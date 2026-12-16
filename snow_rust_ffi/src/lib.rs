//! Snow Shot links the C entry points of these crates in one static archive.
//! Mini omits the two translation dependencies.
use snow_capture_c as _;
use snow_draw_engine_c as _;
#[cfg(feature = "full")]
use snow_language_detection_c as _;
use snow_recording_c as _;
use snow_recording_effects_c as _;
#[cfg(feature = "full")]
use snow_selected_text_c as _;
use snow_stitch_images_c as _;
#[cfg(any(windows, target_os = "macos"))]
use snow_ui_selector_c as _;
use snow_visual_region_detector_c as _;
use snow_webcam as _;

#[unsafe(no_mangle)]
pub extern "C" fn snow_diagnostics_install_panic_hook(callback: snow_diagnostics::PanicCallback) {
    snow_diagnostics::install_panic_hook(callback);
}

// Launch-scoped policy shared by native Qt workers and Rust workers.
#[cfg(target_os = "macos")]
#[unsafe(no_mangle)]
pub extern "C" fn snow_application_qos_initialize(
    level: u32,
    report_error: Option<snow_core::qos::ErrorHandler>,
) -> i32 {
    let Some(qos) = snow_core::qos::ApplicationQos::from_code(level) else {
        return -1;
    };
    if snow_core::qos::initialize_application_qos(qos, report_error) {
        0
    } else {
        -2
    }
}

#[cfg(target_os = "macos")]
#[unsafe(no_mangle)]
pub extern "C" fn snow_application_qos_apply_current_thread() -> i32 {
    snow_core::qos::apply_current_thread_result()
}

#[cfg(target_os = "macos")]
#[unsafe(no_mangle)]
pub extern "C" fn snow_application_qos_active() -> u32 {
    snow_core::qos::active_application_qos().map_or(u32::MAX, |qos| qos as u32)
}
