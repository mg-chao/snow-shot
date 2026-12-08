//! Compression effort is ordered within one encoder. Live latency, quality and
//! rate control are independent of that ordering.
use ffmpeg_next as ffmpeg;
use snow_recording_model::{VideoEncodeConfig, VideoEncodingSpeed};

use crate::codec::VideoEncoderPurpose;
use crate::error::Result;

// Store the requested offline pass separately from the encoder's negotiated native tier.
// Older captures (and drivers without tier readback) may have neither tag.
pub(crate) const EXPORT_PRESET_KEY: &str = "snow_export_encoding_preset";
pub(crate) const METADATA_KEY: &str = "snow_video_encoding_preset";
// The native encoder reported zero lookahead with its default controls. This is
// comparable to a lookahead preset without claiming the entire profile matched.
const VT_WITHOUT_LOOKAHEAD: u8 = 12;
pub(crate) const MIN_COMPACT_BIT_RATE: usize = 256_000;

// FFmpeg represents the complete display transform as nine native-endian 32-bit values.
pub(crate) type DisplayMatrix = [u8; size_of::<[i32; 9]>()];

/// Video-only rate and signaling of an unedited MP4. Audio is remuxed separately.
#[derive(Clone)]
pub(crate) struct OriginalVideo {
    pub encoder: Option<AppliedPreset>,
    pub export_preset: Option<u8>,
    pub bit_rate: i64,
    pub srgb: bool,
    pub display_matrix: Option<DisplayMatrix>,
}

/// Settings derived from an existing video for one encoder opening.
#[derive(Clone)]
pub(crate) struct SourceVideoEncoding {
    pub preferred_encoder: Option<AppliedPreset>,
    pub target_rate: Option<usize>,
    pub srgb: bool,
    pub display_matrix: Option<DisplayMatrix>,
}

pub(crate) fn compact_video_config(mut video: VideoEncodeConfig) -> VideoEncodeConfig {
    video.quality -= video.quality / 10;
    video
}

impl OriginalVideo {
    pub fn read(
        input: &ffmpeg::format::context::Input,
        stream: &ffmpeg::Stream<'_>,
        config: &crate::StreamingEncoderConfig,
        hdr: bool,
    ) -> Option<Self> {
        // The whole-file path replaces one video stream and copies all audio. Keep
        // the original if anything else in the recording would be lost in that mux.
        let parameters = stream.parameters();
        if config.format != crate::ExportFormat::Mp4
            || !input.format().name().split(',').any(|name| name == "mp4")
            || parameters.id() != crate::codec::choose_video_codec_id(config.format, config.codec)
            || (hdr && !crate::preserves_hdr_output(hdr, config.format, config.codec))
            || input.nb_chapters() != 0
            || input.streams().any(|s| {
                s.index() != stream.index() && s.parameters().medium() != ffmpeg::media::Type::Audio
            })
        {
            return None;
        }
        let metadata = input.metadata();
        let display_matrix = match stream
            .side_data()
            .find(|side| side.kind() == ffmpeg::codec::packet::side_data::Type::DisplayMatrix)
        {
            Some(side) => Some(side.data().try_into().ok()?),
            None => None,
        };
        // These codec parameters belong to the open demuxer.
        let video = unsafe { &*parameters.as_ptr() };
        Some(Self {
            display_matrix,
            encoder: metadata.get(METADATA_KEY).and_then(AppliedPreset::parse),
            export_preset: metadata
                .get(EXPORT_PRESET_KEY)
                .and_then(|value| value.parse::<u8>().ok())
                .filter(|&tier| tier <= VideoEncodingSpeed::Placebo as u8),
            bit_rate: video.bit_rate,
            srgb: video.color_trc
                == ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_IEC61966_2_1,
        })
    }

    pub fn searches_rates(&self, preset: VideoEncodingSpeed, hdr: bool) -> bool {
        preset == VideoEncodingSpeed::Placebo && !hdr && self.bit_rate > 0
    }

    pub fn needs_export(&self, requested: VideoEncodingSpeed, hdr: bool) -> bool {
        // Some hardware maps Very slow and Maximum to the same tier. A completed
        // Maximum stays reusable; a lower tier has never tried the smaller budgets.
        self.export_preset.is_none_or(|done| {
            done < requested as u8
                && (self.searches_rates(requested, hdr)
                    || self
                        .encoder
                        .as_ref()
                        .is_none_or(|encoder| encoder.could_upgrade(requested)))
        })
    }

    pub fn encoding(
        &self,
        config: &crate::StreamingEncoderConfig,
        source_rate: i64,
    ) -> SourceVideoEncoding {
        let ceiling = crate::video_quality::smart_quality_bitrate_bps(
            config.width,
            config.height,
            config.fps,
            &compact_video_config(config.video),
            false,
        );
        SourceVideoEncoding {
            preferred_encoder: self.encoder.clone(),
            target_rate: Self::target_bit_rate(source_rate, ceiling),
            srgb: self.srgb,
            display_matrix: self.display_matrix,
        }
    }

    fn target_bit_rate(source_rate: i64, quality_rate: usize) -> Option<usize> {
        // Aim to save one third of the recorded video bytes. A sparse desktop
        // can average almost nothing between scene changes; give those bursts room.
        let rate = usize::try_from(source_rate).ok().filter(|rate| *rate > 0)?;
        Some(
            (rate - rate / 3)
                .max(MIN_COMPACT_BIT_RATE)
                .min(quality_rate),
        )
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Family {
    Software,
    Nvenc,
    Qsv,
    Amf,
    VideoToolbox,
    MediaFoundation,
}

fn family(name: &str) -> Option<Family> {
    Some(match name {
        "libx264" | "libx265" => Family::Software,
        "h264_nvenc" | "hevc_nvenc" => Family::Nvenc,
        "h264_qsv" | "hevc_qsv" => Family::Qsv,
        "h264_amf" | "hevc_amf" => Family::Amf,
        "h264_videotoolbox" | "hevc_videotoolbox" => Family::VideoToolbox,
        "h264_mf" | "hevc_mf" => Family::MediaFoundation,
        _ => return None,
    })
}

fn hardware_index(speed: VideoEncodingSpeed) -> usize {
    use VideoEncodingSpeed::*;
    match speed {
        UltraFast => 0,
        SuperFast | VeryFast | Faster | Fast => 1,
        Medium | Slow => 2,
        Slower | VerySlow => 3,
        Placebo => 4,
    }
}

pub(crate) fn set_hardware_effort(
    options: &mut ffmpeg::Dictionary<'_>,
    name: &str,
    speed: VideoEncodingSpeed,
) {
    if let Some((key, value, _)) = family(name).and_then(|family| hardware_effort(family, speed)) {
        options.set(key, value);
    }
}

pub(crate) fn nvenc_default(purpose: VideoEncoderPurpose) -> (&'static str, u8) {
    match purpose {
        VideoEncoderPurpose::RecordingSource => ("p1", 1),
        VideoEncoderPurpose::LiveOutput => ("p4", 4),
        VideoEncoderPurpose::OfflineOutput => ("p5", 5),
    }
}

pub(crate) fn open_with_higher_effort<T>(
    name: &str,
    purpose: VideoEncoderPurpose,
    requested: VideoEncodingSpeed,
    mut open: impl FnMut(Option<VideoEncodingSpeed>) -> Result<(T, Option<AppliedPreset>)>,
) -> Result<(T, Option<AppliedPreset>)> {
    // NVENC either opens with the specified preset or rejects it.
    if family(name) == Some(Family::Nvenc) {
        if mapped_tier(Family::Nvenc, requested) > nvenc_default(purpose).1 {
            return open(Some(requested)).or_else(|_| open(None));
        }
        return open(None);
    }

    let (encoder, applied) = open(None)?;
    let Some(baseline) = applied.as_ref() else {
        // A driver without tier readback can still accept a high-effort request.
        // The completed file size decides whether a whole-file pass is published.
        if requested >= VideoEncodingSpeed::VerySlow {
            drop(encoder);
            return open(Some(requested)).or_else(|_| open(None));
        }
        return Ok((encoder, None));
    };
    if !baseline.could_upgrade(requested) {
        return Ok((encoder, applied));
    }

    // Release each encoder before opening the next one. Some devices limit
    // concurrent encoding sessions.
    drop(encoder);
    if let Ok((upgraded, Some(preset))) = open(Some(requested))
        && preset.higher_than(baseline)
    {
        return Ok((upgraded, Some(preset)));
    }
    open(None)
}

fn hardware_effort(
    family: Family,
    speed: VideoEncodingSpeed,
) -> Option<(&'static str, &'static str, u8)> {
    let i = hardware_index(speed);
    let (key, options) = match family {
        Family::Software => return None,
        Family::Nvenc => (
            "preset",
            [("p1", 1), ("p2", 2), ("p4", 4), ("p6", 6), ("p7", 7)],
        ),
        Family::Qsv => (
            "preset",
            [
                ("veryfast", 1),
                ("faster", 2),
                ("medium", 4),
                ("slower", 6),
                ("veryslow", 7),
            ],
        ),
        Family::Amf => (
            "quality",
            [
                ("speed", 0),
                ("speed", 0),
                ("balanced", 1),
                ("quality", 2),
                ("high_quality", 3),
            ],
        ),
        Family::VideoToolbox => (
            "snow_effort",
            [("0", 0), ("0", 0), ("1", 1), ("2", 2), ("2", 2)],
        ),
        Family::MediaFoundation => (
            "compression_level",
            [("0", 0), ("0", 0), ("50", 1), ("100", 2), ("100", 2)],
        ),
    };
    let (value, tier) = options[i];
    Some((key, value, tier))
}

fn mapped_tier(family: Family, speed: VideoEncodingSpeed) -> u8 {
    hardware_effort(family, speed).map_or(speed as u8, |(_, _, tier)| tier)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct AppliedPreset {
    name: String,
    tier: u8,
}

impl AppliedPreset {
    pub(crate) fn opened(
        encoder: &ffmpeg::encoder::video::Encoder,
        base: VideoEncodingSpeed,
        export: Option<VideoEncodingSpeed>,
        purpose: VideoEncoderPurpose,
    ) -> Option<Self> {
        let codec = encoder.codec()?;
        let name = codec.name();
        let kind = family(name)?;
        let tier = match kind {
            // These APIs reject unsupported presets during initialization.
            Family::Software => mapped_tier(kind, export.unwrap_or(base)),
            Family::Nvenc => export.map_or_else(
                || nvenc_default(purpose).1,
                |speed| mapped_tier(kind, speed),
            ),
            _ => {
                let mut value = -1;
                // Read the result of the driver's property query from the opened codec.
                // An unpatched FFmpeg or a device without readback has an unknown tier.
                unsafe {
                    let private = (*encoder.as_ptr()).priv_data;
                    if private.is_null()
                        || ffmpeg::ffi::av_opt_get_int(
                            private,
                            c"snow_preset_tier".as_ptr(),
                            0,
                            &mut value,
                        ) < 0
                    {
                        return None;
                    }
                }
                u8::try_from(value).ok()?
            }
        };
        Self::new(name, tier)
    }

    fn new(name: &str, tier: u8) -> Option<Self> {
        let valid = match family(name)? {
            Family::Software => tier <= VideoEncodingSpeed::Placebo as u8,
            Family::Qsv | Family::Nvenc => (1..=7).contains(&tier),
            Family::Amf => tier <= 3,
            Family::VideoToolbox => matches!(tier, 0..=2 | 10..=VT_WITHOUT_LOOKAHEAD),
            Family::MediaFoundation => tier <= 2,
        };
        valid.then(|| Self {
            name: name.into(),
            tier,
        })
    }

    pub(crate) fn encoder_name(&self) -> &str {
        &self.name
    }
    pub(crate) fn encode(&self) -> String {
        format!("{}:{}", self.name, self.tier)
    }
    pub(crate) fn parse(value: &str) -> Option<Self> {
        let (name, tier) = value.split_once(':')?;
        Self::new(name, tier.parse().ok()?)
    }
    pub(crate) fn higher_than(&self, base: &Self) -> bool {
        self.name == base.name
            && if base.tier == VT_WITHOUT_LOOKAHEAD {
                matches!(self.tier, 1..=2)
            } else {
                self.tier != VT_WITHOUT_LOOKAHEAD
                    && (self.tier >= 10) == (base.tier >= 10)
                    && self.tier > base.tier
            }
    }
    pub(crate) fn mapped(&self, speed: VideoEncodingSpeed) -> u8 {
        let tier = mapped_tier(family(&self.name).expect("validated encoder"), speed);
        if matches!(self.tier, 10..=11) {
            10 + u8::from(tier > 0)
        } else {
            tier
        }
    }
    pub(crate) fn could_upgrade(&self, speed: VideoEncodingSpeed) -> bool {
        let baseline = if self.tier == VT_WITHOUT_LOOKAHEAD {
            0
        } else {
            self.tier
        };
        self.mapped(speed) > baseline
    }
    pub(crate) fn matches_tier(&self, speed: VideoEncodingSpeed) -> bool {
        self.mapped(speed) == self.tier
    }
    pub(crate) fn is_software(&self) -> bool {
        family(&self.name) == Some(Family::Software)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use VideoEncodingSpeed::{Medium, Placebo, UltraFast, VeryFast, VerySlow};

    const PRESETS: [VideoEncodingSpeed; 5] = [UltraFast, VeryFast, Medium, VerySlow, Placebo];

    #[test]
    fn reopening_a_compact_export_skips_equivalent_hardware_presets() {
        let mut video = OriginalVideo {
            display_matrix: None,
            encoder: AppliedPreset::parse("hevc_videotoolbox:2"),
            export_preset: None,
            bit_rate: 0,
            srgb: false,
        };
        assert!(video.needs_export(VerySlow, false));
        video.export_preset = Some(VerySlow as u8);
        assert!(!video.needs_export(Placebo, false));
        video.bit_rate = 2_000_000;
        assert!(video.needs_export(Placebo, false));
        assert!(!video.needs_export(Placebo, true));
        video.export_preset = Some(Placebo as u8);
        assert!(!video.needs_export(Placebo, false));
        video.export_preset = Some(VerySlow as u8);
        video.encoder = None;
        assert!(!video.needs_export(VerySlow, false));
        assert!(video.needs_export(Placebo, false));
    }

    #[test]
    fn recording_video_budget_respects_missing_rates_and_quality_limits() {
        let budget = OriginalVideo::target_bit_rate;
        assert_eq!(budget(-1, 8_000_000), None);
        assert_eq!(budget(0, 8_000_000), None);
        assert_eq!(budget(50_000, 8_000_000), Some(256_000));
        assert_eq!(budget(3_000_000, 8_000_000), Some(2_000_000));
        assert_eq!(budget(20_000_000, 8_000_000), Some(8_000_000));
    }

    #[test]
    fn all_preset_pairs_use_the_native_encoder_tier() {
        for (name, tiers) in [
            ("libx264", [0, 2, 5, 8, 9]),
            ("libx265", [0, 2, 5, 8, 9]),
            ("h264_nvenc", [1, 2, 4, 6, 7]),
            ("hevc_qsv", [1, 2, 4, 6, 7]),
            ("h264_amf", [0, 0, 1, 2, 3]),
            ("hevc_mf", [0, 0, 1, 2, 2]),
            ("h264_videotoolbox", [0, 0, 1, 2, 2]),
            ("hevc_videotoolbox", [10, 10, 11, 11, 11]),
        ] {
            for base in tiers {
                let capture = AppliedPreset::new(name, base).unwrap();
                assert_eq!(
                    AppliedPreset::parse(&capture.encode()),
                    Some(capture.clone())
                );
                for (preset, tier) in PRESETS.into_iter().zip(tiers) {
                    assert_eq!(
                        capture.could_upgrade(preset),
                        tier > base,
                        "{name} {base} {preset:?}"
                    );
                }
            }
        }
        for invalid in [
            "",
            "unrecognized:1",
            "h264_qsv:9",
            "libx264:-1",
            "hevc_mf:garbage",
        ] {
            assert!(AppliedPreset::parse(invalid).is_none());
        }
        let legacy = AppliedPreset::new("hevc_videotoolbox", 10).unwrap();
        assert!(!legacy.higher_than(&AppliedPreset::new("hevc_videotoolbox", 2).unwrap()));
        assert!(!legacy.higher_than(&AppliedPreset::new("libx265", 2).unwrap()));
    }

    #[test]
    fn media_foundation_aliases_send_equal_native_options() {
        let mut options = ffmpeg::Dictionary::new();
        for (a, b) in [(UltraFast, VeryFast), (VerySlow, Placebo)] {
            set_hardware_effort(&mut options, "hevc_mf", a);
            let value = options.get("compression_level").unwrap().to_owned();
            set_hardware_effort(&mut options, "hevc_mf", b);
            assert_eq!(options.get("compression_level"), Some(value.as_str()));
        }
    }

    #[test]
    fn nvenc_export_preset_only_raises_the_profile_default() {
        for (purpose, requested, expected) in [
            (VideoEncoderPurpose::OfflineOutput, Medium, None),
            (VideoEncoderPurpose::OfflineOutput, VerySlow, Some(VerySlow)),
            (VideoEncoderPurpose::LiveOutput, Medium, None),
            (VideoEncoderPurpose::LiveOutput, VerySlow, Some(VerySlow)),
        ] {
            let (selected, _) =
                open_with_higher_effort("h264_nvenc", purpose, requested, |preset| {
                    Ok((preset, None))
                })
                .unwrap();
            assert_eq!(selected, expected);
        }
    }

    #[test]
    fn negotiated_export_preserves_a_known_higher_tier() {
        use std::cell::Cell;

        struct EncoderLease<'a>(&'a Cell<bool>);
        impl Drop for EncoderLease<'_> {
            fn drop(&mut self) {
                self.0.set(false);
            }
        }

        let name = "hevc_qsv";
        let purpose = VideoEncoderPurpose::OfflineOutput;
        for (baseline, candidate, requested) in [
            (Some(5), Some(4), Medium),
            (Some(5), Some(4), VerySlow),
            (Some(5), Some(5), VerySlow),
            (Some(5), Some(6), VerySlow),
            (Some(5), None, VerySlow),
            (None, Some(6), VerySlow),
        ] {
            let mut attempts = Vec::new();
            let in_use = Cell::new(false);
            let (_encoder, preset) = open_with_higher_effort(name, purpose, requested, |preset| {
                attempts.push(preset);
                assert!(
                    !in_use.replace(true),
                    "release an encoder before opening another"
                );
                let tier = if preset.is_some() {
                    candidate
                } else {
                    baseline
                };
                Ok((
                    EncoderLease(&in_use),
                    tier.and_then(|tier| AppliedPreset::new(name, tier)),
                ))
            })
            .unwrap();
            let (expected_tier, expected_attempts) = match (baseline, requested, candidate) {
                (None, VerySlow, _) => (candidate, vec![None, Some(requested)]),
                (None, _, _) | (_, Medium, _) => (baseline, vec![None]),
                (_, _, Some(6)) => (candidate, vec![None, Some(requested)]),
                _ => (baseline, vec![None, Some(requested), None]),
            };
            assert_eq!(preset.map(|preset| preset.tier), expected_tier);
            assert_eq!(attempts, expected_attempts);
        }
    }

    #[test]
    fn videotoolbox_default_can_upgrade_to_a_confirmed_lookahead_preset() {
        let baseline = AppliedPreset::parse("h264_videotoolbox:12").unwrap();
        assert!(!baseline.could_upgrade(VeryFast));
        assert!(baseline.could_upgrade(Medium));
        for (tier, higher) in [(0, false), (1, true), (2, true), (11, false), (12, false)] {
            assert_eq!(
                AppliedPreset::new("h264_videotoolbox", tier)
                    .unwrap()
                    .higher_than(&baseline),
                higher
            );
        }
    }

    #[test]
    fn videotoolbox_speed_hint_can_upgrade_only_when_readback_confirms_quality() {
        let name = "h264_videotoolbox";
        for (baseline, upgraded, expected) in [
            (Some(10), Some(11), Some(11)),
            (Some(10), Some(10), Some(10)),
            (Some(10), None, Some(10)),
            (Some(11), Some(11), Some(11)),
            (None, Some(11), Some(11)),
        ] {
            let (_, applied) = open_with_higher_effort(
                name,
                VideoEncoderPurpose::OfflineOutput,
                VerySlow,
                |preset| {
                    let tier = if preset.is_some() { upgraded } else { baseline };
                    Ok(((), tier.and_then(|tier| AppliedPreset::new(name, tier))))
                },
            )
            .unwrap();
            assert_eq!(applied.map(|preset| preset.tier), expected);
        }
    }
}
