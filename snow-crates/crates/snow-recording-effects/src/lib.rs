//! Timestamp-driven input effects shared by video composition and canvas previews.
pub mod keyboard_filter;
pub mod keyboard_hook;
pub mod keyboard_overlay;
pub mod keyboard_rasterizer;
pub mod laser_trail;
pub mod mouse_effects;
pub mod mouse_hook;
pub mod playback;
pub mod preview;
pub mod state;
pub mod surface;
pub mod webcam;
pub use keyboard_filter::KeyboardFilterConfig;
pub use keyboard_overlay::{KeyboardOverlayConfig, KeyboardOverlayFont};
pub use snow_recording_model::{EffectsConfig, FinalizedTimeline, PlaybackOverlay, RenderFrame};
pub use state::{CoalescedPointer, InputEffectsState};
