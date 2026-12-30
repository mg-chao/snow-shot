mod audio;
pub mod bench_timing;
pub mod config;
#[cfg(feature = "bench-audio")]
#[doc(hidden)]
pub mod audio_benchmark {
    pub use crate::audio::{AUDIO_CHANNELS, AUDIO_SAMPLE_RATE, AUDIO_SLOT_FRAMES, LiveAudioMixer};
}
pub mod direct;
pub mod error;

mod capture_failure;
mod capture_policy;
mod capture_queue;
mod capture_viewport;
mod recording_canvas;
pub use capture_viewport::{CaptureViewport, FollowSnapshot};
#[cfg(windows)]
mod gpu;
#[cfg(any(windows, test))]
mod gpu_startup;
pub(crate) mod keyboard_hook;
pub(crate) mod keyboard_overlay;
pub(crate) mod keyboard_rasterizer;
#[cfg(all(test, not(target_os = "macos")))]
#[path = "macos/schedule.rs"]
mod macos_schedule;
pub(crate) mod mouse_hook;
mod mouse_position;
mod output_schedule;
mod webcam;
mod worker_startup;
pub use keyboard_overlay::{KeyboardOverlayConfig, KeyboardOverlayFont};
pub use snow_recording_effects::KeyboardFilterConfig;

pub use audio::{MicrophoneNoiseReduction, RecordingAudioConfig, RecordingAudioMode};
pub use config::{CaptureBackendKind, RecordingRegion};
pub use direct::{DirectRecordingConfig, DirectRecordingReport, DirectRecordingSession};
pub use error::{AudioInputFailure, AudioInputIssue, MediaPermission, ScreenRecorderError};
mod state;
pub use snow_core::cancellation::CancellationToken;
pub use state::RecordingState;

#[cfg(target_os = "macos")]
pub mod macos;

#[cfg(target_os = "macos")]
mod macos_effects;
