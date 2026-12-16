pub mod artifact;
pub mod error;
pub mod input;
pub mod model;
pub mod render;
pub mod shared;
pub mod trim;
pub mod webcam;
pub use trim::{
    AudioSampleTiming, FixedFrameTimeline, PlaybackSpeed, RetimedFrameTiming, SourceFrameClock,
    TrimRange,
};
pub use webcam::{WebcamOrientation, WebcamShape, WebcamStyle};

pub use artifact::{AudioSampleFormat, AudioTrackManifest, AudioTrackRole};
pub use error::{RecordingModelError, Result};
pub use input::{KeyEventRecord, PointerSample, PointerTransform};
pub use model::StoredFrame;
pub use render::{
    EffectsConfig, FinalizedTimeline, KeyboardOverlayConfig, KeyboardOverlayFont, PlaybackOverlay,
    RenderFrame,
};
pub use shared::{VideoCodec, VideoEncodeConfig, VideoEncodingSpeed};
pub mod media;

#[doc(hidden)]
pub mod video_quality;
