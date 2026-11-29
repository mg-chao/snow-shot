use std::sync::Arc;

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
use crate::backend::MonitorCapturer;
use crate::backend::{AutoBackendPolicy, CaptureBackend, CaptureBackendKind};
#[cfg(not(any(target_os = "windows", target_os = "macos")))]
use crate::error::{CaptureError, CaptureResult};
#[cfg(not(any(target_os = "windows", target_os = "macos")))]
use crate::monitor::MonitorId;
use crate::region::MonitorLayout;
#[cfg(not(any(target_os = "windows", target_os = "macos")))]
use crate::window::WindowId;

#[cfg(target_os = "windows")]
pub(crate) mod windows;

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
fn unsupported_error() -> CaptureError {
    CaptureError::platform(anyhow::anyhow!(
        "screen capture is only supported on Windows"
    ))
}

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
struct UnsupportedBackend;

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
impl CaptureBackend for UnsupportedBackend {
    fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>> {
        Err(unsupported_error())
    }

    fn primary_monitor(&self) -> CaptureResult<MonitorId> {
        Err(unsupported_error())
    }

    fn monitor_layout(&self) -> CaptureResult<MonitorLayout> {
        Err(unsupported_error())
    }

    fn inspect_window(
        &self,
        _window: &WindowId,
    ) -> CaptureResult<crate::capture_session::CaptureTargetInfo> {
        Err(unsupported_error())
    }

    fn create_monitor_capturer(
        &self,
        _monitor: &MonitorId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        Err(unsupported_error())
    }

    fn create_window_capturer(
        &self,
        _window: &WindowId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        Err(unsupported_error())
    }
}

#[cfg(target_os = "windows")]
pub(crate) fn build_backend(
    kind: CaptureBackendKind,
    auto_policy: Option<AutoBackendPolicy>,
) -> crate::error::CaptureResult<Arc<dyn CaptureBackend>> {
    let backend = windows::WindowsBackend::with_kind_and_policy(kind, auto_policy)?;
    Ok(Arc::new(backend))
}

#[cfg(target_os = "windows")]
pub(crate) fn monitor_layout_from_monitors(
    monitors: Vec<crate::monitor::MonitorId>,
) -> crate::error::CaptureResult<MonitorLayout> {
    windows::monitor::snapshot_layout_from_monitors(monitors)
}

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
pub(crate) fn build_backend(
    _kind: CaptureBackendKind,
    _auto_policy: Option<AutoBackendPolicy>,
) -> crate::error::CaptureResult<Arc<dyn CaptureBackend>> {
    Ok(Arc::new(UnsupportedBackend))
}

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
pub(crate) fn monitor_layout_from_monitors(
    _monitors: Vec<crate::monitor::MonitorId>,
) -> crate::error::CaptureResult<MonitorLayout> {
    Err(unsupported_error())
}

#[cfg(target_os = "macos")]
pub(crate) mod macos;
#[cfg(target_os = "macos")]
pub(crate) fn build_backend(
    kind: CaptureBackendKind,
    _policy: Option<AutoBackendPolicy>,
) -> crate::error::CaptureResult<Arc<dyn CaptureBackend>> {
    if !matches!(
        kind,
        CaptureBackendKind::Auto | CaptureBackendKind::ScreenCaptureKit
    ) {
        return Err(crate::error::CaptureError::BackendUnavailable(
            "requested backend is unavailable on macOS".into(),
        ));
    }
    Ok(Arc::new(macos::MacBackend))
}
#[cfg(target_os = "macos")]
pub(crate) fn monitor_layout_from_monitors(
    monitors: Vec<crate::monitor::MonitorId>,
) -> crate::error::CaptureResult<MonitorLayout> {
    macos::layout(Some(&monitors))
}
