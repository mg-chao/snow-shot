#![allow(clippy::missing_safety_doc)]
use snow_audio_recorder::{AudioControlHandle, AudioLevelsSnapshot, AudioMonitor, AudioSourceKind};
use snow_capture::error::FirstFrameTimeoutKind;
mod clip;
mod deferred;
#[cfg(test)]
static SESSION_TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
use snow_capture::{backend::CaptureBackendKind, exclusions::SnowCaptureExclusions};
#[cfg(not(target_os = "macos"))]
use snow_screen_recorder::DirectRecordingSession;
#[cfg(target_os = "macos")]
use snow_screen_recorder::macos::DirectSession as DirectRecordingSession;
use snow_screen_recorder::{
    DirectRecordingConfig, ExportFormat, RecordingRegion, RecordingState, ScreenRecorderError,
    VideoCodec, VideoEncodeConfig, VideoEncodingSpeed,
};
#[cfg(feature = "legacy-capture")]
use snow_screen_recorder::{
    EditingSession, ExportRequest, RecordingAudioConfig, RecordingAudioTrackConfig,
    RecordingConfig, RecordingSession, RecordingTarget,
};
use std::cell::RefCell;
use std::ffi::{CStr, CString, c_char};
use std::path::PathBuf;
use std::ptr;
use std::sync::atomic::{AtomicUsize, Ordering};
thread_local! {
    static LAST_ERROR: RefCell<LastRecordingError> = RefCell::new(LastRecordingError::default());
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnowRecordingErrorStatus {
    Other = 0,
    FirstFrameTimeout = 1,
    BlockingFirstFrameTimeout = 2,
}

struct LastRecordingError {
    message: CString,
    status: SnowRecordingErrorStatus,
    audio: Option<(u32, u32, CString)>,
}

impl Default for LastRecordingError {
    fn default() -> Self {
        Self {
            message: CString::default(),
            status: SnowRecordingErrorStatus::Other,
            audio: None,
        }
    }
}

#[repr(C)]
pub struct SnowRecordingAudioInputError {
    system: u32,
    microphone: u32,
    saved_file_utf8: *const c_char,
}

/// Strings remain valid until the next recording error update on this thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_last_audio_input_error(
    out: *mut SnowRecordingAudioInputError,
) -> u8 {
    let Some(out) = (unsafe { out.as_mut() }) else {
        return 0;
    };
    LAST_ERROR.with(|slot| {
        let error = slot.borrow();
        let Some((system, microphone, path)) = &error.audio else {
            return 0;
        };
        *out = SnowRecordingAudioInputError {
            system: *system,
            microphone: *microphone,
            saved_file_utf8: path.as_ptr(),
        };
        1
    })
}

fn sanitize_cstring(value: impl AsRef<str>) -> CString {
    let bytes = value
        .as_ref()
        .as_bytes()
        .iter()
        .copied()
        .filter(|byte| *byte != 0)
        .collect::<Vec<_>>();
    CString::new(bytes).expect("interior NUL bytes were filtered")
}

fn set_last_error(error: impl ToString) {
    LAST_ERROR.with(|slot| {
        slot.replace(LastRecordingError {
            message: sanitize_cstring(error.to_string()),
            ..Default::default()
        })
    });
}

fn set_recording_error(error: ScreenRecorderError) {
    let status = match error.first_frame_timeout_kind() {
        Some(FirstFrameTimeoutKind::Exhausted) => SnowRecordingErrorStatus::FirstFrameTimeout,
        Some(FirstFrameTimeoutKind::BlockingCall) => {
            SnowRecordingErrorStatus::BlockingFirstFrameTimeout
        }
        None => SnowRecordingErrorStatus::Other,
    };
    let audio = if let ScreenRecorderError::AudioInput(failure) = &error {
        use snow_screen_recorder::AudioInputIssue;
        let code = |issue| match issue {
            None => 0,
            Some(AudioInputIssue::PermissionDenied) => 1,
            Some(AudioInputIssue::Unavailable) => 2,
            Some(AudioInputIssue::TimedOut) => 3,
        };
        Some((
            code(failure.system),
            code(failure.microphone),
            failure
                .saved_path
                .as_ref()
                .map(|p| sanitize_cstring(p.to_string_lossy()))
                .unwrap_or_default(),
        ))
    } else {
        None
    };
    LAST_ERROR.with(|slot| {
        slot.replace(LastRecordingError {
            message: sanitize_cstring(error.to_string()),
            status,
            audio,
        })
    });
}

fn clear_last_error() {
    LAST_ERROR.with(|slot| slot.replace(LastRecordingError::default()));
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_last_error_status() -> SnowRecordingErrorStatus {
    LAST_ERROR.with(|slot| slot.borrow().status)
}

// Live meters and the current recording backend also use this entry point
// when the legacy macOS recording interface is disabled.
#[cfg(target_os = "macos")]
#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_macos_set_microphone_diagnostic_callback(
    callback: Option<snow_macos::microphone::MicrophoneDiagnosticCallback>,
) {
    snow_macos::microphone::set_diagnostic_callback(callback);
}

fn video_preset(value: u32) -> Option<VideoEncodingSpeed> {
    const PRESETS: [VideoEncodingSpeed; 5] = [
        VideoEncodingSpeed::UltraFast,
        VideoEncodingSpeed::VeryFast,
        VideoEncodingSpeed::Medium,
        VideoEncodingSpeed::VerySlow,
        VideoEncodingSpeed::Placebo,
    ];
    PRESETS.get(value as usize).copied()
}

fn parse_export_preset(value: u32) -> Result<Option<VideoEncodingSpeed>, String> {
    value
        .checked_sub(1)
        .map(|index| video_preset(index).ok_or_else(|| "invalid export encoding preset".to_owned()))
        .transpose()
}

fn parse_output_format(value: u32) -> Result<ExportFormat, String> {
    match value {
        0 => Ok(ExportFormat::Mp4),
        1 => Ok(ExportFormat::Gif),
        2 => Ok(ExportFormat::Apng),
        3 => Ok(ExportFormat::Webp),
        4 => Ok(ExportFormat::M4a),
        _ => Err(format!("invalid direct recording output format: {value}")),
    }
}

fn parse_capture_backend(value: u8) -> Result<CaptureBackendKind, String> {
    match value {
        0 => Ok(CaptureBackendKind::Auto),
        1 => Ok(CaptureBackendKind::DxgiDuplication),
        2 => Ok(CaptureBackendKind::WindowsGraphicsCapture),
        3 => Ok(CaptureBackendKind::Gdi),
        4 => Ok(CaptureBackendKind::ScreenCaptureKit),
        _ => Err(format!("invalid capture backend: {value}")),
    }
}

pub struct SnowRecordingSessionImpl {
    recording: Option<RecordingSessionKind>,
    state: RecordingState,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SnowRecordingCaptureViewport {
    pub revision: u64,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_capture_viewport(
    session: *const SnowRecordingSessionImpl,
    viewport: *mut SnowRecordingCaptureViewport,
) -> u8 {
    if viewport.is_null() {
        return 0;
    }
    let Some(session) = (unsafe { session.as_ref() }) else {
        return 0;
    };
    let snapshot = match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => recording.capture_viewport(),
        Some(RecordingSessionKind::Deferred(recording)) => recording.capture_viewport(),
        _ => None,
    };
    let Some(snapshot) = snapshot else {
        return 0;
    };
    unsafe {
        *viewport = SnowRecordingCaptureViewport {
            revision: snapshot.revision,
            x: snapshot.source.x,
            y: snapshot.source.y,
            width: snapshot.source.width,
            height: snapshot.source.height,
        };
    }
    1
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SnowRecordingDesktopRect {
    x: f64,
    y: f64,
    width: f64,
    height: f64,
}

impl From<snow_media::geometry::DesktopRect> for SnowRecordingDesktopRect {
    fn from(rect: snow_media::geometry::DesktopRect) -> Self {
        Self {
            x: rect.x,
            y: rect.y,
            width: rect.width,
            height: rect.height,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SnowRecordingFollowSnapshot {
    sequence: u64,
    sampled_at_us: u64,
    display_id: u64,
    display_bounds: SnowRecordingDesktopRect,
    crop: SnowRecordingDesktopRect,
    target_x: f64,
    target_y: f64,
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_follow_snapshot(
    session: *const SnowRecordingSessionImpl,
    output: *mut SnowRecordingFollowSnapshot,
) -> u8 {
    if output.is_null() {
        return 0;
    }
    let snapshot = match unsafe { session.as_ref() }.and_then(|session| session.recording.as_ref())
    {
        Some(RecordingSessionKind::Direct(recording)) => recording.follow_snapshot(),
        Some(RecordingSessionKind::Deferred(recording)) => recording.follow_snapshot(),
        _ => None,
    };
    let Some(snapshot) = snapshot else { return 0 };
    unsafe {
        output.write(SnowRecordingFollowSnapshot {
            sequence: snapshot.sequence,
            sampled_at_us: snapshot.sampled_at.as_micros().min(u128::from(u64::MAX)) as u64,
            display_id: snapshot.display_id,
            display_bounds: snapshot.display_bounds.into(),
            crop: snapshot.crop.into(),
            target_x: snapshot.target.0,
            target_y: snapshot.target.1,
        });
    }
    1
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SnowRecordingAudioLevel {
    pub peak: f32,
    pub clipped: u32,
    pub status: u32,
    pub age_ms: u64,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SnowRecordingAudioLevels {
    pub system_audio: SnowRecordingAudioLevel,
    pub microphone: SnowRecordingAudioLevel,
}
impl From<AudioLevelsSnapshot> for SnowRecordingAudioLevels {
    fn from(value: AudioLevelsSnapshot) -> Self {
        let level = |value: snow_audio_recorder::AudioLevelSnapshot| SnowRecordingAudioLevel {
            peak: value.peak,
            clipped: u32::from(value.clipped),
            status: value.status as u32,
            age_ms: value.age_ms,
        };
        Self {
            system_audio: level(value.system),
            microphone: level(value.microphone),
        }
    }
}
pub struct SnowRecordingAudioMonitorImpl {
    monitor: AudioMonitor,
    source: AudioSourceKind,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SnowRecordingExclusionStatus {
    pub requested_generation: u64,
    pub applied_generation: u64,
    pub status: u32,
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_request_exclusions(
    session: *mut SnowRecordingSessionImpl,
    exclusions: *const SnowCaptureExclusions,
    required_windows: *const u32,
    required_count: u32,
    generation: *mut u64,
) -> u8 {
    if exclusions.is_null()
        || generation.is_null()
        || required_count > 4096
        || (required_count != 0 && required_windows.is_null())
    {
        set_last_error("invalid capture exclusion request");
        return 0;
    }
    let Some(session) = recording_session_ref(session) else {
        return 0;
    };
    let (windows, processes) = match unsafe { (*exclusions).to_owned() } {
        Ok(ids) => ids,
        Err(error) => {
            set_last_error(error);
            return 0;
        }
    };
    let required = if required_count == 0 {
        Vec::new()
    } else {
        unsafe { std::slice::from_raw_parts(required_windows, required_count as usize) }.to_vec()
    };
    let result = match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => {
            recording.request_exclusions(windows.to_vec(), processes.to_vec(), required)
        }
        Some(RecordingSessionKind::Deferred(recording)) => {
            recording.request_exclusions(windows.to_vec(), processes.to_vec(), required)
        }
        _ => {
            set_last_error("capture exclusions require an available recording session");
            return 0;
        }
    };
    match result {
        Ok(value) => {
            unsafe {
                *generation = value;
            }
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_exclusion_status(
    session: *const SnowRecordingSessionImpl,
    status: *mut SnowRecordingExclusionStatus,
) -> u8 {
    if status.is_null() {
        set_last_error("exclusion status output is null");
        return 0;
    }
    let Some(session) = recording_session_ref(session) else {
        return 0;
    };
    let (requested_generation, applied_generation, state) = match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => recording.exclusion_status(),
        Some(RecordingSessionKind::Deferred(recording)) => recording.exclusion_status(),
        _ => {
            set_last_error("capture exclusions require an available recording session");
            return 0;
        }
    };
    unsafe {
        *status = SnowRecordingExclusionStatus {
            requested_generation,
            applied_generation,
            status: state,
        };
    }
    clear_last_error();
    1
}

fn audio_source(value: u32) -> Result<AudioSourceKind, String> {
    match value {
        0 => Ok(AudioSourceKind::System),
        1 => Ok(AudioSourceKind::Microphone),
        _ => Err("invalid recording audio source".into()),
    }
}
fn recording_audio_control(session: *const SnowRecordingSessionImpl) -> Option<AudioControlHandle> {
    let session = recording_session_ref(session)?;
    match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => Some(recording.audio_control()),
        Some(RecordingSessionKind::Deferred(recording)) => Some(recording.audio_control()),
        _ => {
            set_last_error("audio controls require an available recording session");
            None
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_set_audio_gain(
    session: *mut SnowRecordingSessionImpl,
    source: u32,
    gain_db: i32,
) -> u8 {
    let source = match audio_source(source) {
        Ok(source) => source,
        Err(error) => {
            set_last_error(error);
            return 0;
        }
    };
    let Some(control) = recording_audio_control(session) else {
        return 0;
    };
    match control.set_gain_db(source, gain_db) {
        Ok(()) => {
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}
#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_set_audio_metering(
    session: *mut SnowRecordingSessionImpl,
    source_mask: u32,
) -> u8 {
    if source_mask & !3 != 0 {
        set_last_error("invalid audio metering mask");
        return 0;
    }
    let Some(control) = recording_audio_control(session) else {
        return 0;
    };
    control.set_metering(AudioSourceKind::System, source_mask & 1 != 0);
    control.set_metering(AudioSourceKind::Microphone, source_mask & 2 != 0);
    clear_last_error();
    1
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_take_audio_levels(
    session: *const SnowRecordingSessionImpl,
    levels: *mut SnowRecordingAudioLevels,
) -> u8 {
    if levels.is_null() {
        set_last_error("audio levels output is null");
        return 0;
    }
    let Some(control) = recording_audio_control(session) else {
        return 0;
    };
    unsafe {
        *levels = control.take_levels().into();
    }
    clear_last_error();
    1
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_create(
    source: u32,
    gain_db: i32,
    monitor: *mut *mut SnowRecordingAudioMonitorImpl,
) -> SnowRecordingResult {
    if monitor.is_null() {
        set_last_error("audio monitor output is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe {
        *monitor = ptr::null_mut();
    }
    let source = match audio_source(source) {
        Ok(source) => source,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    match AudioMonitor::start(source, gain_db) {
        Ok(value) => {
            unsafe {
                *monitor = Box::into_raw(Box::new(SnowRecordingAudioMonitorImpl {
                    monitor: value,
                    source,
                }));
            }
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(error) => {
            let result = match error {
                snow_audio_recorder::AudioError::InvalidConfig(_) => {
                    SnowRecordingResult::InvalidArgument
                }
                snow_audio_recorder::AudioError::Canceled => SnowRecordingResult::Canceled,
                snow_audio_recorder::AudioError::AccessDenied => {
                    SnowRecordingResult::PermissionDenied
                }
                snow_audio_recorder::AudioError::BackendUnavailable(_) => {
                    SnowRecordingResult::Unsupported
                }
                _ => SnowRecordingResult::InternalError,
            };
            set_last_error(error);
            result
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_cancel(
    monitor: *mut SnowRecordingAudioMonitorImpl,
) {
    if let Some(monitor) = unsafe { monitor.as_ref() } {
        monitor.monitor.cancel();
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_destroy(
    monitor: *mut SnowRecordingAudioMonitorImpl,
) {
    if !monitor.is_null() {
        drop(unsafe { Box::from_raw(monitor) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_set_gain(
    monitor: *mut SnowRecordingAudioMonitorImpl,
    gain_db: i32,
) -> u8 {
    let Some(monitor) = (unsafe { monitor.as_ref() }) else {
        set_last_error("audio monitor is null");
        return 0;
    };
    match monitor
        .monitor
        .control()
        .set_gain_db(monitor.source, gain_db)
    {
        Ok(()) => {
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_set_metering(
    monitor: *mut SnowRecordingAudioMonitorImpl,
    enabled: u8,
) -> u8 {
    let Some(monitor) = (unsafe { monitor.as_ref() }) else {
        set_last_error("audio monitor is null");
        return 0;
    };
    if enabled > 1 {
        set_last_error("invalid audio metering flag");
        return 0;
    }
    monitor
        .monitor
        .control()
        .set_metering(monitor.source, enabled != 0);
    clear_last_error();
    1
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_take_levels(
    monitor: *const SnowRecordingAudioMonitorImpl,
    levels: *mut SnowRecordingAudioLevels,
) -> u8 {
    let Some(monitor) = (unsafe { monitor.as_ref() }) else {
        set_last_error("audio monitor is null");
        return 0;
    };
    if levels.is_null() {
        set_last_error("audio levels output is null");
        return 0;
    }
    unsafe {
        *levels = monitor.monitor.control().take_levels().into();
    }
    clear_last_error();
    1
}

enum RecordingSessionKind {
    #[cfg(feature = "legacy-capture")]
    Legacy(Box<RecordingSession>),
    Direct(Box<DirectRecordingSession>),
    Deferred(Box<snow_screen_recorder::DeferredRecordingSession>),
}

#[cfg(feature = "legacy-capture")]
#[repr(C)]
pub struct SnowRecordingConfig {
    x: i32,
    y: i32,
    width: u32,
    height: u32,
    fps: u32,
    enable_microphone: u8,
    enable_system_audio: u8,
    capture_backend: u8,
    reserved0: u8,
    working_directory_utf8: *const c_char,
    reserved: [u8; 32],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnowRecordingState {
    Created = 0,
    Running = 1,
    Paused = 2,
    Stopped = 3,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnowRecordingResult {
    Ok = 0,
    InvalidArgument = 1,
    InvalidState = 2,
    CaptureError = 3,
    EncoderError = 4,
    IoError = 5,
    Canceled = 6,
    PermissionDenied = 7,
    Unsupported = 8,
    TargetUnavailable = 9,
    InternalError = 255,
}

#[cfg(feature = "legacy-capture")]
#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowRecordingExportConfig {
    version: u32,
    struct_size: u32,
    output_file_utf8: *const c_char,
    format: u32,
    maximum_width: u32,
    maximum_height: u32,
    target_fps: u32,
    codec: u32,
    preset: u32,
    encoder_preference: u32,
    reserved: [u8; 32],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowCaptureKeyboardLabel {
    key_code: u32,
    utf8: *const u8,
    utf8_len: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowCaptureDirectRecordingConfig {
    version: u32,
    struct_size: u32,
    x: i32,
    y: i32,
    width: u32,
    height: u32,
    capture_backend: u32,
    output_file_utf8: *const c_char,
    output_format: u32,
    capture_fps: u32,
    output_fps: u32,
    maximum_width: u32,
    maximum_height: u32,
    codec: u32,
    preset: u32,
    encoder_preference: u32,
    enable_microphone: u8,
    enable_system_audio: u8,
    show_cursor: u8,
    reserved0: u8,
    mouse_trail_rgba: u32,
    mouse_click_rgba: u32,
    reserved: [u8; 64],
    show_keyboard: u32,
    keyboard_background_rgba: u32,
    keyboard_text_rgba: u32,
    keyboard_border_rgba: u32,
    keyboard_labels: *const SnowCaptureKeyboardLabel,
    keyboard_label_count: u32,
    mouse_trail_duration_ms: u32,
    keyboard_size: u32,
    loop_animated_images: u32,
    exclusions: SnowCaptureExclusions,
    mouse_highlight_rgba: u32,
    record_mouse_clicks: u32,
    keyboard_font_family_utf8: *const c_char,
    keyboard_cjk_font_family_utf8: *const c_char,
    keyboard_font_weight: u32,
    quality: u32,
    audio_mode: u32,
    system_audio_gain_db: i32,
    microphone_gain_db: i32,
    mouse_highlight_radius: u32,
    webcam_source: *const snow_webcam::Source,
    webcam_size: u32,
    webcam_shape: u32,
    webcam_offset_left: u32,
    webcam_offset_bottom: u32,
    record_mouse_scrolling: u32,
    webcam_orientation: u32,
    record_number_keys: u32,
    record_letters_and_symbols: u32,
    record_control_keys: u32,
    preserve_keyboard_shortcuts: u32,
    follow_mouse: u32,
    follow_mouse_smooth_movement: u32,
    follow_mouse_reduce_jitter: u32,
    audio_bitrate_kbps: u32,
    mouse_effects_fps: u32,
    follow_mouse_optimize_full_screen: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct SnowCaptureDirectRecordingConfigHeader {
    version: u32,
    struct_size: u32,
}

pub const DIRECT_RECORDING_CONFIG_VERSION: u32 = 22;
const DIRECT_RECORDING_CONFIG_V21_FIELDS_SIZE: usize = std::mem::offset_of!(
    SnowCaptureDirectRecordingConfig,
    follow_mouse_optimize_full_screen
);
const DIRECT_RECORDING_CONFIG_V21_SIZE: u32 = DIRECT_RECORDING_CONFIG_V21_FIELDS_SIZE
    .next_multiple_of(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V20_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, mouse_effects_fps);
const DIRECT_RECORDING_CONFIG_V20_SIZE: u32 = DIRECT_RECORDING_CONFIG_V20_FIELDS_SIZE
    .next_multiple_of(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V19_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, audio_bitrate_kbps);
const DIRECT_RECORDING_CONFIG_V19_SIZE: u32 = DIRECT_RECORDING_CONFIG_V19_FIELDS_SIZE
    .next_multiple_of(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V18_FIELDS_SIZE: usize = std::mem::offset_of!(
    SnowCaptureDirectRecordingConfig,
    follow_mouse_smooth_movement
);
const DIRECT_RECORDING_CONFIG_V18_SIZE: u32 = (DIRECT_RECORDING_CONFIG_V18_FIELDS_SIZE
    .div_ceil(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    * std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V17_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, follow_mouse);
const DIRECT_RECORDING_CONFIG_V17_SIZE: u32 = (DIRECT_RECORDING_CONFIG_V17_FIELDS_SIZE
    .div_ceil(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    * std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V16_SIZE: u32 =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, record_number_keys) as u32;
const DIRECT_RECORDING_CONFIG_V15_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, webcam_orientation);
const DIRECT_RECORDING_CONFIG_V15_SIZE: u32 = (DIRECT_RECORDING_CONFIG_V15_FIELDS_SIZE
    .div_ceil(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    * std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
// Version 8 ended with four padding bytes now occupied by quality.
const DIRECT_RECORDING_CONFIG_V8_SIZE: u32 = 256;
const DIRECT_RECORDING_CONFIG_V4_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, loop_animated_images);
const DIRECT_RECORDING_CONFIG_V4_SIZE: u32 = (DIRECT_RECORDING_CONFIG_V4_FIELDS_SIZE
    .div_ceil(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    * std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;
const DIRECT_RECORDING_CONFIG_V5_SIZE: u32 =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, exclusions) as u32;
const DIRECT_RECORDING_CONFIG_V1_FIELDS_SIZE: usize =
    std::mem::offset_of!(SnowCaptureDirectRecordingConfig, show_keyboard);
// The original structure has pointer alignment and may contain tail padding. Validate its
// complete sizeof, but never reinterpret those unspecified padding bytes as v2 options.
const DIRECT_RECORDING_CONFIG_V1_SIZE: u32 = (DIRECT_RECORDING_CONFIG_V1_FIELDS_SIZE
    .div_ceil(std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    * std::mem::align_of::<SnowCaptureDirectRecordingConfig>())
    as u32;

fn direct_config_size(version: u32) -> Result<u32, String> {
    match version {
        1 => Ok(DIRECT_RECORDING_CONFIG_V1_SIZE),
        2 | 3 => Ok(std::mem::offset_of!(SnowCaptureDirectRecordingConfig, keyboard_size) as u32),
        4 => Ok(DIRECT_RECORDING_CONFIG_V4_SIZE),
        5 => Ok(DIRECT_RECORDING_CONFIG_V5_SIZE),
        6 => {
            Ok(std::mem::offset_of!(SnowCaptureDirectRecordingConfig, mouse_highlight_rgba) as u32)
        }
        7 => Ok(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, keyboard_font_family_utf8)
                as u32,
        ),
        8 | 9 => Ok(DIRECT_RECORDING_CONFIG_V8_SIZE),
        10 => Ok(std::mem::offset_of!(SnowCaptureDirectRecordingConfig, microphone_gain_db) as u32),
        // Version 12 uses the four tail-padding bytes of the version-11 structure.
        11 | 12 => Ok(272),
        13 => Ok(std::mem::offset_of!(SnowCaptureDirectRecordingConfig, webcam_offset_left) as u32),
        14 => Ok(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, record_mouse_scrolling) as u32,
        ),
        // v16 occupies the former v15 tail padding, without changing sizeof.
        15 => Ok(DIRECT_RECORDING_CONFIG_V15_SIZE),
        16 => Ok(DIRECT_RECORDING_CONFIG_V16_SIZE),
        17 => Ok(DIRECT_RECORDING_CONFIG_V17_SIZE),
        18 => Ok(DIRECT_RECORDING_CONFIG_V18_SIZE),
        19 => Ok(DIRECT_RECORDING_CONFIG_V19_SIZE),
        20 => Ok(DIRECT_RECORDING_CONFIG_V20_SIZE),
        21 => Ok(DIRECT_RECORDING_CONFIG_V21_SIZE),
        DIRECT_RECORDING_CONFIG_VERSION => Ok(DIRECT_RECORDING_CONFIG_SIZE),
        _ => Err(format!(
            "unsupported direct recording config version: {version}"
        )),
    }
}
const DIRECT_RECORDING_CONFIG_SIZE: u32 =
    std::mem::size_of::<SnowCaptureDirectRecordingConfig>() as u32;

#[cfg(feature = "legacy-capture")]
#[repr(C)]
#[derive(Clone, Copy)]
struct SnowRecordingExportConfigHeader {
    version: u32,
    struct_size: u32,
}

#[cfg(feature = "legacy-capture")]
pub const RECORDING_EXPORT_CONFIG_VERSION: u32 = 1;
#[cfg(feature = "legacy-capture")]
const RECORDING_EXPORT_CONFIG_SIZE: u32 = std::mem::size_of::<SnowRecordingExportConfig>() as u32;

fn recording_session_mut<'a>(
    session: *mut SnowRecordingSessionImpl,
) -> Option<&'a mut SnowRecordingSessionImpl> {
    if session.is_null() {
        set_last_error("recording session is null");
        None
    } else {
        Some(unsafe { &mut *session })
    }
}

fn recording_session_ref<'a>(
    session: *const SnowRecordingSessionImpl,
) -> Option<&'a SnowRecordingSessionImpl> {
    if session.is_null() {
        set_last_error("recording session is null");
        None
    } else {
        Some(unsafe { &*session })
    }
}

fn path_from_utf8(value: *const c_char, label: &str) -> Result<PathBuf, String> {
    if value.is_null() {
        return Err(format!("{label} is null"));
    }
    let value = unsafe { CStr::from_ptr(value) }
        .to_str()
        .map_err(|_| format!("{label} is not valid UTF-8"))?;
    if value.is_empty() {
        return Err(format!("{label} is empty"));
    }
    Ok(PathBuf::from(value))
}

fn ffi_recording_state(state: RecordingState) -> SnowRecordingState {
    match state {
        RecordingState::Created => SnowRecordingState::Created,
        RecordingState::Running => SnowRecordingState::Running,
        RecordingState::Paused => SnowRecordingState::Paused,
        RecordingState::Stopped => SnowRecordingState::Stopped,
    }
}

// Makes the exactly-once recording session destroy contract observable: a missed
// destroy leaves the count above its baseline and a repeated destroy wraps it far
// below, so tests can fail loudly instead of leaking capture pipelines and input
// hooks silently.
static LIVE_RECORDING_SESSIONS: AtomicUsize = AtomicUsize::new(0);

/// Live recording sessions created and not yet destroyed.
#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_live_count() -> usize {
    LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed)
}

#[cfg(feature = "legacy-capture")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_create(
    config: *const SnowRecordingConfig,
) -> *mut SnowRecordingSessionImpl {
    if config.is_null() {
        set_last_error("recording config is null");
        return ptr::null_mut();
    }
    let config = unsafe { &*config };
    if config.width == 0 || config.height == 0 {
        set_last_error("recording region must have a non-zero width and height");
        return ptr::null_mut();
    }
    if config.width % 2 != 0 || config.height % 2 != 0 {
        set_last_error("recording region width and height must be even");
        return ptr::null_mut();
    }
    if config.fps == 0 {
        set_last_error("recording fps must be greater than zero");
        return ptr::null_mut();
    }
    let capture_backend = match parse_capture_backend(config.capture_backend) {
        Ok(backend) => backend,
        Err(error) => {
            set_last_error(error);
            return ptr::null_mut();
        }
    };
    let output_dir = match path_from_utf8(config.working_directory_utf8, "working directory") {
        Ok(path) => path,
        Err(error) => {
            set_last_error(error);
            return ptr::null_mut();
        }
    };

    let audio = RecordingAudioConfig {
        tracks: vec![
            RecordingAudioTrackConfig {
                enabled: config.enable_system_audio != 0,
                ..RecordingAudioTrackConfig::system_default("system")
            },
            RecordingAudioTrackConfig {
                enabled: config.enable_microphone != 0,
                ..RecordingAudioTrackConfig::microphone_default("microphone")
            },
        ],
        ..RecordingAudioConfig::default()
    };
    let recording_config = RecordingConfig {
        target: RecordingTarget::Region(RecordingRegion::new(
            config.x,
            config.y,
            config.width,
            config.height,
        )),
        capture_backend,
        output_dir,
        fps: config.fps,
        video: VideoEncodeConfig {
            quality: 80,
            speed: VideoEncodingSpeed::UltraFast,
        },
        audio,
        ..RecordingConfig::default()
    };

    match RecordingSession::create(recording_config) {
        Ok(recording) => {
            clear_last_error();
            LIVE_RECORDING_SESSIONS.fetch_add(1, Ordering::Relaxed);
            Box::into_raw(Box::new(SnowRecordingSessionImpl {
                recording: Some(RecordingSessionKind::Legacy(Box::new(recording))),
                state: RecordingState::Created,
            }))
        }
        Err(error) => {
            set_last_error(error);
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_destroy(session: *mut SnowRecordingSessionImpl) {
    if session.is_null() {
        return;
    }
    LIVE_RECORDING_SESSIONS.fetch_sub(1, Ordering::Relaxed);
    let mut session = unsafe { Box::from_raw(session) };
    if matches!(
        session.state,
        RecordingState::Running | RecordingState::Paused
    ) && let Some(recording) = session.recording.take()
    {
        match recording {
            #[cfg(feature = "legacy-capture")]
            RecordingSessionKind::Legacy(recording) => {
                let _ = (*recording).stop();
            }
            RecordingSessionKind::Direct(recording) => drop(recording),
            RecordingSessionKind::Deferred(recording) => drop(recording),
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_start(session: *mut SnowRecordingSessionImpl) -> u8 {
    let Some(session) = recording_session_mut(session) else {
        return 0;
    };
    let Some(recording) = session.recording.as_mut() else {
        set_last_error("recording session has already stopped");
        return 0;
    };
    let result = match recording {
        #[cfg(feature = "legacy-capture")]
        RecordingSessionKind::Legacy(recording) => recording.start(),
        RecordingSessionKind::Direct(recording) => recording.start(),
        RecordingSessionKind::Deferred(recording) => recording.start(),
    };
    match result {
        Ok(()) => {
            session.state = RecordingState::Running;
            clear_last_error();
            1
        }
        Err(error) => {
            set_recording_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_pause(session: *mut SnowRecordingSessionImpl) -> u8 {
    let Some(session) = recording_session_mut(session) else {
        return 0;
    };
    let Some(recording) = session.recording.as_ref() else {
        set_last_error("recording session has already stopped");
        return 0;
    };
    let result = match recording {
        #[cfg(feature = "legacy-capture")]
        RecordingSessionKind::Legacy(recording) => recording.pause(),
        RecordingSessionKind::Direct(recording) => recording.pause(),
        RecordingSessionKind::Deferred(recording) => recording.pause(),
    };
    match result {
        Ok(()) => {
            session.state = RecordingState::Paused;
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_resume(session: *mut SnowRecordingSessionImpl) -> u8 {
    let Some(session) = recording_session_mut(session) else {
        return 0;
    };
    let Some(recording) = session.recording.as_ref() else {
        set_last_error("recording session has already stopped");
        return 0;
    };
    let result = match recording {
        #[cfg(feature = "legacy-capture")]
        RecordingSessionKind::Legacy(recording) => recording.resume(),
        RecordingSessionKind::Direct(recording) => recording.resume(),
        RecordingSessionKind::Deferred(recording) => recording.resume(),
    };
    match result {
        Ok(()) => {
            session.state = RecordingState::Running;
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_state(
    session: *const SnowRecordingSessionImpl,
    out_state: *mut SnowRecordingState,
) -> u8 {
    if out_state.is_null() {
        set_last_error("recording out_state is null");
        return 0;
    }
    let Some(session) = recording_session_ref(session) else {
        return 0;
    };
    let state = match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => recording.state(),
        Some(RecordingSessionKind::Deferred(recording)) => recording.state(),
        #[cfg(feature = "legacy-capture")]
        Some(RecordingSessionKind::Legacy(_)) => session.state,
        None => session.state,
    };
    unsafe { *out_state = ffi_recording_state(state) };
    clear_last_error();
    1
}

fn direct_result_for_error(error: &ScreenRecorderError) -> SnowRecordingResult {
    match error {
        ScreenRecorderError::InvalidConfig(_) => SnowRecordingResult::InvalidArgument,
        ScreenRecorderError::PermissionDenied(_)
        | ScreenRecorderError::Capture(snow_capture::error::CaptureError::PermissionDenied)
        | ScreenRecorderError::Audio(snow_audio_recorder::error::AudioError::AccessDenied) => {
            SnowRecordingResult::PermissionDenied
        }
        ScreenRecorderError::UnsupportedFeature(_) => SnowRecordingResult::Unsupported,
        ScreenRecorderError::Capture(snow_capture::error::CaptureError::MonitorLost) => {
            SnowRecordingResult::TargetUnavailable
        }
        ScreenRecorderError::Capture(_) | ScreenRecorderError::CaptureRecovery { .. } => {
            SnowRecordingResult::CaptureError
        }
        ScreenRecorderError::AudioInput(failure)
            if [failure.system, failure.microphone].contains(&Some(
                snow_screen_recorder::AudioInputIssue::PermissionDenied,
            )) =>
        {
            SnowRecordingResult::PermissionDenied
        }
        ScreenRecorderError::AudioInput(_)
        | ScreenRecorderError::Audio(_)
        | ScreenRecorderError::Encode(_) => SnowRecordingResult::EncoderError,
        ScreenRecorderError::Io(_) => SnowRecordingResult::IoError,
        ScreenRecorderError::ExportCanceled => SnowRecordingResult::Canceled,
        ScreenRecorderError::Decode(_) | ScreenRecorderError::Export(_) => {
            SnowRecordingResult::EncoderError
        }
    }
}

fn packed_rgba(value: u32) -> [u8; 4] {
    [
        (value >> 24) as u8,
        (value >> 16) as u8,
        (value >> 8) as u8,
        value as u8,
    ]
}

fn parse_keyboard_config(
    config: &SnowCaptureDirectRecordingConfig,
) -> Result<Option<snow_screen_recorder::KeyboardOverlayConfig>, String> {
    if config.version == 1 {
        return Ok(None);
    }
    if config.show_keyboard > 1
        || (config.version >= 7 && config.record_mouse_clicks > 1)
        || (config.version >= 15 && config.record_mouse_scrolling > 1)
        || (config.version == 2 && config.mouse_trail_duration_ms != 0)
        || (config.version >= 4 && !(32..=128).contains(&config.keyboard_size))
        || config.keyboard_label_count > 256
    {
        return Err("invalid keyboard recording options".into());
    }
    if config.show_keyboard == 0
        && (config.version < 7 || config.record_mouse_clicks == 0)
        && (config.version < 15 || config.record_mouse_scrolling == 0)
    {
        return Ok(None);
    }
    if config.keyboard_label_count != 0 && config.keyboard_labels.is_null() {
        return Err("keyboard labels pointer is null".into());
    }
    let mut labels = std::collections::BTreeMap::new();
    for index in 0..config.keyboard_label_count as usize {
        let label = unsafe { std::ptr::read_unaligned(config.keyboard_labels.add(index)) };
        if (label.key_code > 255 && !(0x200..=0x206).contains(&label.key_code))
            || label.utf8_len == 0
            || label.utf8_len > 128
            || label.utf8.is_null()
        {
            return Err("invalid keyboard label".into());
        }
        let bytes = unsafe { std::slice::from_raw_parts(label.utf8, label.utf8_len as usize) };
        let text = std::str::from_utf8(bytes).map_err(|_| "keyboard label is not UTF-8")?;
        if text.trim().is_empty() || text.chars().any(char::is_control) {
            return Err("invalid keyboard label text".into());
        }
        if labels
            .insert(label.key_code as u16, text.to_owned())
            .is_some()
        {
            return Err("duplicate keyboard label".into());
        }
    }
    Ok(Some(snow_screen_recorder::KeyboardOverlayConfig {
        font: if config.version >= 8 && !config.keyboard_font_family_utf8.is_null() {
            if config.keyboard_cjk_font_family_utf8.is_null() {
                return Err("missing keyboard CJK font family".into());
            }
            Some(snow_screen_recorder::KeyboardOverlayFont::new(
                unsafe { CStr::from_ptr(config.keyboard_font_family_utf8) }
                    .to_str()
                    .map_err(|e| e.to_string())?,
                unsafe { CStr::from_ptr(config.keyboard_cjk_font_family_utf8) }
                    .to_str()
                    .map_err(|e| e.to_string())?,
                config.keyboard_font_weight,
            )?)
        } else {
            None
        },
        keycap_size: if config.version < 4 {
            64
        } else {
            config.keyboard_size
        },
        background_rgba: packed_rgba(config.keyboard_background_rgba),
        text_rgba: packed_rgba(config.keyboard_text_rgba),
        border_rgba: packed_rgba(config.keyboard_border_rgba),
        labels,
    }))
}

fn parse_direct_recording_config(
    config: &SnowCaptureDirectRecordingConfig,
) -> Result<DirectRecordingConfig, String> {
    let required_size = direct_config_size(config.version)?;
    if config.struct_size < required_size {
        return Err(format!(
            "direct recording config is too small: {} < {}",
            config.struct_size, required_size
        ));
    }
    if config.reserved0 != 0 || config.reserved.iter().any(|byte| *byte != 0) {
        return Err("direct recording reserved fields must be zero".to_string());
    }
    if config.enable_microphone > 1 || config.enable_system_audio > 1 {
        return Err("direct recording audio enable flags must be zero or one".into());
    }
    let output_path = path_from_utf8(config.output_file_utf8, "direct recording output file")?;
    let format = parse_output_format(config.output_format)?;
    let audio_mode = if config.version < 10 {
        snow_screen_recorder::RecordingAudioMode::Mixed
    } else {
        match config.audio_mode {
            0 => snow_screen_recorder::RecordingAudioMode::Mixed,
            1 => snow_screen_recorder::RecordingAudioMode::Separate,
            value => return Err(format!("invalid recording audio mode: {value}")),
        }
    };
    let common = DirectRecordingConfig {
        format,
        audio_mode,
        audio_bitrate_kbps: if config.version < 20 || config.audio_bitrate_kbps == 0 {
            160
        } else {
            u16::try_from(config.audio_bitrate_kbps).map_err(|_| "invalid audio bitrate")?
        },
        system_audio_gain_db: if config.version >= 11 {
            config.system_audio_gain_db
        } else {
            0
        },
        microphone_gain_db: if config.version >= 11 {
            config.microphone_gain_db
        } else {
            0
        },
        enable_microphone: config.enable_microphone != 0 && !format.is_animated_image(),
        enable_system_audio: config.enable_system_audio != 0 && !format.is_animated_image(),
        ..DirectRecordingConfig::audio_only(output_path)
    };
    if format == ExportFormat::M4a {
        common.validate()?;
        return Ok(common);
    }
    if config.show_cursor > 1 {
        return Err("show_cursor must be zero or one".into());
    }
    if config.version >= 22 && config.follow_mouse_optimize_full_screen > 1 {
        return Err("full-screen follow option must be zero or one".to_string());
    }
    if config.version >= 18 && config.follow_mouse > 1 {
        return Err("follow mouse must be zero or one".to_string());
    }
    if config.version >= 19
        && (config.follow_mouse_smooth_movement > 1 || config.follow_mouse_reduce_jitter > 1)
    {
        return Err("follow mouse motion options must be zero or one".to_string());
    }
    if config.version >= 17
        && [
            config.record_number_keys,
            config.record_letters_and_symbols,
            config.record_control_keys,
            config.preserve_keyboard_shortcuts,
        ]
        .into_iter()
        .any(|value| value > 1)
    {
        return Err("keyboard filter boolean fields must be zero or one".to_string());
    }
    let capture_backend = parse_capture_backend(
        u8::try_from(config.capture_backend)
            .map_err(|_| format!("invalid capture backend: {}", config.capture_backend))?,
    )?;
    let codec = match config.codec {
        0 => VideoCodec::H264,
        1 => VideoCodec::H265,
        value => return Err(format!("invalid direct recording video codec: {value}")),
    };
    let preset = video_preset(config.preset).ok_or_else(|| {
        format!(
            "invalid direct recording encoding preset: {}",
            config.preset
        )
    })?;
    let quality = if config.version >= 9 {
        u8::try_from(config.quality)
            .ok()
            .filter(|quality| *quality <= 100)
            .ok_or_else(|| "direct recording quality must be in 0..=100".to_string())?
    } else {
        80
    };
    let prefer_hardware_encoder = match config.encoder_preference {
        0 => false,
        1 => true,
        value => {
            return Err(format!(
                "invalid direct recording encoder preference: {value}"
            ));
        }
    };

    let loop_animated_images = if config.version < 5 {
        true
    } else {
        match config.loop_animated_images {
            0 => false,
            1 => true,
            value => return Err(format!("invalid animated image loop flag: {value}")),
        }
    };
    let (excluded_windows, excluded_processes) = if config.version >= 6 {
        unsafe { config.exclusions.to_owned() }?
    } else {
        (
            std::sync::Arc::from(Vec::<u32>::new()),
            std::sync::Arc::from(Vec::<i32>::new()),
        )
    };
    let orientation = snow_webcam::WebcamOrientation::from_raw(if config.version >= 16 {
        config.webcam_orientation
    } else {
        0
    })?;
    let direct = DirectRecordingConfig {
        webcam: if config.version >= 13 {
            unsafe {
                snow_webcam::config_from_raw(
                    config.webcam_source,
                    config.webcam_size,
                    config.webcam_shape,
                )?
                .map(|mut webcam| {
                    webcam.style.orientation = orientation;
                    if config.version >= 14 {
                        webcam.style.offset_left = config.webcam_offset_left;
                        webcam.style.offset_bottom = config.webcam_offset_bottom;
                    }
                    webcam
                })
            }
        } else {
            None
        },
        loop_animated_images,
        region: RecordingRegion::new(config.x, config.y, config.width, config.height),
        follow_mouse: config.version >= 18 && config.follow_mouse != 0,
        follow_mouse_optimize_full_screen: config.version >= 22
            && config.follow_mouse_optimize_full_screen != 0,
        follow_mouse_options: snow_media::follow_mouse::FollowMouseOptions {
            smooth_movement: config.version >= 19 && config.follow_mouse_smooth_movement != 0,
            reduce_jitter: config.version >= 19 && config.follow_mouse_reduce_jitter != 0,
        },
        capture_backend,
        capture_fps: config.capture_fps,
        output_fps: config.output_fps,
        mouse_effects_fps: if config.version >= 21 && config.mouse_effects_fps != 0 {
            config.mouse_effects_fps
        } else {
            DirectRecordingConfig::DEFAULT_MOUSE_EFFECTS_FPS
        },
        maximum_width: (config.maximum_width != 0).then_some(config.maximum_width),
        maximum_height: (config.maximum_height != 0).then_some(config.maximum_height),
        codec,
        preset,
        quality,
        prefer_hardware_encoder,
        show_cursor: config.show_cursor != 0,
        keyboard: parse_keyboard_config(config)?,
        keyboard_filter: if config.version >= 17 {
            snow_screen_recorder::KeyboardFilterConfig {
                record_number_keys: config.record_number_keys != 0,
                record_letters_and_symbols: config.record_letters_and_symbols != 0,
                record_control_keys: config.record_control_keys != 0,
                preserve_keyboard_shortcuts: config.preserve_keyboard_shortcuts != 0,
            }
        } else {
            Default::default()
        },
        mouse_trail_rgba: packed_rgba(config.mouse_trail_rgba),
        mouse_trail_duration_ms: if config.version < 3 {
            500
        } else {
            u64::from(config.mouse_trail_duration_ms)
        },
        mouse_click_rgba: packed_rgba(config.mouse_click_rgba),
        mouse_highlight_radius: if config.version >= 12 {
            config.mouse_highlight_radius
        } else {
            snow_screen_recorder::EffectsConfig::default().mouse_highlight_radius
        },
        mouse_highlight_rgba: if config.version >= 7 {
            packed_rgba(config.mouse_highlight_rgba)
        } else {
            [0; 4]
        },
        record_mouse_clicks: config.version >= 7 && config.record_mouse_clicks != 0,
        record_mouse_scrolling: config.version >= 15 && config.record_mouse_scrolling != 0,
        show_keyboard: config.show_keyboard != 0,
        excluded_windows,
        excluded_processes,
        ..common
    };
    direct.validate()?;
    Ok(direct)
}

unsafe fn read_direct_recording_config(
    config: *const SnowCaptureDirectRecordingConfig,
) -> Result<SnowCaptureDirectRecordingConfig, String> {
    if config.is_null() {
        return Err("direct recording config is null".to_string());
    }
    let header = unsafe {
        std::ptr::read_unaligned(config.cast::<SnowCaptureDirectRecordingConfigHeader>())
    };
    let required_size = direct_config_size(header.version)?;
    if header.struct_size < required_size {
        return Err(format!(
            "direct recording config is too small: {} < {}",
            header.struct_size, required_size
        ));
    }
    // Zero-extension preserves the v1 ABI without reading past the caller's allocation.
    let mut value: SnowCaptureDirectRecordingConfig = unsafe { std::mem::zeroed() };
    let copy_size = if header.version == 1 {
        DIRECT_RECORDING_CONFIG_V1_FIELDS_SIZE
    } else if header.version == 4 {
        DIRECT_RECORDING_CONFIG_V4_FIELDS_SIZE
    } else if header.version == 15 {
        // Do not import the old caller's uninitialized tail padding as orientation.
        DIRECT_RECORDING_CONFIG_V15_FIELDS_SIZE
    } else if header.version == 18 {
        // The first v19 flag occupies v18's tail padding.
        DIRECT_RECORDING_CONFIG_V18_FIELDS_SIZE
    } else if header.version == 19 {
        DIRECT_RECORDING_CONFIG_V19_FIELDS_SIZE
    } else if header.version == 20 {
        DIRECT_RECORDING_CONFIG_V20_FIELDS_SIZE
    } else if header.version == 21 {
        DIRECT_RECORDING_CONFIG_V21_FIELDS_SIZE
    } else {
        required_size as usize
    };
    unsafe {
        std::ptr::copy_nonoverlapping(
            config.cast::<u8>(),
            (&raw mut value).cast::<u8>(),
            copy_size,
        );
    }
    Ok(value)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_output_dimensions(
    width: u32,
    height: u32,
    maximum_width: u32,
    maximum_height: u32,
    format: u32,
    output_width: *mut u32,
    output_height: *mut u32,
) -> i32 {
    let Ok(format) = parse_output_format(format) else {
        return 0;
    };
    if output_width.is_null()
        || output_height.is_null()
        || (format != ExportFormat::M4a
            && (width == 0 || height == 0 || (maximum_width == 0) != (maximum_height == 0)))
    {
        return 0;
    }
    let (w, h) = snow_screen_recorder::scaled_output_dimensions(
        width,
        height,
        (maximum_width != 0).then_some(maximum_width),
        (maximum_height != 0).then_some(maximum_height),
        format,
    );
    unsafe {
        *output_width = w;
        *output_height = h;
    }
    1
}

/// Resolves output pixels for a desktop region. On macOS this queries display scale
/// on a worker thread; it neither starts capture nor requests permissions.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_region_output_dimensions(
    x: i32,
    y: i32,
    width: u32,
    height: u32,
    maximum_width: u32,
    maximum_height: u32,
    format: u32,
    output_width: *mut u32,
    output_height: *mut u32,
) -> i32 {
    let Ok(media) = parse_output_format(format) else {
        return 0;
    };
    if media == ExportFormat::M4a {
        return unsafe {
            snow_recording_output_dimensions(
                width,
                height,
                maximum_width,
                maximum_height,
                format,
                output_width,
                output_height,
            )
        };
    }
    if width == 0
        || height == 0
        || output_width.is_null()
        || output_height.is_null()
        || (maximum_width == 0) != (maximum_height == 0)
    {
        return 0;
    }
    #[cfg(target_os = "macos")]
    let (width, height) = match snow_screen_recorder::macos::recording_dimensions(
        RecordingRegion::new(x, y, width, height),
        (maximum_width != 0).then_some(maximum_width),
        (maximum_height != 0).then_some(maximum_height),
        media,
    ) {
        Ok(size) => (size.width, size.height),
        Err(error) => {
            set_last_error(error);
            return 0;
        }
    };
    #[cfg(target_os = "macos")]
    let (maximum_width, maximum_height) = (0, 0);
    #[cfg(not(target_os = "macos"))]
    let _ = (x, y);
    unsafe {
        snow_recording_output_dimensions(
            width,
            height,
            maximum_width,
            maximum_height,
            format,
            output_width,
            output_height,
        )
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_reencode_source_quality(quality: u32) -> u32 {
    u8::try_from(quality)
        .map(snow_recording_export::streaming::reencode_source_quality)
        .map(u32::from)
        .unwrap_or(quality)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_create_direct(
    config: *const SnowCaptureDirectRecordingConfig,
    out_session: *mut *mut SnowRecordingSessionImpl,
) -> SnowRecordingResult {
    if out_session.is_null() {
        set_last_error("direct recording out_session is null");
        return SnowRecordingResult::InvalidArgument;
    }
    unsafe { *out_session = ptr::null_mut() };
    let config = match unsafe { read_direct_recording_config(config) }
        .and_then(|config| parse_direct_recording_config(&config))
    {
        Ok(config) => config,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    match DirectRecordingSession::create(config) {
        Ok(recording) => {
            LIVE_RECORDING_SESSIONS.fetch_add(1, Ordering::Relaxed);
            unsafe {
                *out_session = Box::into_raw(Box::new(SnowRecordingSessionImpl {
                    recording: Some(RecordingSessionKind::Direct(Box::new(recording))),
                    state: RecordingState::Created,
                }));
            }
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
pub extern "C" fn snow_recording_session_request_stop(
    session: *mut SnowRecordingSessionImpl,
) -> SnowRecordingResult {
    let Some(session) = recording_session_ref(session) else {
        return SnowRecordingResult::InvalidArgument;
    };
    if !matches!(
        session.state,
        RecordingState::Running | RecordingState::Paused
    ) {
        set_last_error("request_stop requires a running or paused recording");
        return SnowRecordingResult::InvalidState;
    }
    let result = match session.recording.as_ref() {
        Some(RecordingSessionKind::Direct(recording)) => recording.request_stop(),
        Some(RecordingSessionKind::Deferred(recording)) => recording.request_stop(),
        _ => {
            set_last_error("request_stop is available for direct and deferred sessions");
            return SnowRecordingResult::Unsupported;
        }
    };
    match result {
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
pub extern "C" fn snow_recording_session_stop(
    session: *mut SnowRecordingSessionImpl,
) -> SnowRecordingResult {
    let Some(session) = recording_session_mut(session) else {
        return SnowRecordingResult::InvalidArgument;
    };
    if !matches!(
        session.state,
        RecordingState::Running | RecordingState::Paused
    ) {
        set_last_error("direct recording stop requires a running or paused session");
        return SnowRecordingResult::InvalidState;
    }
    if !matches!(session.recording, Some(RecordingSessionKind::Direct(_))) {
        set_last_error("recording session was not created with create_direct");
        return SnowRecordingResult::InvalidState;
    }
    let Some(RecordingSessionKind::Direct(recording)) = session.recording.take() else {
        set_last_error("direct recording session is unavailable");
        return SnowRecordingResult::InternalError;
    };
    session.state = RecordingState::Stopped;
    match recording.stop() {
        Ok(_) => {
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

/// Disposable packaged-runtime diagnostic. Uses the ordinary direct session,
/// including startup negotiation, pause/resume, audio and MP4 finalization.
///
/// # Safety
/// `config` and its strings must satisfy the same contract as create_direct.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_gpu_probe(
    config: *const SnowCaptureDirectRecordingConfig,
    recover: u32,
) -> SnowRecordingResult {
    if recover > 1 {
        set_last_error("GPU probe recovery mode must be 0 or 1");
        return SnowRecordingResult::InvalidArgument;
    }
    let config = match unsafe { read_direct_recording_config(config) }
        .and_then(|config| parse_direct_recording_config(&config))
    {
        Ok(config) if config.prefer_hardware_encoder && config.format == ExportFormat::Mp4 => {
            config
        }
        Ok(_) => {
            set_last_error("GPU probe requires hardware H.264 or H.265 MP4");
            return SnowRecordingResult::InvalidArgument;
        }
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    let result = (|| {
        let mut session = snow_screen_recorder::DirectRecordingSession::create(config)?;
        session.start()?;
        std::thread::sleep(std::time::Duration::from_millis(400));
        session.pause()?;
        std::thread::sleep(std::time::Duration::from_millis(100));
        session.resume()?;
        if recover == 1 {
            std::thread::sleep(std::time::Duration::from_millis(200));
            session.disconnect_gpu_capture_for_diagnostics()?;
            std::thread::sleep(std::time::Duration::from_millis(400));
        } else {
            std::thread::sleep(std::time::Duration::from_millis(600));
        }
        session.stop()
    })();
    match result {
        Ok(report) => {
            eprintln!(
                "recording_probe pipeline={} adapter={:?} encoder={} frames={} recovery={} fallback={:?}",
                report.selected_pipeline,
                report.adapter,
                report.video_encoder,
                report.encoded_frames,
                report.recovery_count,
                report.fallback_reason
            );
            let expected = if recover == 1 {
                "d3d11_to_software"
            } else {
                "d3d11"
            };
            if report.selected_pipeline == expected
                && report.recovery_count == recover
                && report.encoded_frames > 0
            {
                clear_last_error();
                SnowRecordingResult::Ok
            } else {
                set_last_error(format!(
                    "GPU probe selected {}: {:?}",
                    report.selected_pipeline, report.fallback_reason
                ));
                SnowRecordingResult::InternalError
            }
        }
        Err(error) => {
            let result = direct_result_for_error(&error);
            set_last_error(error);
            result
        }
    }
}

#[cfg(feature = "legacy-capture")]
#[derive(Debug)]
struct RecordingExportOptions {
    output_path: PathBuf,
    format: ExportFormat,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    target_fps: Option<u32>,
    codec: VideoCodec,
    preset: VideoEncodingSpeed,
    prefer_hardware_h264: bool,
}

#[cfg(feature = "legacy-capture")]
fn parse_recording_export_config(
    config: &SnowRecordingExportConfig,
) -> Result<RecordingExportOptions, String> {
    if config.version != RECORDING_EXPORT_CONFIG_VERSION {
        return Err(format!(
            "unsupported recording export config version: {}",
            config.version
        ));
    }
    if config.struct_size < RECORDING_EXPORT_CONFIG_SIZE {
        return Err("recording export config is too small".to_string());
    }
    if (config.maximum_width == 0) != (config.maximum_height == 0) {
        return Err(
            "recording export maximum_width and maximum_height must both be zero or non-zero"
                .to_string(),
        );
    }

    let output_path = path_from_utf8(config.output_file_utf8, "output file")?;
    let format = match config.format {
        0 => ExportFormat::Mp4,
        1 => ExportFormat::Gif,
        2 => ExportFormat::Apng,
        3 => ExportFormat::Webp,
        value => return Err(format!("invalid recording export format: {value}")),
    };
    let codec = match config.codec {
        0 => VideoCodec::H264,
        1 => VideoCodec::H265,
        value => return Err(format!("invalid recording video codec: {value}")),
    };
    let preset = video_preset(config.preset)
        .ok_or_else(|| format!("invalid recording encoding preset: {}", config.preset))?;
    let prefer_hardware_h264 = match config.encoder_preference {
        0 => false,
        1 => true,
        value => return Err(format!("invalid recording encoder preference: {value}")),
    };

    Ok(RecordingExportOptions {
        output_path,
        format,
        maximum_width: (config.maximum_width != 0).then_some(config.maximum_width),
        maximum_height: (config.maximum_height != 0).then_some(config.maximum_height),
        target_fps: (config.target_fps != 0).then_some(config.target_fps),
        codec,
        preset,
        prefer_hardware_h264,
    })
}

#[cfg(feature = "legacy-capture")]
unsafe fn read_recording_export_config(
    config: *const SnowRecordingExportConfig,
) -> Result<SnowRecordingExportConfig, String> {
    if config.is_null() {
        return Err("recording export config is null".to_string());
    }

    // Read only the fixed header until the caller-provided size has been
    // validated. This keeps undersized future/foreign-language inputs from
    // being dereferenced as a complete structure.
    let header =
        unsafe { std::ptr::read_unaligned(config.cast::<SnowRecordingExportConfigHeader>()) };
    if header.version != RECORDING_EXPORT_CONFIG_VERSION {
        return Err(format!(
            "unsupported recording export config version: {}",
            header.version
        ));
    }
    if header.struct_size < RECORDING_EXPORT_CONFIG_SIZE {
        return Err("recording export config is too small".to_string());
    }

    Ok(unsafe { std::ptr::read_unaligned(config) })
}

#[cfg(feature = "legacy-capture")]
fn configure_recording_export_request(
    mut request: ExportRequest,
    options: RecordingExportOptions,
) -> ExportRequest {
    request.output_path = options.output_path;
    request.format = options.format;
    request.maximum_width = options.maximum_width;
    request.maximum_height = options.maximum_height;
    request.target_fps = options.target_fps;
    request.codec = options.codec;
    request.video.speed = options.preset;
    request.prefer_hardware_h264 = options.prefer_hardware_h264;
    request
}

#[cfg(feature = "legacy-capture")]
fn stop_and_export_recording(
    session: *mut SnowRecordingSessionImpl,
    options: RecordingExportOptions,
) -> u8 {
    let Some(session) = recording_session_mut(session) else {
        return 0;
    };
    if !matches!(session.recording, Some(RecordingSessionKind::Legacy(_))) {
        set_last_error("direct recording sessions must be finalized with recording_session_stop");
        return 0;
    }
    let Some(RecordingSessionKind::Legacy(recording)) = session.recording.take() else {
        set_last_error("recording session has already stopped");
        return 0;
    };

    let artifact = match (*recording).stop() {
        Ok(artifact) => artifact,
        Err(error) => {
            session.state = RecordingState::Stopped;
            set_recording_error(error);
            return 0;
        }
    };
    session.state = RecordingState::Stopped;

    let bundle_path = artifact.bundle_path.clone();
    let editing = match EditingSession::open(artifact) {
        Ok(editing) => editing,
        Err(error) => {
            set_last_error(format!(
                "{error}; recoverable media is retained in {}",
                bundle_path.display()
            ));
            return 0;
        }
    };
    let request = configure_recording_export_request(editing.export_request(), options);

    let result = editing.export(request);
    match result {
        Ok(_) => {
            let _ = std::fs::remove_file(bundle_path);
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(format!(
                "{error}; recoverable media is retained in {}",
                bundle_path.display()
            ));
            0
        }
    }
}

#[cfg(feature = "legacy-capture")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_stop_and_export(
    session: *mut SnowRecordingSessionImpl,
    config: *const SnowRecordingExportConfig,
) -> u8 {
    let config = match unsafe { read_recording_export_config(config) } {
        Ok(config) => config,
        Err(error) => {
            set_last_error(error);
            return 0;
        }
    };
    let options = match parse_recording_export_config(&config) {
        Ok(options) => options,
        Err(error) => {
            set_last_error(error);
            return 0;
        }
    };
    stop_and_export_recording(session, options)
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_last_error_message() -> *const c_char {
    LAST_ERROR.with(|slot| slot.borrow().message.as_ptr())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn first_frame_timeout_keeps_recording_capture_status_through_finalization() {
        #[cfg(windows)]
        {
            let deadline = snow_capture::first_frame::FirstFrameDeadline::snapshot_named(
                "monitor",
                std::time::Instant::now() - std::time::Duration::from_secs(2),
            );
            let error = ScreenRecorderError::CaptureRecovery {
                cause: deadline.check().unwrap_err(),
                recovery: Box::new(ScreenRecorderError::Export("retained capture".into())),
            };
            assert!(direct_result_for_error(&error) == SnowRecordingResult::CaptureError);
            set_recording_error(error);
            assert_eq!(
                snow_recording_last_error_status(),
                SnowRecordingErrorStatus::FirstFrameTimeout
            );
        }
        clear_last_error();
        assert_eq!(
            snow_recording_last_error_status(),
            SnowRecordingErrorStatus::Other
        );
    }

    fn read_config_from_exact_prefix(
        config: &SnowCaptureDirectRecordingConfig,
    ) -> Result<SnowCaptureDirectRecordingConfig, String> {
        let size = config.struct_size as usize;
        assert!(size >= std::mem::size_of::<SnowCaptureDirectRecordingConfigHeader>());
        assert!(size <= std::mem::size_of_val(config));
        let mut prefix = vec![std::mem::MaybeUninit::<u8>::uninit(); size];
        // Preserve padding without reading it as initialized bytes.
        unsafe {
            std::ptr::copy_nonoverlapping(
                std::ptr::from_ref(config).cast(),
                prefix.as_mut_ptr(),
                size,
            );
            read_direct_recording_config(prefix.as_ptr().cast())
        }
    }

    #[test]
    fn follow_mouse_v18_validates_flag_and_preserves_every_legacy_prefix() {
        for value in [0, 1, 2, u32::MAX] {
            let mut raw = direct_config(c"follow-mouse.mp4");
            raw.version = 18;
            raw.struct_size = direct_config_size(raw.version).unwrap();
            raw.follow_mouse = value;
            raw.follow_mouse_smooth_movement = u32::MAX;
            let copied = read_config_from_exact_prefix(&raw).unwrap();
            assert_eq!(copied.follow_mouse_smooth_movement, 0);
            assert_eq!(copied.follow_mouse_reduce_jitter, 0);
            let result = parse_direct_recording_config(&copied);
            if value <= 1 {
                let config = result.unwrap();
                assert_eq!(config.follow_mouse, value == 1);
                assert_eq!(config.follow_mouse_options, Default::default());
            } else {
                assert!(result.unwrap_err().contains("follow mouse"));
            }
        }
        for version in 1..=17 {
            let mut raw = direct_config(c"follow-mouse.mp4");
            raw.follow_mouse = u32::MAX;
            raw.version = version;
            raw.struct_size = direct_config_size(version).unwrap();
            if version == 2 {
                raw.mouse_trail_duration_ms = 0;
            }
            let copied = read_config_from_exact_prefix(&raw).unwrap();
            assert!(
                !parse_direct_recording_config(&copied).unwrap().follow_mouse,
                "legacy version {version}"
            );
        }
        for version in [18, 19] {
            let mut raw = direct_config(c"follow-mouse.mp4");
            raw.version = version;
            raw.struct_size = direct_config_size(version).unwrap() - 1;
            assert!(read_config_from_exact_prefix(&raw).is_err());
        }
    }

    #[test]
    fn follow_mouse_full_screen_flag_respects_version_size_and_legacy_padding() {
        let mut raw = direct_config(c"full-screen.mp4");
        raw.follow_mouse = 1;
        for flag in [0, 1, 2, u32::MAX] {
            raw.follow_mouse_optimize_full_screen = flag;
            let copied = read_config_from_exact_prefix(&raw).unwrap();
            let result = parse_direct_recording_config(&copied);
            if flag > 1 {
                assert!(result.is_err());
            } else {
                assert_eq!(result.unwrap().follow_mouse_optimize_full_screen, flag != 0);
            }
        }
        raw.version = 21;
        raw.struct_size = direct_config_size(21).unwrap();
        let copied = read_config_from_exact_prefix(&raw).unwrap();
        assert_eq!(copied.follow_mouse_optimize_full_screen, 0);
        assert!(
            !parse_direct_recording_config(&copied)
                .unwrap()
                .follow_mouse_optimize_full_screen
        );
        raw.version = 22;
        raw.struct_size = direct_config_size(22).unwrap() - 1;
        assert!(read_config_from_exact_prefix(&raw).is_err());
    }

    #[test]
    fn follow_mouse_v19_validates_and_preserves_independent_motion_flags() {
        for smooth in [0, 1, 2, u32::MAX] {
            for jitter in [0, 1, 2, u32::MAX] {
                let mut raw = direct_config(c"follow-mouse.mp4");
                raw.follow_mouse = 1;
                raw.follow_mouse_smooth_movement = smooth;
                raw.follow_mouse_reduce_jitter = jitter;
                let copied = unsafe { read_direct_recording_config(&raw) }.unwrap();
                let result = parse_direct_recording_config(&copied);
                if smooth <= 1 && jitter <= 1 {
                    let config = result.unwrap();
                    assert!(config.follow_mouse);
                    assert_eq!(config.follow_mouse_options.smooth_movement, smooth != 0);
                    assert_eq!(config.follow_mouse_options.reduce_jitter, jitter != 0);
                } else {
                    assert!(result.unwrap_err().contains("follow mouse motion options"));
                }
            }
        }
    }
    #[test]
    fn keyboard_filter_flags_round_trip_and_validate() {
        for mask in 0..16 {
            let mut raw = direct_config(c"keyboard-filter.mp4");
            raw.record_number_keys = mask & 1;
            raw.record_letters_and_symbols = (mask >> 1) & 1;
            raw.record_control_keys = (mask >> 2) & 1;
            raw.preserve_keyboard_shortcuts = (mask >> 3) & 1;
            let copied = unsafe { read_direct_recording_config(&raw) }.unwrap();
            let filter = parse_direct_recording_config(&copied)
                .unwrap()
                .keyboard_filter;
            assert_eq!(filter.record_number_keys, mask & 1 != 0);
            assert_eq!(filter.record_letters_and_symbols, mask & 2 != 0);
            assert_eq!(filter.record_control_keys, mask & 4 != 0);
            assert_eq!(filter.preserve_keyboard_shortcuts, mask & 8 != 0);
        }
        for index in 0..4 {
            let mut raw = direct_config(c"keyboard-filter.mp4");
            let fields = [
                &mut raw.record_number_keys,
                &mut raw.record_letters_and_symbols,
                &mut raw.record_control_keys,
                &mut raw.preserve_keyboard_shortcuts,
            ];
            *fields.into_iter().nth(index).unwrap() = 2;
            assert!(
                parse_direct_recording_config(&raw)
                    .unwrap_err()
                    .contains("keyboard filter")
            );
        }
    }

    #[test]
    fn keyboard_filter_legacy_prefixes_enable_every_option() {
        for version in 1..=16 {
            let mut raw = direct_config(c"keyboard-filter.mp4");
            raw.version = version;
            raw.struct_size = direct_config_size(version).unwrap();
            if version == 2 {
                raw.mouse_trail_duration_ms = 0;
            }
            // Garbage outside the caller's prefix must never change the legacy defaults.
            raw.record_number_keys = u32::MAX;
            raw.record_letters_and_symbols = u32::MAX;
            raw.record_control_keys = u32::MAX;
            raw.preserve_keyboard_shortcuts = u32::MAX;
            let prefix = unsafe {
                std::slice::from_raw_parts((&raw const raw).cast::<u8>(), raw.struct_size as usize)
            }
            .to_vec();
            let copied = unsafe { read_direct_recording_config(prefix.as_ptr().cast()) }.unwrap();
            assert_eq!(
                parse_direct_recording_config(&copied)
                    .unwrap()
                    .keyboard_filter,
                snow_screen_recorder::KeyboardFilterConfig::default(),
                "legacy version {version}"
            );
        }
        let mut raw = direct_config(c"keyboard-filter.mp4");
        raw.struct_size -= 1;
        assert!(unsafe { read_direct_recording_config(&raw) }.is_err());
    }

    #[test]
    fn keyboard_font_is_owned_validated_and_legacy_compatible() {
        let mut raw = direct_config(c"font.mp4");
        raw.show_keyboard = 1;
        let family = CString::new("Courier New").unwrap();
        let cjk = CString::new("Microsoft JhengHei UI").unwrap();
        raw.keyboard_font_family_utf8 = family.as_ptr();
        raw.keyboard_cjk_font_family_utf8 = cjk.as_ptr();
        raw.keyboard_font_weight = 700;
        let parsed = parse_keyboard_config(&raw).unwrap().unwrap();
        drop(family);
        drop(cjk);
        let font = parsed.font.unwrap();
        assert_eq!(font.family, "Courier New");
        assert_eq!(font.cjk_family, "Microsoft JhengHei UI");
        assert_eq!(font.weight, 700);
        raw.keyboard_font_family_utf8 = c"Segoe UI".as_ptr();
        raw.keyboard_cjk_font_family_utf8 = c"Microsoft YaHei UI".as_ptr();
        raw.keyboard_font_weight = 1000;
        assert!(parse_keyboard_config(&raw).is_err());
        raw.keyboard_font_weight = 400;
        raw.keyboard_cjk_font_family_utf8 = std::ptr::null();
        assert!(parse_keyboard_config(&raw).is_err());
        raw.version = 7;
        raw.struct_size = direct_config_size(7).unwrap();
        assert!(
            (parse_keyboard_config(&raw).unwrap().unwrap())
                .font
                .is_none()
        );
    }

    #[test]
    fn direct_audio_mode_is_versioned_and_validated() {
        use snow_screen_recorder::RecordingAudioMode;
        for version in 1..=DIRECT_RECORDING_CONFIG_VERSION {
            let mut config = direct_config(c"recording.mp4");
            config.version = version;
            config.struct_size = direct_config_size(version).unwrap();
            config.audio_mode = 1;
            if version == 2 {
                config.mouse_trail_duration_ms = 0;
            }
            // Allocate only the caller's versioned prefix to catch overreads under sanitizers.
            let bytes = unsafe {
                std::slice::from_raw_parts(
                    (&raw const config).cast::<u8>(),
                    config.struct_size as usize,
                )
            }
            .to_vec();
            let read = unsafe { read_direct_recording_config(bytes.as_ptr().cast()) }.unwrap();
            let parsed = parse_direct_recording_config(&read).unwrap();
            assert_eq!(
                parsed.audio_mode,
                if version < 10 {
                    RecordingAudioMode::Mixed
                } else {
                    RecordingAudioMode::Separate
                }
            );
        }
        let mut config = direct_config(c"recording.mp4");
        config.audio_mode = 2;
        assert!(
            parse_direct_recording_config(&config)
                .unwrap_err()
                .contains("audio mode")
        );
        config.audio_mode = 0;
        assert_eq!(
            parse_direct_recording_config(&config).unwrap().audio_mode,
            RecordingAudioMode::Mixed
        );
    }

    #[test]
    fn direct_audio_gain_preserves_all_older_config_prefixes() {
        for version in 1..=DIRECT_RECORDING_CONFIG_VERSION {
            let mut config = direct_config(c"recording.mp4");
            config.version = version;
            config.struct_size = direct_config_size(version).unwrap();
            config.system_audio_gain_db = 24;
            config.microphone_gain_db = -24;
            if version == 2 {
                config.mouse_trail_duration_ms = 0;
            }
            let prefix = unsafe {
                std::slice::from_raw_parts(
                    (&raw const config).cast::<u8>(),
                    config.struct_size as usize,
                )
            }
            .to_vec();
            let read = unsafe { read_direct_recording_config(prefix.as_ptr().cast()) }.unwrap();
            let parsed = parse_direct_recording_config(&read).unwrap();
            assert_eq!(
                parsed.system_audio_gain_db,
                if version >= 11 { 24 } else { 0 }
            );
            assert_eq!(
                parsed.microphone_gain_db,
                if version >= 11 { -24 } else { 0 }
            );
        }
        let mut config = direct_config(c"recording.mp4");
        for (system, microphone) in [(25, 0), (-25, 0), (0, 25), (0, -25)] {
            config.system_audio_gain_db = system;
            config.microphone_gain_db = microphone;
            assert!(parse_direct_recording_config(&config).is_err());
        }
    }

    #[test]
    fn capture_viewport_ffi_is_unavailable_until_output_accepts_a_frame() {
        let mut config = direct_config(c"viewport.mp4");
        config.capture_backend = 0;
        config.follow_mouse = 1;
        for deferred in [false, true] {
            let config = parse_direct_recording_config(&config).unwrap();
            let recording = if deferred {
                RecordingSessionKind::Deferred(Box::new(
                    snow_screen_recorder::DeferredRecordingSession::create(
                        config,
                        Default::default(),
                    )
                    .unwrap(),
                ))
            } else {
                RecordingSessionKind::Direct(Box::new(
                    DirectRecordingSession::create(config).unwrap(),
                ))
            };
            let session = SnowRecordingSessionImpl {
                recording: Some(recording),
                state: RecordingState::Created,
            };
            let sentinel = SnowRecordingCaptureViewport {
                revision: 99,
                x: -0.5,
                y: 12.25,
                width: 300.5,
                height: 150.75,
            };
            let mut follow = SnowRecordingFollowSnapshot {
                sequence: 99,
                ..Default::default()
            };
            let untouched = follow;
            assert_eq!(
                unsafe { snow_recording_session_follow_snapshot(&session, &mut follow) },
                0
            );
            assert_eq!(
                unsafe { snow_recording_session_follow_snapshot(ptr::null(), &mut follow) },
                0
            );
            assert_eq!(
                unsafe { snow_recording_session_follow_snapshot(&session, ptr::null_mut()) },
                0
            );
            assert_eq!(follow, untouched);
            let mut viewport = sentinel;
            assert_eq!(
                unsafe { snow_recording_session_capture_viewport(&session, &mut viewport) },
                0
            );
            assert_eq!(viewport, sentinel);
            assert_eq!(
                unsafe { snow_recording_session_capture_viewport(&session, ptr::null_mut()) },
                0
            );
            assert_eq!(
                unsafe { snow_recording_session_capture_viewport(ptr::null(), &mut viewport) },
                0
            );
            assert_eq!(viewport, sentinel);
        }
    }

    #[test]
    fn audio_ffi_controls_validate_and_share_recording_targets() {
        let _guard = SESSION_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let mut config = direct_config(c"recording.mp4");
        config.capture_backend = 0; // Select the platform's native backend.
        config.system_audio_gain_db = -9;
        config.microphone_gain_db = 6;
        let mut session = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, &mut session) },
            SnowRecordingResult::Ok
        );
        let control = recording_audio_control(session).unwrap();
        assert_eq!(control.gain_db(AudioSourceKind::System), -9);
        assert_eq!(control.gain_db(AudioSourceKind::Microphone), 6);
        assert_eq!(snow_recording_session_set_audio_gain(session, 0, 12), 1);
        assert_eq!(snow_recording_session_set_audio_gain(session, 1, -12), 1);
        assert_eq!(snow_recording_session_set_audio_gain(session, 2, 0), 0);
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
        assert_eq!(
            unsafe { snow_recording_session_take_audio_levels(session, ptr::null_mut()) },
            0
        );
        unsafe {
            snow_recording_session_destroy(session);
        }
        assert_eq!(
            snow_recording_session_set_audio_gain(ptr::null_mut(), 0, 0),
            0
        );
        let mut monitor = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_audio_monitor_create(0, 25, &mut monitor) },
            SnowRecordingResult::InvalidArgument
        );
        assert!(monitor.is_null());
        assert_eq!(
            unsafe { snow_recording_audio_monitor_create(2, 0, &mut monitor) },
            SnowRecordingResult::InvalidArgument
        );
        unsafe {
            snow_recording_audio_monitor_cancel(ptr::null_mut());
            snow_recording_audio_monitor_destroy(ptr::null_mut());
        }
    }

    #[cfg(not(target_os = "macos"))]
    #[test]
    fn exclusion_ffi_generations_validate_required_windows() {
        let _guard = SESSION_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let config = direct_config(c"recording.mp4");
        let mut session = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, &mut session) },
            SnowRecordingResult::Ok
        );
        let windows = [123_u32];
        let exclusions = SnowCaptureExclusions {
            windows: windows.as_ptr(),
            window_count: 1,
            ..Default::default()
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
        assert_eq!(generation, 1);
        let mut status = SnowRecordingExclusionStatus::default();
        assert_eq!(
            unsafe { snow_recording_session_exclusion_status(session, &mut status) },
            1
        );
        assert_eq!(
            (
                status.requested_generation,
                status.applied_generation,
                status.status
            ),
            (1, 1, 0)
        );
        let missing = 999;
        assert_eq!(
            unsafe {
                snow_recording_session_request_exclusions(
                    session,
                    &exclusions,
                    &missing,
                    1,
                    &mut generation,
                )
            },
            0
        );
        assert_eq!(
            unsafe {
                snow_recording_session_request_exclusions(
                    session,
                    &exclusions,
                    ptr::null(),
                    1,
                    &mut generation,
                )
            },
            0
        );
        unsafe {
            snow_recording_session_destroy(session);
        }
    }

    #[test]
    fn m4a_abi_defaults_and_requires_enabled_audio() {
        let file = CString::new("recording.m4a").unwrap();
        let mut config = direct_config(&file);
        config.output_format = 4;
        for version in [19, 20, DIRECT_RECORDING_CONFIG_VERSION] {
            config.version = version;
            config.struct_size = direct_config_size(version).unwrap();
            for rate in [0, 128, 160, 192, 200] {
                config.audio_bitrate_kbps = rate;
                let raw = unsafe { read_direct_recording_config(&config) }.unwrap();
                let parsed = parse_direct_recording_config(&raw);
                if version >= 20 && rate == 200 {
                    assert!(parsed.is_err());
                } else {
                    let parsed = parsed.unwrap();
                    assert_eq!(parsed.format, ExportFormat::M4a);
                    assert_eq!(
                        parsed.audio_bitrate_kbps,
                        if version < 20 || rate == 0 {
                            160
                        } else {
                            rate as u16
                        }
                    );
                }
            }
        }
        config.width = 0;
        config.height = 0;
        config.capture_fps = 0;
        config.output_fps = 0;
        config.mouse_highlight_radius = 0;
        config.mouse_trail_duration_ms = 0;
        config.codec = u32::MAX;
        config.show_cursor = 3;
        config.enable_microphone = 1;
        config.audio_bitrate_kbps = 160;
        let audio = parse_direct_recording_config(&config).unwrap();
        assert_eq!(audio.output_fps, 0);
        assert!(audio.webcam.is_none() && !audio.show_cursor);
        config.audio_bitrate_kbps = 160;
        config.enable_microphone = 0;
        config.enable_system_audio = 0;
        assert!(parse_direct_recording_config(&config).is_err());
    }

    #[test]
    fn m4a_device_error_preserves_both_reasons_and_saved_path_until_cleared() {
        use snow_screen_recorder::{AudioInputFailure, AudioInputIssue as Issue};
        let error = ScreenRecorderError::AudioInput(AudioInputFailure {
            system: Some(Issue::Unavailable),
            microphone: Some(Issue::PermissionDenied),
            saved_path: Some("partial.m4a".into()),
            cause: None,
        });
        assert_eq!(
            direct_result_for_error(&error),
            SnowRecordingResult::PermissionDenied
        );
        set_recording_error(error);
        let mut info = SnowRecordingAudioInputError {
            system: 0,
            microphone: 0,
            saved_file_utf8: ptr::null(),
        };
        assert_eq!(
            unsafe { snow_recording_last_audio_input_error(&mut info) },
            1
        );
        assert_eq!((info.system, info.microphone), (2, 1));
        assert_eq!(
            unsafe { CStr::from_ptr(info.saved_file_utf8) }.to_bytes(),
            b"partial.m4a"
        );
        set_last_error("some other failure");
        assert_eq!(
            unsafe { snow_recording_last_audio_input_error(&mut info) },
            0
        );
    }

    #[test]
    fn direct_recording_exclusion_abi_layout() {
        assert_eq!(DIRECT_RECORDING_CONFIG_VERSION, 22);
        assert_eq!(direct_config_size(21).unwrap(), 344);
        assert_eq!(direct_config_size(20).unwrap(), 336);
        assert_eq!(direct_config_size(19).unwrap(), 336);
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, exclusions),
            192
        );
        assert_eq!(DIRECT_RECORDING_CONFIG_SIZE, 344);
        assert_eq!(direct_config_size(18).unwrap(), 328);
        assert_eq!(direct_config_size(17).unwrap(), 320);
        assert_eq!(direct_config_size(16).unwrap(), 304);
        assert_eq!(direct_config_size(15).unwrap(), 304);
        assert_eq!(direct_config_size(14).unwrap(), 296);
        assert_eq!(direct_config_size(13).unwrap(), 288);
        assert_eq!(direct_config_size(12).unwrap(), 272);
        assert_eq!(direct_config_size(11).unwrap(), 272);
        assert_eq!(direct_config_size(10).unwrap(), 264);
        assert_eq!(direct_config_size(9).unwrap(), 256);
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, audio_mode),
            256
        );
        assert_eq!(direct_config_size(7).unwrap(), 232);
        assert_eq!(direct_config_size(6).unwrap(), 224);
        assert_eq!(DIRECT_RECORDING_CONFIG_V5_SIZE, 192);
        for version in [5, 6, 7, 8, 9, 10, 11, 12, 13] {
            let header = SnowCaptureDirectRecordingConfigHeader {
                version,
                struct_size: 8,
            };
            assert!(unsafe { read_direct_recording_config((&raw const header).cast()) }.is_err());
        }
        let mut config = direct_config(c"recording.mp4");
        config.version = 5;
        config.struct_size = DIRECT_RECORDING_CONFIG_V5_SIZE;
        let prefix = unsafe {
            std::slice::from_raw_parts(
                (&raw const config).cast::<u8>(),
                DIRECT_RECORDING_CONFIG_V5_SIZE as usize,
            )
        }
        .to_vec();
        let parsed = unsafe { read_direct_recording_config(prefix.as_ptr().cast()) }.unwrap();
        let owned = parse_direct_recording_config(&parsed).unwrap();
        assert!(owned.excluded_windows.is_empty());
        assert!(owned.excluded_processes.is_empty());
    }

    #[test]
    fn mouse_effects_rate_reads_v21_and_defaults_for_v20_or_zero() {
        let mut config = direct_config(c"recording.mp4");
        config.mouse_effects_fps = 117;
        let read = |config: &SnowCaptureDirectRecordingConfig| {
            parse_direct_recording_config(&read_config_from_exact_prefix(config).unwrap()).unwrap()
        };
        assert_eq!(read(&config).mouse_effects_fps, 117);
        config.version = 20;
        config.struct_size = direct_config_size(20).unwrap();
        assert_eq!(read(&config).mouse_effects_fps, 60);
        config.version = DIRECT_RECORDING_CONFIG_VERSION;
        config.struct_size = DIRECT_RECORDING_CONFIG_SIZE;
        config.mouse_effects_fps = 0;
        assert_eq!(read(&config).mouse_effects_fps, 60);
    }

    #[test]
    fn direct_recording_exclusions_are_copied_and_normalized() {
        let mut windows = [9, 7, 9];
        let processes = [5, 3, 5];
        let mut config = direct_config(c"recording.mp4");
        config.exclusions = SnowCaptureExclusions {
            windows: windows.as_ptr(),
            window_count: 3,
            processes: processes.as_ptr(),
            process_count: 3,
        };
        let parsed = parse_direct_recording_config(&config).unwrap();
        windows[0] = 20;
        assert_eq!(&*parsed.excluded_windows, &[7, 9]);
        assert_eq!(&*parsed.excluded_processes, &[3, 5]);
        assert_eq!(windows[0], 20);
        config.exclusions.windows = std::ptr::null();
        assert!(parse_direct_recording_config(&config).is_err());
        config.exclusions.window_count = 4097;
        assert!(parse_direct_recording_config(&config).is_err());
    }

    #[test]
    fn region_dimensions_reject_invalid_queries_without_native_access() {
        for (width, height, max_width, max_height, format) in [
            (0, 239, 0, 0, 0),
            (321, 0, 0, 0, 0),
            (321, 239, 640, 0, 0),
            (321, 239, 0, 0, 5),
        ] {
            let (mut out_width, mut out_height) = (17, 19);
            assert_eq!(
                unsafe {
                    super::snow_recording_region_output_dimensions(
                        -20,
                        -40,
                        width,
                        height,
                        max_width,
                        max_height,
                        format,
                        &mut out_width,
                        &mut out_height,
                    )
                },
                0
            );
            assert_eq!((out_width, out_height), (17, 19));
        }
        let mut height = 19;
        assert_eq!(
            unsafe {
                super::snow_recording_region_output_dimensions(
                    0,
                    0,
                    321,
                    239,
                    0,
                    0,
                    0,
                    std::ptr::null_mut(),
                    &mut height,
                )
            },
            0
        );
        assert_eq!(height, 19);
    }
    #[test]
    fn recording_preview_output_dimensions_match_export_formats() {
        let (mut audio_width, mut audio_height) = (1, 1);
        assert_eq!(
            unsafe {
                snow_recording_region_output_dimensions(
                    0,
                    0,
                    0,
                    0,
                    0,
                    0,
                    4,
                    &mut audio_width,
                    &mut audio_height,
                )
            },
            1
        );
        assert_eq!((audio_width, audio_height), (0, 0));

        let (mut w, mut h) = (1, 1);
        assert_eq!(
            unsafe {
                snow_recording_region_output_dimensions(0, 0, 321, 239, 0, 0, 4, &mut w, &mut h)
            },
            1
        );
        assert_eq!((w, h), (0, 0));
        let (mut w, mut h) = (1, 1);
        assert_eq!(
            unsafe { snow_recording_output_dimensions(321, 239, 0, 0, 4, &mut w, &mut h) },
            1
        );
        assert_eq!((w, h), (0, 0));
        for format in 0..=3 {
            let mut width = 0;
            let mut height = 0;
            assert_eq!(
                unsafe {
                    super::snow_recording_output_dimensions(
                        129,
                        131,
                        0,
                        0,
                        format,
                        &mut width,
                        &mut height,
                    )
                },
                1
            );
            assert_eq!(
                (width, height),
                if format == 0 { (128, 130) } else { (129, 131) }
            );
        }
        let mut width = 0;
        let mut height = 0;
        assert_eq!(
            unsafe {
                super::snow_recording_output_dimensions(
                    3840,
                    2160,
                    1920,
                    1080,
                    0,
                    &mut width,
                    &mut height,
                )
            },
            1
        );
        assert_eq!((width, height), (1920, 1080));
        assert_eq!(
            unsafe {
                super::snow_recording_output_dimensions(
                    100,
                    100,
                    1920,
                    0,
                    0,
                    &mut width,
                    &mut height,
                )
            },
            0
        );
        assert_eq!(
            unsafe {
                super::snow_recording_output_dimensions(100, 100, 0, 0, 9, &mut width, &mut height)
            },
            0
        );
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn compatibility_export_adapter_preserves_cursor_visibility() {
        let output_path = PathBuf::from("recording.gif");
        let request = configure_recording_export_request(
            ExportRequest::default(),
            RecordingExportOptions {
                output_path: output_path.clone(),
                format: ExportFormat::Gif,
                maximum_width: None,
                maximum_height: None,
                target_fps: None,
                codec: VideoCodec::H264,
                preset: VideoEncodingSpeed::UltraFast,
                prefer_hardware_h264: false,
            },
        );

        assert_eq!(request.output_path, output_path);
        assert_eq!(request.format, ExportFormat::Gif);
        assert!(!request.mouse.visible);
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn versioned_export_config_maps_all_fields() {
        let output = CString::new("recording.webp").unwrap();
        let config = SnowRecordingExportConfig {
            version: RECORDING_EXPORT_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingExportConfig>() as u32,
            output_file_utf8: output.as_ptr(),
            format: 3,
            maximum_width: 1280,
            maximum_height: 720,
            target_fps: 24,
            codec: 1,
            preset: 4,
            encoder_preference: 1,
            reserved: [0; 32],
        };
        let options = parse_recording_export_config(&config).unwrap();
        let request = configure_recording_export_request(ExportRequest::default(), options);

        assert_eq!(request.output_path, PathBuf::from("recording.webp"));
        assert_eq!(request.format, ExportFormat::Webp);
        assert_eq!(request.maximum_width, Some(1280));
        assert_eq!(request.maximum_height, Some(720));
        assert_eq!(request.target_fps, Some(24));
        assert_eq!(request.codec, VideoCodec::H265);
        assert_eq!(request.video.speed, VideoEncodingSpeed::Placebo);
        assert!(request.prefer_hardware_h264);
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn versioned_export_config_rejects_unknown_encoder_preference() {
        let output = CString::new("recording.mp4").unwrap();
        let config = SnowRecordingExportConfig {
            version: RECORDING_EXPORT_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingExportConfig>() as u32,
            output_file_utf8: output.as_ptr(),
            format: 0,
            maximum_width: 0,
            maximum_height: 0,
            target_fps: 30,
            codec: 0,
            preset: 1,
            encoder_preference: 2,
            reserved: [0; 32],
        };

        assert!(parse_recording_export_config(&config).is_err());
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn versioned_export_config_rejects_partial_size_caps() {
        let output = CString::new("recording.mp4").unwrap();
        let config = SnowRecordingExportConfig {
            version: RECORDING_EXPORT_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingExportConfig>() as u32,
            output_file_utf8: output.as_ptr(),
            format: 0,
            maximum_width: 1920,
            maximum_height: 0,
            target_fps: 30,
            codec: 0,
            preset: 1,
            encoder_preference: 0,
            reserved: [0; 32],
        };

        assert!(parse_recording_export_config(&config).is_err());
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn versioned_export_config_rejects_unknown_version_and_short_struct() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = SnowRecordingExportConfig {
            version: RECORDING_EXPORT_CONFIG_VERSION + 1,
            struct_size: std::mem::size_of::<SnowRecordingExportConfig>() as u32,
            output_file_utf8: output.as_ptr(),
            format: 0,
            maximum_width: 1920,
            maximum_height: 1080,
            target_fps: 30,
            codec: 0,
            preset: 1,
            encoder_preference: 0,
            reserved: [0; 32],
        };
        assert!(parse_recording_export_config(&config).is_err());

        config.version = RECORDING_EXPORT_CONFIG_VERSION;
        config.struct_size -= 1;
        assert!(parse_recording_export_config(&config).is_err());
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn versioned_export_config_reads_only_the_header_before_size_validation() {
        let short = SnowRecordingExportConfigHeader {
            version: RECORDING_EXPORT_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowRecordingExportConfigHeader>() as u32,
        };
        let config = (&raw const short).cast::<SnowRecordingExportConfig>();

        assert!(unsafe { read_recording_export_config(config) }.is_err());
    }
    #[test]
    fn direct_duration_versions_and_bounds() {
        let output = CString::new("recording.mp4").unwrap();
        let mut raw = direct_config(&output);
        for duration in [100, 500, 2000] {
            raw.mouse_trail_duration_ms = duration;
            assert_eq!(
                parse_direct_recording_config(&raw)
                    .unwrap()
                    .mouse_trail_duration_ms,
                u64::from(duration)
            );
        }
        for duration in [0, 99, 2001] {
            raw.mouse_trail_duration_ms = duration;
            assert!(parse_direct_recording_config(&raw).is_err());
        }
        for version in [1, 2] {
            raw.version = version;
            raw.mouse_trail_duration_ms = 0;
            assert_eq!(
                parse_direct_recording_config(&raw)
                    .unwrap()
                    .mouse_trail_duration_ms,
                500
            );
        }
    }
    #[test]
    fn keyboard_size_round_trips_and_legacy_configs_default() {
        let output = CString::new("keyboard-size.mp4").unwrap();
        let mut raw = direct_config(&output);
        raw.show_keyboard = 1;
        raw.keyboard_size = 96;
        assert_eq!(
            parse_keyboard_config(&raw).unwrap().unwrap().keycap_size,
            96
        );
        raw.keyboard_size = 129;
        assert!(parse_keyboard_config(&raw).is_err());
        raw.version = 3;
        assert_eq!(
            parse_keyboard_config(&raw).unwrap().unwrap().keycap_size,
            64
        );
    }
    #[test]
    fn scrolling_config_is_independent_and_old_layouts_default_off() {
        let mut raw = direct_config(c"scroll.mp4");
        raw.record_mouse_scrolling = 1;
        let parsed = parse_direct_recording_config(&raw).unwrap();
        assert!(parsed.record_mouse_scrolling && parsed.keyboard.is_some());
        assert!(!parsed.record_mouse_clicks && !parsed.show_keyboard);
        raw.record_mouse_scrolling = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
        raw.version = 14;
        raw.struct_size = direct_config_size(14).unwrap();
        let old = unsafe { read_direct_recording_config(&raw) }.unwrap();
        let parsed = parse_direct_recording_config(&old).unwrap();
        assert!(!parsed.record_mouse_scrolling && parsed.keyboard.is_none());
    }
    #[test]
    fn mouse_config_round_trips_and_legacy_callers_default_off() {
        let output = CString::new("mouse.mp4").unwrap();
        let mut raw = direct_config(&output);
        raw.record_mouse_clicks = 1;
        raw.mouse_highlight_rgba = 0xffff0080;
        let parsed = parse_direct_recording_config(&raw).unwrap();
        assert!(parsed.record_mouse_clicks && parsed.keyboard.is_some() && !parsed.show_keyboard);
        assert_eq!(parsed.mouse_highlight_rgba, [255, 255, 0, 128]);
        raw.record_mouse_clicks = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
        raw.version = 6;
        raw.struct_size = direct_config_size(6).unwrap();
        let legacy = unsafe { read_direct_recording_config(&raw) }.unwrap();
        let parsed = parse_direct_recording_config(&legacy).unwrap();
        assert!(!parsed.record_mouse_clicks && parsed.keyboard.is_none());
        assert_eq!(parsed.mouse_highlight_rgba, [0; 4]);
    }
    #[test]
    fn custom_highlight_radius_and_legacy_tail_padding() {
        let output = c"highlight.mp4";
        let mut raw = direct_config(output);
        for radius in [8, 41, 96, 128] {
            raw.mouse_highlight_radius = radius;
            assert_eq!(
                parse_direct_recording_config(&raw)
                    .unwrap()
                    .mouse_highlight_radius,
                radius
            );
        }
        for radius in [0, 7, 129, u32::MAX] {
            raw.mouse_highlight_radius = radius;
            assert!(parse_direct_recording_config(&raw).is_err());
        }
        raw.version = 11;
        raw.struct_size = direct_config_size(11).unwrap();
        let copied = unsafe { read_direct_recording_config(&raw) }.unwrap();
        assert_eq!(
            parse_direct_recording_config(&copied)
                .unwrap()
                .mouse_highlight_radius,
            41
        );
    }

    pub(super) fn direct_config(output: &CStr) -> SnowCaptureDirectRecordingConfig {
        SnowCaptureDirectRecordingConfig {
            webcam_source: std::ptr::null(),
            webcam_size: 150,
            webcam_shape: 0,
            webcam_offset_left: 48,
            webcam_offset_bottom: 48,
            webcam_orientation: 0,
            record_number_keys: 1,
            record_letters_and_symbols: 1,
            record_control_keys: 1,
            preserve_keyboard_shortcuts: 1,
            follow_mouse: 0,
            follow_mouse_smooth_movement: 0,
            follow_mouse_reduce_jitter: 0,
            follow_mouse_optimize_full_screen: 0,
            exclusions: Default::default(),
            audio_mode: 0,
            audio_bitrate_kbps: 0,
            mouse_effects_fps: 0,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            mouse_highlight_radius: snow_screen_recorder::EffectsConfig::default()
                .mouse_highlight_radius,
            version: DIRECT_RECORDING_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowCaptureDirectRecordingConfig>() as u32,
            x: -100,
            y: 50,
            width: 1280,
            height: 720,
            capture_backend: 2,
            output_file_utf8: output.as_ptr(),
            output_format: 0,
            capture_fps: 30,
            output_fps: 30,
            maximum_width: 1920,
            maximum_height: 1080,
            codec: 0,
            preset: 1,
            encoder_preference: 1,
            enable_microphone: 1,
            enable_system_audio: 1,
            show_cursor: 1,
            reserved0: 0,
            mouse_trail_rgba: 0x11223344,
            mouse_click_rgba: 0xAABBCC80,
            mouse_highlight_rgba: 0,
            record_mouse_clicks: 0,
            record_mouse_scrolling: 0,
            keyboard_font_family_utf8: std::ptr::null(),
            keyboard_cjk_font_family_utf8: std::ptr::null(),
            keyboard_font_weight: 0,
            quality: 80,
            reserved: [0; 64],
            show_keyboard: 0,
            keyboard_background_rgba: 0,
            keyboard_text_rgba: 0,
            keyboard_border_rgba: 0,
            keyboard_labels: std::ptr::null(),
            keyboard_label_count: 0,
            mouse_trail_duration_ms: 500,
            keyboard_size: 64,
            loop_animated_images: 1,
        }
    }
    #[test]
    fn webcam_direct_v13_retains_source_and_v12_defaults_disabled() {
        let output = CString::new("webcam-abi.mp4").unwrap();
        let source = snow_webcam::Source::with_backend(
            snow_webcam::CaptureOptions { size: 150, fps: 30 },
            |_| Err("unused".into()),
        )
        .unwrap();
        let mut raw = direct_config(&output);
        raw.webcam_source = &source;
        raw.webcam_size = 500;
        raw.webcam_offset_left = 300;
        raw.webcam_offset_bottom = 220;
        raw.webcam_orientation = 7;
        raw.webcam_shape = 1;
        let parsed =
            parse_direct_recording_config(&unsafe { read_direct_recording_config(&raw) }.unwrap())
                .unwrap();
        assert_eq!(parsed.webcam.as_ref().unwrap().style.size, 500);
        assert_eq!(parsed.webcam.as_ref().unwrap().style.offset_left, 300);
        assert_eq!(parsed.webcam.as_ref().unwrap().style.offset_bottom, 220);
        assert_eq!(parsed.webcam.as_ref().unwrap().style.orientation as u32, 7);
        raw.webcam_orientation = 8;
        assert!(parse_direct_recording_config(&raw).is_err());
        raw.version = 15;
        assert_eq!(
            unsafe { read_direct_recording_config(&raw) }
                .unwrap()
                .webcam_orientation,
            0
        );
        assert_eq!(
            parse_direct_recording_config(&raw)
                .unwrap()
                .webcam
                .unwrap()
                .style
                .orientation as u32,
            0
        );
        raw.version = 16;
        raw.webcam_orientation = 7;
        raw.struct_size = direct_config_size(16).unwrap() - 1;
        assert!(unsafe { read_direct_recording_config(&raw) }.is_err());
        raw.version = 13;
        raw.struct_size = direct_config_size(13).unwrap();
        let legacy =
            parse_direct_recording_config(&unsafe { read_direct_recording_config(&raw) }.unwrap())
                .unwrap();
        assert_eq!(legacy.webcam.unwrap().style.offset_left, 48);
        assert_eq!(parsed.webcam.as_ref().unwrap().source, source);
        raw.webcam_shape = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
        raw.version = 12;
        raw.struct_size = direct_config_size(12).unwrap();
        assert!(
            parse_direct_recording_config(&unsafe { read_direct_recording_config(&raw) }.unwrap())
                .unwrap()
                .webcam
                .is_none()
        );
    }
    #[test]
    fn gpu_probe_rejects_invalid_and_software_configs_before_capture() {
        let _guard = SESSION_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        assert_eq!(
            unsafe { snow_recording_gpu_probe(ptr::null(), 0) },
            SnowRecordingResult::InvalidArgument
        );
        let output = CString::new("unused-gpu-probe.mp4").unwrap();
        let mut config = direct_config(&output);
        config.encoder_preference = 0;
        assert_eq!(
            unsafe { snow_recording_gpu_probe(&config, 0) },
            SnowRecordingResult::InvalidArgument
        );
        config.encoder_preference = 1;
        assert_eq!(
            unsafe { snow_recording_gpu_probe(&config, 2) },
            SnowRecordingResult::InvalidArgument
        );
        assert_eq!(snow_recording_session_live_count(), 0);
    }
    #[test]
    fn direct_config_loop_flag_and_legacy_padding() {
        let output = CString::new("recording.mp4").unwrap();
        for version in 1..=DIRECT_RECORDING_CONFIG_VERSION {
            for enabled in [false, true] {
                let mut config = direct_config(&output);
                config.version = version;
                if version == 2 {
                    config.mouse_trail_duration_ms = 0;
                }
                config.struct_size = direct_config_size(version).unwrap();
                config.loop_animated_images = u32::from(enabled);
                if version < 5 {
                    // This occupies v4 tail padding on x64 and is absent in older versions.
                    config.loop_animated_images = u32::MAX;
                }
                let read = unsafe { read_direct_recording_config(&config) }.unwrap();
                let parsed = parse_direct_recording_config(&read).unwrap();
                assert_eq!(parsed.loop_animated_images, version < 5 || enabled);
            }
        }
        let mut config = direct_config(&output);
        config.loop_animated_images = 2;
        assert!(parse_direct_recording_config(&config).is_err());
        config.struct_size = DIRECT_RECORDING_CONFIG_SIZE - 1;
        assert!(unsafe { read_direct_recording_config(&config) }.is_err());
    }
    #[test]
    fn direct_config_maps_all_fields_and_rgba_order() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.quality = 63;
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(parsed.region, RecordingRegion::new(-100, 50, 1280, 720));
        assert_eq!(
            parsed.capture_backend,
            CaptureBackendKind::WindowsGraphicsCapture
        );
        assert_eq!(parsed.output_path, PathBuf::from("recording.mp4"));
        assert_eq!(parsed.format, ExportFormat::Mp4);
        assert_eq!(parsed.capture_fps, 30);
        assert_eq!(parsed.output_fps, 30);
        assert_eq!(parsed.maximum_width, Some(1920));
        assert_eq!(parsed.maximum_height, Some(1080));
        assert_eq!(parsed.codec, VideoCodec::H264);
        assert_eq!(parsed.preset, VideoEncodingSpeed::VeryFast);
        assert_eq!(parsed.quality, 63);
        assert!(parsed.prefer_hardware_encoder);
        assert!(parsed.enable_microphone && parsed.enable_system_audio && parsed.show_cursor);
        assert_eq!(parsed.mouse_trail_rgba, [0x11, 0x22, 0x33, 0x44]);
        assert_eq!(parsed.mouse_click_rgba, [0xAA, 0xBB, 0xCC, 0x80]);
    }
    #[test]
    fn direct_hevc_hardware_config_preserves_codec_and_preference() {
        let output = CString::new("hevc.mp4").unwrap();
        let mut config = direct_config(&output);
        config.codec = 1;
        config.encoder_preference = 1;
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(parsed.codec, VideoCodec::H265);
        assert!(parsed.prefer_hardware_encoder);
        config.encoder_preference = 0;
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(parsed.codec, VideoCodec::H265);
        assert!(!parsed.prefer_hardware_encoder);
    }

    #[test]
    fn animated_direct_configs_omit_audio() {
        let output = CString::new("recording.webp").unwrap();
        let mut config = direct_config(&output);
        config.output_format = 3;
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(parsed.format, ExportFormat::Webp);
        assert!(!parsed.enable_microphone);
        assert!(!parsed.enable_system_audio);
    }
    #[test]
    fn direct_config_rejects_reserved_bytes_unknown_enums_and_invalid_sizes() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.reserved[7] = 1;
        assert!(parse_direct_recording_config(&config).is_err());
        config.reserved[7] = 0;
        config.output_format = 99;
        assert!(parse_direct_recording_config(&config).is_err());
        config.output_format = 0;
        config.maximum_height = 0;
        assert!(parse_direct_recording_config(&config).is_err());
        config.maximum_height = 1080;
        config.quality = 101;
        assert!(parse_direct_recording_config(&config).is_err());
        config.quality = 80;
        config.struct_size -= 1;
        assert!(parse_direct_recording_config(&config).is_err());
    }
    #[test]
    fn direct_config_v8_ignores_tail_padding_and_uses_default_quality() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.version = 8;
        config.struct_size = direct_config_size(8).unwrap();
        config.quality = u32::MAX;
        let parsed = parse_direct_recording_config(
            &unsafe { read_direct_recording_config(&config) }.unwrap(),
        )
        .unwrap();
        assert_eq!(parsed.quality, 80);
    }
    #[test]
    fn direct_config_reads_only_header_before_size_validation() {
        let short = SnowCaptureDirectRecordingConfigHeader {
            version: DIRECT_RECORDING_CONFIG_VERSION,
            struct_size: std::mem::size_of::<SnowCaptureDirectRecordingConfigHeader>() as u32,
        };
        let config = (&raw const short).cast::<SnowCaptureDirectRecordingConfig>();
        assert!(unsafe { read_direct_recording_config(config) }.is_err());
    }
    #[test]
    fn direct_config_v1_reads_exact_prefix_and_defaults_keyboard_off() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.version = 1;
        config.struct_size = DIRECT_RECORDING_CONFIG_V1_SIZE;
        config.show_keyboard = 1;
        // An allocation containing only the old ABI, not a full v2 struct.
        let prefix = unsafe {
            std::slice::from_raw_parts(
                (&raw const config).cast::<u8>(),
                DIRECT_RECORDING_CONFIG_V1_SIZE as usize,
            )
        }
        .to_vec();
        let read = unsafe { read_direct_recording_config(prefix.as_ptr().cast()) }.unwrap();
        assert_eq!(read.show_keyboard, 0);
        assert!(
            parse_direct_recording_config(&read)
                .unwrap()
                .keyboard
                .is_none()
        );
        #[cfg(target_pointer_width = "64")]
        assert_eq!(DIRECT_RECORDING_CONFIG_V1_SIZE, 152);
    }
    #[test]
    fn direct_config_keyboard_copies_labels_and_validates_the_extension() {
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.show_keyboard = 1;
        config.keyboard_background_rgba = 0x112233cc;
        config.keyboard_text_rgba = 0xfafafaff;
        let text = String::from("空格");
        let mut label = SnowCaptureKeyboardLabel {
            key_code: 32,
            utf8: text.as_ptr(),
            utf8_len: text.len() as u32,
        };
        config.keyboard_labels = &raw const label;
        config.keyboard_label_count = 1;
        let parsed = parse_direct_recording_config(&config)
            .unwrap()
            .keyboard
            .unwrap();
        assert_eq!(parsed.background_rgba, [0x11, 0x22, 0x33, 0xcc]);
        assert_eq!(parsed.labels[&32], "空格");
        label.utf8_len = 129;
        config.keyboard_labels = &raw const label;
        assert!(parse_direct_recording_config(&config).is_err());
        config.keyboard_labels = std::ptr::null();
        assert!(parse_direct_recording_config(&config).is_err());
        config.keyboard_label_count = 257;
        assert!(parse_direct_recording_config(&config).is_err());
        config.keyboard_label_count = 0;
        config.show_keyboard = 2;
        assert!(parse_direct_recording_config(&config).is_err());
        drop(text);
        assert_eq!(parsed.labels[&32], "空格");
    }
    #[test]
    fn direct_create_validates_output_pointer_without_starting_workers() {
        let output = CString::new("recording.mp4").unwrap();
        let config = direct_config(&output);
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, ptr::null_mut()) },
            SnowRecordingResult::InvalidArgument
        );
    }
    #[test]
    fn recording_session_live_count_tracks_create_and_destroy_exactly_once() {
        let _guard = SESSION_TEST_LOCK
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.capture_backend = 0;
        let baseline = snow_recording_session_live_count();
        let mut first = ptr::null_mut();
        let mut second = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, &mut first) },
            SnowRecordingResult::Ok
        );
        assert!(!first.is_null());
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, &mut second) },
            SnowRecordingResult::Ok
        );
        assert!(!second.is_null());
        assert_eq!(snow_recording_session_live_count(), baseline + 2);
        // A null destroy must not disturb the count; destroy pairs with create once.
        unsafe { snow_recording_session_destroy(ptr::null_mut()) };
        assert_eq!(snow_recording_session_live_count(), baseline + 2);
        unsafe { snow_recording_session_destroy(first) };
        assert_eq!(snow_recording_session_live_count(), baseline + 1);
        unsafe { snow_recording_session_destroy(second) };
        assert_eq!(snow_recording_session_live_count(), baseline);
    }
    #[cfg(feature = "legacy-capture")]
    #[test]
    fn odd_recording_region_is_rejected_before_session_creation() {
        let config = SnowRecordingConfig {
            x: 0,
            y: 0,
            width: 801,
            height: 451,
            fps: 60,
            enable_microphone: 0,
            enable_system_audio: 0,
            capture_backend: 0,
            reserved0: 0,
            working_directory_utf8: ptr::null(),
            reserved: [0; 32],
        };

        let session = unsafe { snow_recording_session_create(&config) };
        assert!(session.is_null());
        let error = unsafe { CStr::from_ptr(snow_recording_last_error_message()) };
        assert_eq!(
            error.to_str().expect("recording error should be UTF-8"),
            "recording region width and height must be even"
        );
    }
}

#[cfg(all(target_os = "macos", feature = "legacy-capture"))]
pub mod macos;
