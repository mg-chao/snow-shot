//! Versioned, explicitly owned deferred sources and cancellable render tasks.
use super::clip::SnowRecordingClipOptions;
use super::*;
use snow_recording_export::{
    RecordingExportError, StreamingEncoderConfig,
    clip::{CaptureFile, ClipExportOptions, ClipExportPlan, ClipExportPreset, ClipSource},
};
use snow_screen_recorder::{
    DeferredRecordingOptions, DeferredRecordingSession, DeferredRecordingSource,
    DeferredRenderState, DeferredRenderTask, ExportStage, PlaybackOverlay,
};
use std::path::Path;
use std::sync::Arc;

const OPTIONS_VERSION: u32 = 3;
const PROGRESS_VERSION: u32 = 1;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowRecordingDeferredOptions {
    version: u32,
    struct_size: u32,
    overlay: u32,
    progress_bar_rgba: u32,
    working_directory_utf8: *const c_char,
    progress_bar_size: u32,
    export_preset: u32,
}

#[repr(C)]
pub struct SnowRecordingRenderProgress {
    version: u32,
    struct_size: u32,
    state: u32,
    stage: u32,
    percent: f32,
    completed_pts: u64,
    total_pts: u64,
    duration_ms: u64,
}

enum RenderSource {
    Deferred(DeferredRecordingSource),
    Upgrade(Box<FullRecordingUpgrade>),
}
struct FullRecordingUpgrade {
    capture: StreamingEncoderConfig,
    original: Option<CaptureFile>,
    preset: VideoEncodingSpeed,
    prepared: Option<ClipExportPlan>,
}

impl FullRecordingUpgrade {
    fn verify_original(&self) -> Result<(), ScreenRecorderError> {
        self.original
            .as_ref()
            .ok_or(RecordingExportError::SourceChanged)?
            .open_verified(&self.capture.output_path)?;
        Ok(())
    }

    fn plan(&self) -> Result<ClipExportPlan, ScreenRecorderError> {
        self.verify_original()?;
        let source = Arc::new(ClipSource::open(
            &self.capture.output_path,
            Some(self.capture.clone()),
        )?);
        self.verify_original()?;
        let range = source.range(0, source.frame_count())?;
        Ok(ClipExportPlan::new(
            source,
            range,
            &ClipExportOptions {
                export_preset: ClipExportPreset::HigherEffort(self.preset),
                ..Default::default()
            },
        )?)
    }
}

impl RenderSource {
    fn path(&self) -> &Path {
        match self {
            Self::Deferred(source) => source.path(),
            Self::Upgrade(source) => &source.capture.output_path,
        }
    }
    fn render_async(&self) -> Result<DeferredRenderTask, ScreenRecorderError> {
        match self {
            Self::Deferred(source) => source.render_async(),
            Self::Upgrade(source) => {
                let plan = match &source.prepared {
                    Some(plan) => plan.clone(),
                    None => source.plan()?,
                };
                Ok(DeferredRenderTask::start_upgrade(plan)?)
            }
        }
    }
    fn discard(&self) -> Result<(), ScreenRecorderError> {
        match self {
            Self::Deferred(source) => source.discard(),
            Self::Upgrade(_) => Err(ScreenRecorderError::InvalidConfig(
                "the original recording is retained".into(),
            )),
        }
    }
}

pub struct SnowRecordingSourceImpl {
    source: RenderSource,
    active_tasks: Arc<AtomicUsize>,
}

pub struct SnowRecordingRenderTaskImpl {
    task: DeferredRenderTask,
    active_tasks: Arc<AtomicUsize>,
}

impl Drop for SnowRecordingRenderTaskImpl {
    fn drop(&mut self) {
        // Task teardown joins before decrementing the source's lease count.
        self.task.cancel();
    }
}

unsafe fn parse_options(
    options: *const SnowRecordingDeferredOptions,
) -> Result<DeferredRecordingOptions, String> {
    if options.is_null() {
        return Err("deferred recording options are null".into());
    }
    let header =
        unsafe { ptr::read_unaligned(options.cast::<SnowCaptureDirectRecordingConfigHeader>()) };
    let required = match header.version {
        1 => std::mem::offset_of!(SnowRecordingDeferredOptions, progress_bar_size),
        2 => std::mem::offset_of!(SnowRecordingDeferredOptions, export_preset),
        OPTIONS_VERSION => std::mem::size_of::<SnowRecordingDeferredOptions>(),
        _ => return Err("unsupported deferred recording options version".into()),
    };
    if (header.struct_size as usize) < required {
        return Err("deferred recording options are too small".into());
    }
    // Read just the supplied prefix. Version 1 ends after the directory pointer.
    let mut value: SnowRecordingDeferredOptions = unsafe { std::mem::zeroed() };
    unsafe { ptr::copy_nonoverlapping(options.cast::<u8>(), (&raw mut value).cast(), required) };
    let options = value;
    let playback_overlay = match options.overlay {
        0 => PlaybackOverlay::None,
        1 => PlaybackOverlay::ProgressBar {
            rgba: packed_rgba(options.progress_bar_rgba),
            height: if options.progress_bar_size == 0 {
                PlaybackOverlay::DEFAULT_BAR_HEIGHT
            } else {
                options.progress_bar_size
            },
        },
        2 => PlaybackOverlay::PlaybackTime {
            rgba: [255, 255, 255, 255],
        },
        _ => return Err("invalid playback overlay".into()),
    };
    playback_overlay.validate()?;
    let working_directory = if options.working_directory_utf8.is_null() {
        None
    } else {
        let value = unsafe { CStr::from_ptr(options.working_directory_utf8) }
            .to_str()
            .map_err(|_| "deferred working directory must be UTF-8")?;
        if value.is_empty() {
            return Err("deferred working directory must not be empty".into());
        }
        Some(PathBuf::from(value))
    };
    Ok(DeferredRecordingOptions {
        working_directory,
        playback_overlay,
        export_preset: parse_export_preset(options.export_preset)?,
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_create_deferred(
    config: *const SnowCaptureDirectRecordingConfig,
    options: *const SnowRecordingDeferredOptions,
    out_session: *mut *mut SnowRecordingSessionImpl,
) -> SnowRecordingResult {
    if out_session.is_null() {
        set_last_error("deferred recording out_session is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out_session = ptr::null_mut() };
    let parsed = unsafe { read_direct_recording_config(config) }.and_then(|raw| {
        let mut config = parse_direct_recording_config(&raw)?;
        let options = unsafe { parse_options(options) }?;
        // The time badge uses the application font even when no keycaps are enabled.
        // Retaining its style must not enable keyboard observation or keycap rendering.
        if matches!(
            options.playback_overlay,
            PlaybackOverlay::PlaybackTime { .. }
        ) && config.keyboard.is_none()
        {
            let font_config = SnowCaptureDirectRecordingConfig {
                show_keyboard: 1,
                ..raw
            };
            config.keyboard = parse_keyboard_config(&font_config)?;
        }
        Ok((config, options))
    });
    let (config, options) = match parsed {
        Ok(parsed) => parsed,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    match DeferredRecordingSession::create(config, options) {
        Ok(recording) => {
            let session = SnowRecordingSessionImpl {
                recording: Some(RecordingSessionKind::Deferred(Box::new(recording))),
                state: RecordingState::Created,
            };
            LIVE_RECORDING_SESSIONS.fetch_add(1, Ordering::Relaxed);
            unsafe { *out_session = Box::into_raw(Box::new(session)) };
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            let result = direct_result_for_error(&error);
            set_last_error(error);
            result
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_finalize_deferred(
    session: *mut SnowRecordingSessionImpl,
    out_source: *mut *mut SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    if out_source.is_null() {
        set_last_error("deferred out_source is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out_source = ptr::null_mut() };
    let Some(session) = recording_session_mut(session) else {
        return SnowRecordingResult::InvalidArgument;
    };
    if !matches!(
        session.state,
        RecordingState::Running | RecordingState::Paused
    ) || !matches!(session.recording, Some(RecordingSessionKind::Deferred(_)))
    {
        set_last_error("finalize_deferred requires a running or paused deferred session");
        return SnowRecordingResult::InvalidState;
    }
    let Some(RecordingSessionKind::Deferred(recording)) = session.recording.take() else {
        return SnowRecordingResult::InternalError;
    };
    session.state = RecordingState::Stopped;
    match (*recording).stop() {
        Ok(source) => {
            let source = SnowRecordingSourceImpl {
                source: RenderSource::Deferred(source),
                active_tasks: Arc::new(AtomicUsize::new(0)),
            };
            unsafe { *out_source = Box::into_raw(Box::new(source)) };
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            let result = direct_result_for_error(&error);
            set_recording_error(error);
            result
        }
    }
}

/// Probe only the finalized file's immutable metadata. An I/O failure retains
/// the request so the render dialog can retry preparation or deliver its original.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_prepare_mp4_upgrade(
    file: *const c_char,
    capture: *const SnowRecordingClipOptions,
    export_preset: u32,
    out: *mut *mut SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    if out.is_null() {
        set_last_error("upgrade out_source is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out = ptr::null_mut() };
    let parsed = (|| -> Result<_, String> {
        let path = unsafe { clip::path(file) }?;
        let capture =
            unsafe { clip::recorded_config(&path, capture) }?.ok_or("missing capture settings")?;
        Ok((capture, parse_export_preset(export_preset)?))
    })();
    let (capture, preset) = match parsed {
        Ok(value) => value,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    clear_last_error();
    if capture.format != ExportFormat::Mp4 {
        return SnowRecordingResult::Ok;
    }
    if let Some(preset) = preset {
        let mut upgrade = FullRecordingUpgrade {
            original: CaptureFile::read(&capture.output_path).ok(),
            capture,
            preset,
            prepared: None,
        };
        if let Ok(plan) = upgrade.plan() {
            if !plan.is_preset_upgrade() {
                return SnowRecordingResult::Ok;
            }
            upgrade.prepared = Some(plan);
        }
        unsafe {
            *out = Box::into_raw(Box::new(SnowRecordingSourceImpl {
                source: RenderSource::Upgrade(Box::new(upgrade)),
                active_tasks: Arc::new(AtomicUsize::new(0)),
            }))
        };
    }
    SnowRecordingResult::Ok
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_source_render_start(
    source: *mut SnowRecordingSourceImpl,
    out_task: *mut *mut SnowRecordingRenderTaskImpl,
) -> SnowRecordingResult {
    if out_task.is_null() {
        set_last_error("render out_task is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out_task = ptr::null_mut() };
    let Some(source) = (unsafe { source.as_ref() }) else {
        set_last_error("render source is null");
        return SnowRecordingResult::InvalidArgument;
    };
    if source
        .active_tasks
        .compare_exchange(0, 1, Ordering::AcqRel, Ordering::Acquire)
        .is_err()
    {
        set_last_error("source already has a render task");
        return SnowRecordingResult::InvalidState;
    }
    match source.source.render_async() {
        Ok(task) => {
            let task = SnowRecordingRenderTaskImpl {
                task,
                active_tasks: Arc::clone(&source.active_tasks),
            };
            unsafe { *out_task = Box::into_raw(Box::new(task)) };
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            source.active_tasks.store(0, Ordering::Release);
            let result = direct_result_for_error(&error);
            set_last_error(error);
            result
        }
    }
}

unsafe fn copy_text(value: &str, buffer: *mut c_char, capacity: usize) -> usize {
    let value = sanitize_cstring(value);
    let bytes = value.as_bytes();
    if !buffer.is_null() && capacity > 0 {
        let count = bytes.len().min(capacity - 1);
        unsafe {
            ptr::copy_nonoverlapping(bytes.as_ptr(), buffer.cast(), count);
            *buffer.add(count) = 0;
        }
    }
    bytes.len() + 1
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_source_path(
    source: *const SnowRecordingSourceImpl,
    buffer: *mut c_char,
    capacity: usize,
) -> usize {
    let Some(source) = (unsafe { source.as_ref() }) else {
        return 0;
    };
    unsafe { copy_text(&source.source.path().to_string_lossy(), buffer, capacity) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_source_discard(
    source: *mut SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    let Some(source) = (unsafe { source.as_ref() }) else {
        set_last_error("discard source is null");
        return SnowRecordingResult::InvalidArgument;
    };
    if source
        .active_tasks
        .compare_exchange(0, usize::MAX, Ordering::AcqRel, Ordering::Acquire)
        .is_err()
    {
        set_last_error("cannot discard a source with an active render task");
        return SnowRecordingResult::InvalidState;
    }
    match source.source.discard() {
        Ok(()) => {
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            source.active_tasks.store(0, Ordering::Release);
            let result = direct_result_for_error(&error);
            set_last_error(error);
            result
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_source_verify_original(
    source: *const SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    let Some(RenderSource::Upgrade(upgrade)) =
        (unsafe { source.as_ref() }).map(|source| &source.source)
    else {
        set_last_error("source is not a full recording upgrade");
        return SnowRecordingResult::InvalidArgument;
    };
    match upgrade.verify_original() {
        Ok(()) => {
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            let result = direct_result_for_error(&error);
            set_last_error(error);
            result
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_source_destroy(source: *mut SnowRecordingSourceImpl) {
    if !source.is_null() {
        unsafe { drop(Box::from_raw(source)) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_poll(
    task: *const SnowRecordingRenderTaskImpl,
    progress: *mut SnowRecordingRenderProgress,
) -> SnowRecordingResult {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return SnowRecordingResult::InvalidArgument;
    };
    if progress.is_null() {
        return SnowRecordingResult::InvalidArgument;
    }
    let header =
        unsafe { ptr::read_unaligned(progress.cast::<SnowCaptureDirectRecordingConfigHeader>()) };
    if header.version != PROGRESS_VERSION
        || (header.struct_size as usize) < std::mem::size_of::<SnowRecordingRenderProgress>()
    {
        return SnowRecordingResult::InvalidArgument;
    }
    let snapshot = task.task.snapshot();
    let state = match snapshot.state {
        DeferredRenderState::Running => 0,
        DeferredRenderState::Succeeded => 1,
        DeferredRenderState::Canceled => 2,
        DeferredRenderState::Failed => 3,
    };
    let stage = match snapshot.stage {
        ExportStage::Plan => 0,
        ExportStage::Mux | ExportStage::Finalize => 2,
        _ => 1,
    };
    let value = SnowRecordingRenderProgress {
        version: PROGRESS_VERSION,
        struct_size: std::mem::size_of::<SnowRecordingRenderProgress>() as u32,
        state,
        stage,
        percent: snapshot.percent.clamp(0.0, 100.0),
        completed_pts: snapshot.completed_frames,
        total_pts: snapshot.total_frames,
        duration_ms: snapshot.duration_ms,
    };
    unsafe { ptr::write_unaligned(progress, value) };
    SnowRecordingResult::Ok
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_cancel(
    task: *mut SnowRecordingRenderTaskImpl,
) -> SnowRecordingResult {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return SnowRecordingResult::InvalidArgument;
    };
    task.task.cancel();
    SnowRecordingResult::Ok
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_error(
    task: *const SnowRecordingRenderTaskImpl,
    buffer: *mut c_char,
    capacity: usize,
) -> usize {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return 0;
    };
    let snapshot = task.task.snapshot();
    unsafe { copy_text(snapshot.error.as_deref().unwrap_or(""), buffer, capacity) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_source_changed(
    task: *const SnowRecordingRenderTaskImpl,
) -> u8 {
    unsafe { task.as_ref() }.is_some_and(|task| task.task.snapshot().source_changed) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_output_path(
    task: *const SnowRecordingRenderTaskImpl,
    buffer: *mut c_char,
    capacity: usize,
) -> usize {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return 0;
    };
    let snapshot = task.task.snapshot();
    let output = snapshot
        .output_path
        .as_deref()
        .map(|path| path.to_string_lossy());
    unsafe { copy_text(output.as_deref().unwrap_or(""), buffer, capacity) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_destroy(
    task: *mut SnowRecordingRenderTaskImpl,
) {
    if task.is_null() {
        return;
    }
    let task = unsafe { Box::from_raw(task) };
    let active_tasks = Arc::clone(&task.active_tasks);
    drop(task);
    active_tasks.store(0, Ordering::Release);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn string_getter_queries_size_terminates_and_preserves_guard() {
        let mut bytes = [0x7fu8; 5];
        let required = unsafe { copy_text("abcdef", bytes.as_mut_ptr().cast(), 4) };
        assert_eq!(required, 7);
        assert_eq!(&bytes, b"abc\0\x7f");
        assert_eq!(unsafe { copy_text("abcdef", ptr::null_mut(), 0) }, 7);
        assert_eq!(unsafe { copy_text("", ptr::null_mut(), 0) }, 1);
    }

    #[test]
    fn options_validate_header_without_reading_later_fields() {
        let header = SnowCaptureDirectRecordingConfigHeader {
            version: 1,
            struct_size: 8,
        };
        assert!(unsafe { parse_options((&raw const header).cast()) }.is_err());
        assert!(unsafe { parse_options(ptr::null()) }.is_err());
    }

    #[test]
    fn deferred_creation_accepts_every_supported_c_prefix_and_owns_strings() {
        let _guard = SESSION_TEST_LOCK
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        for version in 1..=DIRECT_RECORDING_CONFIG_VERSION {
            let output = CString::new("retained.mp4").unwrap();
            let mut raw = crate::tests::direct_config(&output);
            raw.version = version;
            raw.struct_size = direct_config_size(version).unwrap();
            raw.system_audio_gain_db = -9;
            raw.microphone_gain_db = 6;
            if version == 2 {
                raw.mouse_trail_duration_ms = 0;
            }
            let prefix = unsafe {
                std::slice::from_raw_parts((&raw const raw).cast::<u8>(), raw.struct_size as usize)
            }
            .to_vec();
            let options = SnowRecordingDeferredOptions {
                version: OPTIONS_VERSION,
                struct_size: std::mem::size_of::<SnowRecordingDeferredOptions>() as u32,
                overlay: 2,
                progress_bar_rgba: 0x1677ffff,
                progress_bar_size: 0,
                export_preset: 0,
                working_directory_utf8: ptr::null(),
            };
            let mut session = ptr::null_mut();
            assert_eq!(
                unsafe {
                    snow_recording_session_create_deferred(
                        prefix.as_ptr().cast(),
                        &options,
                        &mut session,
                    )
                },
                SnowRecordingResult::Ok,
                "version={version}"
            );
            drop(output);
            drop(prefix);
            assert!(!session.is_null());
            let control = recording_audio_control(session).unwrap();
            assert_eq!(
                control.gain_db(AudioSourceKind::System),
                if version >= 11 { -9 } else { 0 }
            );
            assert_eq!(
                control.gain_db(AudioSourceKind::Microphone),
                if version >= 11 { 6 } else { 0 }
            );
            assert_eq!(snow_recording_session_set_audio_gain(session, 0, 12), 1);
            assert_eq!(snow_recording_session_set_audio_gain(session, 1, -12), 1);
            assert_eq!(snow_recording_session_set_audio_gain(session, 1, 25), 0);
            assert_eq!(control.gain_db(AudioSourceKind::System), 12);
            assert_eq!(control.gain_db(AudioSourceKind::Microphone), -12);
            assert_eq!(snow_recording_session_set_audio_metering(session, 3), 1);
            assert_eq!(snow_recording_session_set_audio_metering(session, 4), 0);
            let mut levels = SnowRecordingAudioLevels::default();
            assert_eq!(
                unsafe { snow_recording_session_take_audio_levels(session, &mut levels) },
                1
            );
            assert_eq!(levels.system_audio.status, 0);
            assert_eq!(levels.microphone.peak, 0.0);
            let windows = [10u32, 20];
            let exclusions = SnowCaptureExclusions {
                windows: windows.as_ptr(),
                window_count: windows.len(),
                processes: ptr::null(),
                process_count: 0,
            };
            let mut generation = 0;
            assert_eq!(
                unsafe {
                    snow_recording_session_request_exclusions(
                        session,
                        &exclusions,
                        windows.as_ptr(),
                        1,
                        &mut generation,
                    )
                },
                1
            );
            let mut status = SnowRecordingExclusionStatus::default();
            assert_eq!(
                unsafe { snow_recording_session_exclusion_status(session, &mut status) },
                1
            );
            assert_eq!(status.requested_generation, generation);
            #[cfg(not(target_os = "macos"))]
            assert_eq!(status.applied_generation, generation);
            assert_eq!(
                snow_recording_session_request_stop(session),
                SnowRecordingResult::InvalidState
            );
            let mut source = ptr::null_mut();
            assert_eq!(
                unsafe { snow_recording_session_finalize_deferred(session, &mut source) },
                SnowRecordingResult::InvalidState
            );
            assert!(source.is_null());
            unsafe { snow_recording_session_destroy(session) };
        }
    }

    #[test]
    fn null_opaque_handles_fail_without_accessing_buffers() {
        let mut source = ptr::null_mut();
        let mut task = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_session_finalize_deferred(ptr::null_mut(), &mut source) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(
            unsafe { snow_recording_source_render_start(ptr::null_mut(), &mut task) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(
            unsafe { snow_recording_source_discard(ptr::null_mut()) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(
            unsafe { snow_recording_render_task_cancel(ptr::null_mut()) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(
            unsafe { snow_recording_render_task_poll(ptr::null_mut(), ptr::null_mut()) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(
            unsafe { snow_recording_render_task_output_path(ptr::null_mut(), ptr::null_mut(), 0) },
            0
        );
        unsafe {
            snow_recording_source_destroy(ptr::null_mut());
            snow_recording_render_task_destroy(ptr::null_mut());
        }
    }

    #[test]
    fn deferred_options_own_working_directory_and_overlay() {
        let directory = CString::new("working directory").unwrap();
        let raw = SnowRecordingDeferredOptions {
            version: OPTIONS_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingDeferredOptions>() as u32,
            overlay: 1,
            progress_bar_rgba: 0x1677ff80,
            progress_bar_size: 29,
            export_preset: 5,
            working_directory_utf8: directory.as_ptr(),
        };
        let parsed = unsafe { parse_options(&raw) }.unwrap();
        drop(directory);
        assert_eq!(parsed.export_preset, Some(VideoEncodingSpeed::Placebo));
        assert_eq!(
            parsed.working_directory,
            Some(PathBuf::from("working directory"))
        );
        assert!(matches!(
            parsed.playback_overlay,
            PlaybackOverlay::ProgressBar {
                rgba: [22, 119, 255, 128],
                height: 29
            }
        ));
        let legacy = SnowRecordingDeferredOptions {
            version: 1,
            struct_size: std::mem::offset_of!(SnowRecordingDeferredOptions, progress_bar_size)
                as u32,
            working_directory_utf8: ptr::null(),
            ..raw
        };
        assert!(matches!(
            unsafe { parse_options(&legacy) }.unwrap().playback_overlay,
            PlaybackOverlay::ProgressBar { height: 12, .. }
        ));
        for size in [2, 33] {
            let invalid = SnowRecordingDeferredOptions {
                progress_bar_size: size,
                working_directory_utf8: ptr::null(),
                ..raw
            };
            assert!(unsafe { parse_options(&invalid) }.is_err());
        }
        let invalid = SnowRecordingDeferredOptions {
            overlay: 99,
            working_directory_utf8: ptr::null(),
            ..raw
        };
        assert!(unsafe { parse_options(&invalid) }.is_err());
    }
}
