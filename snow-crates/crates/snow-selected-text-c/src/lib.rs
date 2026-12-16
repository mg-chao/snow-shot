//! Snow Shot's asynchronous selection capture. See include/snow_selected_text.h.

use std::ptr;
use std::sync::Arc;
use std::time::Duration;

use snow_selected_text::{
    CaptureOptions, CaptureRequest, CaptureResult, CaptureStrategy, ErrorKind, SelectedTextService,
    SelectionOutcome,
};

// Standalone Snow Shot builds keep both Full-only C boundaries in one archive.
#[cfg(feature = "language-detection")]
use snow_language_detection_c as _;

pub enum SnowSelectedTextRequest {
    Pending(CaptureRequest),
    Ready(Arc<CaptureResult>),
}

#[repr(C)]
#[derive(Default)]
pub struct SnowSelectedTextBytes {
    pub data: *const u8,
    pub length: usize,
}

const PENDING: u32 = 0;
const SELECTED: u32 = 1;
const NO_SELECTION: u32 = 2;
const UNSUPPORTED: u32 = 3;
const FAILED: u32 = 4;
const BUSY: u32 = 5;
const TIMED_OUT: u32 = 6;

fn error_status(kind: ErrorKind) -> u32 {
    match kind {
        ErrorKind::Busy => BUSY,
        ErrorKind::TimedOut => TIMED_OUT,
        ErrorKind::UnsupportedPlatform => UNSUPPORTED,
        _ => FAILED,
    }
}

fn capture_options() -> CaptureOptions {
    if cfg!(target_os = "macos") {
        // Try Accessibility before guarded Copy fallback.
        CaptureOptions::default()
    } else {
        CaptureOptions {
            strategy: CaptureStrategy::Clipboard,
            timeout: Duration::from_millis(800),
            ..CaptureOptions::default()
        }
    }
}

/// Submit to the process-wide worker before the host activates its own window.
/// # Safety
/// A non-null output must be writable for one request pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_selected_text_start(
    output: *mut *mut SnowSelectedTextRequest,
) -> u32 {
    if output.is_null() {
        return FAILED;
    }
    match SelectedTextService::new().and_then(|service| service.start_capture(capture_options())) {
        Ok(request) => {
            let handle = Box::new(SnowSelectedTextRequest::Pending(request));
            unsafe { output.write(Box::into_raw(handle)) };
            PENDING
        }
        Err(error) => {
            unsafe { output.write(ptr::null_mut()) };
            error_status(error.kind)
        }
    }
}

/// Return the current status and borrow any selected text from the request.
/// # Safety
/// A non-null request must be live and exclusively owned by this call. A non-null
/// output must be writable and separate from the request and its contents.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_selected_text_request_poll(
    request: *mut SnowSelectedTextRequest,
    output: *mut SnowSelectedTextBytes,
) -> u32 {
    if output.is_null() {
        return FAILED;
    }
    unsafe { output.write(SnowSelectedTextBytes::default()) };
    let Some(request) = (unsafe { request.as_mut() }) else {
        return FAILED;
    };
    if let SnowSelectedTextRequest::Pending(capture) = request {
        let Some(result) = capture.try_result() else {
            return PENDING;
        };
        // Retain the immutable result in the same handle that Qt already owns.
        *request = SnowSelectedTextRequest::Ready(result);
    }
    let SnowSelectedTextRequest::Ready(result) = request else {
        return PENDING;
    };
    match result.as_ref() {
        Ok(SelectionOutcome::Selected(text)) => {
            unsafe {
                output.write(SnowSelectedTextBytes {
                    data: text.text.as_ptr(),
                    length: text.text.len(),
                });
            }
            SELECTED
        }
        Ok(SelectionOutcome::NoSelection) => NO_SELECTION,
        Ok(SelectionOutcome::Unsupported) => UNSUPPORTED,
        Err(error) => error_status(error.kind),
    }
}

/// Dropping a pending CaptureRequest cancels it without joining the worker.
/// # Safety
/// The request must be null or a live, exclusively owned handle returned by start.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_selected_text_request_destroy(request: *mut SnowSelectedTextRequest) {
    if !request.is_null() {
        drop(unsafe { Box::from_raw(request) });
    }
}

/// SelectedTextService::new accesses the same process-wide runtime after a request is dropped.
#[unsafe(no_mangle)]
pub extern "C" fn snow_selected_text_service_busy() -> u8 {
    u8::from(SelectedTextService::new().is_ok_and(|service| service.is_busy()))
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_selected_text::{
        ClipboardStatus, RetrievalMethod, SelectedText, SelectionError, SourceApplication,
    };

    #[test]
    fn platform_strategy_preserves_snow_shot_timeout_and_limits() {
        let options = capture_options();
        options.validate().unwrap();
        assert_eq!(options.max_text_bytes, 1024 * 1024);
        if cfg!(target_os = "macos") {
            assert_eq!(options.strategy, CaptureStrategy::Auto);
            assert_eq!(options.timeout, Duration::from_secs(2));
            assert!(options.copy_fallback);
        } else {
            assert_eq!(options.strategy, CaptureStrategy::Clipboard);
            assert_eq!(options.timeout, Duration::from_millis(800));
        }
    }

    #[test]
    fn request_owns_utf8_view_until_destroyed() {
        let result = Arc::new(Ok(SelectionOutcome::Selected(SelectedText {
            text: "中文\0😀".into(),
            ranges: Vec::new(),
            source: SourceApplication {
                native_window: Some(1),
                process_id: 2,
                native_focus: Some(3),
                executable: "edit.exe".into(),
            },
            method: RetrievalMethod::Accessibility,
            clipboard_status: ClipboardStatus::Unchanged,
        })));
        let weak = Arc::downgrade(&result);
        let request = Box::into_raw(Box::new(SnowSelectedTextRequest::Ready(result)));
        let mut view = SnowSelectedTextBytes::default();
        unsafe {
            assert_eq!(
                snow_selected_text_request_poll(request, &mut view),
                SELECTED
            );
            let first = view.data;
            assert_eq!(
                snow_selected_text_request_poll(request, &mut view),
                SELECTED
            );
            assert_eq!(first, view.data);
            assert_eq!(
                std::slice::from_raw_parts(first, view.length),
                "中文\0😀".as_bytes()
            );
            snow_selected_text_request_destroy(request);
        }
        assert!(weak.upgrade().is_none());
    }

    #[test]
    fn empty_and_failed_results_clear_the_view() {
        let failure = |kind| {
            Err(SelectionError {
                kind,
                operation: "test",
                native_code: None,
                clipboard_status: ClipboardStatus::Unchanged,
            })
        };
        for (result, status) in [
            (Ok(SelectionOutcome::NoSelection), NO_SELECTION),
            (Ok(SelectionOutcome::Unsupported), UNSUPPORTED),
            (failure(ErrorKind::UnsupportedPlatform), UNSUPPORTED),
            (failure(ErrorKind::Busy), BUSY),
            (failure(ErrorKind::TimedOut), TIMED_OUT),
            (failure(ErrorKind::AccessDenied), FAILED),
        ] {
            let mut request = SnowSelectedTextRequest::Ready(Arc::new(result));
            let mut view = SnowSelectedTextBytes {
                data: ptr::dangling(),
                length: 10,
            };
            assert_eq!(
                unsafe { snow_selected_text_request_poll(&mut request, &mut view) },
                status
            );
            assert!(view.data.is_null());
            assert_eq!(view.length, 0);
        }
    }

    #[test]
    fn null_arguments_fail_without_starting_capture() {
        unsafe {
            assert_eq!(snow_selected_text_start(ptr::null_mut()), FAILED);
            let mut view = SnowSelectedTextBytes::default();
            assert_eq!(
                snow_selected_text_request_poll(ptr::null_mut(), &mut view),
                FAILED
            );
            assert_eq!(
                snow_selected_text_request_poll(ptr::null_mut(), ptr::null_mut()),
                FAILED
            );
            snow_selected_text_request_destroy(ptr::null_mut());
        }
    }
}
