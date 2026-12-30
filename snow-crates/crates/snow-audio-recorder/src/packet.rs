use std::time::{Duration, Instant};

use crate::format::AudioFormat;
use snow_core::event::{DeliveryLane, StreamEvent};
use snow_core::timestamp::{StreamTimestamp, TickFormat};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AudioSourceKind {
    System,
    Microphone,
}

#[derive(Clone, Debug, Default)]
pub struct AudioPacketMetadata {
    /// Device position in source frames at packet end.
    pub device_position_frames: Option<u64>,
    /// The first sample follows a capture break, including a device replacement.
    pub discontinuity: bool,
    pub is_silent: bool,
    /// Consecutive per-source packet number. Zero denotes unnumbered PCM.
    pub sequence: u64,
    /// The recording stop boundary clipped this packet's capture interval.
    pub clipped_at_stop: bool,
    /// The packet time was estimated without a valid source clock observation.
    pub capture_time_estimated: bool,
    /// Packet-end timestamp in the source clock domain.
    pub stream_timestamp: Option<StreamTimestamp>,
}

impl AudioPacketMetadata {
    #[cfg(any(target_os = "windows", test))]
    pub(crate) fn set_timing(
        &mut self,
        capture_time: Option<Instant>,
        qpc_position_100ns: Option<i64>,
    ) {
        self.stream_timestamp = Some(StreamTimestamp {
            instant: capture_time.unwrap_or_else(Instant::now),
            raw_os_ticks: qpc_position_100ns,
            tick_format: TickFormat::Hns100,
        });
    }
}

#[derive(Clone, Debug)]
pub struct AudioPacket {
    pub source: AudioSourceKind,
    pub format: AudioFormat,
    pub frames: u32,
    pub data: Vec<i16>,
    pub metadata: AudioPacketMetadata,
}

impl AudioPacket {
    pub fn duration(&self) -> Duration {
        frames_to_duration(self.frames, self.format.sample_rate)
    }

    pub fn duration_100ns(&self) -> i64 {
        frames_to_100ns(self.frames, self.format.sample_rate)
    }

    pub fn end_capture_time(&self) -> Option<Instant> {
        self.metadata.stream_timestamp.as_ref().map(|st| st.instant)
    }

    pub fn start_capture_time(&self) -> Option<Instant> {
        self.end_capture_time()
            .and_then(|end| end.checked_sub(self.duration()))
    }

    /// Keep samples placed before Stop by the backend's clock or bounded estimate.
    /// A read-time upper bound preserves only the prefix known to precede Stop.
    /// Untimed packets retain the stream's existing fallback.
    pub(crate) fn truncate_at(&mut self, stop: Instant) -> bool {
        let Some(start) = self.start_capture_time() else {
            return true;
        };
        let duration = stop.saturating_duration_since(start);
        if duration >= self.duration() {
            return self.frames != 0;
        }
        let frames = (duration.as_nanos() * u128::from(self.format.sample_rate))
            .div_ceil(1_000_000_000) as u32;
        if frames == 0 {
            return false;
        }
        self.metadata.clipped_at_stop = true;
        if frames == self.frames {
            return true;
        }
        let new_duration = frames_to_duration(frames, self.format.sample_rate);
        let removed = self.duration() - new_duration;
        self.frames = frames;
        self.data
            .truncate(frames as usize * usize::from(self.format.channels));
        let stamp = self.metadata.stream_timestamp.as_mut().unwrap();
        stamp.instant = start + new_duration;
        stamp.raw_os_ticks = stamp.raw_os_ticks.and_then(|end| {
            let scale = match stamp.tick_format {
                TickFormat::Hns100 => 10_000_000,
                TickFormat::Rational { timescale, .. } => timescale,
                TickFormat::RawQpc => return None,
            };
            let ticks =
                i64::try_from(removed.as_nanos() * u128::from(scale) / 1_000_000_000).ok()?;
            end.checked_sub(ticks)
        });
        // The native device frame rate may differ from the converted PCM rate.
        self.metadata.device_position_frames = None;
        true
    }

    pub fn end_qpc_position_100ns(&self) -> Option<i64> {
        self.metadata
            .stream_timestamp
            .as_ref()
            .filter(|st| st.tick_format == TickFormat::Hns100)
            .and_then(|st| st.raw_os_ticks)
    }

    pub fn start_qpc_position_100ns(&self) -> Option<i64> {
        self.end_qpc_position_100ns()
            .map(|end| end.saturating_sub(self.duration_100ns()))
    }

    pub fn sample_count(&self) -> usize {
        self.data.len()
    }

    pub fn as_i16_slice(&self) -> &[i16] {
        &self.data
    }
}

pub(crate) fn frames_to_duration(frames: u32, sample_rate: u32) -> Duration {
    if frames == 0 || sample_rate == 0 {
        return Duration::ZERO;
    }
    let nanos = u128::from(frames)
        .saturating_mul(1_000_000_000u128)
        .checked_div(u128::from(sample_rate))
        .unwrap_or(0);
    Duration::from_nanos(nanos.min(u128::from(u64::MAX)) as u64)
}

pub(crate) fn frames_to_100ns(frames: u32, sample_rate: u32) -> i64 {
    if frames == 0 || sample_rate == 0 {
        return 0;
    }
    let hns = u128::from(frames)
        .saturating_mul(10_000_000u128)
        .checked_div(u128::from(sample_rate))
        .unwrap_or(0);
    hns.min(i64::MAX as u128) as i64
}

#[derive(Clone, Debug)]
pub enum AudioEvent {
    Packet(AudioPacket),
    PacketDropped {
        source: AudioSourceKind,
        dropped_frames: u64,
    },
    SourceRestarted {
        source: AudioSourceKind,
        old_device_id: Option<String>,
        new_device_id: String,
        downtime: Duration,
    },
    Paused {
        at: Instant,
    },
    Resumed {
        at: Instant,
        gap: Duration,
    },
    StreamEnded,
    Error(crate::error::AudioError),
}

impl AudioEvent {
    pub(crate) fn truncate_at(&mut self, stop: Instant) -> bool {
        match self {
            Self::Packet(packet) => packet.truncate_at(stop),
            _ => true,
        }
    }
}

impl StreamEvent for AudioEvent {
    fn is_paused(&self) -> bool {
        matches!(self, AudioEvent::Paused { .. })
    }

    fn is_resumed(&self) -> bool {
        matches!(self, AudioEvent::Resumed { .. })
    }

    fn is_stream_ended(&self) -> bool {
        matches!(self, AudioEvent::StreamEnded)
    }

    fn is_error(&self) -> bool {
        matches!(self, AudioEvent::Error(_))
    }

    fn delivery_lane(&self) -> DeliveryLane {
        match self {
            AudioEvent::Packet(_) => DeliveryLane::Data,
            AudioEvent::PacketDropped { .. }
            | AudioEvent::SourceRestarted { .. }
            | AudioEvent::Paused { .. }
            | AudioEvent::Resumed { .. }
            | AudioEvent::StreamEnded
            | AudioEvent::Error(_) => DeliveryLane::Control,
        }
    }

    fn timestamp(&self) -> Option<&StreamTimestamp> {
        match self {
            AudioEvent::Packet(packet) => packet.metadata.stream_timestamp.as_ref(),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    fn make_packet(frames: u32) -> AudioPacket {
        let format = AudioFormat::new(48_000, 2);
        let samples = format
            .samples_for_frames(frames)
            .expect("test format should be valid");
        AudioPacket {
            source: AudioSourceKind::System,
            format,
            frames,
            data: vec![0; samples],
            metadata: AudioPacketMetadata::default(),
        }
    }

    #[test]
    fn stop_inside_a_packet_preserves_its_prefix_and_source_time() {
        let origin = Instant::now();
        let mut packet = make_packet(480);
        packet.data = (0..960).collect();
        packet
            .metadata
            .set_timing(Some(origin + Duration::from_millis(10)), Some(100_000));
        packet.metadata.device_position_frames = Some(960);
        assert!(!packet.clone().truncate_at(origin));
        assert!(packet.truncate_at(origin + Duration::from_micros(5_001)));
        assert_eq!(packet.frames, 241);
        assert!(packet.metadata.clipped_at_stop);
        assert!(packet.data.into_iter().eq(0..482));
        assert_eq!(packet.metadata.device_position_frames, None);
        let stamp = packet.metadata.stream_timestamp.unwrap();
        assert_eq!(stamp.instant, origin + frames_to_duration(241, 48_000));
        assert!(stamp.raw_os_ticks.unwrap().abs_diff(50_208) <= 1);
    }

    #[test]
    fn duration_helpers_match_packet_length() {
        let packet = make_packet(480);
        assert_eq!(packet.duration(), Duration::from_millis(10));
        assert_eq!(packet.duration_100ns(), 100_000);
        assert_eq!(packet.sample_count(), 960);
    }

    #[test]
    fn capture_time_helpers_subtract_duration() {
        let mut packet = make_packet(480);
        let end = Instant::now();
        packet.metadata.set_timing(Some(end), Some(1_000_000));

        assert_eq!(packet.end_capture_time(), Some(end));
        assert_eq!(
            packet.start_capture_time(),
            end.checked_sub(Duration::from_millis(10))
        );
        assert_eq!(packet.end_qpc_position_100ns(), Some(1_000_000));
        assert_eq!(packet.start_qpc_position_100ns(), Some(900_000));
    }

    proptest! {
        #[test]
        fn frame_duration_roundtrip_is_monotonic(frames in 0u32..10_000u32) {
            let duration = frames_to_duration(frames, 48_000);
            prop_assert!(duration >= Duration::ZERO);
            prop_assert!(frames_to_100ns(frames, 48_000) >= 0);
        }
    }
}
