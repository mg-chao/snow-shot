//! Owned, deadline-bound macOS media acquisition. No legacy screenshot APIs.
#![cfg(target_os = "macos")]
pub mod content;
mod error;
mod exclusion_update;
pub mod permission;
pub use error::{MacError, MacResult};
pub mod audio;
pub mod bench;
pub mod capabilities;
pub mod capture;
pub mod compositor;
pub mod desktop;
pub mod display;
pub mod microphone;
pub mod run_loop;
pub mod startup;
pub mod time;
pub mod webcam;

pub mod cursor;
mod deadline;
pub mod input;
mod keyboard_layout;
pub mod text;
pub use snow_core::cancellation::CancellationToken;

pub mod qos;
