// macOS runs these as library unit tests. Other hosts can exercise the same
// request and acknowledgment logic without linking ScreenCaptureKit.
#[cfg(not(target_os = "macos"))]
#[path = "../src/exclusion_update.rs"]
mod exclusion_update;
