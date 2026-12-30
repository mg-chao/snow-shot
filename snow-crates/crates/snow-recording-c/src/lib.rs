#![allow(clippy::missing_safety_doc)]
use snow_audio_recorder::{AudioControlHandle, AudioLevelsSnapshot, AudioMonitor, AudioSourceKind};
use snow_capture::error::FirstFrameTimeoutKind;
mod capture_export;
mod clip;
#[cfg(test)]
static SESSION_TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
use snow_capture::{backend::CaptureBackendKind, exclusions::SnowCaptureExclusions};
use snow_recording_export::{ExportFormat, VideoCodec, streaming::PublishedCapture};
use snow_recording_model::{VideoEncodeConfig, VideoEncodingSpeed};
#[cfg(not(target_os = "macos"))]
use snow_recording_runtime::DirectRecordingSession;
#[cfg(target_os = "macos")]
use snow_recording_runtime::macos::DirectSession as DirectRecordingSession;
use snow_recording_runtime::{
    CancellationToken, DirectRecordingConfig, MicrophoneNoiseReduction, RecordingAudioConfig,
    RecordingAudioMode, RecordingRegion, RecordingState, ScreenRecorderError,
};
use std::cell::RefCell;
use std::ffi::{CStr, CString, c_char, c_void};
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
        use snow_recording_runtime::AudioInputIssue;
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
    published: Option<PublishedCapture>,
    recording: Option<DirectRecordingSession>,
    state: RecordingState,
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
        Some(recording) => recording.follow_snapshot(),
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
        Some(recording) => {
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
        Some(recording) => recording.exclusion_status(),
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
        Some(recording) => Some(recording.audio_control()),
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

type MicrophoneCallback = unsafe extern "C" fn(*mut c_void, *const c_char, *const c_char);

fn visit_microphones(
    devices: Vec<snow_audio_recorder::AudioDeviceInfo>,
    mut visit: impl FnMut(&CStr, &CStr),
) {
    for device in devices {
        if device.flow != snow_audio_recorder::DeviceFlow::Capture || device.id.is_empty() {
            continue;
        }
        if let Ok(id) = CString::new(device.id) {
            visit(&id, &sanitize_cstring(device.name));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_enumerate_microphones(
    callback: Option<MicrophoneCallback>,
    context: *mut c_void,
) -> SnowRecordingResult {
    let Some(callback) = callback else {
        set_last_error("missing microphone callback");
        return SnowRecordingResult::InvalidArgument;
    };
    let devices = snow_audio_recorder::AudioSession::new()
        .and_then(|session| session.enumerate_capture_devices());
    match devices {
        Ok(devices) => {
            visit_microphones(devices, |id, name| unsafe {
                callback(context, id.as_ptr(), name.as_ptr());
            });
            clear_last_error();
            SnowRecordingResult::Ok
        }
        Err(err) => {
            set_last_error(err.to_string());
            SnowRecordingResult::CaptureError
        }
    }
}

fn microphone_device_id(value: *const c_char) -> Result<Option<String>, String> {
    if value.is_null() {
        return Ok(None);
    }
    let id = unsafe { CStr::from_ptr(value) }
        .to_str()
        .map_err(|_| "microphone ID is not UTF-8")?;
    Ok((!id.is_empty()).then(|| id.to_owned()))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_audio_monitor_create(
    source: u32,
    gain_db: i32,
    microphone_device_id_utf8: *const c_char,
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
    let microphone_id = match microphone_device_id(microphone_device_id_utf8) {
        Ok(id) => id,
        Err(error) => {
            set_last_error(error);
            return SnowRecordingResult::InvalidArgument;
        }
    };
    match AudioMonitor::start(source, gain_db, microphone_id.as_deref()) {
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
    retain_capture_identity: u8,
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
    playback_overlay: u32,
    animation_source: u32,
    merge_consecutive_text: u32,
    microphone_noise_reduction: u32,
    microphone_device_id_utf8: *const c_char,
    temporary_directory_utf8: *const c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct OptionsHeader {
    version: u32,
    struct_size: u32,
}

pub const DIRECT_RECORDING_CONFIG_VERSION: u32 = 30;
// All recording options begin with the same two u32 fields. Read only that
// header until the caller's version and allocation size have been checked.
unsafe fn read_options<T: Copy>(options: *const T, version: u32, label: &str) -> Result<T, String> {
    if options.is_null() {
        return Err(format!("{label} is null"));
    }
    let header = unsafe { options.cast::<OptionsHeader>().read_unaligned() };
    if header.version != version || header.struct_size as usize != std::mem::size_of::<T>() {
        return Err(format!("unsupported {label} version or size"));
    }
    Ok(unsafe { options.read_unaligned() })
}

#[cfg(test)]
const DIRECT_RECORDING_CONFIG_SIZE: u32 =
    std::mem::size_of::<SnowCaptureDirectRecordingConfig>() as u32;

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

#[cfg(test)]
static LIVE_RECORDING_SESSIONS: AtomicUsize = AtomicUsize::new(0);

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_session_destroy(session: *mut SnowRecordingSessionImpl) {
    if session.is_null() {
        return;
    }
    #[cfg(test)]
    LIVE_RECORDING_SESSIONS.fetch_sub(1, Ordering::Relaxed);
    drop(unsafe { Box::from_raw(session) });
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_recording_session_cancellation(
    session: *const SnowRecordingSessionImpl,
) -> *mut CancellationToken {
    recording_session_ref(session)
        .and_then(|session| session.recording.as_ref())
        .map_or(ptr::null_mut(), |recording| {
            Box::into_raw(Box::new(recording.cancellation()))
        })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_cancellation_cancel(token: *const CancellationToken) {
    if let Some(token) = unsafe { token.as_ref() } {
        token.cancel();
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_recording_cancellation_destroy(token: *mut CancellationToken) {
    if !token.is_null() {
        drop(unsafe { Box::from_raw(token) });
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
    let result = recording.start();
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
    let result = recording.pause();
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
    let result = recording.resume();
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
        Some(recording) => recording.state(),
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
                snow_recording_runtime::AudioInputIssue::PermissionDenied,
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
) -> Result<Option<snow_recording_runtime::KeyboardOverlayConfig>, String> {
    if config.show_keyboard > 1
        || config.record_mouse_clicks > 1
        || config.record_mouse_scrolling > 1
        || config.merge_consecutive_text > 1
        || !(32..=128).contains(&config.keyboard_size)
        || config.keyboard_label_count > 256
    {
        return Err("invalid keyboard recording options".into());
    }
    if config.show_keyboard == 0
        && config.record_mouse_clicks == 0
        && config.record_mouse_scrolling == 0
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
    Ok(Some(snow_recording_runtime::KeyboardOverlayConfig {
        font: unsafe {
            parse_font(
                config.keyboard_font_family_utf8,
                config.keyboard_cjk_font_family_utf8,
                config.keyboard_font_weight,
            )
        }?,
        keycap_size: config.keyboard_size,
        merge_consecutive_text: config.merge_consecutive_text != 0,
        background_rgba: packed_rgba(config.keyboard_background_rgba),
        text_rgba: packed_rgba(config.keyboard_text_rgba),
        border_rgba: packed_rgba(config.keyboard_border_rgba),
        labels,
    }))
}

unsafe fn parse_font(
    family: *const c_char,
    cjk: *const c_char,
    weight: u32,
) -> Result<Option<snow_recording_model::KeyboardOverlayFont>, String> {
    if family.is_null() {
        return Ok(None);
    }
    if cjk.is_null() {
        return Err("missing keyboard CJK font family".into());
    }
    snow_recording_model::KeyboardOverlayFont::new(
        unsafe { CStr::from_ptr(family) }
            .to_str()
            .map_err(|e| e.to_string())?,
        unsafe { CStr::from_ptr(cjk) }
            .to_str()
            .map_err(|e| e.to_string())?,
        weight,
    )
    .map(Some)
}

fn parse_recording_audio(
    config: &SnowCaptureDirectRecordingConfig,
    format: ExportFormat,
) -> Result<RecordingAudioConfig, String> {
    if config.enable_microphone > 1 || config.enable_system_audio > 1 {
        return Err("direct recording audio enable flags must be zero or one".into());
    }
    let supported = !format.is_animated_image();
    let microphone = supported && config.enable_microphone != 0;
    Ok(RecordingAudioConfig {
        system: supported && config.enable_system_audio != 0,
        microphone,
        microphone_device_id: if microphone {
            microphone_device_id(config.microphone_device_id_utf8)?
        } else {
            None
        },
        mode: match config.audio_mode {
            0 => RecordingAudioMode::Mixed,
            1 => RecordingAudioMode::Separate,
            value => return Err(format!("invalid recording audio mode: {value}")),
        },
        bitrate_kbps: if config.audio_bitrate_kbps == 0 {
            RecordingAudioConfig::default().bitrate_kbps
        } else {
            u16::try_from(config.audio_bitrate_kbps).map_err(|_| "invalid audio bitrate")?
        },
        system_gain_db: config.system_audio_gain_db,
        microphone_gain_db: config.microphone_gain_db,
        noise_reduction: match config.microphone_noise_reduction {
            0 => MicrophoneNoiseReduction::Disabled,
            1 => MicrophoneNoiseReduction::Low,
            2 => MicrophoneNoiseReduction::Medium,
            3 => MicrophoneNoiseReduction::High,
            value => return Err(format!("invalid microphone noise reduction level: {value}")),
        },
    })
}

fn parse_direct_recording_config(
    config: &SnowCaptureDirectRecordingConfig,
) -> Result<DirectRecordingConfig, String> {
    if config.reserved.iter().any(|byte| *byte != 0) {
        return Err("direct recording reserved fields must be zero".to_string());
    }
    if config.retain_capture_identity > 1 {
        return Err("invalid capture identity flag".into());
    }
    let output_path = path_from_utf8(config.output_file_utf8, "direct recording output file")?;
    if output_path.as_os_str().is_empty() {
        return Err("direct recording output file is empty".into());
    }
    let format = parse_output_format(config.output_format)?;
    let common = DirectRecordingConfig {
        temporary_directory: if config.temporary_directory_utf8.is_null() {
            None
        } else {
            Some(path_from_utf8(
                config.temporary_directory_utf8,
                "recording temporary directory",
            )?)
        },
        format,
        playback_source: match config.playback_overlay {
            0 => config.retain_capture_identity != 0,
            1 | 2 => true,
            _ => return Err("invalid playback overlay".into()),
        },
        animation_source: match config.animation_source {
            0 => false,
            1 => true,
            _ => return Err("invalid animation source flag".into()),
        },
        audio: parse_recording_audio(config, format)?,
        ..DirectRecordingConfig::audio_only(output_path)
    };
    if format == ExportFormat::M4a {
        common.validate()?;
        return Ok(common);
    }
    if config.show_cursor > 1 {
        return Err("show_cursor must be zero or one".into());
    }
    if config.follow_mouse_optimize_full_screen > 1 {
        return Err("full-screen follow option must be zero or one".to_string());
    }
    if config.follow_mouse > 1 {
        return Err("follow mouse must be zero or one".to_string());
    }
    if config.follow_mouse_smooth_movement > 1 || config.follow_mouse_reduce_jitter > 1 {
        return Err("follow mouse motion options must be zero or one".to_string());
    }
    if [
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
    let quality = u8::try_from(config.quality)
        .ok()
        .filter(|quality| *quality <= 100)
        .ok_or_else(|| "direct recording quality must be in 0..=100".to_string())?;
    let prefer_hardware_encoder = match config.encoder_preference {
        0 => false,
        1 => true,
        value => {
            return Err(format!(
                "invalid direct recording encoder preference: {value}"
            ));
        }
    };

    let loop_animated_images = match config.loop_animated_images {
        0 => false,
        1 => true,
        value => return Err(format!("invalid animated image loop flag: {value}")),
    };
    let (excluded_windows, excluded_processes) = unsafe { config.exclusions.to_owned() }?;
    let orientation = snow_webcam::WebcamOrientation::from_raw(config.webcam_orientation)?;
    let direct = DirectRecordingConfig {
        webcam: unsafe {
            snow_webcam::config_from_raw(
                config.webcam_source,
                config.webcam_size,
                config.webcam_shape,
            )?
            .map(|mut webcam| {
                webcam.style.orientation = orientation;
                webcam.style.offset_left = config.webcam_offset_left;
                webcam.style.offset_bottom = config.webcam_offset_bottom;
                webcam
            })
        },
        loop_animated_images,
        region: RecordingRegion::new(config.x, config.y, config.width, config.height),
        follow_mouse: config.follow_mouse != 0,
        follow_mouse_optimize_full_screen: config.follow_mouse_optimize_full_screen != 0,
        follow_mouse_options: snow_media::follow_mouse::FollowMouseOptions {
            smooth_movement: config.follow_mouse_smooth_movement != 0,
            reduce_jitter: config.follow_mouse_reduce_jitter != 0,
        },
        capture_backend,
        capture_fps: config.capture_fps,
        output_fps: config.output_fps,
        mouse_effects_fps: if config.mouse_effects_fps != 0 {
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
        reserve_playback_time: config.playback_overlay == 2,
        keyboard: parse_keyboard_config(config)?,
        keyboard_filter: snow_recording_runtime::KeyboardFilterConfig {
            record_number_keys: config.record_number_keys != 0,
            record_letters_and_symbols: config.record_letters_and_symbols != 0,
            record_control_keys: config.record_control_keys != 0,
            preserve_keyboard_shortcuts: config.preserve_keyboard_shortcuts != 0,
        },
        mouse_trail_rgba: packed_rgba(config.mouse_trail_rgba),
        mouse_trail_duration_ms: u64::from(config.mouse_trail_duration_ms),
        mouse_click_rgba: packed_rgba(config.mouse_click_rgba),
        mouse_highlight_radius: config.mouse_highlight_radius,
        mouse_highlight_rgba: packed_rgba(config.mouse_highlight_rgba),
        record_mouse_clicks: config.record_mouse_clicks != 0,
        record_mouse_scrolling: config.record_mouse_scrolling != 0,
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
    unsafe {
        read_options(
            config,
            DIRECT_RECORDING_CONFIG_VERSION,
            "direct recording config",
        )
    }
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
    let (w, h) = snow_recording_export::scaled_output_dimensions(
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
    let (width, height) = match snow_recording_runtime::macos::recording_dimensions(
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
            #[cfg(test)]
            LIVE_RECORDING_SESSIONS.fetch_add(1, Ordering::Relaxed);
            unsafe {
                *out_session = Box::into_raw(Box::new(SnowRecordingSessionImpl {
                    published: None,
                    recording: Some(recording),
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
        Some(recording) => recording.request_stop(),
        _ => {
            set_last_error("recording session has already stopped");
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
    let Some(recording) = session.recording.take() else {
        set_last_error("direct recording session is unavailable");
        return SnowRecordingResult::InternalError;
    };
    session.state = RecordingState::Stopped;
    match recording.stop() {
        Ok(report) => {
            #[cfg(target_os = "macos")]
            let report = report.encoder;
            session.published = report.playback_source;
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
        let mut session = snow_recording_runtime::DirectRecordingSession::create(config)?;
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

    #[test]
    fn follow_mouse_validates_flag() {
        for value in [0, 1, 2, u32::MAX] {
            let mut raw = direct_config(c"follow-mouse.mp4");
            raw.follow_mouse = value;
            let result = parse_direct_recording_config(&raw);
            if value <= 1 {
                let config = result.unwrap();
                assert_eq!(config.follow_mouse, value == 1);
                assert_eq!(config.follow_mouse_options, Default::default());
            } else {
                assert!(result.unwrap_err().contains("follow mouse"));
            }
        }
    }

    #[test]
    fn follow_mouse_validates_full_screen_flag() {
        let mut raw = direct_config(c"full-screen.mp4");
        raw.follow_mouse = 1;
        for flag in [0, 1, 2, u32::MAX] {
            raw.follow_mouse_optimize_full_screen = flag;
            let result = parse_direct_recording_config(&raw);
            if flag > 1 {
                assert!(result.is_err());
            } else {
                assert_eq!(result.unwrap().follow_mouse_optimize_full_screen, flag != 0);
            }
        }
    }

    #[test]
    fn follow_mouse_validates_and_preserves_independent_motion_flags() {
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
    fn merge_consecutive_text_is_opt_in_and_validated() {
        let mut raw = direct_config(c"keyboard.mp4");
        raw.show_keyboard = 1;
        for value in [0, 1] {
            raw.merge_consecutive_text = value;
            let copied = unsafe { read_direct_recording_config(&raw) }.unwrap();
            let style = parse_direct_recording_config(&copied)
                .unwrap()
                .keyboard
                .unwrap();
            assert_eq!(style.merge_consecutive_text, value == 1);
        }
        raw.merge_consecutive_text = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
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
    fn keyboard_font_is_owned_and_validated() {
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
    }

    #[test]
    fn microphone_options_only_include_inputs_with_ids_and_retain_default_by_id() {
        use snow_audio_recorder::{AudioDeviceInfo, DeviceFlow};
        let input = AudioDeviceInfo {
            id: "a".into(),
            name: "USB 麦克风".into(),
            is_default: true,
            flow: DeviceFlow::Capture,
        };
        let mut seen = Vec::new();
        visit_microphones(
            vec![
                input.clone(),
                AudioDeviceInfo {
                    id: "b".into(),
                    is_default: false,
                    ..input.clone()
                },
                AudioDeviceInfo {
                    flow: DeviceFlow::Render,
                    ..input.clone()
                },
                AudioDeviceInfo {
                    id: String::new(),
                    ..input
                },
            ],
            |id, name| {
                assert_eq!(name.to_str().unwrap(), "USB 麦克风");
                seen.push(id.to_str().unwrap().to_owned());
            },
        );
        assert_eq!(seen, ["a", "b"]);
    }

    #[test]
    fn recording_copies_the_microphone_preference_and_ignores_it_when_disabled() {
        let mut raw = direct_config(c"recording.mp4");
        assert_eq!(
            parse_direct_recording_config(&raw)
                .unwrap()
                .audio
                .microphone_device_id,
            None
        );
        raw.microphone_device_id_utf8 = c"".as_ptr();
        assert_eq!(
            parse_direct_recording_config(&raw)
                .unwrap()
                .audio
                .microphone_device_id,
            None
        );
        let id = CString::new("usb-🎙").unwrap();
        raw.microphone_device_id_utf8 = id.as_ptr();
        let parsed = parse_direct_recording_config(&raw).unwrap();
        drop(id);
        assert_eq!(parsed.audio.microphone_device_id.as_deref(), Some("usb-🎙"));
        raw.microphone_device_id_utf8 = c"\xff".as_ptr();
        assert!(parse_direct_recording_config(&raw).is_err());
        raw.enable_microphone = 0;
        assert_eq!(
            parse_direct_recording_config(&raw)
                .unwrap()
                .audio
                .microphone_device_id,
            None
        );
    }

    #[test]
    fn microphone_noise_reduction_is_validated_for_video_and_audio_only() {
        for (format, file) in [(0, c"recording.mp4"), (4, c"recording.m4a")] {
            let mut raw = direct_config(file);
            raw.output_format = format;
            for (value, level) in [
                (0, MicrophoneNoiseReduction::Disabled),
                (1, MicrophoneNoiseReduction::Low),
                (2, MicrophoneNoiseReduction::Medium),
                (3, MicrophoneNoiseReduction::High),
            ] {
                raw.microphone_noise_reduction = value;
                assert_eq!(
                    parse_direct_recording_config(&raw)
                        .unwrap()
                        .audio
                        .noise_reduction,
                    level
                );
            }
            raw.microphone_noise_reduction = 4;
            assert!(
                parse_direct_recording_config(&raw)
                    .unwrap_err()
                    .contains("noise reduction")
            );
        }
    }

    #[test]
    fn direct_audio_mode_is_validated() {
        let mut config = direct_config(c"recording.mp4");
        config.audio_mode = 1;
        assert_eq!(
            parse_direct_recording_config(&config).unwrap().audio.mode,
            RecordingAudioMode::Separate
        );
        config.audio_mode = 2;
        assert!(
            parse_direct_recording_config(&config)
                .unwrap_err()
                .contains("audio mode")
        );
        config.audio_mode = 0;
        assert_eq!(
            parse_direct_recording_config(&config).unwrap().audio.mode,
            RecordingAudioMode::Mixed
        );
    }

    #[test]
    fn direct_audio_gain_preserves_limits_and_rejects_out_of_range_values() {
        let mut config = direct_config(c"recording.mp4");
        config.system_audio_gain_db = 24;
        config.microphone_gain_db = -24;
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(parsed.audio.system_gain_db, 24);
        assert_eq!(parsed.audio.microphone_gain_db, -24);
        for (system, microphone) in [(25, 0), (-25, 0), (0, 25), (0, -25)] {
            config.system_audio_gain_db = system;
            config.microphone_gain_db = microphone;
            assert!(parse_direct_recording_config(&config).is_err());
        }
    }

    #[test]
    fn follow_snapshot_is_unavailable_until_output_accepts_a_frame() {
        let mut config = direct_config(c"viewport.mp4");
        config.capture_backend = 0;
        config.follow_mouse = 1;
        let config = parse_direct_recording_config(&config).unwrap();
        let recording = DirectRecordingSession::create(config).unwrap();
        let session = SnowRecordingSessionImpl {
            published: None,
            recording: Some(recording),
            state: RecordingState::Created,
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
            unsafe { snow_recording_audio_monitor_create(0, 25, ptr::null(), &mut monitor) },
            SnowRecordingResult::InvalidArgument
        );
        assert!(monitor.is_null());
        assert_eq!(
            unsafe { snow_recording_audio_monitor_create(2, 0, ptr::null(), &mut monitor) },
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
        config.temporary_directory_utf8 = c"".as_ptr();
        for rate in [0, 128, 160, 192, 200] {
            config.audio_bitrate_kbps = rate;
            let raw = unsafe { read_direct_recording_config(&config) }.unwrap();
            let parsed = parse_direct_recording_config(&raw);
            if rate == 200 {
                assert!(parsed.is_err());
            } else {
                let parsed = parsed.unwrap();
                assert_eq!(parsed.format, ExportFormat::M4a);
                assert_eq!(parsed.temporary_directory, Some(PathBuf::new()));
                assert_eq!(
                    parsed.audio.bitrate_kbps,
                    if rate == 0 { 160 } else { rate as u16 }
                );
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
        use snow_recording_runtime::{AudioInputFailure, AudioInputIssue as Issue};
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
        assert_eq!(DIRECT_RECORDING_CONFIG_VERSION, 30);
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, microphone_noise_reduction),
            356
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, merge_consecutive_text),
            352
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, animation_source),
            348
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, exclusions),
            192
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, microphone_device_id_utf8),
            360
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, temporary_directory_utf8),
            368
        );
        assert_eq!(DIRECT_RECORDING_CONFIG_SIZE, 376);
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, playback_overlay),
            344
        );
        assert_eq!(
            std::mem::offset_of!(SnowCaptureDirectRecordingConfig, audio_mode),
            256
        );
    }

    #[test]
    fn playback_capture_publishes_exclusively_and_reserves_only_the_timer() {
        let mut config = direct_config(c"recording.mp4");
        for overlay in 0..=2 {
            config.playback_overlay = overlay;
            let recording = parse_direct_recording_config(&config).unwrap();
            assert_eq!(recording.playback_source, overlay != 0);
            assert_eq!(recording.reserve_playback_time, overlay == 2);
        }
        config.playback_overlay = 3;
        assert!(parse_direct_recording_config(&config).is_err());
        config.playback_overlay = 0;
        config.retain_capture_identity = 1;
        let upgrade = parse_direct_recording_config(&config).unwrap();
        assert!(upgrade.playback_source && !upgrade.reserve_playback_time);
        config.retain_capture_identity = 2;
        assert!(parse_direct_recording_config(&config).is_err());
        let mut animation = direct_config(c"recording.gif");
        animation.output_format = 1;
        animation.playback_overlay = 1;
        assert!(parse_direct_recording_config(&animation).is_err());
    }

    #[test]
    fn animation_source_flag_only_applies_to_intermediate_mp4() {
        let mut config = direct_config(c"recording.mp4");
        assert!(
            !parse_direct_recording_config(&config)
                .unwrap()
                .animation_source
        );
        config.animation_source = 1;
        assert!(
            parse_direct_recording_config(&config)
                .unwrap()
                .animation_source
        );
        config.animation_source = 2;
        assert!(parse_direct_recording_config(&config).is_err());
        let mut animation = direct_config(c"recording.gif");
        animation.output_format = 1;
        animation.animation_source = 1;
        assert!(parse_direct_recording_config(&animation).is_err());
    }

    #[test]
    fn mouse_effects_rate_defaults_for_zero() {
        let mut config = direct_config(c"recording.mp4");
        config.mouse_effects_fps = 117;
        assert_eq!(
            parse_direct_recording_config(&config)
                .unwrap()
                .mouse_effects_fps,
            117
        );
        config.mouse_effects_fps = 0;
        assert_eq!(
            parse_direct_recording_config(&config)
                .unwrap()
                .mouse_effects_fps,
            60
        );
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
    #[test]
    fn direct_duration_bounds() {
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
    }
    #[test]
    fn keyboard_size_round_trips() {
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
    }
    #[test]
    fn scrolling_config_is_independent() {
        let mut raw = direct_config(c"scroll.mp4");
        raw.record_mouse_scrolling = 1;
        let parsed = parse_direct_recording_config(&raw).unwrap();
        assert!(parsed.record_mouse_scrolling && parsed.keyboard.is_some());
        assert!(!parsed.record_mouse_clicks && !parsed.show_keyboard);
        raw.record_mouse_scrolling = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
    }
    #[test]
    fn mouse_config_round_trips() {
        let output = CString::new("mouse.mp4").unwrap();
        let mut raw = direct_config(&output);
        raw.record_mouse_clicks = 1;
        raw.mouse_highlight_rgba = 0xffff0080;
        let parsed = parse_direct_recording_config(&raw).unwrap();
        assert!(parsed.record_mouse_clicks && parsed.keyboard.is_some() && !parsed.show_keyboard);
        assert_eq!(parsed.mouse_highlight_rgba, [255, 255, 0, 128]);
        raw.record_mouse_clicks = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
    }
    #[test]
    fn custom_highlight_radius() {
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
            merge_consecutive_text: 0,
            follow_mouse: 0,
            follow_mouse_smooth_movement: 0,
            follow_mouse_reduce_jitter: 0,
            follow_mouse_optimize_full_screen: 0,
            playback_overlay: 0,
            animation_source: 0,
            exclusions: Default::default(),
            audio_mode: 0,
            audio_bitrate_kbps: 0,
            mouse_effects_fps: 0,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            mouse_highlight_radius: snow_recording_model::EffectsConfig::default()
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
            microphone_noise_reduction: 1,
            microphone_device_id_utf8: ptr::null(),
            temporary_directory_utf8: ptr::null(),
            enable_system_audio: 1,
            show_cursor: 1,
            retain_capture_identity: 0,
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
    fn webcam_direct_retains_source_and_validates_style() {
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
        raw.webcam_orientation = 7;
        assert_eq!(parsed.webcam.as_ref().unwrap().source, source);
        raw.webcam_shape = 2;
        assert!(parse_direct_recording_config(&raw).is_err());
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
        assert_eq!(LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed), 0);
    }
    #[test]
    fn direct_config_loop_flag() {
        let output = CString::new("recording.mp4").unwrap();
        for enabled in [false, true] {
            let mut config = direct_config(&output);
            config.loop_animated_images = u32::from(enabled);
            let read = unsafe { read_direct_recording_config(&config) }.unwrap();
            let parsed = parse_direct_recording_config(&read).unwrap();
            assert_eq!(parsed.loop_animated_images, enabled);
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
        config.temporary_directory_utf8 = c"portable/temp".as_ptr();
        let parsed = parse_direct_recording_config(&config).unwrap();
        assert_eq!(
            parsed.temporary_directory,
            Some(PathBuf::from("portable/temp"))
        );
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
        assert!(parsed.audio.microphone && parsed.audio.system && parsed.show_cursor);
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
        assert!(!parsed.audio.microphone);
        assert!(!parsed.audio.system);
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
        assert!(unsafe { read_direct_recording_config(&config) }.is_err());
    }
    #[test]
    fn direct_config_reads_only_header_before_size_validation() {
        let short = OptionsHeader {
            version: DIRECT_RECORDING_CONFIG_VERSION,
            struct_size: std::mem::size_of::<OptionsHeader>() as u32,
        };
        let config = (&raw const short).cast::<SnowCaptureDirectRecordingConfig>();
        assert!(unsafe { read_direct_recording_config(config) }.is_err());
    }
    #[test]
    fn direct_config_rejects_wrong_version_even_when_sizes_match() {
        for version in
            (0..DIRECT_RECORDING_CONFIG_VERSION).chain([DIRECT_RECORDING_CONFIG_VERSION + 1])
        {
            let header = OptionsHeader {
                version,
                struct_size: DIRECT_RECORDING_CONFIG_SIZE,
            };
            assert!(unsafe { read_direct_recording_config((&raw const header).cast()) }.is_err());
        }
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
    fn canceled_start_cannot_publish_a_session() {
        let _guard = SESSION_TEST_LOCK
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        let output = CString::new("canceled.mp4").unwrap();
        let mut config = direct_config(&output);
        config.capture_backend = 0;
        let mut session = ptr::null_mut();
        assert_eq!(
            unsafe { snow_recording_session_create_direct(&config, &mut session) },
            SnowRecordingResult::Ok
        );
        let token = snow_recording_session_cancellation(session);
        assert!(!token.is_null());
        unsafe { snow_recording_cancellation_cancel(token) };
        assert_eq!(snow_recording_session_start(session), 0);
        unsafe {
            snow_recording_session_destroy(session);
            // The GUI's token can safely outlive the worker's exclusive session.
            snow_recording_cancellation_cancel(token);
            snow_recording_cancellation_destroy(token);
        }
    }

    #[test]
    fn recording_session_live_count_tracks_create_and_destroy_exactly_once() {
        let _guard = SESSION_TEST_LOCK
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        let output = CString::new("recording.mp4").unwrap();
        let mut config = direct_config(&output);
        config.capture_backend = 0;
        let baseline = LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed);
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
        assert_eq!(
            LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed),
            baseline + 2
        );
        // A null destroy must not disturb the count; destroy pairs with create once.
        unsafe { snow_recording_session_destroy(ptr::null_mut()) };
        assert_eq!(
            LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed),
            baseline + 2
        );
        unsafe { snow_recording_session_destroy(first) };
        assert_eq!(
            LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed),
            baseline + 1
        );
        unsafe { snow_recording_session_destroy(second) };
        assert_eq!(LIVE_RECORDING_SESSIONS.load(Ordering::Relaxed), baseline);
    }
}
