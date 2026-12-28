pub mod backend;
#[cfg(feature = "bench-internals")]
pub mod benchmark;
mod control;
pub mod device;
pub mod error;
pub mod format;
mod monitor;
pub mod packet;
mod platform;
pub mod session;
pub mod streaming;
pub mod timeline;

/// Maximum delivery delay a live recording allows an active audio source, including
/// a batched native callback and scheduling jitter. The same bound applies at Stop.
pub const MAX_AUDIO_DELIVERY_DELAY: std::time::Duration = std::time::Duration::from_millis(500);

pub use backend::AudioBackendKind;
pub use control::{
    AudioControlHandle, AudioLevelSnapshot, AudioLevelsSnapshot, AudioSourceStatus, MAX_GAIN_DB,
    METER_STALE_MS, MIN_GAIN_DB,
};
pub use device::{AudioDeviceInfo, DeviceFlow, MicrophoneSelection};
pub use error::{
    AudioError, AudioErrorClass, AudioResult, RecvError, RecvTimeoutError, TryRecvError,
};
pub use format::{AudioFormat, MAX_CHANNELS};
pub use monitor::AudioMonitor;
pub use packet::{AudioEvent, AudioPacket, AudioPacketMetadata, AudioSourceKind};
pub use session::{
    AudioSession, AudioSessionBuilder, AudioStreamConfig, RestartPolicy, SourceConfig,
};
pub use streaming::{AudioStreamHandle, AudioStreamStats, AudioStreamStatsSnapshot};

#[cfg(any(windows, target_os = "macos"))]
mod convert;
