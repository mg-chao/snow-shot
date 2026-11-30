use std::sync::Mutex;

use snow_capture::snapshot_diagnostics::{self, BackendAttempt};

#[repr(C)]
pub struct SnowCaptureDiagnosticText {
    data: *const u8,
    size: usize,
}

impl From<&str> for SnowCaptureDiagnosticText {
    fn from(text: &str) -> Self {
        Self {
            data: text.as_ptr(),
            size: text.len(),
        }
    }
}

#[repr(C)]
pub struct SnowCaptureBackendAttempt {
    group_id: u64,
    elapsed_us: u64,
    backend: SnowCaptureDiagnosticText,
    operation: SnowCaptureDiagnosticText,
    outcome: SnowCaptureDiagnosticText,
    stage: SnowCaptureDiagnosticText,
    reason: SnowCaptureDiagnosticText,
    error: SnowCaptureDiagnosticText,
    hresult: i32,
    has_hresult: u8,
}

pub type SnowCaptureBackendAttemptCallback = extern "C" fn(*const SnowCaptureBackendAttempt);

static CALLBACK: Mutex<Option<SnowCaptureBackendAttemptCallback>> = Mutex::new(None);

#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_set_backend_attempt_callback(
    callback: Option<SnowCaptureBackendAttemptCallback>,
) {
    let mut registered = CALLBACK.lock().unwrap();
    *registered = callback;
    snapshot_diagnostics::set_backend_attempt_handler(callback.map(|_| forward_attempt as _));
}

fn forward_attempt(attempt: &BackendAttempt<'_>) {
    let callback = *CALLBACK.lock().unwrap();
    if let Some(callback) = callback {
        let error = attempt.error.map(ToString::to_string);
        callback(&SnowCaptureBackendAttempt {
            group_id: attempt.group_id,
            elapsed_us: u64::try_from(attempt.elapsed.as_micros()).unwrap_or(u64::MAX),
            backend: attempt.backend.as_str().into(),
            operation: attempt.operation.as_str().into(),
            outcome: attempt.outcome.as_str().into(),
            stage: attempt.stage.map_or("", |stage| stage.as_str()).into(),
            reason: attempt.reason.unwrap_or_default().into(),
            error: error.as_deref().unwrap_or_default().into(),
            hresult: attempt.hresult.unwrap_or_default(),
            has_hresult: u8::from(attempt.hresult.is_some()),
        });
    }
}
