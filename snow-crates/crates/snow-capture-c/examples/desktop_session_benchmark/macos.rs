//! Measure the desktop C path used by the Qt capture worker, including layout
//! validation. No keyboard events, overlay windows or saved screenshots.
use anyhow::{Result, ensure};
use snow_capture_c::*;
use std::{
    ffi::CStr,
    time::{Duration, Instant},
};

pub(super) fn run() -> Result<()> {
    ensure!(!cfg!(debug_assertions), "use the macOS performance preset");
    ensure!(
        snow_macos::permission::screen_capture_authorized(),
        "screen recording permission required"
    );
    let worker = std::thread::spawn(measure);
    snow_macos::run_loop::drive_until(|| worker.is_finished());
    worker.join().expect("capture benchmark worker panicked")
}

fn measure() -> Result<()> {
    println!("sample,scenario,displays,setup_ms,first_ms,repeat_ms");
    // Compare the same quiet interval with and without preparation. The cost of
    // the first frame after an idle desktop differs from back-to-back requests.
    let scenarios = [
        ("cold", false, false),
        ("immediate", true, false),
        ("idle_cold", false, true),
        ("idle", true, true),
    ];
    for sample in 0..24 {
        for offset in 0..scenarios.len() {
            let (scenario, prepare, idle) = scenarios[(sample + offset) % scenarios.len()];
            objc2::rc::autoreleasepool(|_| {
                let config = SnowCaptureDesktopSessionConfig {
                    pixel_format: SnowCapturePixelFormat::Bgra8 as u8,
                    ..Default::default()
                };
                let start = Instant::now();
                let session = snow_capture_desktop_session_create(&config);
                ensure!(!session.is_null(), "{}", last_error());
                let measurement = session_timings(session, start, prepare, idle);
                unsafe { snow_capture_desktop_session_destroy(session) };
                let (count, setup, first, repeat) = measurement?;
                println!("{sample},{scenario},{count},{setup:.3},{first:.3},{repeat:.3}");
                Ok::<_, anyhow::Error>(())
            })?;
        }
    }
    Ok(())
}

fn session_timings(
    session: *mut SnowCaptureDesktopSessionImpl,
    start: Instant,
    prepare: bool,
    idle: bool,
) -> Result<(usize, f64, f64, f64)> {
    if prepare {
        ensure!(
            snow_capture_desktop_session_prepare(session) != 0,
            "{}",
            last_error()
        );
    }
    let setup = start.elapsed().as_secs_f64() * 1000.0;
    if idle {
        std::thread::sleep(Duration::from_millis(200));
    }
    let (count, first) = capture(session)?;
    let (second_count, repeat) = capture(session)?;
    ensure!(
        count == second_count,
        "display count changed between captures"
    );
    Ok((count, setup, first, repeat))
}

fn capture(session: *mut SnowCaptureDesktopSessionImpl) -> Result<(usize, f64)> {
    let start = Instant::now();
    let token = snow_capture_cancellation_token_create();
    let request = SnowCaptureScreenshotRequest {
        version: SCREENSHOT_REQUEST_VERSION,
        struct_size: size_of::<SnowCaptureScreenshotRequest>() as u32,
        flags: 0,
        reserved0: 0,
        focused_window: 0,
        cancellation_token: token,
        reserved: [0; 32],
    };
    let layout = snow_capture_desktop_session_layout_snapshot(session, 0);
    // All handles are local to this request. The native layout check verifies
    // each frame's dimensions and transform before returning it.
    unsafe {
        if layout.is_null() {
            snow_capture_cancellation_token_destroy(token);
            anyhow::bail!("{}", last_error());
        }
        let result = snow_capture_desktop_session_capture_with_layout(session, &request, layout);
        let elapsed = start.elapsed().as_secs_f64() * 1000.0;
        snow_capture_desktop_layout_destroy(layout);
        snow_capture_cancellation_token_destroy(token);
        ensure!(!result.is_null(), "{}", last_error());
        let count = validate_frames(result);
        snow_capture_screenshot_result_destroy(result);
        Ok((count?, elapsed))
    }
}

// Validate the same borrowed frame data that the Qt worker consumes. Keep
// these checks outside the timed interval and release the result on error.
fn validate_frames(result: *const SnowCaptureScreenshotResultImpl) -> Result<usize> {
    let count = unsafe { snow_capture_screenshot_result_display_count(result) };
    ensure!(count > 0, "no displays captured");
    for index in 0..count {
        let mut info = std::mem::MaybeUninit::<SnowCaptureFrameInfo>::uninit();
        let ok = unsafe {
            snow_capture_screenshot_result_display_info(result, index, info.as_mut_ptr())
        };
        ensure!(ok != 0, "{}", last_error());
        let info = unsafe { info.assume_init() };
        ensure!(
            info.width > 0
                && info.height > 0
                && !info.rgba_bytes.is_null()
                && info.pixel_format == SnowCapturePixelFormat::Bgra8 as u8
                && info.rgba_len >= info.stride_bytes as usize * info.height as usize,
            "invalid BGRA frame for display {index}"
        );
    }
    Ok(count)
}

fn last_error() -> String {
    unsafe { CStr::from_ptr(snow_capture_last_error_message()) }
        .to_string_lossy()
        .into_owned()
}
