//! The same capture format, processing and track layout drive MP4 and M4A.
mod microphone;
mod mixer;
mod track;

pub use microphone::MicrophoneNoiseReduction;
pub use mixer::LiveAudioMixer;

use crate::CancellationToken;
use snow_audio_recorder::{
    AudioControlHandle, AudioFormat, AudioSourceKind, AudioStreamConfig, MAX_GAIN_DB, MIN_GAIN_DB,
};
use snow_recording_export::{ExportFormat, StreamingAudioConfig};
use std::time::Duration;

pub const AUDIO_SAMPLE_RATE: u32 = 48_000;
pub const AUDIO_CHANNELS: u16 = 2;
const AUDIO_FORMAT: AudioFormat = AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS);
pub(crate) const AUDIO_SLOT_MS: u64 = 10;
pub const AUDIO_SLOT_FRAMES: u64 = AUDIO_SAMPLE_RATE as u64 * AUDIO_SLOT_MS / 1_000;
pub(crate) const SLOT_SAMPLES: usize = AUDIO_SLOT_FRAMES as usize * AUDIO_CHANNELS as usize;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum RecordingAudioMode {
    #[default]
    Mixed,
    Separate,
}

#[derive(Clone, Debug)]
pub struct RecordingAudioConfig {
    pub system: bool,
    pub microphone: bool,
    /// Machine-local input preference, resolved only when opening the microphone.
    pub microphone_device_id: Option<String>,
    pub noise_reduction: MicrophoneNoiseReduction,
    pub mode: RecordingAudioMode,
    pub bitrate_kbps: u16,
    pub system_gain_db: i32,
    pub microphone_gain_db: i32,
}

impl Default for RecordingAudioConfig {
    fn default() -> Self {
        Self {
            system: false,
            microphone: false,
            microphone_device_id: None,
            noise_reduction: Default::default(),
            mode: Default::default(),
            bitrate_kbps: 160,
            system_gain_db: 0,
            microphone_gain_db: 0,
        }
    }
}

/// M4A and the direct video worker need individual device statuses. Native
/// macOS video requires every selected source to open before capture starts.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum AudioStartup {
    ReportEach,
    RequireAll,
}

impl RecordingAudioConfig {
    pub(crate) fn enabled(&self, format: ExportFormat) -> bool {
        !format.is_animated_image() && (self.system || self.microphone)
    }

    pub(crate) fn validate(&self, format: ExportFormat) -> Result<(), String> {
        let gains = MIN_GAIN_DB..=MAX_GAIN_DB;
        if !gains.contains(&self.system_gain_db) || !gains.contains(&self.microphone_gain_db) {
            return Err(format!(
                "audio gain must be between {MIN_GAIN_DB} and {MAX_GAIN_DB} dB"
            ));
        }
        if !matches!(self.bitrate_kbps, 128 | 160 | 192) {
            return Err("unsupported recording audio bitrate".into());
        }
        if format == ExportFormat::M4a && !self.enabled(format) {
            return Err("M4A requires an enabled audio source".into());
        }
        Ok(())
    }

    pub(crate) fn controls(&self) -> snow_audio_recorder::AudioResult<AudioControlHandle> {
        let controls = AudioControlHandle::new();
        controls.set_gain_db(AudioSourceKind::System, self.system_gain_db)?;
        controls.set_gain_db(AudioSourceKind::Microphone, self.microphone_gain_db)?;
        Ok(controls)
    }

    pub(crate) fn stream_config(
        &self,
        cancellation: &CancellationToken,
        startup: AudioStartup,
    ) -> AudioStreamConfig {
        let mut stream = AudioStreamConfig::for_sources(
            self.system,
            self.microphone,
            self.microphone_device_id.as_deref(),
            cancellation.clone(),
        );
        for source in [&mut stream.system, &mut stream.microphone] {
            source.output_format = AUDIO_FORMAT;
            source.packet_duration = Duration::from_millis(AUDIO_SLOT_MS);
            source.required = source.enabled && startup == AudioStartup::RequireAll;
        }
        stream
    }

    pub(crate) fn tracks(&self, format: ExportFormat) -> Vec<StreamingAudioConfig> {
        if !self.enabled(format) {
            return Vec::new();
        }
        let audio = StreamingAudioConfig {
            sample_rate_hz: AUDIO_SAMPLE_RATE,
            channels: AUDIO_CHANNELS,
            bitrate_kbps: self.bitrate_kbps,
            ..Default::default()
        };
        if self.mode == RecordingAudioMode::Mixed {
            return vec![audio];
        }
        let mut tracks = Vec::new();
        if self.system {
            tracks.push(StreamingAudioConfig {
                track_id: "system".into(),
                title: "Speaker audio".into(),
                ..audio.clone()
            });
        }
        if self.microphone {
            tracks.push(StreamingAudioConfig {
                track_id: "microphone".into(),
                title: "Microphone".into(),
                default: !self.system,
                ..audio
            });
        }
        tracks
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn video_and_audio_only_sessions_agree_on_format_and_keep_their_startup_policy() {
        let audio = RecordingAudioConfig {
            microphone: true,
            system: true,
            mode: RecordingAudioMode::Separate,
            bitrate_kbps: 192,
            ..Default::default()
        };
        for startup in [AudioStartup::ReportEach, AudioStartup::RequireAll] {
            let stream = audio.stream_config(&CancellationToken::default(), startup);
            for source in [stream.system, stream.microphone] {
                assert!(source.enabled);
                assert_eq!(source.required, startup == AudioStartup::RequireAll);
                assert_eq!(source.packet_duration, Duration::from_millis(10));
                assert_eq!(source.output_format, AudioFormat::new(48_000, 2));
                for format in [ExportFormat::Mp4, ExportFormat::M4a] {
                    let tracks = audio.tracks(format);
                    assert_eq!(tracks.len(), 2);
                    for track in tracks {
                        assert_eq!(track.sample_rate_hz, source.output_format.sample_rate);
                        assert_eq!(track.channels, source.output_format.channels);
                        assert_eq!(track.bitrate_kbps, audio.bitrate_kbps);
                    }
                }
            }
        }
    }
}
