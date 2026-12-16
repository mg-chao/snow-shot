pub mod input;
pub mod render;
pub mod shared;
pub mod trim;
pub mod webcam;
pub use trim::{
    AudioSampleTiming, FixedFrameTimeline, PlaybackSpeed, RetimedFrameTiming, SourceFrameClock,
    TrimRange,
};
pub use webcam::{WebcamOrientation, WebcamShape, WebcamStyle};

pub use input::{KeyEventRecord, PointerSample, PointerTransform};
pub use render::{
    EffectsConfig, FinalizedTimeline, KeyboardOverlayConfig, KeyboardOverlayFont, PlaybackOverlay,
    RenderFrame,
};
pub use shared::{VideoCodec, VideoEncodeConfig, VideoEncodingSpeed};

#[doc(hidden)]
pub mod video_quality;
