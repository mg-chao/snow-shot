//! macOS extension. All blocking acquisition calls require a worker thread.
use snow_macos::{
    MacError,
    desktop::{DesktopConfig, DesktopEvent, DesktopFrame, DesktopSession, DesktopTarget, WindowId},
};
use snow_media::{CpuFrame, CursorMode, PixelFormat};
use std::{
    ptr,
    sync::{Arc, OnceLock},
    time::Duration,
};

#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_macos_set_startup_callback(
    callback: Option<snow_macos::startup::Callback>,
) {
    snow_macos::startup::set_callback(callback);
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_macos_set_display_diagnostic_callback(
    callback: Option<snow_macos::display::DisplayDiagnosticCallback>,
) {
    snow_macos::display::set_diagnostic_callback(callback);
}

#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnowMacStatus {
    Ok = 0,
    InvalidArgument = 1,
    PermissionDenied = 2,
    TargetUnavailable = 3,
    Unsupported = 4,
    Timeout = 5,
    Canceled = 6,
    Interrupted = 7,
    StreamStopped = 8,
    StartupTimeout = 9,
    Internal = 255,
}
fn status(error: MacError) -> SnowMacStatus {
    super::set_last_error(&error);
    match error {
        MacError::PermissionDenied | MacError::MicrophonePermissionDenied => {
            SnowMacStatus::PermissionDenied
        }
        MacError::TargetUnavailable => SnowMacStatus::TargetUnavailable,
        MacError::UnsupportedOs | MacError::Unsupported(_) => SnowMacStatus::Unsupported,
        MacError::InvalidConfig(_) => SnowMacStatus::InvalidArgument,
        MacError::Timeout => SnowMacStatus::Timeout,
        MacError::StartupTimeout => SnowMacStatus::StartupTimeout,
        MacError::Canceled => SnowMacStatus::Canceled,
        MacError::Inactive | MacError::DisplayChanged => SnowMacStatus::Interrupted,
        MacError::StreamStopped => SnowMacStatus::StreamStopped,
        _ => SnowMacStatus::Internal,
    }
}
fn boundary(action: impl FnOnce() -> Result<(), MacError>) -> SnowMacStatus {
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(action)) {
        Ok(Ok(())) => {
            super::clear_last_error();
            SnowMacStatus::Ok
        }
        Ok(Err(error)) => status(error),
        Err(_) => {
            super::set_last_error("panic at macOS capture boundary");
            SnowMacStatus::Internal
        }
    }
}
pub struct SnowMacCancellation(snow_core::cancellation::CancellationToken);
#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_macos_cancellation_create() -> *mut SnowMacCancellation {
    Box::into_raw(Box::new(SnowMacCancellation(Default::default())))
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_cancellation_cancel(token: *const SnowMacCancellation) {
    if let Some(token) = unsafe { token.as_ref() } {
        token.0.cancel();
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_cancellation_release(token: *mut SnowMacCancellation) {
    if !token.is_null() {
        unsafe {
            drop(Box::from_raw(token));
        }
    }
}

fn live_window_config(
    window_id: u32,
    cancellation: Option<&SnowMacCancellation>,
) -> Result<DesktopConfig, MacError> {
    if window_id == 0 {
        return Err(MacError::InvalidConfig("missing window ID".into()));
    }
    let mut config = DesktopConfig::new(DesktopTarget::Window(WindowId(window_id)));
    if let Some(token) = cancellation {
        config.cancellation = token.0.clone();
    }
    config.cursor = CursorMode::Hidden;
    config.fps = 30;
    config.timeout = Duration::from_secs(5);
    config.persistent_window = true;
    Ok(config)
}

struct Lease {
    frame: DesktopFrame,
    rgba: OnceLock<Result<CpuFrame, String>>,
}
pub struct SnowMacFrame {
    lease: Arc<Lease>,
}
pub struct SnowMacStream {
    stream: DesktopSession,
}
#[repr(C)]
pub struct SnowMacFrameInfo {
    pub width: u32,
    pub height: u32,
    pub alpha_mode: u32,
    pub duplicate: u32,
    pub desktop_x: f64,
    pub desktop_y: f64,
    pub desktop_width: f64,
    pub desktop_height: f64,
}
#[repr(C)]
pub struct SnowMacPlane {
    pub data: *const u8,
    pub len: usize,
    pub width: usize,
    pub height: usize,
    pub stride: usize,
}
fn lease(frame: DesktopFrame) -> *mut SnowMacFrame {
    Box::into_raw(Box::new(SnowMacFrame {
        lease: Arc::new(Lease {
            frame,
            rgba: OnceLock::new(),
        }),
    }))
}
fn require_output<T>(output: *mut T) -> Result<(), MacError> {
    if output.is_null() {
        Err(MacError::InvalidConfig("null output".into()))
    } else {
        Ok(())
    }
}
#[repr(C)]
#[derive(Default)]
pub struct SnowMacCaptureEvent {
    /// 1 = configuration, 2 = frame. Configuration precedes its first frame.
    pub kind: u32,
    pub frame: *mut SnowMacFrame,
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_live_window_stream_create(
    window_id: u32,
    cancellation: *const SnowMacCancellation,
    output: *mut *mut SnowMacStream,
) -> SnowMacStatus {
    boundary(|| {
        require_output(output)?;
        unsafe { output.write(ptr::null_mut()) };
        let config = live_window_config(window_id, unsafe { cancellation.as_ref() })?;
        let stream = DesktopSession::new(config)?;
        unsafe { output.write(Box::into_raw(Box::new(SnowMacStream { stream }))) };
        Ok(())
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_stream_next(
    stream: *mut SnowMacStream,
    timeout_ms: u32,
    output: *mut SnowMacCaptureEvent,
) -> SnowMacStatus {
    boundary(|| {
        require_output(output)?;
        unsafe {
            output.write(SnowMacCaptureEvent::default());
        }
        let stream = unsafe { stream.as_mut() }
            .ok_or_else(|| MacError::InvalidConfig("null stream".into()))?;
        if timeout_ms > 60_000 {
            return Err(MacError::InvalidConfig("timeout exceeds 60 seconds".into()));
        }
        let mut event = SnowMacCaptureEvent::default();
        match stream
            .stream
            .next_event(Duration::from_millis(u64::from(timeout_ms)))?
        {
            DesktopEvent::Configuration { .. } => event.kind = 1,
            DesktopEvent::Frame(frame) => {
                event.kind = 2;
                event.frame = lease(frame);
            }
        }
        unsafe {
            output.write(event);
        }
        Ok(())
    })
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_stream_destroy(stream: *mut SnowMacStream) {
    if !stream.is_null() {
        unsafe {
            drop(Box::from_raw(stream));
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_frame_retain(
    frame: *const SnowMacFrame,
) -> *mut SnowMacFrame {
    unsafe { frame.as_ref() }.map_or(ptr::null_mut(), |frame| {
        Box::into_raw(Box::new(SnowMacFrame {
            lease: frame.lease.clone(),
        }))
    })
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_frame_release(frame: *mut SnowMacFrame) {
    if !frame.is_null() {
        unsafe {
            drop(Box::from_raw(frame));
        }
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_frame_info(
    frame: *const SnowMacFrame,
    output: *mut SnowMacFrameInfo,
) -> SnowMacStatus {
    boundary(|| {
        let frame = &unsafe { frame.as_ref() }
            .ok_or_else(|| MacError::InvalidConfig("null frame".into()))?
            .lease
            .frame;
        require_output(output)?;
        let color = frame.image.color();
        unsafe {
            output.write(SnowMacFrameInfo {
                width: frame.image.size().width,
                height: frame.image.size().height,
                alpha_mode: color.alpha as u32,
                duplicate: u32::from(frame.duplicate),
                desktop_x: frame.transform.source.x,
                desktop_y: frame.transform.source.y,
                desktop_width: frame.transform.source.width,
                desktop_height: frame.transform.source.height,
            });
        }
        Ok(())
    })
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_frame_map_rgba(
    frame: *const SnowMacFrame,
    output: *mut SnowMacPlane,
) -> SnowMacStatus {
    boundary(|| {
        require_output(output)?;
        let lease = &unsafe { frame.as_ref() }
            .ok_or_else(|| MacError::InvalidConfig("null frame".into()))?
            .lease;
        let cpu = lease
            .rgba
            .get_or_init(|| {
                lease
                    .frame
                    .image
                    .to_cpu_format(PixelFormat::Rgba8)
                    .map_err(|error| error.to_string())
            })
            .as_ref()
            .map_err(|error| MacError::Unsupported(error.clone()))?;
        let bytes = cpu
            .plane_bytes(0)
            .ok_or_else(|| MacError::InvalidConfig("invalid CPU plane layout".into()))?;
        let plane = &cpu.planes[0];
        unsafe {
            output.write(SnowMacPlane {
                data: bytes.as_ptr(),
                len: bytes.len(),
                width: plane.width,
                height: plane.height,
                stride: plane.stride,
            });
        }
        Ok(())
    })
}

/// Borrowed CVPixelBufferRef; retain the frame lease through asynchronous reads.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_macos_frame_pixel_buffer(
    frame: *const SnowMacFrame,
) -> *const std::ffi::c_void {
    unsafe { frame.as_ref() }.map_or(ptr::null(), |f| unsafe {
        f.lease.frame.image.native_buffer() as *const _ as *const std::ffi::c_void
    })
}
#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_macos_permission_check() -> u8 {
    snow_macos::permission::screen_capture_authorized().into()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stream_termination_is_distinct_from_temporary_observation_loss() {
        assert_eq!(status(MacError::Timeout), SnowMacStatus::Timeout);
        assert_eq!(status(MacError::Inactive), SnowMacStatus::Interrupted);
        assert_eq!(status(MacError::DisplayChanged), SnowMacStatus::Interrupted);
        assert_eq!(
            status(MacError::StreamStopped),
            SnowMacStatus::StreamStopped
        );
        assert_eq!(
            status(MacError::StartupTimeout),
            SnowMacStatus::StartupTimeout
        );
    }

    #[test]
    fn live_window_uses_native_sdr_without_cursor() {
        let config = live_window_config(42, None).unwrap();
        assert!(matches!(config.target, DesktopTarget::Window(WindowId(42))));
        assert!(config.persistent_window);
        assert_eq!(config.fps, 30);
        assert_eq!(config.timeout, Duration::from_secs(5));
        assert_eq!(config.cursor, CursorMode::Hidden);
        assert_eq!(config.dynamic_range, snow_media::DynamicRange::Sdr);
        assert!(config.output.is_none());
    }

    #[test]
    fn cancellation_state_survives_c_handle_release() {
        let handle = snow_capture_macos_cancellation_create();
        let parsed = live_window_config(42, unsafe { handle.as_ref() }).unwrap();
        assert!(!parsed.cancellation.is_canceled());
        unsafe {
            snow_capture_macos_cancellation_cancel(handle);
            snow_capture_macos_cancellation_release(handle);
        }
        assert!(matches!(
            DesktopSession::new(parsed),
            Err(MacError::Canceled)
        ));
    }

    #[test]
    fn invalid_or_canceled_stream_does_not_start_capture() {
        let handle = snow_capture_macos_cancellation_create();
        let mut stream = ptr::dangling_mut();
        unsafe {
            assert_eq!(
                snow_capture_macos_live_window_stream_create(0, handle, &mut stream),
                SnowMacStatus::InvalidArgument
            );
            assert!(stream.is_null());
            snow_capture_macos_cancellation_cancel(handle);
            stream = ptr::dangling_mut();
            assert_eq!(
                snow_capture_macos_live_window_stream_create(42, handle, &mut stream),
                SnowMacStatus::Canceled
            );
            assert!(stream.is_null());
            snow_capture_macos_cancellation_release(handle);
        }
    }

    #[test]
    fn null_arguments_produce_typed_errors() {
        assert_eq!(
            unsafe { snow_capture_macos_frame_map_rgba(ptr::null(), ptr::null_mut()) },
            SnowMacStatus::InvalidArgument
        );
        assert_eq!(
            unsafe {
                snow_capture_macos_live_window_stream_create(42, ptr::null(), ptr::null_mut())
            },
            SnowMacStatus::InvalidArgument
        );
        assert!(unsafe { snow_capture_macos_frame_retain(ptr::null()) }.is_null());
        unsafe {
            snow_capture_macos_frame_release(ptr::null_mut());
            snow_capture_macos_stream_destroy(ptr::null_mut());
        }
    }
}
