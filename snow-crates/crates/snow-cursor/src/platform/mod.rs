#[cfg(target_os = "windows")]
mod windows;

#[cfg(target_os = "windows")]
pub use windows::WindowsCrosshairNormalizer;
#[cfg(target_os = "windows")]
pub(crate) use windows::WindowsCursorSampler as CursorSamplerImpl;

#[cfg(not(target_os = "windows"))]
pub(crate) struct CursorSamplerImpl;

#[cfg(not(target_os = "windows"))]
impl CursorSamplerImpl {
    pub(crate) fn new() -> Result<Self, crate::CursorCaptureError> {
        Err(crate::CursorCaptureError::UnsupportedPlatform)
    }

    pub(crate) fn sample_cursor(
        &mut self,
    ) -> Result<crate::sampler::CursorProbe, crate::CursorCaptureError> {
        Err(crate::CursorCaptureError::UnsupportedPlatform)
    }
}

// Native tests exercise the same USER32 cursor resources from several test
// threads (including stream workers). Isolate those fixtures from each other.
// Pure resolution tests stay parallel and the capture path never takes a lock.
#[cfg(all(test, windows))]
pub(crate) fn native_cursor_test() -> std::sync::MutexGuard<'static, ()> {
    static LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    LOCK.lock().unwrap_or_else(|error| error.into_inner())
}
