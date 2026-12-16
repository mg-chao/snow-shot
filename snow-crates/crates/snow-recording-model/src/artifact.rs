use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Serialize, Deserialize, PartialEq, Eq, Hash)]
pub enum AudioTrackRole {
    SystemOutput,
    MicrophoneInput,
    Auxiliary,
}

/// Sample encoding of a recorded audio track.
///
/// Audio assets contain interleaved PCM.
/// The manifest describes the sample encoding and channel layout.
#[derive(Clone, Copy, Debug, Serialize, Deserialize, PartialEq, Eq, Hash)]
pub enum AudioSampleFormat {
    /// Signed 16-bit little-endian PCM.
    PcmS16Le,
}

impl AudioSampleFormat {
    /// Size in bytes of one sample of a single channel.
    pub const fn bytes_per_sample(self) -> u16 {
        match self {
            Self::PcmS16Le => 2,
        }
    }
}
/// Describes one audio track asset in a recording.
///
/// This manifest is the single source of format metadata for the asset: the
/// asset bytes are `duration_frames` frames of `channels` interleaved samples
/// in `sample_format`, with nothing before or after them.
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct AudioTrackManifest {
    pub track_id: String,
    pub role: AudioTrackRole,
    pub asset_id: String,
    pub sample_rate_hz: u32,
    pub channels: u16,
    pub sample_format: AudioSampleFormat,
    pub duration_frames: u64,
    pub recorded: bool,
}

impl AudioTrackManifest {
    /// Size in bytes of one interleaved frame (all channels of one sample
    /// instant) of this track.
    pub fn frame_bytes(&self) -> u64 {
        u64::from(self.channels.max(1)) * u64::from(self.sample_format.bytes_per_sample())
    }
}
