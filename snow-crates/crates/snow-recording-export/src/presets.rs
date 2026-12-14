//! Compression effort is ordered within one encoder. Live latency, quality and
//! rate control are independent of that ordering.
use ffmpeg_next as ffmpeg;
use snow_recording_model::{VideoEncodeConfig, VideoEncodingSpeed};

use crate::codec::{EncoderOpenError, EncoderOpenResult, VideoEncoderPurpose};

// Store the requested offline pass separately from the encoder's negotiated native tier.
// Older captures (and drivers without tier readback) may have neither tag.
pub(crate) const EXPORT_PRESET_KEY: &str = "snow_export_encoding_preset";
// Only needed when the base raised the effort above the requested export preset.
pub(crate) const EXPORT_BASE_KEY: &str = "snow_export_base_preset";
pub(crate) const METADATA_KEY: &str = "snow_video_encoding_preset";
// The native encoder reported zero lookahead with its default controls. This is
// comparable to a lookahead preset without claiming the entire profile matched.
const VT_WITHOUT_LOOKAHEAD: u8 = 12;
const MIN_COMPACT_BIT_RATE: usize = 256_000;

// FFmpeg represents the complete display transform as nine native-endian 32-bit values.
pub(crate) type DisplayMatrix = [u8; size_of::<[i32; 9]>()];

/// A compact export can raise the effort. Keep the base for fallback even when
/// both settings map to the same encoder option.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct PresetRequest {
    pub base: VideoEncodingSpeed,
    pub export: Option<VideoEncodingSpeed>,
}

impl PresetRequest {
    pub fn compact(self) -> bool {
        self.export.is_some()
    }

    fn effective(self) -> VideoEncodingSpeed {
        self.base.max(self.export.unwrap_or(self.base))
    }

    /// Until the backend opens, different hardware bases may negotiate differently.
    pub fn same_output(self, other: Self, hardware: bool) -> bool {
        self.compact() == other.compact()
            && self.effective() == other.effective()
            && (!hardware || self.base == other.base)
    }
}

/// Video-only rate and signaling of an unedited MP4. Audio is remuxed separately.
#[derive(Clone)]
pub(crate) struct OriginalVideo {
    pub encoder: Option<AppliedPreset>,
    pub export_preset: Option<VideoEncodingSpeed>,
    pub export_base: Option<VideoEncodingSpeed>,
    pub bit_rate: i64,
    pub srgb: bool,
    pub display_matrix: Option<DisplayMatrix>,
}

/// Settings derived from an existing video for one encoder opening.
#[derive(Clone)]
pub(crate) struct SourceVideoEncoding {
    pub preferred_encoder: Option<AppliedPreset>,
    pub rate: RatePolicy,
    pub srgb: bool,
    pub display_matrix: Option<DisplayMatrix>,
}

/// Independent of effort. Only a separate copy can spend fewer bits by lowering quality.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum RatePolicy {
    CaptureQuality,
    Compact { target_rate: Option<usize> },
}

impl RatePolicy {
    pub fn resolve(self, video: VideoEncodeConfig) -> (VideoEncodeConfig, Option<usize>) {
        match self {
            Self::CaptureQuality => (video, None),
            Self::Compact { target_rate } => (compact_video_config(video), target_rate),
        }
    }
}

fn compact_video_config(mut video: VideoEncodeConfig) -> VideoEncodeConfig {
    video.quality -= video.quality / 10;
    video
}

fn parse_export_preset(value: &str) -> Option<VideoEncodingSpeed> {
    use VideoEncodingSpeed::*;
    // MP4 tags store the model discriminant, not the index in the settings list.
    let id = value.parse::<u8>().ok()?;
    [
        UltraFast, SuperFast, VeryFast, Faster, Fast, Medium, Slow, Slower, VerySlow, Placebo,
    ]
    .into_iter()
    .find(|&speed| speed as u8 == id)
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
                .and_then(parse_export_preset),
            export_base: metadata.get(EXPORT_BASE_KEY).and_then(parse_export_preset),
            bit_rate: video.bit_rate,
            srgb: video.color_trc
                == ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_IEC61966_2_1,
        })
    }

    pub fn needs_export(&self, request: PresetRequest) -> bool {
        let Some(export) = request.export else {
            return false;
        };
        // The first compact pass also enables offline compression options. Once
        // applied, only a higher native tier justifies another pass over the file.
        let Some(done) = self.export_preset else {
            return true;
        };
        // Legacy hardware exports ignored the configured base. Only a recorded
        // base proves that a higher tier was attempted, even if the driver capped it.
        let previous = done.max(self.export_base.unwrap_or(done));
        let requested = request.effective();
        previous < export
            && self.encoder.as_ref().is_none_or(|encoder| {
                encoder.mapped(previous) < encoder.mapped(requested)
                    && encoder.could_upgrade(requested)
            })
    }

    pub fn compact_encoding(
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
        self.encoding(RatePolicy::Compact {
            target_rate: Self::target_bit_rate(source_rate, ceiling),
        })
    }

    pub fn encoding(&self, rate: RatePolicy) -> SourceVideoEncoding {
        SourceVideoEncoding {
            preferred_encoder: self.encoder.clone(),
            rate,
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

type Effort = (&'static str, &'static str, u8);

fn default_effort(kind: Family, purpose: VideoEncoderPurpose) -> Option<Effort> {
    use VideoEncoderPurpose::*;
    use VideoEncodingSpeed::*;
    let speed = match (kind, purpose) {
        (Family::Nvenc, OfflineOutput) => return Some(("preset", "p5", 5)),
        (Family::Qsv, OfflineOutput) => return Some(("preset", "slow", 5)),
        (Family::Amf, OfflineOutput) => VerySlow,
        (Family::Nvenc | Family::Qsv | Family::Amf, RecordingSource) => UltraFast,
        (Family::Nvenc | Family::Qsv | Family::Amf, LiveOutput) => Medium,
        _ => return None,
    };
    hardware_effort(kind, speed)
}

pub(crate) fn set_hardware_effort(
    options: &mut ffmpeg::Dictionary<'_>,
    name: &str,
    pixel: ffmpeg::format::Pixel,
    purpose: VideoEncoderPurpose,
    preset: Option<VideoEncodingSpeed>,
) {
    let Some(kind) = family(name) else { return };
    let effort = match preset {
        Some(speed) => hardware_effort(kind, speed),
        None => default_effort(kind, purpose),
    };
    if let Some((key, value, tier)) = effort {
        if kind == Family::VideoToolbox && pixel == ffmpeg::format::Pixel::VIDEOTOOLBOX {
            // Native presets can retain more frames than the live surface pool holds,
            // even in real-time mode. The speed hint leaves lookahead disabled.
            options.set("prio_speed", if tier == 0 { "1" } else { "0" });
        } else {
            options.set(key, value);
        }
    }
}

pub(crate) fn open_encoder<T>(
    name: &str,
    purpose: VideoEncoderPurpose,
    request: PresetRequest,
    mut open: impl FnMut(Option<VideoEncodingSpeed>) -> EncoderOpenResult<(T, Option<AppliedPreset>)>,
) -> EncoderOpenResult<(T, Option<AppliedPreset>)> {
    use EncoderOpenError::Rejected;
    let Some(kind) = family(name) else {
        return open(None);
    };
    if purpose == VideoEncoderPurpose::RecordingSource {
        return open(None);
    }

    let base = request.base;
    let target = request.effective();
    // Software and NVENC either accept the preset or reject it. A driver that
    // negotiates effort can silently promote the base or cap the higher request.
    let upgrade = mapped_tier(kind, target) > mapped_tier(kind, base);
    let probe = upgrade && !matches!(kind, Family::Software | Family::Nvenc);
    let (first, second) = if upgrade && !probe {
        (target, base)
    } else {
        (base, target)
    };
    let result = match open(Some(first)) {
        Ok((encoder, baseline)) if probe => {
            if baseline.as_ref().is_some_and(|p| !p.could_upgrade(target)) {
                return Ok((encoder, baseline));
            }
            // Release each encoder before opening another hardware session.
            drop(encoder);
            let preserves_base = |applied: Option<&AppliedPreset>| {
                baseline
                    .as_ref()
                    .is_none_or(|old| applied.is_some_and(|new| new == old || new.higher_than(old)))
            };
            match open(Some(target)) {
                Ok(candidate) if preserves_base(candidate.1.as_ref()) => return Ok(candidate),
                Ok(_) | Err(Rejected(_)) => {}
                Err(error) => return Err(error),
            }
            return open(Some(base));
        }
        Err(Rejected(_)) if upgrade => open(Some(second)),
        result => result,
    };
    if !matches!(result, Err(Rejected(_))) || kind == Family::Software {
        return result;
    }
    // A profile default may already have been tried under a user-facing name.
    if let Some(default) = default_effort(kind, purpose)
        && [first, second]
            .into_iter()
            .any(|speed| hardware_effort(kind, speed) == Some(default))
    {
        return result;
    }
    open(None)
}

fn hardware_effort(family: Family, speed: VideoEncodingSpeed) -> Option<Effort> {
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
        preset: Option<VideoEncodingSpeed>,
        purpose: VideoEncoderPurpose,
    ) -> Option<Self> {
        let codec = encoder.codec()?;
        let name = codec.name();
        let kind = family(name)?;
        let tier = match kind {
            // These APIs reject unsupported presets during initialization.
            Family::Software => mapped_tier(kind, preset.unwrap_or(base)),
            Family::Nvenc => preset.map_or_else(
                || default_effort(kind, purpose).expect("NVENC profile").2,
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
    pub(crate) fn matches_request(&self, previous: PresetRequest, request: PresetRequest) -> bool {
        // A driver can cap both identical native requests below the requested tier.
        previous.compact() == request.compact()
            && (self.matches_tier(request.effective())
                || (self.mapped(previous.base) == self.mapped(request.base)
                    && self.mapped(previous.effective()) == self.mapped(request.effective())))
    }
    pub(crate) fn is_software(&self) -> bool {
        family(&self.name) == Some(Family::Software)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use VideoEncodingSpeed::{Medium, Placebo, UltraFast, VeryFast, VerySlow};

    fn request(base: VideoEncodingSpeed, export: Option<VideoEncodingSpeed>) -> PresetRequest {
        PresetRequest { base, export }
    }

    const PRESETS: [VideoEncodingSpeed; 5] = [UltraFast, VeryFast, Medium, VerySlow, Placebo];

    #[test]
    fn legacy_hardware_exports_did_not_apply_the_configured_base() {
        let mut video = OriginalVideo {
            display_matrix: None,
            encoder: None,
            export_preset: Some(Medium),
            export_base: None,
            bit_rate: 2_000_000,
            srgb: false,
        };
        // Older exports selected the offline profile default for Medium, even
        // when the recording settings specified VerySlow.
        for name in ["h264_nvenc:5", "hevc_qsv:5", "h264_mf:1"] {
            video.encoder = AppliedPreset::parse(name);
            assert!(
                video.needs_export(request(VerySlow, Some(VerySlow))),
                "{name}"
            );
            assert!(
                !video.needs_export(request(VerySlow, Some(Medium))),
                "{name}"
            );
        }
        for name in ["h264_nvenc:6", "hevc_qsv:7", "h264_mf:2"] {
            video.encoder = AppliedPreset::parse(name);
            assert!(
                !video.needs_export(request(VerySlow, Some(VerySlow))),
                "{name}"
            );
        }
    }

    #[test]
    fn reopening_a_compact_export_skips_equivalent_hardware_presets() {
        let mut video = OriginalVideo {
            display_matrix: None,
            encoder: AppliedPreset::parse("hevc_videotoolbox:2"),
            export_preset: None,
            export_base: None,
            bit_rate: 0,
            srgb: false,
        };
        assert!(!video.needs_export(request(VeryFast, None)));
        assert!(video.needs_export(request(VeryFast, Some(VerySlow))));
        video.export_preset = Some(VerySlow);
        // A driver may have accepted the request at a lower native tier.
        for name in [
            "hevc_videotoolbox:2",
            "h264_videotoolbox:11",
            "h264_mf:2",
            "hevc_mf:1",
        ] {
            video.encoder = AppliedPreset::parse(name);
            for rate in [0, 2_000_000] {
                video.bit_rate = rate;
                assert!(
                    !video.needs_export(request(VeryFast, Some(Placebo))),
                    "{name} {rate}"
                );
            }
        }
        video.encoder = AppliedPreset::parse("h264_nvenc:6");
        assert!(video.needs_export(request(VeryFast, Some(Placebo))));
        video.export_preset = Some(Placebo);
        assert!(!video.needs_export(request(VeryFast, Some(Placebo))));
        video.export_preset = Some(VerySlow);
        video.encoder = None;
        assert!(!video.needs_export(request(VeryFast, Some(VerySlow))));
        assert!(video.needs_export(request(VeryFast, Some(Placebo))));
        video.encoder = AppliedPreset::parse("h264_mf:1");
        video.export_preset = Some(Medium);
        video.export_base = Some(VerySlow);
        assert!(!video.needs_export(request(VerySlow, Some(Placebo))));
        video.export_base = None;
        assert!(video.needs_export(request(VeryFast, Some(Placebo))));
    }

    #[test]
    fn export_tags_keep_the_original_speed_ids() {
        for (id, speed) in [0, 2, 5, 8, 9].into_iter().zip(PRESETS) {
            assert_eq!(parse_export_preset(&id.to_string()), Some(speed));
        }
        for invalid in ["", "-1", "10", "256", "bad"] {
            assert_eq!(parse_export_preset(invalid), None);
        }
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
    fn hardware_output_uses_the_selected_base_and_preserves_capture_defaults() {
        use VideoEncoderPurpose::{LiveOutput, OfflineOutput, RecordingSource};
        for (family, key, values) in [
            ("nvenc", "preset", ["p1", "p2", "p4", "p6", "p7"]),
            (
                "qsv",
                "preset",
                ["veryfast", "faster", "medium", "slower", "veryslow"],
            ),
            (
                "amf",
                "quality",
                ["speed", "speed", "balanced", "quality", "high_quality"],
            ),
            ("mf", "compression_level", ["0", "0", "50", "100", "100"]),
            ("videotoolbox", "snow_effort", ["0", "0", "1", "2", "2"]),
        ] {
            for codec in ["h264", "hevc"] {
                let name = format!("{codec}_{family}");
                for (base, expected) in PRESETS.into_iter().zip(values) {
                    for purpose in [LiveOutput, OfflineOutput, RecordingSource] {
                        let mut attempts = Vec::new();
                        open_encoder(&name, purpose, request(base, None), |preset| {
                            attempts.push(preset);
                            if let Some(preset) = preset {
                                let mut options = ffmpeg::Dictionary::new();
                                set_hardware_effort(
                                    &mut options,
                                    &name,
                                    ffmpeg::format::Pixel::NV12,
                                    purpose,
                                    Some(preset),
                                );
                                assert_eq!(options.get(key), Some(expected), "{name} {base:?}");
                            }
                            Ok(((), None))
                        })
                        .unwrap();
                        assert_eq!(attempts, [(purpose != RecordingSource).then_some(base)]);
                    }
                }
            }
        }
    }

    #[test]
    fn native_videotoolbox_uses_speed_hints_without_lookahead_presets() {
        use VideoEncoderPurpose::{LiveOutput, RecordingSource};
        use ffmpeg::format::Pixel::VIDEOTOOLBOX;

        for name in ["h264_videotoolbox", "hevc_videotoolbox"] {
            for (base, hint) in PRESETS.into_iter().zip(["1", "1", "0", "0", "0"]) {
                for purpose in [LiveOutput, RecordingSource] {
                    open_encoder(name, purpose, request(base, None), |preset| {
                        let mut options = ffmpeg::Dictionary::new();
                        crate::codec::apply_hardware_encoder_options(
                            &mut options,
                            name,
                            VIDEOTOOLBOX,
                            80,
                            purpose,
                            false,
                            preset,
                        );
                        assert_eq!(options.get("snow_effort"), None);
                        assert_eq!(
                            options.get("prio_speed"),
                            (purpose == LiveOutput).then_some(hint)
                        );
                        Ok(((), None))
                    })
                    .unwrap();
                }
            }
        }
    }

    #[test]
    fn export_only_raises_the_selected_hardware_tier() {
        for (name, base, requested, expected) in [
            ("h264_nvenc", UltraFast, Medium, Medium),
            ("hevc_nvenc", Placebo, VerySlow, Placebo),
            ("h264_qsv", VerySlow, Medium, VerySlow),
            ("hevc_amf", Placebo, VerySlow, Placebo),
            ("h264_mf", VerySlow, Placebo, VerySlow),
            ("hevc_videotoolbox", VerySlow, Placebo, VerySlow),
        ] {
            let mut attempts = Vec::new();
            open_encoder(
                name,
                VideoEncoderPurpose::OfflineOutput,
                request(base, Some(requested)),
                |preset| {
                    attempts.push(preset);
                    Ok(((), None))
                },
            )
            .unwrap();
            assert_eq!(attempts, [Some(expected)], "{name}");
        }
    }

    #[test]
    fn maximum_and_very_slow_use_identical_attempts_for_native_aliases() {
        use VideoEncoderPurpose::{LiveOutput, OfflineOutput};
        for name in [
            "h264_mf",
            "hevc_mf",
            "h264_videotoolbox",
            "hevc_videotoolbox",
        ] {
            for profile in [LiveOutput, OfflineOutput] {
                for reject in [false, true] {
                    let attempts = |request| {
                        let mut calls = Vec::new();
                        open_encoder(name, profile, request, |preset| {
                            let mut options = ffmpeg::Dictionary::new();
                            crate::codec::apply_hardware_encoder_options(
                                &mut options,
                                name,
                                ffmpeg::format::Pixel::NV12,
                                80,
                                profile,
                                request.compact(),
                                preset,
                            );
                            calls.push(
                                options
                                    .iter()
                                    .map(|(k, v)| (k.to_owned(), v.to_owned()))
                                    .collect::<Vec<_>>(),
                            );
                            if reject && preset.is_some() {
                                return Err(EncoderOpenError::Rejected(
                                    "unsupported preset".into(),
                                ));
                            }
                            Ok(((), None))
                        })
                        .unwrap();
                        calls
                    };
                    assert_eq!(
                        attempts(request(VerySlow, None)),
                        attempts(request(Placebo, None))
                    );
                    for base in PRESETS {
                        assert_eq!(
                            attempts(request(base, Some(VerySlow))),
                            attempts(request(base, Some(Placebo))),
                            "{name} {base:?}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn rejected_presets_do_not_repeat_identical_profile_defaults() {
        use VideoEncoderPurpose::{LiveOutput, OfflineOutput};
        for (name, profile, speed) in [
            ("h264_nvenc", LiveOutput, Medium),
            ("hevc_qsv", LiveOutput, Medium),
            ("hevc_amf", OfflineOutput, VerySlow),
            ("libx264", OfflineOutput, VerySlow),
        ] {
            let mut attempts = 0;
            let result = open_encoder::<()>(name, profile, request(speed, None), |_| {
                attempts += 1;
                Err(EncoderOpenError::Rejected("unsupported preset".into()))
            });
            assert!(result.is_err());
            assert_eq!(attempts, 1, "{name}");
        }
    }

    #[test]
    fn unsupported_hardware_presets_retry_the_base_then_the_profile_default() {
        for (name, export, expected) in [
            (
                "h264_nvenc",
                Some(Placebo),
                vec![Some(Placebo), Some(VerySlow), None],
            ),
            ("hevc_mf", None, vec![Some(VerySlow), None]),
        ] {
            let mut attempts = Vec::new();
            open_encoder(
                name,
                VideoEncoderPurpose::OfflineOutput,
                request(VerySlow, export),
                |preset| {
                    attempts.push(preset);
                    if preset.is_some() {
                        return Err(EncoderOpenError::Rejected("unsupported preset".into()));
                    }
                    Ok(((), None))
                },
            )
            .unwrap();
            assert_eq!(attempts, expected);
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
            (None, Some(4), Medium),
        ] {
            let mut attempts = Vec::new();
            let in_use = Cell::new(false);
            let (_encoder, preset) = open_encoder(
                name,
                purpose,
                request(VeryFast, Some(requested)),
                |preset| {
                    attempts.push(preset);
                    assert!(
                        !in_use.replace(true),
                        "release an encoder before opening another"
                    );
                    let tier = if preset == Some(requested) {
                        candidate
                    } else {
                        baseline
                    };
                    Ok((
                        EncoderLease(&in_use),
                        tier.and_then(|tier| AppliedPreset::new(name, tier)),
                    ))
                },
            )
            .unwrap();
            let (expected_tier, expected_attempts) = match (baseline, requested, candidate) {
                (None, _, _) | (_, _, Some(5 | 6)) => {
                    (candidate, vec![Some(VeryFast), Some(requested)])
                }
                (_, Medium, _) => (baseline, vec![Some(VeryFast)]),
                _ => (
                    baseline,
                    vec![Some(VeryFast), Some(requested), Some(VeryFast)],
                ),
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
            let (_, applied) = open_encoder(
                name,
                VideoEncoderPurpose::OfflineOutput,
                request(VeryFast, Some(VerySlow)),
                |preset| {
                    let tier = if preset == Some(VerySlow) {
                        upgraded
                    } else {
                        baseline
                    };
                    Ok(((), tier.and_then(|tier| AppliedPreset::new(name, tier))))
                },
            )
            .unwrap();
            assert_eq!(applied.map(|preset| preset.tier), expected);
        }
    }
}
