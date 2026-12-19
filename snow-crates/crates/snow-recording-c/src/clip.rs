use super::*;
use snow_recording_export::PlaybackSpeed;
use snow_recording_export::StreamingEncoderConfig;
use snow_recording_export::clip::{
    ClipExportOptions, ClipExportOutcome, ClipExportPlan, ClipExportPreset, ClipExportTarget,
    ClipSource, ClipVolume,
};
use snow_recording_export::playback::{ClipExportTask, Playback};
use std::sync::Arc;

const CLIP_EXPORT_OPTIONS_VERSION: u32 = 3;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SnowRecordingPlaybackOptions {
    overlay: u32,
    progress_bar_rgba: u32,
    progress_bar_size: u32,
    keyboard_font_family_utf8: *const c_char,
    keyboard_cjk_font_family_utf8: *const c_char,
    keyboard_font_weight: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowRecordingClipOptions {
    version: u32,
    struct_size: u32,
    format: u32,
    codec: u32,
    preset: u32,
    quality: u32,
    fps: u32,
    hardware: u32,
    loop_images: u32,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowRecordingClipExportOptions {
    version: u32,
    struct_size: u32,
    target: SnowRecordingClipOptions,
    maximum_width: u32,
    maximum_height: u32,
    audio_bitrate_kbps: u32,
    speed_percent: u32,
    volume_percent: u32,
    export_preset: u32,
    playback: SnowRecordingPlaybackOptions,
}

impl SnowRecordingClipOptions {
    fn video_settings(&self) -> Result<(VideoCodec, VideoEncodeConfig), String> {
        if self.quality > 100
            || !(1..=1000).contains(&self.fps)
            || self.hardware > 1
            || self.loop_images > 1
        {
            return Err("invalid clip settings".into());
        }
        let codec = match self.codec {
            0 => VideoCodec::H264,
            1 => VideoCodec::H265,
            _ => return Err("invalid clip codec".into()),
        };
        let speed = video_preset(self.preset).ok_or("invalid clip preset")?;
        Ok((
            codec,
            VideoEncodeConfig {
                quality: self.quality as u8,
                speed,
            },
        ))
    }
}

pub(super) unsafe fn export_options(
    options: *const SnowRecordingClipExportOptions,
) -> Result<ClipExportOptions, String> {
    let options =
        unsafe { read_options(options, CLIP_EXPORT_OPTIONS_VERSION, "clip export options") }?;
    let target = &options.target;
    let target = if target.version == 0 {
        None
    } else {
        if target.version != 1
            || (target.struct_size as usize) < std::mem::size_of::<SnowRecordingClipOptions>()
        {
            return Err("unsupported clip target".into());
        }
        let format = parse_output_format(target.format)?;
        let (codec, video) = if format == ExportFormat::M4a {
            (VideoCodec::H264, VideoEncodeConfig::default())
        } else {
            if options.maximum_width == 0 || options.maximum_height == 0 {
                return Err("invalid clip target dimensions".into());
            }
            target.video_settings()?
        };
        if !format.is_animated_image() && !(8..=192).contains(&options.audio_bitrate_kbps) {
            return Err("invalid clip audio bitrate".into());
        }
        Some(ClipExportTarget {
            format,
            maximum_size: (options.maximum_width, options.maximum_height),
            fps: target.fps,
            codec,
            video,
            execution_mode: format.encoder_mode(target.hardware != 0),
            loop_images: target.loop_images != 0,
            audio_bitrate_kbps: options.audio_bitrate_kbps as u16,
        })
    };
    let export_preset = match options.export_preset {
        0 => ClipExportPreset::Disabled,
        preset => ClipExportPreset::HigherEffort(
            video_preset(preset - 1).ok_or("invalid export encoding preset")?,
        ),
    };
    use snow_recording_model::PlaybackOverlay;
    let playback = options.playback;
    let playback_overlay = match playback.overlay {
        0 => PlaybackOverlay::None,
        1 => PlaybackOverlay::ProgressBar {
            rgba: packed_rgba(playback.progress_bar_rgba),
            height: if playback.progress_bar_size == 0 {
                PlaybackOverlay::DEFAULT_BAR_HEIGHT
            } else {
                playback.progress_bar_size
            },
        },
        2 => PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
        _ => return Err("invalid playback overlay".into()),
    };
    playback_overlay.validate()?;
    let playback_font = if matches!(playback_overlay, PlaybackOverlay::PlaybackTime { .. }) {
        unsafe {
            parse_font(
                playback.keyboard_font_family_utf8,
                playback.keyboard_cjk_font_family_utf8,
                playback.keyboard_font_weight,
            )
        }?
    } else {
        None
    };
    Ok(ClipExportOptions {
        playback_overlay,
        playback_font,
        target,
        export_preset,
        speed: PlaybackSpeed::from_percent(options.speed_percent)?,
        volume: ClipVolume::from_percent(options.volume_percent)?,
    })
}

#[repr(C)]
pub struct SnowRecordingClipInfo {
    width: u32,
    height: u32,
    duration_us: u64,
    frame_count: u64,
}
#[repr(C)]
pub struct SnowRecordingClipPreview {
    revision: u64,
    position_us: u64,
    playing: u32,
    rgba: *const u8,
    byte_count: usize,
}
pub struct SnowRecordingClipImpl {
    source: Arc<ClipSource>,
    playback: Playback,
}
pub struct SnowRecordingClipFrameImpl {
    _pixels: Arc<snow_memory::RasterBuffer>,
}
pub struct SnowRecordingClipExportPlanImpl(ClipExportPlan);
pub struct SnowRecordingClipExportResultImpl(ClipExportOutcome);
pub struct SnowRecordingClipExportImpl {
    task: ClipExportTask,
}

pub(super) unsafe fn path(value: *const c_char) -> Result<PathBuf, String> {
    if value.is_null() {
        return Err("clip path is null".into());
    }
    let value = unsafe { CStr::from_ptr(value) }
        .to_str()
        .map_err(|e| e.to_string())?;
    if value.is_empty() {
        return Err("clip path is empty".into());
    }
    Ok(value.into())
}

pub(super) unsafe fn recorded_config(
    file: &std::path::Path,
    options: *const SnowRecordingClipOptions,
) -> Result<StreamingEncoderConfig, String> {
    let options = unsafe { read_options(options, 1, "clip options") }?;
    let format = parse_output_format(options.format)?;
    if format == ExportFormat::M4a {
        Ok(StreamingEncoderConfig::audio_only(
            file.to_owned(),
            Vec::new(),
        ))
    } else {
        let (codec, video) = options.video_settings()?;
        Ok(StreamingEncoderConfig {
            output_path: file.to_owned(),
            format,
            codec,
            video,
            width: 1,
            height: 1,
            fps: options.fps,
            execution_mode: format.encoder_mode(options.hardware != 0),
            encode_threads: 0,
            audio: Vec::new(),
            loop_animated_images: options.loop_images != 0,
        })
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_open(
    file: *const c_char,
    options: *const SnowRecordingClipOptions,
) -> *mut SnowRecordingClipImpl {
    let result = (|| -> Result<_, String> {
        let file = unsafe { path(file) }?;
        let config = unsafe { recorded_config(&file, options) }?;
        let source = ClipSource::open(&file, config).map_err(|e| e.to_string())?;
        open_playback(source)
    })();
    into_handle(result)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_capture_open_clip(
    published: *const PublishedCapture,
    options: *const SnowRecordingClipOptions,
) -> *mut SnowRecordingClipImpl {
    let result = (|| -> Result<_, String> {
        let published = unsafe { published.as_ref() }.ok_or("playback capture is null")?;
        let config = unsafe { recorded_config(&published.path, options) }?;
        if config.format != ExportFormat::Mp4 {
            return Err("a playback capture must be an MP4".into());
        }
        let source =
            ClipSource::open_capture(config, &published.original).map_err(|e| e.to_string())?;
        open_playback(source)
    })();
    into_handle(result)
}

fn open_playback(source: ClipSource) -> Result<SnowRecordingClipImpl, String> {
    let playback = Playback::open(source.clone()).map_err(|e| e.to_string())?;
    Ok(SnowRecordingClipImpl {
        source: Arc::new(source),
        playback,
    })
}

fn into_handle<T>(result: Result<T, String>) -> *mut T {
    match result {
        Ok(value) => {
            clear_last_error();
            Box::into_raw(Box::new(value))
        }
        Err(error) => {
            set_last_error(error);
            ptr::null_mut()
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_destroy(clip: *mut SnowRecordingClipImpl) {
    if !clip.is_null() {
        drop(unsafe { Box::from_raw(clip) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_info(
    clip: *const SnowRecordingClipImpl,
    info: *mut SnowRecordingClipInfo,
) -> u8 {
    let (Some(clip), Some(info)) = (unsafe { clip.as_ref() }, unsafe { info.as_mut() }) else {
        return 0;
    };
    let (width, height) = clip.source.canvas();
    *info = SnowRecordingClipInfo {
        width,
        height,
        duration_us: clip.source.duration_us,
        frame_count: clip.source.frame_count(),
    };
    1
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_boundary(
    clip: *const SnowRecordingClipImpl,
    frame: u64,
) -> u64 {
    unsafe { clip.as_ref() }.map_or(0, |clip| clip.source.boundary(frame))
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_seek(
    clip: *mut SnowRecordingClipImpl,
    frame: u64,
    end: u64,
    play: u8,
) -> u64 {
    let Some(clip) = (unsafe { clip.as_ref() }) else {
        return 0;
    };
    if frame >= end || end > clip.source.frame_count() {
        return 0;
    }
    clip.playback.seek(
        clip.source.boundary(frame),
        clip.source.boundary(end),
        play != 0,
    )
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_set_speed(
    clip: *mut SnowRecordingClipImpl,
    speed_percent: u32,
) -> u64 {
    let Some(clip) = (unsafe { clip.as_ref() }) else {
        set_last_error("clip is null");
        return 0;
    };
    match PlaybackSpeed::from_percent(speed_percent) {
        Ok(speed) => {
            clear_last_error();
            clip.playback.set_speed(speed)
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_set_presentation(
    clip: *mut SnowRecordingClipImpl,
    format: u32,
    volume_percent: u32,
) -> u64 {
    let result = (|| -> Result<u64, String> {
        let clip = unsafe { clip.as_ref() }.ok_or("clip is null")?;
        clip.playback
            .set_presentation(
                parse_output_format(format)?,
                ClipVolume::from_percent(volume_percent)?,
            )
            .map_err(|error| error.to_string())
    })();
    match result {
        Ok(revision) => {
            clear_last_error();
            revision
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_acquire(
    clip: *const SnowRecordingClipImpl,
    preview: *mut SnowRecordingClipPreview,
) -> *mut SnowRecordingClipFrameImpl {
    let (Some(clip), Some(preview)) = (unsafe { clip.as_ref() }, unsafe { preview.as_mut() })
    else {
        return ptr::null_mut();
    };
    let frame = clip.playback.snapshot();
    *preview = SnowRecordingClipPreview {
        revision: frame.revision,
        position_us: frame.position_us,
        playing: u32::from(frame.playing),
        rgba: if frame.pixels.is_empty() {
            ptr::null()
        } else {
            frame.pixels.as_ptr()
        },
        byte_count: frame.pixels.len(),
    };
    Box::into_raw(Box::new(SnowRecordingClipFrameImpl {
        _pixels: frame.pixels,
    }))
}
unsafe fn text(value: &str, buffer: *mut c_char, capacity: usize) -> usize {
    let value = sanitize_cstring(value);
    let bytes = value.as_bytes();
    if !buffer.is_null() && capacity > 0 {
        unsafe {
            let count = bytes.len().min(capacity - 1);
            ptr::copy_nonoverlapping(bytes.as_ptr(), buffer.cast(), count);
            *buffer.add(count) = 0;
        }
    }
    bytes.len() + 1
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_frame_destroy(frame: *mut SnowRecordingClipFrameImpl) {
    if !frame.is_null() {
        drop(unsafe { Box::from_raw(frame) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_error(
    clip: *const SnowRecordingClipImpl,
    buffer: *mut c_char,
    capacity: usize,
) -> usize {
    unsafe {
        text(
            &clip
                .as_ref()
                .map_or_else(String::new, |clip| clip.playback.snapshot().error),
            buffer,
            capacity,
        )
    }
}
fn prepare(
    clip: Option<&SnowRecordingClipImpl>,
    first: u64,
    end: u64,
    edits: &ClipExportOptions,
) -> Result<ClipExportPlan, String> {
    let clip = clip.ok_or("clip is null")?;
    let range = clip.source.range(first, end).map_err(|e| e.to_string())?;
    ClipExportPlan::new(Arc::clone(&clip.source), range, edits).map_err(|e| e.to_string())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_prepare_export(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    options: *const SnowRecordingClipExportOptions,
) -> *mut SnowRecordingClipExportPlanImpl {
    let result = unsafe { export_options(options) }
        .and_then(|edits| prepare(unsafe { clip.as_ref() }, first, end, &edits));
    into_handle(result.map(SnowRecordingClipExportPlanImpl))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_destroy(
    plan: *mut SnowRecordingClipExportPlanImpl,
) {
    if !plan.is_null() {
        drop(unsafe { Box::from_raw(plan) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_reuses_source(
    plan: *const SnowRecordingClipExportPlanImpl,
) -> u8 {
    unsafe { plan.as_ref() }.is_some_and(|plan| plan.0.reuses_source()) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_is_preset_upgrade(
    plan: *const SnowRecordingClipExportPlanImpl,
) -> u8 {
    unsafe { plan.as_ref() }.is_some_and(|plan| plan.0.is_preset_upgrade()) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_matches(
    a: *const SnowRecordingClipExportPlanImpl,
    b: *const SnowRecordingClipExportPlanImpl,
) -> u8 {
    match (unsafe { a.as_ref() }, unsafe { b.as_ref() }) {
        (Some(a), Some(b)) => a.0.same_output(&b.0) as u8,
        _ => 0,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_deliver(
    plan: *const SnowRecordingClipExportPlanImpl,
    destination: *const c_char,
    replace: u8,
) -> *mut SnowRecordingClipExportImpl {
    let result = (|| -> Result<_, String> {
        let plan = unsafe { plan.as_ref() }.ok_or("export plan is null")?;
        let destination = unsafe { path(destination) }?;
        if replace > 1 {
            return Err("invalid export replacement mode".into());
        }
        let task = ClipExportTask::start_delivery(plan.0.clone(), destination, replace == 1)
            .map_err(|error| error.to_string())?;
        Ok(SnowRecordingClipExportImpl { task })
    })();
    into_handle(result)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_plan_deliver_original(
    plan: *const SnowRecordingClipExportPlanImpl,
    destination: *const c_char,
) -> *mut SnowRecordingClipExportImpl {
    let result = (|| -> Result<_, String> {
        let plan = unsafe { plan.as_ref() }.ok_or("export plan is null")?;
        let destination = (!destination.is_null())
            .then(|| unsafe { path(destination) })
            .transpose()?;
        let task = ClipExportTask::start_original_delivery(plan.0.clone(), destination)
            .map_err(|error| error.to_string())?;
        Ok(SnowRecordingClipExportImpl { task })
    })();
    into_handle(result)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_result(
    task: *const SnowRecordingClipExportImpl,
) -> *mut SnowRecordingClipExportResultImpl {
    unsafe { task.as_ref() }
        .and_then(|task| task.task.snapshot().outcome)
        .map_or(ptr::null_mut(), |outcome| {
            Box::into_raw(Box::new(SnowRecordingClipExportResultImpl(outcome)))
        })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_result_reuses_source(
    result: *const SnowRecordingClipExportResultImpl,
) -> u8 {
    unsafe { result.as_ref() }
        .is_some_and(|result| matches!(result.0, ClipExportOutcome::ReusedSource)) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_result_matches(
    result: *const SnowRecordingClipExportResultImpl,
    plan: *const SnowRecordingClipExportPlanImpl,
) -> u8 {
    match (unsafe { result.as_ref() }, unsafe { plan.as_ref() }) {
        (
            Some(SnowRecordingClipExportResultImpl(ClipExportOutcome::Written(artifact))),
            Some(plan),
        ) => artifact.matches(&plan.0) as u8,
        _ => 0,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_result_destroy(
    result: *mut SnowRecordingClipExportResultImpl,
) {
    if !result.is_null() {
        drop(unsafe { Box::from_raw(result) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_poll(
    task: *const SnowRecordingClipExportImpl,
    percent: *mut f32,
) -> u32 {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return 3;
    };
    let state = task.task.snapshot();
    if let Some(percent) = unsafe { percent.as_mut() } {
        *percent = state.percent;
    }
    state.state
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_error(
    task: *const SnowRecordingClipExportImpl,
    buffer: *mut c_char,
    capacity: usize,
) -> usize {
    unsafe {
        text(
            &task
                .as_ref()
                .map_or_else(String::new, |task| task.task.snapshot().error),
            buffer,
            capacity,
        )
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_source_changed(
    task: *const SnowRecordingClipExportImpl,
) -> u8 {
    unsafe { task.as_ref() }.is_some_and(|task| task.task.snapshot().source_changed) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_cancel(task: *mut SnowRecordingClipExportImpl) {
    if let Some(task) = unsafe { task.as_ref() } {
        task.task.cancel();
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_destroy(
    task: *mut SnowRecordingClipExportImpl,
) {
    if !task.is_null() {
        drop(unsafe { Box::from_raw(task) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn test_directory(name: &str) -> PathBuf {
        let directory = std::env::temp_dir().join(format!(
            "snow-clip-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir(&directory).unwrap();
        directory
    }

    #[test]
    fn clip_export_validates_preset_and_playback_settings() {
        let mut options = SnowRecordingClipExportOptions {
            version: 1,
            struct_size: std::mem::offset_of!(SnowRecordingClipExportOptions, export_preset) as u32,
            target: unsafe { std::mem::zeroed() },
            maximum_width: 0,
            maximum_height: 0,
            audio_bitrate_kbps: 0,
            speed_percent: 100,
            volume_percent: 100,
            export_preset: 3,
            playback: Default::default(),
        };
        let preset = |options| unsafe { export_options(options) }.unwrap().export_preset;
        assert!(unsafe { export_options(&options) }.is_err());
        options.version = CLIP_EXPORT_OPTIONS_VERSION;
        assert!(unsafe { export_options(&options) }.is_err());
        options.struct_size = std::mem::size_of::<SnowRecordingClipExportOptions>() as u32;
        options.version = 1;
        assert!(unsafe { export_options(&options) }.is_err());
        options.version = CLIP_EXPORT_OPTIONS_VERSION;
        assert_eq!(
            preset(&options),
            ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium)
        );
        options.export_preset = 0;
        assert_eq!(preset(&options), ClipExportPreset::Disabled);
        options.export_preset = 6;
        assert!(unsafe { export_options(&options) }.is_err());
        options.export_preset = 0;
        options.playback.overlay = 1;
        options.playback.progress_bar_rgba = 0x12345678;
        let parsed = unsafe { export_options(&options) }.unwrap();
        assert_eq!(
            parsed.playback_overlay,
            snow_recording_model::PlaybackOverlay::ProgressBar {
                rgba: [0x12, 0x34, 0x56, 0x78],
                height: 12
            }
        );
        options.playback.progress_bar_size = 33;
        assert!(unsafe { export_options(&options) }.is_err());
        options.playback.overlay = 3;
        assert!(unsafe { export_options(&options) }.is_err());
    }

    #[test]
    fn clip_abi_rejects_video_presentation_for_audio_only_recordings() {
        let directory = test_directory("audio-only");
        let path = directory.join("source.m4a");
        let config = StreamingEncoderConfig::audio_only(path.clone(), vec![Default::default()]);
        let mut encoder =
            snow_recording_export::streaming::AudioOnlyEncoder::create(&config).unwrap();
        encoder
            .push(&config.audio[0].track_id, 0, &[0; 9600])
            .unwrap();
        encoder.finish(100_000, None).unwrap();
        let path = CString::new(path.to_str().unwrap()).unwrap();
        let options = SnowRecordingClipOptions {
            version: 1,
            struct_size: std::mem::size_of::<SnowRecordingClipOptions>() as u32,
            format: 4,
            codec: 0,
            preset: 0,
            quality: 0,
            fps: 0,
            hardware: 0,
            loop_images: 0,
        };
        unsafe {
            let clip = snow_recording_clip_open(path.as_ptr(), &options);
            assert!(!clip.is_null());
            let revision = snow_recording_clip_set_presentation(clip, options.format, 100);
            assert_ne!(revision, 0);
            assert_eq!(snow_recording_clip_set_presentation(clip, 0, 0), 0);
            assert!(
                CStr::from_ptr(snow_recording_last_error_message())
                    .to_str()
                    .unwrap()
                    .contains("this recording has no video")
            );
            assert_eq!(
                snow_recording_clip_set_presentation(clip, options.format, 100),
                revision
            );
            snow_recording_clip_destroy(clip);
        }
        std::fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn playback_export_retries_without_overwriting_or_discarding_a_replacement() {
        use capture_export::*;
        let directory = test_directory("playback");
        let path = directory.join("capture.mp4");
        let output = directory.join("published.mp4");
        let config = StreamingEncoderConfig::mp4(path.clone(), 32, 24, 10);
        let mut encoder = snow_recording_export::StreamingEncoder::builder(config.clone())
            .playback_source()
            .create()
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[255; 32 * 24 * 4])
            .unwrap();
        let mut session = SnowRecordingSessionImpl {
            recording: None,
            published: encoder.finish_at_duration_ms(500).unwrap().playback_source,
            state: RecordingState::Stopped,
        };
        let original = std::fs::read(&path).unwrap();
        let file = CString::new(path.to_str().unwrap()).unwrap();
        let destination = CString::new(output.to_str().unwrap()).unwrap();
        let capture = SnowRecordingClipOptions {
            version: 1,
            struct_size: std::mem::size_of::<SnowRecordingClipOptions>() as u32,
            format: 0,
            codec: 0,
            preset: 0,
            quality: 90,
            fps: 10,
            hardware: 0,
            loop_images: 0,
        };
        let options = SnowRecordingClipExportOptions {
            version: CLIP_EXPORT_OPTIONS_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingClipExportOptions>() as u32,
            target: capture,
            maximum_width: 32,
            maximum_height: 24,
            audio_bitrate_kbps: 160,
            speed_percent: 100,
            volume_percent: 100,
            export_preset: 0,
            playback: SnowRecordingPlaybackOptions {
                overlay: 1,
                progress_bar_rgba: 0xff0000ff,
                progress_bar_size: 4,
                ..Default::default()
            },
        };
        unsafe {
            let published = snow_recording_session_take_capture(&mut session);
            assert!(!published.is_null());
            assert!(snow_recording_session_take_capture(&mut session).is_null());
            drop(session);
            let mut source = ptr::null_mut();
            assert_eq!(
                snow_recording_capture_prepare_export(
                    published,
                    &capture,
                    file.as_ptr(),
                    &options,
                    &mut source
                ),
                SnowRecordingResult::InvalidArgument
            );
            assert!(source.is_null());
            let temporarily_unavailable = directory.join("unavailable.mp4");
            std::fs::rename(&path, &temporarily_unavailable).unwrap();
            assert_eq!(
                snow_recording_capture_prepare_export(
                    published,
                    &capture,
                    destination.as_ptr(),
                    &options,
                    &mut source
                ),
                SnowRecordingResult::IoError
            );
            assert!(source.is_null());
            assert_eq!(
                snow_recording_capture_prepare_mp4_upgrade(published, &capture, 3, &mut source),
                SnowRecordingResult::IoError
            );
            assert!(source.is_null());
            // A file appearing before the first successful bind must not be adopted,
            // even if it is a valid MP4 with exactly the same contents.
            std::fs::copy(&temporarily_unavailable, &path).unwrap();
            assert_eq!(
                snow_recording_capture_prepare_export(
                    published,
                    &capture,
                    destination.as_ptr(),
                    &options,
                    &mut source
                ),
                SnowRecordingResult::IoError
            );
            assert!(source.is_null() && !output.exists());
            assert_eq!(
                snow_recording_capture_prepare_mp4_upgrade(published, &capture, 3, &mut source),
                SnowRecordingResult::IoError
            );
            assert!(source.is_null());
            assert!(snow_recording_capture_open_clip(published, &capture).is_null());
            assert_eq!(std::fs::read(&path).unwrap(), original);
            std::fs::remove_file(&path).unwrap();
            std::fs::rename(&temporarily_unavailable, &path).unwrap();
            assert_eq!(
                snow_recording_capture_prepare_mp4_upgrade(published, &capture, 3, &mut source),
                SnowRecordingResult::Ok
            );
            snow_recording_source_destroy(source);
            let clip = snow_recording_capture_open_clip(published, &capture);
            assert!(!clip.is_null());
            snow_recording_clip_destroy(clip);
            assert_eq!(
                snow_recording_capture_prepare_export(
                    published,
                    &capture,
                    destination.as_ptr(),
                    &options,
                    &mut source
                ),
                SnowRecordingResult::Ok
            );
            snow_recording_capture_destroy(published);
            std::fs::write(&output, b"another export").unwrap();
            for expected in [3, 1] {
                let mut task = ptr::null_mut();
                assert_eq!(
                    snow_recording_source_render_start(source, &mut task),
                    SnowRecordingResult::Ok
                );
                assert_eq!(
                    snow_recording_source_discard(source),
                    SnowRecordingResult::InvalidState
                );
                let mut progress = SnowRecordingRenderProgress {
                    version: PROGRESS_VERSION,
                    struct_size: std::mem::size_of::<SnowRecordingRenderProgress>() as u32,
                    state: 0,
                    stage: 0,
                    percent: 0.,
                    duration_ms: 0,
                };
                let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
                while progress.state == 0 {
                    assert!(std::time::Instant::now() < deadline);
                    assert_eq!(
                        snow_recording_render_task_poll(task, &mut progress),
                        SnowRecordingResult::Ok
                    );
                    std::thread::yield_now();
                }
                assert_eq!(progress.state, expected);
                assert_eq!(progress.duration_ms, 500);
                snow_recording_render_task_destroy(task);
                assert_eq!(std::fs::read(&path).unwrap(), original);
                if expected == 3 {
                    assert_eq!(std::fs::read(&output).unwrap(), b"another export");
                    std::fs::remove_file(&output).unwrap();
                }
            }
            assert_eq!(
                ClipSource::open(&output, config).unwrap().duration_us,
                500_000
            );
            let moved = directory.join("moved.mp4");
            std::fs::rename(&path, &moved).unwrap();
            std::fs::copy(&moved, &path).unwrap();
            assert_ne!(
                snow_recording_source_discard(source),
                SnowRecordingResult::Ok
            );
            assert!(path.exists());
            std::fs::remove_file(&path).unwrap();
            std::fs::rename(&moved, &path).unwrap();
            assert_eq!(
                snow_recording_source_discard(source),
                SnowRecordingResult::Ok
            );
            snow_recording_source_destroy(source);
            assert!(!path.exists() && output.exists());
        }
        std::fs::remove_dir_all(directory).unwrap();
    }

    #[test]
    fn owned_clip_abi_keeps_frames_and_exports_alive_after_editor_close() {
        let directory = test_directory("export");
        let config = StreamingEncoderConfig {
            output_path: directory.join("source.mp4"),
            width: 32,
            height: 24,
            fps: 10,
            execution_mode: snow_recording_export::ExportExecutionMode::SoftwareOnly,
            format: ExportFormat::Mp4,
            codec: VideoCodec::H264,
            video: VideoEncodeConfig {
                quality: 90,
                speed: VideoEncodingSpeed::UltraFast,
            },
            encode_threads: 1,
            audio: Vec::new(),
            loop_animated_images: false,
        };
        let mut encoder = snow_recording_export::StreamingEncoder::builder(config.clone())
            .playback_source()
            .create()
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[255; 32 * 24 * 4])
            .unwrap();
        let published = encoder
            .finish_at_duration_ms(500)
            .unwrap()
            .playback_source
            .unwrap();
        let file = CString::new(config.output_path.to_str().unwrap()).unwrap();
        let destination = CString::new(directory.join("trim.mp4").to_str().unwrap()).unwrap();
        let fast_destination = CString::new(directory.join("fast.mp4").to_str().unwrap()).unwrap();
        let mut options = SnowRecordingClipOptions {
            version: 1,
            struct_size: std::mem::size_of::<SnowRecordingClipOptions>() as u32,
            format: 0,
            codec: 0,
            preset: 0,
            quality: 90,
            fps: 10,
            hardware: 0,
            loop_images: 0,
        };
        unsafe {
            let mut upgrade_source = ptr::null_mut();
            assert_eq!(
                capture_export::snow_recording_capture_prepare_mp4_upgrade(
                    &published,
                    &options,
                    3,
                    &mut upgrade_source,
                ),
                SnowRecordingResult::Ok
            );
            assert!(!upgrade_source.is_null());
            let moved = directory.join("moved.mp4");
            std::fs::rename(&config.output_path, &moved).unwrap();
            std::fs::copy(&moved, &config.output_path).unwrap();
            assert_ne!(
                capture_export::snow_recording_source_verify_original(upgrade_source),
                SnowRecordingResult::Ok
            );
            std::fs::remove_file(&config.output_path).unwrap();
            std::fs::rename(moved, &config.output_path).unwrap();
            assert_eq!(
                capture_export::snow_recording_source_verify_original(upgrade_source),
                SnowRecordingResult::Ok
            );
            capture_export::snow_recording_source_destroy(upgrade_source);

            options.version = 999;
            assert!(snow_recording_clip_open(file.as_ptr(), &options).is_null());
            options.version = 1;
            let clip = snow_recording_clip_open(file.as_ptr(), &options);
            assert!(!clip.is_null());
            let mut edits = SnowRecordingClipExportOptions {
                version: CLIP_EXPORT_OPTIONS_VERSION,
                struct_size: std::mem::size_of::<SnowRecordingClipExportOptions>() as u32,
                target: options,
                maximum_width: 32,
                maximum_height: 24,
                audio_bitrate_kbps: 160,
                speed_percent: 100,
                volume_percent: 100,
                export_preset: 0,
                playback: Default::default(),
            };
            // The app's hardware toggle allows software fallback when the device is unavailable.
            edits.target.hardware = 1;
            assert_eq!(
                export_options(&edits)
                    .unwrap()
                    .target
                    .unwrap()
                    .execution_mode,
                snow_recording_export::ExportExecutionMode::HardwarePreferred
            );
            edits.target.hardware = 0;
            let original = snow_recording_clip_prepare_export(clip, 0, 5, &edits);
            assert_eq!(snow_recording_clip_export_plan_reuses_source(original), 1);
            edits.export_preset = 3;
            let upgrade = snow_recording_clip_prepare_export(clip, 0, 5, &edits);
            assert_eq!(
                snow_recording_clip_export_plan_is_preset_upgrade(upgrade),
                1
            );
            let fallback_path = directory.join("fallback.mp4");
            let fallback_name = CString::new(fallback_path.to_str().unwrap()).unwrap();
            let fallback =
                snow_recording_clip_export_plan_deliver_original(upgrade, fallback_name.as_ptr());
            assert!(!fallback.is_null());
            let started = std::time::Instant::now();
            while snow_recording_clip_export_poll(fallback, ptr::null_mut()) == 0 {
                assert!(started.elapsed().as_secs() < 5);
                std::thread::yield_now();
            }
            assert_eq!(
                snow_recording_clip_export_poll(fallback, ptr::null_mut()),
                1
            );
            assert_eq!(
                std::fs::read(&fallback_path).unwrap(),
                std::fs::read(&config.output_path).unwrap()
            );
            snow_recording_clip_export_destroy(fallback);
            std::fs::remove_file(fallback_path).unwrap();
            snow_recording_clip_export_plan_destroy(upgrade);
            edits.export_preset = 0;
            edits.target.quality = 80;
            let changed = snow_recording_clip_prepare_export(clip, 0, 5, &edits);
            assert_eq!(snow_recording_clip_export_plan_reuses_source(changed), 0);
            assert_eq!(
                snow_recording_clip_export_plan_matches(original, changed),
                0
            );
            snow_recording_clip_export_plan_destroy(changed);
            edits.target.quality = 90;
            edits.volume_percent = 125;
            edits.maximum_width = 1920;
            edits.maximum_height = 1080;
            let equivalent = snow_recording_clip_prepare_export(clip, 0, 5, &edits);
            assert_eq!(snow_recording_clip_export_plan_reuses_source(equivalent), 1);
            assert_eq!(
                snow_recording_clip_export_plan_matches(original, equivalent),
                1
            );
            snow_recording_clip_export_plan_destroy(equivalent);
            edits.struct_size = 8;
            assert!(snow_recording_clip_prepare_export(clip, 0, 5, &edits).is_null());
            edits.struct_size = std::mem::size_of_val(&edits) as u32;
            edits.volume_percent = 201;
            assert!(snow_recording_clip_prepare_export(clip, 0, 5, &edits).is_null());
            assert_eq!(snow_recording_clip_set_presentation(clip, 0, 201), 0);
            assert_eq!(snow_recording_clip_set_presentation(clip, 99, 100), 0);
            assert_ne!(snow_recording_clip_set_presentation(clip, 0, 100), 0);
            assert_eq!(snow_recording_clip_set_speed(ptr::null_mut(), 100), 0);
            assert_eq!(snow_recording_clip_set_speed(clip, 99), 0);
            assert_ne!(snow_recording_clip_set_speed(clip, 25), 0);
            assert_eq!(snow_recording_clip_seek(clip, 3, 2, 1), 0);
            let revision = snow_recording_clip_seek(clip, 1, 3, 0);
            let start = std::time::Instant::now();
            let (frame, view) = loop {
                let mut view = SnowRecordingClipPreview {
                    revision: 0,
                    position_us: 0,
                    playing: 0,
                    rgba: ptr::null(),
                    byte_count: 0,
                };
                let frame = snow_recording_clip_acquire(clip, &mut view);
                if view.revision == revision && view.byte_count != 0 {
                    break (frame, view);
                }
                snow_recording_clip_frame_destroy(frame);
                assert!(start.elapsed().as_secs() < 5);
                std::thread::yield_now();
            };
            edits.volume_percent = 100;
            edits.speed_percent = 250;
            assert!(snow_recording_clip_prepare_export(clip, 1, 3, &edits).is_null());
            let mut start_export = |speed, path| {
                edits.speed_percent = speed;
                let plan = snow_recording_clip_prepare_export(clip, 1, 3, &edits);
                assert!(!plan.is_null());
                let task = snow_recording_clip_export_plan_deliver(plan, path, 0);
                snow_recording_clip_export_plan_destroy(plan);
                task
            };
            let export = start_export(100, destination.as_ptr());
            assert!(!export.is_null());
            let fast = start_export(300, fast_destination.as_ptr());
            assert!(!fast.is_null());
            snow_recording_clip_destroy(clip);
            let reuse_path = directory.join("no_duplicate.mp4");
            let reuse_name = CString::new(reuse_path.to_str().unwrap()).unwrap();
            let reuse_task =
                snow_recording_clip_export_plan_deliver(original, reuse_name.as_ptr(), 0);
            assert!(!reuse_task.is_null());
            while snow_recording_clip_export_poll(reuse_task, ptr::null_mut()) == 0 {
                assert!(start.elapsed().as_secs() < 10);
                std::thread::yield_now();
            }
            let reused = snow_recording_clip_export_result(reuse_task);
            snow_recording_clip_export_destroy(reuse_task);
            assert!(!reused.is_null());
            assert_eq!(snow_recording_clip_export_result_reuses_source(reused), 1);
            assert_eq!(
                snow_recording_clip_export_result_matches(reused, original),
                0
            );
            snow_recording_clip_export_result_destroy(reused);
            assert!(!reuse_path.exists());
            snow_recording_clip_export_plan_destroy(original);
            assert_eq!(view.byte_count, 32 * 24 * 4);
            assert_eq!(
                *view.rgba.add(3),
                255,
                "frame lease owns its pixels independently"
            );
            snow_recording_clip_frame_destroy(frame);
            let mut percent = 0.0;
            while snow_recording_clip_export_poll(export, &mut percent) == 0 {
                assert!(start.elapsed().as_secs() < 10);
                std::thread::yield_now();
            }
            assert_eq!(snow_recording_clip_export_poll(export, &mut percent), 1);
            assert_eq!(percent, 100.0);
            snow_recording_clip_export_destroy(export);
            while snow_recording_clip_export_poll(fast, &mut percent) == 0 {
                assert!(start.elapsed().as_secs() < 10);
                std::thread::yield_now();
            }
            assert_eq!(snow_recording_clip_export_poll(fast, &mut percent), 1);
            snow_recording_clip_export_destroy(fast);
            snow_recording_clip_destroy(ptr::null_mut());
        }
        assert!(config.output_path.exists());
        let fast = ClipSource::open(&directory.join("fast.mp4"), config.clone()).unwrap();
        assert!(fast.duration_us.abs_diff(66_667) < 2_000);
        for file in [
            config.output_path,
            directory.join("trim.mp4"),
            directory.join("fast.mp4"),
        ] {
            std::fs::remove_file(file).unwrap();
        }
        std::fs::remove_dir(directory).unwrap();
    }
}
