use super::*;
use snow_recording_export::PlaybackSpeed;
use snow_recording_export::clip::{
    ClipExportOptions, ClipExportOutcome, ClipExportPlan, ClipExportPreset, ClipExportTarget,
    ClipSource, ClipVolume,
};
use snow_recording_export::playback::{ClipExportTask, Playback};
use snow_recording_export::{ExportExecutionMode, SoftwareH264Priority, StreamingEncoderConfig};
use std::sync::Arc;

const CLIP_EXPORT_PRESET_INHERIT: u32 = 6;

#[repr(C)]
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

unsafe fn export_options(
    options: *const SnowRecordingClipExportOptions,
) -> Result<ClipExportOptions, String> {
    if options.is_null() {
        return Err("clip export options are null".into());
    }
    let header =
        unsafe { ptr::read_unaligned(options.cast::<SnowCaptureDirectRecordingConfigHeader>()) };
    let prefix = std::mem::offset_of!(SnowRecordingClipExportOptions, export_preset);
    let required = match header.version {
        1 => prefix,
        2 => std::mem::size_of::<SnowRecordingClipExportOptions>(),
        _ => return Err("unsupported clip export options".into()),
    };
    if (header.struct_size as usize) < required {
        return Err("unsupported clip export options".into());
    }
    let mut value: SnowRecordingClipExportOptions = unsafe { std::mem::zeroed() };
    unsafe { ptr::copy_nonoverlapping(options.cast::<u8>(), (&raw mut value).cast(), required) };
    let options = &value;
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
            hardware: target.hardware != 0,
            loop_images: target.loop_images != 0,
            audio_bitrate_kbps: options.audio_bitrate_kbps as u16,
        })
    };
    let export_preset = match (header.version, options.export_preset) {
        (1, _) if target.is_none() => ClipExportPreset::Inherit,
        (1, _) | (_, 0) => ClipExportPreset::Disabled,
        (_, CLIP_EXPORT_PRESET_INHERIT) => ClipExportPreset::Inherit,
        (_, preset) => ClipExportPreset::HigherEffort(
            video_preset(preset - 1).ok_or("invalid export encoding preset")?,
        ),
    };
    Ok(ClipExportOptions {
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
) -> Result<Option<StreamingEncoderConfig>, String> {
    Ok(if options.is_null() {
        None
    } else {
        let header = unsafe {
            ptr::read_unaligned(options.cast::<SnowCaptureDirectRecordingConfigHeader>())
        };
        if header.version != 1
            || (header.struct_size as usize) < std::mem::size_of::<SnowRecordingClipOptions>()
        {
            return Err("unsupported clip options".into());
        }
        let options = unsafe { &*options };
        let format = parse_output_format(options.format)?;
        if format == ExportFormat::M4a {
            Some(StreamingEncoderConfig::audio_only(
                file.to_owned(),
                Vec::new(),
            ))
        } else {
            let (codec, video) = options.video_settings()?;
            Some(StreamingEncoderConfig {
                output_path: file.to_owned(),
                format,
                codec,
                video,
                width: 1,
                height: 1,
                fps: options.fps,
                prefer_hardware_h264: options.hardware != 0,
                execution_mode: if options.hardware != 0 {
                    ExportExecutionMode::HardwarePreferred
                } else {
                    ExportExecutionMode::SoftwareOnly
                },
                software_h264_priority: SoftwareH264Priority::X264First,
                encode_threads: 0,
                audio: Vec::new(),
                loop_animated_images: options.loop_images != 0,
            })
        }
    })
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
        let playback = Playback::open(source.clone()).map_err(|e| e.to_string())?;
        Ok(SnowRecordingClipImpl {
            source: Arc::new(source),
            playback,
        })
    })();
    into_handle(result)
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
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_start(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    destination: *const c_char,
) -> *mut SnowRecordingClipExportImpl {
    unsafe { snow_recording_clip_export_start_with_speed(clip, first, end, destination, 100) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_start_with_speed(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    destination: *const c_char,
    speed_percent: u32,
) -> *mut SnowRecordingClipExportImpl {
    let options = PlaybackSpeed::from_percent(speed_percent).map(|speed| ClipExportOptions {
        speed,
        ..Default::default()
    });
    let plan = options.and_then(|edits| prepare(unsafe { clip.as_ref() }, first, end, &edits));
    into_handle(plan.and_then(|plan| start_plan(plan, unsafe { path(destination) }?)))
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

fn start_plan(plan: ClipExportPlan, path: PathBuf) -> Result<SnowRecordingClipExportImpl, String> {
    ClipExportTask::start_prepared(plan, path)
        .map(|task| SnowRecordingClipExportImpl { task })
        .map_err(|e| e.to_string())
}

unsafe fn prepare_with_options(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    options: *const SnowRecordingClipExportOptions,
) -> Result<ClipExportPlan, String> {
    let edits = unsafe { export_options(options) }?;
    prepare(unsafe { clip.as_ref() }, first, end, &edits)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_can_reuse_source(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    options: *const SnowRecordingClipExportOptions,
) -> u8 {
    unsafe { prepare_with_options(clip, first, end, options) }
        .is_ok_and(|plan| plan.reuses_source()) as u8
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_export_start_with_options(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    destination: *const c_char,
    options: *const SnowRecordingClipExportOptions,
) -> *mut SnowRecordingClipExportImpl {
    let plan = unsafe { prepare_with_options(clip, first, end, options) };
    into_handle(plan.and_then(|plan| start_plan(plan, unsafe { path(destination) }?)))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_clip_prepare_export(
    clip: *const SnowRecordingClipImpl,
    first: u64,
    end: u64,
    options: *const SnowRecordingClipExportOptions,
) -> *mut SnowRecordingClipExportPlanImpl {
    let result = unsafe { prepare_with_options(clip, first, end, options) };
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
pub unsafe extern "C" fn snow_recording_clip_export_plan_start(
    plan: *const SnowRecordingClipExportPlanImpl,
    destination: *const c_char,
) -> *mut SnowRecordingClipExportImpl {
    let result = unsafe { plan.as_ref() }
        .ok_or_else(|| "export plan is null".to_string())
        .and_then(|plan| start_plan(plan.0.clone(), unsafe { path(destination) }?));
    into_handle(result)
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
    fn clip_export_preset_distinguishes_inherit_from_disabled() {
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
        };
        let preset = |options| unsafe { export_options(options) }.unwrap().export_preset;
        assert_eq!(preset(&options), ClipExportPreset::Inherit);
        options.version = 2;
        options.struct_size = std::mem::size_of::<SnowRecordingClipExportOptions>() as u32;
        assert_eq!(
            preset(&options),
            ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium)
        );
        options.export_preset = 0;
        assert_eq!(preset(&options), ClipExportPreset::Disabled);
        options.export_preset = CLIP_EXPORT_PRESET_INHERIT;
        assert_eq!(preset(&options), ClipExportPreset::Inherit);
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
    fn owned_clip_abi_keeps_frames_and_exports_alive_after_editor_close() {
        let directory = test_directory("export");
        let config = StreamingEncoderConfig {
            output_path: directory.join("source.mp4"),
            width: 32,
            height: 24,
            fps: 10,
            prefer_hardware_h264: false,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            software_h264_priority: SoftwareH264Priority::X264First,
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
        let mut encoder = snow_recording_export::StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[255; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_duration_ms(500).unwrap();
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
                deferred::snow_recording_prepare_mp4_upgrade(
                    file.as_ptr(),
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
                deferred::snow_recording_source_verify_original(upgrade_source),
                SnowRecordingResult::Ok
            );
            std::fs::remove_file(&config.output_path).unwrap();
            std::fs::rename(moved, &config.output_path).unwrap();
            assert_eq!(
                deferred::snow_recording_source_verify_original(upgrade_source),
                SnowRecordingResult::Ok
            );
            deferred::snow_recording_source_destroy(upgrade_source);

            options.version = 999;
            assert!(snow_recording_clip_open(file.as_ptr(), &options).is_null());
            options.version = 1;
            let clip = snow_recording_clip_open(file.as_ptr(), &options);
            assert!(!clip.is_null());
            let mut edits = SnowRecordingClipExportOptions {
                version: 1,
                struct_size: std::mem::size_of::<SnowRecordingClipExportOptions>() as u32,
                target: options,
                maximum_width: 32,
                maximum_height: 24,
                audio_bitrate_kbps: 160,
                speed_percent: 100,
                volume_percent: 100,
                export_preset: 0,
            };
            assert_eq!(snow_recording_clip_can_reuse_source(clip, 0, 5, &edits), 1);
            let original = snow_recording_clip_prepare_export(clip, 0, 5, &edits);
            assert_eq!(snow_recording_clip_export_plan_reuses_source(original), 1);
            edits.export_preset = 3;
            assert_eq!(snow_recording_clip_can_reuse_source(clip, 0, 5, &edits), 1);
            edits.version = 2;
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
            assert!(
                snow_recording_clip_export_start_with_options(
                    clip,
                    0,
                    5,
                    destination.as_ptr(),
                    &edits
                )
                .is_null()
            );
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
            let export = snow_recording_clip_export_start(clip, 1, 3, destination.as_ptr());
            assert!(!export.is_null());
            assert!(
                snow_recording_clip_export_start_with_speed(
                    clip,
                    1,
                    3,
                    fast_destination.as_ptr(),
                    250
                )
                .is_null()
            );
            let fast = snow_recording_clip_export_start_with_speed(
                clip,
                1,
                3,
                fast_destination.as_ptr(),
                300,
            );
            assert!(!fast.is_null());
            snow_recording_clip_destroy(clip);
            let copied_path = directory.join("reused.mp4");
            let copied_name = CString::new(copied_path.to_str().unwrap()).unwrap();
            let copied = snow_recording_clip_export_plan_start(original, copied_name.as_ptr());
            assert!(!copied.is_null());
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
            while snow_recording_clip_export_poll(copied, &mut percent) == 0 {
                assert!(start.elapsed().as_secs() < 10);
                std::thread::yield_now();
            }
            assert_eq!(snow_recording_clip_export_poll(copied, &mut percent), 1);
            snow_recording_clip_export_destroy(copied);
            assert_eq!(
                std::fs::read(&copied_path).unwrap(),
                std::fs::read(&config.output_path).unwrap()
            );
            std::fs::remove_file(copied_path).unwrap();
            snow_recording_clip_destroy(ptr::null_mut());
        }
        assert!(config.output_path.exists());
        let fast = ClipSource::open(&directory.join("fast.mp4"), Some(config.clone())).unwrap();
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
