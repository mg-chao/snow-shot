#![allow(clippy::too_many_arguments)]

pub(crate) mod codec;
pub mod config;
pub mod deferred;
pub mod error;
pub mod export;
#[cfg(windows)]
pub mod gpu;
pub mod resize;
pub mod streaming;
mod webcam;

#[cfg(feature = "bench-timing")]
pub mod bench_timing;

mod animation;
#[doc(hidden)]
pub mod ffmpeg_util;
mod frame_converter;
mod gif_encoder;
mod gif_palette;
mod output_scaler;
mod presets;
pub(crate) use snow_recording_model::video_quality;

pub use config::{
    ExportExecutionMode, ExportFormat, ExportPerformanceConfig, SoftwareH264Priority, VideoCodec,
};
pub use deferred::{
    DeferredRenderProgress, DeferredRenderState, DeferredRenderTask, read_deferred_output_settings,
    write_deferred_output_profile, write_deferred_output_settings,
};
pub use error::RecordingExportError;
pub use export::{
    ExportPathKind, ExportResult, ExportRuntimeReport, ExportStage, ExportStageDurationsMs,
};
pub use snow_recording_model::PlaybackSpeed;
pub use streaming::{
    StreamingAudioConfig, StreamingEncoder, StreamingEncoderBuilder, StreamingEncoderConfig,
    StreamingEncoderReport, VideoFrameReuse, VideoStartupReport, cleanup_stale_staging_files,
    scaled_output_dimensions,
};

#[cfg(target_os = "macos")]
mod videotoolbox;

mod color;

pub mod clip;
pub(crate) mod decoder;
pub mod playback;
pub(crate) mod tempo;
