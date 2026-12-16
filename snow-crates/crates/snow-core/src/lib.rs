//! Shared abstractions for the snow screen recording workspace.
//!
//! `snow-core` provides common traits, timestamp types, and error foundations
//! consumed by all leaf crates (`snow-capture`, `snow-audio-recorder`,
//! `snow-cursor`) and the recording runtime (`snow-recording-runtime`).

pub mod error;
pub mod event;
pub mod recording_clock;
pub mod stream_queue;
pub mod streaming;
pub mod timestamp;

pub mod cancellation;

pub mod keycap_layout;

pub mod qos;

pub mod raster_admission;
