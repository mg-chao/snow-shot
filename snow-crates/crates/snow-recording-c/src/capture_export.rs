//! Whole-recording exports use the same immutable clip plans and workers as trims.
use super::clip::{SnowRecordingClipExportOptions, SnowRecordingClipOptions};
use super::*;
use snow_recording_export::{
    StreamingEncoderConfig,
    clip::{CaptureFile, ClipExportOptions, ClipExportPlan, ClipExportPreset, ClipSource},
    playback::ClipExportTask,
};
use std::sync::Arc;

pub(super) const PROGRESS_VERSION: u32 = 2;

#[repr(C)]
pub struct SnowRecordingRenderProgress {
    pub(super) version: u32,
    pub(super) struct_size: u32,
    pub(super) state: u32,
    pub(super) stage: u32,
    pub(super) percent: f32,
    pub(super) duration_ms: u64,
}

pub struct SnowRecordingSourceImpl {
    capture: StreamingEncoderConfig,
    original: CaptureFile,
    edits: ClipExportOptions,
    // Only an optional size upgrade may replace the original MP4.
    destination: Option<PathBuf>,
    prepared: Option<ClipExportPlan>,
    active_tasks: Arc<AtomicUsize>,
}

impl SnowRecordingSourceImpl {
    fn new(
        capture: StreamingEncoderConfig,
        original: CaptureFile,
        edits: ClipExportOptions,
        destination: Option<PathBuf>,
    ) -> Self {
        Self {
            original,
            capture,
            edits,
            destination,
            prepared: None,
            active_tasks: Default::default(),
        }
    }

    fn verify_original(&self) -> Result<(), ScreenRecorderError> {
        self.original.open_verified(&self.capture.output_path)?;
        Ok(())
    }

    fn plan(&self) -> Result<ClipExportPlan, ScreenRecorderError> {
        let source = Arc::new(ClipSource::open_capture(
            self.capture.clone(),
            &self.original,
        )?);
        let range = source.range(0, source.frame_count())?;
        Ok(ClipExportPlan::new(source, range, &self.edits)?)
    }

    fn render_async(&self) -> Result<(ClipExportTask, u64), ScreenRecorderError> {
        let plan = match &self.prepared {
            Some(plan) => plan.clone(),
            None => self.plan()?,
        };
        let duration_ms = plan.duration_ms();
        let task = match &self.destination {
            Some(destination) => ClipExportTask::start_delivery(plan, destination.clone(), false)?,
            None => ClipExportTask::start_upgrade(plan)?,
        };
        Ok((task, duration_ms))
    }

    fn discard(&self) -> Result<(), ScreenRecorderError> {
        if self.destination.is_none() {
            return Err(ScreenRecorderError::InvalidConfig(
                "the original recording is retained".into(),
            ));
        }
        self.original.discard(&self.capture.output_path)?;
        Ok(())
    }
}

pub struct SnowRecordingRenderTaskImpl {
    task: ClipExportTask,
    duration_ms: u64,
    active_tasks: Arc<AtomicUsize>,
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_take_capture(
    session: *mut SnowRecordingSessionImpl,
) -> *mut PublishedCapture {
    let Some(session) = recording_session_mut(session) else {
        return ptr::null_mut();
    };
    let Some(published) = session.published.take() else {
        set_last_error("no published MP4 capture is available");
        return ptr::null_mut();
    };
    clear_last_error();
    Box::into_raw(Box::new(published))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_capture_destroy(published: *mut PublishedCapture) {
    if !published.is_null() {
        drop(unsafe { Box::from_raw(published) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_capture_prepare_export(
    published: *const PublishedCapture,
    capture: *const SnowRecordingClipOptions,
    destination: *const c_char,
    options: *const SnowRecordingClipExportOptions,
    out: *mut *mut SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    if out.is_null() {
        set_last_error("playback out_source is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out = ptr::null_mut() };
    let Some(published) = (unsafe { published.as_ref() }) else {
        set_last_error("playback capture is null");
        return SnowRecordingResult::InvalidArgument;
    };
    let parsed = (|| -> Result<_, String> {
        let destination = unsafe { clip::path(destination) }?;
        let capture = unsafe { clip::recorded_config(&published.path, capture) }?;
        let edits = unsafe { clip::export_options(options) }?;
        if published.path == destination
            || capture.format != ExportFormat::Mp4
            || !edits.playback_overlay.enabled()
            || edits
                .target
                .as_ref()
                .is_some_and(|target| target.format == ExportFormat::M4a)
        {
            return Err(
                "playback export requires a separate MP4 source and a video overlay".into(),
            );
        }
        Ok((capture, edits, destination))
    })();
    let (capture, edits, destination) = match parsed {
        Ok(value) => value,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    let source = SnowRecordingSourceImpl::new(
        capture,
        published.original.clone(),
        edits,
        Some(destination),
    );
    if let Err(error) = source.verify_original() {
        set_last_error(error);
        return SnowRecordingResult::IoError;
    }
    unsafe { *out = Box::into_raw(Box::new(source)) };
    clear_last_error();
    SnowRecordingResult::Ok
}

/// Every attempt must refer to the MP4 identified before publication.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_capture_prepare_mp4_upgrade(
    published: *const PublishedCapture,
    capture: *const SnowRecordingClipOptions,
    export_preset: u32,
    out: *mut *mut SnowRecordingSourceImpl,
) -> SnowRecordingResult {
    if out.is_null() {
        set_last_error("upgrade out_source is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out = ptr::null_mut() };
    let Some(published) = (unsafe { published.as_ref() }) else {
        set_last_error("upgrade capture is null");
        return SnowRecordingResult::InvalidArgument;
    };
    let parsed = (|| -> Result<_, String> {
        let capture = unsafe { clip::recorded_config(&published.path, capture) }?;
        Ok((capture, parse_export_preset(export_preset)?))
    })();
    let (capture, preset) = match parsed {
        Ok(value) => value,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    if capture.format != ExportFormat::Mp4 {
        set_last_error("a preset upgrade requires an MP4 capture");
        return SnowRecordingResult::InvalidArgument;
    }
    if let Err(error) = published.original.open_verified(&published.path) {
        set_last_error(error);
        return SnowRecordingResult::IoError;
    }
    clear_last_error();
    if let Some(preset) = preset {
        let edits = ClipExportOptions {
            export_preset: ClipExportPreset::HigherEffort(preset),
            ..Default::default()
        };
        let mut upgrade =
            SnowRecordingSourceImpl::new(capture, published.original.clone(), edits, None);
        if let Ok(plan) = upgrade.plan() {
            if !plan.is_preset_upgrade() {
                return SnowRecordingResult::Ok;
            }
            upgrade.prepared = Some(plan);
        }
        unsafe { *out = Box::into_raw(Box::new(upgrade)) };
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
    match source.render_async() {
        Ok((task, duration_ms)) => {
            let task = SnowRecordingRenderTaskImpl {
                duration_ms,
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
    unsafe {
        copy_text(
            &source.capture.output_path.to_string_lossy(),
            buffer,
            capacity,
        )
    }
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
    match source.discard() {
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
    let Some(upgrade) = (unsafe { source.as_ref() }).filter(|source| source.destination.is_none())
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
    let header = unsafe { ptr::read_unaligned(progress.cast::<OptionsHeader>()) };
    if header.version != PROGRESS_VERSION
        || (header.struct_size as usize) < std::mem::size_of::<SnowRecordingRenderProgress>()
    {
        return SnowRecordingResult::InvalidArgument;
    }
    let snapshot = task.task.snapshot();
    let state = snapshot.state;
    let stage = if snapshot.percent >= 98.0 { 2 } else { 1 };
    let value = SnowRecordingRenderProgress {
        version: PROGRESS_VERSION,
        struct_size: std::mem::size_of::<SnowRecordingRenderProgress>() as u32,
        state,
        stage,
        percent: snapshot.percent.clamp(0.0, 100.0),
        duration_ms: task.duration_ms,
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
    unsafe { copy_text(&snapshot.error, buffer, capacity) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_render_task_source_changed(
    task: *const SnowRecordingRenderTaskImpl,
) -> u8 {
    unsafe { task.as_ref() }.is_some_and(|task| task.task.snapshot().source_changed) as u8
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
    fn null_opaque_handles_fail_without_accessing_buffers() {
        let mut task = ptr::null_mut();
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
        unsafe {
            snow_recording_source_destroy(ptr::null_mut());
            snow_recording_render_task_destroy(ptr::null_mut());
        }
    }
}
