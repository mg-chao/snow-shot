//! Independent codec instances share an active timeline, never codec parameters.
use super::*;
use ffmpeg::Rescale;
use std::collections::BTreeMap;

fn error(value: impl std::fmt::Display) -> RecordingExportError {
    RecordingExportError::Encode(format!("recording recovery: {value}"))
}

struct Segment {
    path: PathBuf,
    start: i64,
    packets: u64,
}

pub(super) struct RecoveryState {
    capture: StreamingEncoderBuilder,
    directory: PathBuf,
    segments: Vec<Segment>,
    pub(super) current_start: Option<i64>,
    audio_path: Option<PathBuf>,
    preserve: bool,
    recovered: bool,
    previous_frames: u64,
}

impl Drop for RecoveryState {
    fn drop(&mut self) {
        if !self.preserve {
            // This exact directory was created with create_dir for this session.
            // No externally supplied path is recursively removed.
            let _ = fs::remove_dir_all(&self.directory);
        }
    }
}

pub(super) fn create(builder: StreamingEncoderBuilder) -> Result<StreamingEncoder> {
    if builder.config.format != ExportFormat::Mp4 {
        return Err(error("segmented recovery requires MP4"));
    }
    let parent = builder
        .config
        .output_path
        .parent()
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    fs::create_dir_all(parent)?;
    let _ = cleanup_stale_staging_files(parent);
    let directory = parent.join(format!(
        "{DIRECT_STAGING_PREFIX}{}.recovery",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory)?;
    let mut recovery = RecoveryState {
        // Never retain the native device across a failed recording segment.
        capture: builder.clone().cpu_input(),
        directory,
        segments: Vec::new(),
        audio_path: None,
        preserve: false,
        recovered: false,
        previous_frames: 0,
        current_start: None,
    };
    let mut encoder = segment(builder, recovery.directory.join("video-0.mp4"))?;
    let config = &recovery.capture.config;
    let audio_path = recovery.directory.join("audio.mp4");
    if !config.audio.is_empty() {
        let mut output = ffmpeg::format::output(&audio_path).map_err(error)?;
        let global_header = output
            .format()
            .flags()
            .contains(ffmpeg::format::Flags::GLOBAL_HEADER);
        let mut audio = create_audio_states(
            &mut output,
            &audio_path,
            ExportFormat::Mp4,
            global_header,
            &config.audio,
            config.encode_threads,
            None,
        )?;
        crate::codec::write_audio_bitrate_metadata(&mut output, &config.audio);
        let mut options = ffmpeg::Dictionary::new();
        options.set("movflags", "use_metadata_tags");
        output.write_header_with(options).map_err(error)?;
        for state in &mut audio {
            state.stream_time_base = output
                .stream(state.stream_index)
                .ok_or_else(|| error("missing audio stream"))?
                .time_base();
        }
        encoder.audio = audio;
        encoder.audio_output = Some(output);
        encoder.report.audio_encoder = Some("aac".into());
        recovery.audio_path = Some(audio_path);
    }
    encoder.recovery = Some(recovery);
    Ok(encoder)
}

fn segment(builder: StreamingEncoderBuilder, path: PathBuf) -> Result<StreamingEncoder> {
    let staging = StagedOutput::in_directory(&path)?;
    StreamingEncoder::create_at_path(builder.video_only(path), staging, true)
}

impl StreamingEncoder {
    /// Abandon queued GPU work once; emitted packets and continuous audio survive.
    pub fn recover_to_software(&mut self, reason: &str) -> Result<()> {
        let state = self
            .recovery
            .as_ref()
            .ok_or_else(|| error("encoder does not support recovery"))?;
        if state.recovered {
            return Err(error("software recording failed after GPU recovery"));
        }
        let next = segment(
            state.capture.clone().software_only(),
            state.directory.join("video-1.mp4"),
        );
        let mut next = match next {
            Ok(next) => next,
            Err(cause) => {
                return Err(self.preserve_failure(&cause.to_string()).unwrap_or(cause));
            }
        };
        // No send_eof or receive_frame is required from the failed device.
        self.seal_segment(false)?;
        let mut state = self.recovery.take().expect("recovery state");
        state.previous_frames += self.report.video_packets;
        state.recovered = true;
        state.current_start = None;
        next.audio = std::mem::take(&mut self.audio);
        next.audio_output = self.audio_output.take();
        next.report.audio_encoder = self.report.audio_encoder.clone();
        next.report.encoded_audio_frames = self.report.encoded_audio_frames;
        next.report.inserted_silence_frames = self.report.inserted_silence_frames;
        next.report.dropped_audio_frames = self.report.dropped_audio_frames;
        next.report.abandoned_frames = self.report.abandoned_frames;
        next.report.recovery_count = 1;
        next.report.recovery_reason = Some(reason.to_owned());
        next.report.hardware_fallback = true;
        next.report.requested_video_encoder = self.report.requested_video_encoder.clone();
        #[cfg(feature = "bench-timing")]
        {
            next.report.timings = std::mem::take(&mut self.report.timings);
        }
        next.playback_source = self.playback_source;
        next.recovery = Some(state);
        *self = next;
        Ok(())
    }

    fn seal_segment(&mut self, require_trailer: bool) -> Result<()> {
        self.report.abandoned_frames += self
            .admitted_frames
            .saturating_sub(self.report.video_packets);
        self.pending.take();
        if let Some(mut output) = self.output.take() {
            let result = output.write_trailer();
            drop(output);
            if require_trailer {
                result.map_err(error)?;
            }
        }
        let path = self
            .staging
            .take()
            .ok_or_else(|| error("missing video segment"))?;
        let state = self.recovery.as_mut().expect("recovery state");
        // Keep the owned staging file directly; it is never published to the user.
        state.segments.push(Segment {
            path: path.into_segment(),
            start: state.current_start.unwrap_or(0),
            packets: self.report.video_packets,
        });
        Ok(())
    }

    pub(super) fn finish_recoverable(
        mut self,
        endpoint: i64,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        #[cfg(feature = "bench-timing")]
        let started = std::time::Instant::now();
        let result = self.finalize_segments(endpoint, cancellation);
        if matches!(result, Err(RecordingExportError::ExportCanceled)) {
            return result.map(|()| self.report.clone());
        }
        if let Err(cause) = result {
            return Err(self
                .retain_failure(&cause.to_string(), Some(endpoint))
                .expect("recovery state"));
        }
        self.finished = true;
        #[cfg(feature = "bench-timing")]
        self.report.timings.record("encode.finalize", started);
        Ok(self.report.clone())
    }

    /// Retain recoverable tracks when reopening capture or another live stage
    /// fails after startup. Explicit cancellation still drops session staging.
    pub(super) fn preserve_recovery_failure(
        &mut self,
        cause: &str,
    ) -> Option<RecordingExportError> {
        let endpoint = self.final_duration_us.map(|duration| {
            (u128::from(duration) * u128::from(self.fps))
                .div_ceil(1_000_000)
                .min(i64::MAX as u128) as i64
        });
        self.retain_failure(cause, endpoint)
    }

    fn retain_failure(
        &mut self,
        cause: &str,
        endpoint: Option<i64>,
    ) -> Option<RecordingExportError> {
        self.recovery.as_ref()?;
        if self.staging.is_some() {
            let _ = self.seal_segment(false);
        }
        if let Some(output) = self.audio_output.as_mut() {
            for audio in &mut self.audio {
                let _ = audio.finish(output, &mut self.report, self.final_duration_us);
            }
            let _ = output.write_trailer();
        }
        self.output.take();
        self.audio_output.take();
        let state = self.recovery.as_mut().expect("recovery");
        state.preserve = true;
        let mut timeline = format!(
            "fps={}\nwidth={}\nheight={}\nendpoint={}\n",
            state.capture.config.fps,
            state.capture.config.width,
            state.capture.config.height,
            endpoint.map_or_else(|| "unknown".into(), |value| value.to_string())
        );
        if let Some(duration) = self.final_duration_us {
            timeline.push_str(&format!("duration_us={duration}\n"));
        }
        for segment in &state.segments {
            timeline.push_str(&format!(
                "video\t{}\t{}\t{}\n",
                segment.start,
                segment.packets,
                segment.path.display()
            ));
        }
        if let Some(audio) = &state.audio_path {
            timeline.push_str(&format!("audio\t{}\n", audio.display()));
        }
        let _ = fs::write(state.directory.join("timeline.txt"), timeline);
        Some(error(format!(
            "{cause}; recoverable media is retained in {}",
            state.directory.display()
        )))
    }

    fn finalize_segments(
        &mut self,
        endpoint: i64,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<()> {
        let duration = self
            .pending
            .as_ref()
            .map_or(1, |frame| (endpoint - frame.pts).max(1));
        let video_result = (|| {
            #[cfg(any(test, feature = "bench-experiments"))]
            self.check_injected_failure(GpuFailureStage::Stop)?;
            self.encode_pending(duration)?;
            retry_send(
                self,
                |state| {
                    state
                        .encoder
                        .ffmpeg_mut()
                        .expect("MP4 recovery codec")
                        .send_eof()
                },
                |state| state.drain_available_packets(),
            )?;
            self.drain_packets(true)?;
            Ok(())
        })();
        if let Err(cause) = video_result {
            let state = self.recovery.as_mut().expect("recovery");
            if state.recovered {
                return Err(cause);
            }
            state.recovered = true;
            self.report.recovery_count = 1;
            self.report.recovery_reason = Some(format!("GPU stop: {cause}"));
        }
        self.seal_segment(false)?;
        if let Some(output) = self.audio_output.as_mut() {
            for audio in &mut self.audio {
                audio.finish(output, &mut self.report, self.final_duration_us)?;
            }
            output.write_trailer().map_err(error)?;
        }
        self.audio_output.take();
        let state = self.recovery.as_ref().expect("recovery");
        self.report.video_packets += state.previous_frames;
        self.report.encoded_frames = self.report.video_packets;
        let normalized;
        let video = if state.recovered {
            normalized = state.directory.join("normalized.mp4");
            self.report.encoded_frames = normalize(
                &state.segments,
                &state.capture,
                &normalized,
                endpoint,
                self.final_duration_us.map(|us| us / 1000),
            )?;
            self.report.video_encoder = crate::codec::exact_mp4_encoder(state.capture.config.codec)
                .0
                .into();
            self.report.used_hardware_video_encoder = false;
            self.report.hardware_fallback = true;
            &normalized
        } else {
            &state
                .segments
                .first()
                .ok_or_else(|| error("no recoverable video segment"))?
                .path
        };
        let assembled = state.directory.join("assembled.mp4");
        let video_start = if state.recovered {
            0
        } else {
            state.segments[0].start
        };
        let frame_clock = ffmpeg::Rational(1, state.capture.config.fps as i32);
        let video_end = self
            .final_duration_us
            .map_or((endpoint, frame_clock), |us| {
                (
                    us.min(i64::MAX as u64) as i64,
                    ffmpeg::Rational(1, 1_000_000),
                )
            });
        remux(
            video,
            state.audio_path.as_deref(),
            &assembled,
            (video_start, frame_clock),
            video_end,
            None,
            cancellation,
        )?;
        self.report.playback_source = publish_unless_canceled(
            &assembled,
            &state.capture.config.output_path,
            cancellation,
            self.playback_source,
        )?;
        Ok(())
    }
}

/// MP4 sample durations describe decode order. Reconstruct presentation holds
/// before remuxing, or a B-frame's PTS + decode duration can extend the movie.
#[derive(Default)]
struct RemuxVideoPackets {
    presentation: BTreeMap<i64, ffmpeg::Packet>,
    decode_order: VecDeque<i64>,
    durations: VideoPacketDurations,
}

impl RemuxVideoPackets {
    fn push(
        &mut self,
        mut packet: ffmpeg::Packet,
        output: &mut ffmpeg::format::context::Output,
    ) -> Result<()> {
        let pts = packet.pts().ok_or_else(|| error("missing video PTS"))?;
        let dts = packet.dts().ok_or_else(|| error("missing video DTS"))?;
        if pts < dts {
            return Err(error("recording video PTS precedes DTS"));
        }
        // Zero marks a duration whose presentation successor is not known yet.
        packet.set_duration(0);
        if self.presentation.insert(pts, packet).is_some() {
            return Err(error("duplicate video PTS"));
        }
        self.decode_order.push_back(pts);
        self.write_ready(output, dts, None)
    }

    fn write_ready(
        &mut self,
        output: &mut ffmpeg::format::context::Output,
        watermark: i64,
        endpoint: Option<i64>,
    ) -> Result<()> {
        // Packets arrive in increasing DTS, and these encoders have PTS >= DTS.
        // Once a successor is at/below that watermark, no future packet can
        // precede it in presentation order. Retain only this reorder window,
        // including already resolved packets blocked by an earlier decode packet.
        let points: Vec<_> = self.presentation.keys().copied().chain(endpoint).collect();
        for pair in points.windows(2) {
            if pair[1] <= watermark {
                let packet = self
                    .presentation
                    .get_mut(&pair[0])
                    .expect("queued presentation timestamp");
                // A resolved successor may already have been written while
                // this packet still waits behind a later presentation frame.
                if packet.duration() == 0 {
                    packet.set_duration((pair[1] - pair[0]).max(1));
                }
            }
        }
        while let Some(&pts) = self.decode_order.front() {
            if self.presentation[&pts].duration() == 0 {
                break;
            }
            self.decode_order.pop_front();
            let mut packet = self
                .presentation
                .remove(&pts)
                .expect("queued decode timestamp");
            self.durations.push_back((pts, packet.duration()));
            // Preserve the decode tail as well as the presentation endpoint,
            // using the same final-packet policy as direct encoding.
            self.durations.apply(
                &mut packet,
                endpoint.is_some() && self.decode_order.is_empty(),
            );
            packet.write_interleaved(output).map_err(error)?;
        }
        Ok(())
    }
}

/// Pull one packet per input so muxing long recordings stays interleaved and bounded.
/// Propagate demux errors: an incomplete audio track must never replace a playable capture.
struct RemuxInput {
    input: ffmpeg::format::context::Input,
    streams: BTreeMap<usize, (ffmpeg::Rational, usize)>,
    video_offset: Option<i64>,
    video_clock: Option<RemuxVideoClock>,
    next: Option<(i64, ffmpeg::Packet)>,
}

struct RemuxVideoClock {
    last_pts: i64,
    end: i64,
    remaining: i64,
    initial_composition_offset: Option<i64>,
    saw_last_picture: bool,
}

impl RemuxVideoClock {
    fn retime(&mut self, packet: &mut ffmpeg::Packet) -> Result<()> {
        let pts = packet.pts().ok_or_else(|| error("missing video PTS"))?;
        let dts = packet.dts().ok_or_else(|| error("missing video DTS"))?;
        if self.remaining <= 0 || pts < dts || pts > self.last_pts || self.last_pts >= self.end {
            return Err(error("unexpected upgraded video packet timing"));
        }
        let lead = *self.initial_composition_offset.get_or_insert(pts - dts);
        self.remaining -= 1;
        self.saw_last_picture |= pts == self.last_pts;

        // The MP4 media duration counts decode ticks from the first DTS. Reserve
        // one tick per remaining sample so the final DTS can fit the original span
        // even when a long hold moves the B-frame reorder delay past the endpoint.
        let latest_dts = self.last_pts - lead - self.remaining;
        if self.remaining == 0 {
            let dts = pts.min(latest_dts);
            packet.set_dts(Some(dts));
            packet.set_duration(self.end - lead - dts);
        } else {
            packet.set_dts(Some(dts.min(latest_dts)));
            // The muxer derives nonfinal sample durations from adjacent DTS.
            // Only the last picture needs to establish the presentation endpoint.
            packet.set_duration(if pts == self.last_pts {
                self.end - pts
            } else {
                1
            });
        }
        Ok(())
    }
}

impl RemuxInput {
    fn advance(
        &mut self,
        output: &ffmpeg::format::context::Output,
        video_start: (i64, ffmpeg::Rational),
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<()> {
        loop {
            if cancellation.is_some_and(|token| token.is_canceled()) {
                return Err(RecordingExportError::ExportCanceled);
            }
            let mut packet = ffmpeg::Packet::empty();
            match packet.read(&mut self.input) {
                Ok(()) => {}
                Err(ffmpeg::Error::Eof) => {
                    self.next = None;
                    return Ok(());
                }
                Err(cause) => return Err(error(cause)),
            }
            let Some(&(time_base, index)) = self.streams.get(&packet.stream()) else {
                continue;
            };
            let target_base = output
                .stream(index)
                .ok_or_else(|| error("missing mux track"))?
                .time_base();
            packet.rescale_ts(time_base, target_base);
            if index == 0 {
                let offset = *self.video_offset.get_or_insert_with(|| {
                    video_start.0.rescale(video_start.1, target_base) - packet.pts().unwrap_or(0)
                });
                packet.set_pts(packet.pts().map(|pts| pts + offset));
                packet.set_dts(packet.dts().map(|dts| dts + offset));
                if let Some(clock) = &mut self.video_clock {
                    clock.retime(&mut packet)?;
                }
            }
            packet.set_stream(index);
            packet.set_position(-1);
            let dts = packet
                .dts()
                .ok_or_else(|| error("missing mux packet DTS"))?;
            self.next = Some((dts.rescale(target_base, (1, 1_000_000)), packet));
            return Ok(());
        }
    }
}

pub(crate) fn remux(
    video: &Path,
    audio: Option<&Path>,
    destination: &Path,
    video_start: (i64, ffmpeg::Rational),
    video_end: (i64, ffmpeg::Rational),
    last_picture: Option<(i64, ffmpeg::Rational)>,
    cancellation: Option<&snow_core::cancellation::CancellationToken>,
) -> Result<()> {
    let mut inputs = vec![ffmpeg::format::input(video).map_err(error)?];
    if let Some(audio) = audio {
        inputs.push(ffmpeg::format::input(audio).map_err(error)?);
    }
    let mut output = ffmpeg::format::output(destination).map_err(error)?;
    let mut streams = Vec::new();
    let mut video_frame_count = 0;
    for (index, input) in inputs.iter_mut().enumerate() {
        let medium = if index == 0 {
            ffmpeg::media::Type::Video
        } else {
            ffmpeg::media::Type::Audio
        };
        let mut mapping = BTreeMap::new();
        for mut source in input.streams_mut() {
            if source.parameters().medium() != medium {
                // The MP4 demuxer can skip the original video payload while copying its audio.
                unsafe { (*source.as_mut_ptr()).discard = ffmpeg::ffi::AVDiscard::AVDISCARD_ALL };
                continue;
            }
            let mut target = output
                .add_stream(ffmpeg::encoder::find(ffmpeg::codec::Id::None))
                .map_err(error)?;
            target.set_parameters(source.parameters());
            if index == 0 && last_picture.is_some() {
                video_frame_count = source.frames();
                target.set_time_base(video_start.1);
            } else {
                target.set_time_base(source.time_base());
            }
            target.set_metadata(source.metadata().to_owned());
            unsafe {
                // These segments were encoded with a global HEVC header. Keep
                // their hvc1 sample entry through recovery and ordinary remux.
                if source.parameters().id() != ffmpeg::codec::Id::HEVC {
                    (*target.parameters().as_mut_ptr()).codec_tag = 0;
                }
                (*target.as_mut_ptr()).disposition = source.disposition().bits();
            }
            mapping.insert(source.index(), (source.time_base(), target.index()));
        }
        if mapping.is_empty() {
            return Err(error("missing staged track"));
        }
        streams.push(mapping);
    }
    let mut options = ffmpeg::Dictionary::new();
    let mut metadata = ffmpeg::Dictionary::new();
    for key in [
        CANVAS_METADATA,
        crate::presets::METADATA_KEY,
        crate::presets::EXPORT_PRESET_KEY,
        crate::presets::EXPORT_BASE_KEY,
    ] {
        if let Some(value) = inputs[0].metadata().get(key) {
            metadata.set(key, value);
        }
    }
    if let Some(audio) = inputs.get(1)
        && let Some(rates) = audio.metadata().get(crate::codec::AUDIO_BITRATES_METADATA)
    {
        metadata.set(crate::codec::AUDIO_BITRATES_METADATA, rates);
    }
    if metadata.iter().next().is_some() {
        output.set_metadata(metadata);
        options.set("movflags", "use_metadata_tags");
    }
    output.write_header_with(options).map_err(error)?;
    let mut readers = inputs
        .into_iter()
        .zip(streams)
        .map(|(input, streams)| RemuxInput {
            input,
            streams,
            video_offset: None,
            video_clock: None,
            next: None,
        })
        .collect::<Vec<_>>();
    let video_time_base = output
        .stream(0)
        .ok_or_else(|| error("missing video track"))?
        .time_base();
    let end = video_end.0.rescale(video_end.1, video_time_base);
    readers[0].video_clock = last_picture.map(|(pts, base)| RemuxVideoClock {
        last_pts: pts.rescale(base, video_time_base),
        end,
        remaining: video_frame_count,
        initial_composition_offset: None,
        saw_last_picture: false,
    });
    for reader in &mut readers {
        reader.advance(&output, video_start, cancellation)?;
    }
    let mut video_packets = last_picture.is_none().then(RemuxVideoPackets::default);
    while let Some(reader) = readers
        .iter_mut()
        .filter(|r| r.next.is_some())
        .min_by_key(|r| r.next.as_ref().map(|p| p.0))
    {
        let (_, packet) = reader.next.take().expect("selected a pending packet");
        let video = packet.stream() == 0;
        if video && let Some(packets) = &mut video_packets {
            packets.push(packet, &mut output)?;
        } else {
            packet.write_interleaved(&mut output).map_err(error)?;
        }
        reader.advance(&output, video_start, cancellation)?;
        if video
            && reader.next.is_none()
            && let Some(packets) = &mut video_packets
        {
            packets.write_ready(&mut output, i64::MAX, Some(end))?;
        }
    }
    if readers[0]
        .video_clock
        .as_ref()
        .is_some_and(|clock| clock.remaining != 0 || !clock.saw_last_picture)
    {
        return Err(error("upgraded video is missing frames"));
    }
    output.write_trailer().map_err(error)
}

/// Decoding only happens after recovery, with one software decoder per segment.
/// Pending-frame durations hold the last decoded image over the transition gap.
fn normalize(
    segments: &[Segment],
    capture: &StreamingEncoderBuilder,
    path: &Path,
    endpoint: i64,
    duration_ms: Option<u64>,
) -> Result<u64> {
    let config = &capture.config;
    // Decoded pictures are already padded. Submit them as coded frames while
    // retaining the capture's logical canvas in the normalized file.
    let mut output = capture
        .clone()
        .video_only(path.to_owned())
        .offline_output()
        .software_only()
        .create()?;
    let mut last_pts = None;
    let mut pixels = RasterBuffer::new();
    for segment in segments {
        // A failed probe/first submission can leave only an empty MP4 header.
        // It has no image to recover, and must not prevent decoding later segments.
        if segment.packets == 0 {
            continue;
        }
        let mut input = ffmpeg::format::input(&segment.path).map_err(error)?;
        let stream = input
            .streams()
            .best(ffmpeg::media::Type::Video)
            .ok_or_else(|| error("segment has no video track"))?;
        let index = stream.index();
        let time_base = stream.time_base();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())
            .map_err(error)?
            .decoder()
            .video()
            .map_err(error)?;
        let mut scaler = crate::decoder::SdrScaler::new(1)?;
        let mut rgba = ffmpeg::frame::Video::empty();
        let mut offset = None;
        let mut receive = |decoder: &mut ffmpeg::decoder::Video| -> Result<()> {
            let mut decoded = ffmpeg::frame::Video::empty();
            loop {
                match decoder.receive_frame(&mut decoded) {
                    Ok(()) => {}
                    Err(cause)
                        if crate::ffmpeg_util::is_eagain(&cause) || cause == ffmpeg::Error::Eof =>
                    {
                        break;
                    }
                    Err(cause) => return Err(error(cause)),
                }
                let pts = decoded
                    .timestamp()
                    .or(decoded.pts())
                    .ok_or_else(|| error("decoded frame has no timestamp"))?
                    .rescale(time_base, (1, config.fps as i32));
                let offset = *offset.get_or_insert(segment.start - pts);
                let pts = pts + offset;
                if pts < 0 || pts >= endpoint || last_pts.is_some_and(|last| pts <= last) {
                    continue;
                }
                scaler.convert(
                    &decoded,
                    &mut rgba,
                    (config.width, config.height),
                    ffmpeg::software::scaling::Flags::BICUBIC,
                )?;
                let row_bytes = config.width as usize * 4;
                pixels.clear();
                for row in 0..config.height as usize {
                    pixels.extend_from_slice(
                        &rgba.data(0)[row * rgba.stride(0)..row * rgba.stride(0) + row_bytes],
                    );
                }
                if last_pts.is_none() && pts > 0 {
                    output.push_coded_rgba_frame_at_pts(0, pixels.clone())?;
                }
                pixels =
                    output.push_coded_rgba_frame_at_pts(pts as u64, std::mem::take(&mut pixels))?;
                last_pts = Some(pts);
            }
            Ok(())
        };
        for (stream, packet) in input.packets() {
            if stream.index() != index {
                continue;
            }
            match decoder.send_packet(&packet) {
                Err(cause) if crate::ffmpeg_util::is_eagain(&cause) => {
                    receive(&mut decoder)?;
                    decoder.send_packet(&packet).map_err(error)?;
                }
                Err(cause) => return Err(error(cause)),
                Ok(()) => {}
            }
            receive(&mut decoder)?;
        }
        decoder.send_eof().map_err(error)?;
        receive(&mut decoder)?;
    }
    if last_pts.is_none() {
        return Err(error("no decodable video remains"));
    }
    Ok(if let Some(ms) = duration_ms {
        output.finish_at_duration_ms(ms)?
    } else {
        output.finish_at_pts(endpoint as u64)?
    }
    .encoded_frames)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn config(path: PathBuf) -> StreamingEncoderConfig {
        StreamingEncoderConfig {
            loop_animated_images: true,
            output_path: path,
            format: ExportFormat::Mp4,
            width: 32,
            height: 32,
            fps: 10,
            codec: VideoCodec::H264,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            video: VideoEncodeConfig {
                quality: 80,
                speed: snow_recording_model::VideoEncodingSpeed::VeryFast,
            },
            encode_threads: 1,
            audio: vec![StreamingAudioConfig {
                sample_rate_hz: 48_000,
                channels: 2,
                bitrate_kbps: 128,
                ..Default::default()
            }],
        }
    }

    #[test]
    fn static_source_admission_establishes_an_image_before_stop_failure() -> anyhow::Result<()> {
        let directory = tempfile::tempdir()?;
        let path = directory.path().join("static-source.mp4");
        let mut settings = config(path.clone());
        settings.audio.clear();
        let mut encoder = StreamingEncoder::builder(settings)
            .recoverable()
            .software_only()
            .create()?;
        let pixels: RasterBuffer = [80, 80, 80, 255].repeat(32 * 32).into();
        assert!(encoder.needs_video_frame(false));
        encoder.push_raster_rgba_frame_at_pts(0, pixels.clone())?;
        assert!(encoder.pending.is_some());
        assert_eq!(encoder.report.video_packets, 0);
        assert!(encoder.needs_video_frame(false));

        // No source changes occur. The production admission gate must still
        // drive the pending image through the real codec to a durable packet.
        let mut pts = 1;
        while pts < 32 && encoder.needs_video_frame(false) {
            encoder.push_raster_rgba_frame_at_pts(pts, pixels.clone())?;
            pts += 1;
        }
        assert!(!encoder.needs_video_frame(false));
        assert!(encoder.needs_video_frame(true));
        assert!(encoder.report.video_packets > 0);
        let endpoint = pts + 100;
        encoder.inject_gpu_failure(GpuFailureStage::Stop);
        let report = encoder.finish_at_pts(endpoint)?;
        assert_eq!(report.recovery_count, 1);
        assert!(report.abandoned_frames > 0);

        let mut input = ffmpeg::format::input(&path)?;
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let time_base = stream.time_base();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())?
            .decoder()
            .video()?;
        let mut scaler = None;
        let mut decoded_count = 0;
        let mut receive = |decoder: &mut ffmpeg::decoder::Video| -> anyhow::Result<()> {
            let mut decoded = ffmpeg::frame::Video::empty();
            while decoder.receive_frame(&mut decoded).is_ok() {
                if decoded_count == 0 {
                    assert_eq!(
                        decoded
                            .timestamp()
                            .or(decoded.pts())
                            .unwrap()
                            .rescale(time_base, (1, 10)),
                        0
                    );
                }
                if scaler.is_none() {
                    scaler = Some(ffmpeg::software::scaling::Context::get(
                        decoded.format(),
                        decoded.width(),
                        decoded.height(),
                        ffmpeg::format::Pixel::RGBA,
                        32,
                        32,
                        ffmpeg::software::scaling::flag::Flags::BILINEAR,
                    )?);
                }
                let mut rgba = ffmpeg::frame::Video::empty();
                scaler.as_mut().unwrap().run(&decoded, &mut rgba)?;
                for row in 0..32 {
                    let bytes = &rgba.data(0)[row * rgba.stride(0)..row * rgba.stride(0) + 128];
                    for pixel in bytes.chunks_exact(4) {
                        assert!(pixel[..3].iter().all(|value| value.abs_diff(80) <= 3));
                    }
                }
                decoded_count += 1;
            }
            Ok(())
        };
        let mut end = 0;
        for (stream, packet) in input.packets() {
            if stream.index() == index {
                end = end
                    .max((packet.pts().unwrap() + packet.duration()).rescale(time_base, (1, 10)));
                decoder.send_packet(&packet)?;
                receive(&mut decoder)?;
            }
        }
        decoder.send_eof()?;
        receive(&mut decoder)?;
        assert_eq!(decoded_count, report.encoded_frames);
        assert!(decoded_count > 0);
        assert_eq!(end, endpoint as i64);
        Ok(())
    }

    #[test]
    fn nonrecoverable_encoder_can_hold_an_unchanged_pending_image() -> anyhow::Result<()> {
        let directory = tempfile::tempdir()?;
        let mut settings = config(directory.path().join("ordinary-source.mp4"));
        settings.audio.clear();
        let mut encoder = StreamingEncoder::builder(settings)
            .software_only()
            .create()?;
        assert!(!encoder.needs_video_frame(false));
        assert!(encoder.needs_video_frame(true));
        encoder.push_raster_rgba_frame_at_pts(0, [80, 80, 80, 255].repeat(32 * 32).into())?;
        assert!(encoder.pending.is_some());
        assert_eq!(encoder.report.video_packets, 0);
        assert!(!encoder.needs_video_frame(false));
        encoder.finish_at_pts(100)?;
        Ok(())
    }

    #[test]
    fn padded_capture_keeps_canvas_through_remux_and_device_loss() -> anyhow::Result<()> {
        let directory = tempfile::tempdir()?;
        for recovered in [false, true] {
            for codec in [VideoCodec::H264, VideoCodec::H265] {
                let path = directory.path().join(format!("{codec:?}-{recovered}.mp4"));
                let mut settings = config(path.clone());
                settings.codec = codec;
                settings.audio.clear();
                (settings.width, settings.height) = (33, 13);
                let mut encoder = StreamingEncoder::builder(settings.clone())
                    .pad_animation_canvas()
                    .software_fallback_threads(2)
                    .recoverable()
                    .playback_source()
                    .create()?;
                for pts in 0..10 {
                    if recovered && pts == 5 {
                        encoder.recover_to_software("injected device loss")?;
                        assert_eq!(encoder.report.effective_encode_threads, 2);
                    }
                    encoder.push_rgba_frame_at_pts(pts, &[pts as u8 * 20; 33 * 13 * 4])?;
                }
                let report = encoder.finish_at_pts(10)?;
                assert_eq!(report.recovery_count, u32::from(recovered));
                let original = report.playback_source.unwrap().original;
                let source = crate::clip::ClipSource::open_capture(settings, &original)?;
                assert_eq!(source.canvas(), (33, 13));
                assert_eq!(source.config.width, 34);
                assert_eq!(
                    source.config.height,
                    if codec == VideoCodec::H264 { 14 } else { 16 }
                );
            }
        }
        Ok(())
    }

    #[test]
    fn recovery_keeps_capture_quality_and_encoding_speed() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("source.mp4");
        let mut settings = config(path.clone());
        settings.audio.clear();
        settings.video.speed = snow_recording_model::VideoEncodingSpeed::Slow;
        settings.video.quality = reencode_source_quality(settings.video.quality);
        let source_video = settings.video;
        let mut encoder = StreamingEncoder::builder(settings)
            .playback_source()
            .recoverable()
            .software_only()
            .create()
            .unwrap();
        for recovered in [false, true] {
            let state = encoder.recovery.as_ref().unwrap();
            assert_eq!(state.capture.config.video, source_video);
            assert!(
                encoder
                    .applied_preset
                    .as_ref()
                    .unwrap()
                    .matches_tier(source_video.speed)
            );
            assert_eq!(state.recovered, recovered);
            for pts in 0..8 {
                encoder
                    .push_raster_rgba_frame_at_pts(
                        pts + u64::from(recovered) * 10,
                        vec![pts as u8 * 20; 32 * 32 * 4].into(),
                    )
                    .unwrap();
            }
            if !recovered {
                encoder.recover_to_software("injected device loss").unwrap();
            }
        }
        let report = encoder.finish_at_pts(20).unwrap();
        assert_eq!(report.recovery_count, 1);
        let capture = report.playback_source.unwrap();
        assert_eq!(capture.path, path);
        capture.original.open_verified(&path).unwrap();
    }

    #[test]
    #[cfg(windows)]
    #[ignore = "requires offscreen VideoProcessor and a native H.264 encoder"]
    fn hardware_static_image_survives_failure_without_a_successor() -> anyhow::Result<()> {
        hardware_static_image_recovery(VideoCodec::H264)
    }

    #[test]
    #[cfg(windows)]
    #[ignore = "requires offscreen D3D11 video processing and a native HEVC encoder"]
    fn hevc_hardware_static_image_survives_failure_without_a_successor() -> anyhow::Result<()> {
        hardware_static_image_recovery(VideoCodec::H265)
    }

    #[cfg(windows)]
    fn hardware_static_image_recovery(codec: VideoCodec) -> anyhow::Result<()> {
        use snow_d3d11::{Rect, SharedDevice, VideoLayer, VideoProcessor};
        use windows::Win32::Graphics::Direct3D11::*;
        use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_B8G8R8A8_UNORM;
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;

        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }?;
        let adapter = unsafe { factory.EnumAdapters1(0) }?.cast()?;
        let device = SharedDevice::create(&adapter)?;
        // 360 rows exercises HEVC QSV's 32-row surface alignment and crop.
        let size = (640, 360);
        let processor = VideoProcessor::new(device.clone(), size, size, 30)?;
        let texture = device.texture(
            size.0,
            size.1,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
        )?;
        {
            let _lock = device.lock();
            let mut view = None;
            unsafe {
                device
                    .device()
                    .CreateRenderTargetView(texture.raw(), None, Some(&mut view))?;
                device
                    .context()
                    .ClearRenderTargetView(view.as_ref().unwrap(), &[0.2, 0.4, 0.6, 1.0]);
            }
        }
        let layer = VideoLayer {
            texture,
            source: Rect::full(size),
            destination: Rect::full(size),
            rotation: 0,
            alpha: false,
        };
        let directory = tempfile::tempdir()?;
        let path = directory.path().join("static.mp4");
        let mut settings = config(path.clone());
        settings.codec = codec;
        settings.width = size.0;
        settings.height = size.1;
        settings.fps = 30;
        settings.audio.clear();
        settings.execution_mode = ExportExecutionMode::HardwarePreferred;
        let mut encoder = StreamingEncoder::builder(settings)
            .gpu_input(crate::gpu::GpuInputConfig { device })
            .recoverable()
            .create()?;
        assert!(encoder.needs_video_frame(false));
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
        let mut pts = 0;
        while encoder.needs_video_frame(false) {
            anyhow::ensure!(
                std::time::Instant::now() < deadline,
                "no recoverable initial GPU packet"
            );
            encoder.poll_gpu_packets()?;
            if !encoder.needs_video_frame(false) {
                break;
            }
            if let Some(surface) = encoder.allocate_gpu_frame()? {
                processor.blit(
                    std::slice::from_ref(&layer),
                    &surface.texture()?,
                    surface.slice(),
                )?;
                encoder.push_gpu_frame_at_pts(pts, surface)?;
                pts += 1;
            }
            std::thread::sleep(std::time::Duration::from_millis(34));
        }
        // No desktop changes, successor capture, or successful hardware flush.
        // The initial encoded image must cover the entire remaining interval.
        let endpoint = pts + 30;
        let outstanding = encoder
            .hardware_frames
            .as_ref()
            .unwrap()
            .outstanding_tracker();
        encoder.inject_gpu_failure(GpuFailureStage::Stop);
        let report = encoder.finish_at_pts(endpoint)?;
        assert_eq!(
            outstanding.load(std::sync::atomic::Ordering::Acquire),
            0,
            "closing a failed hardware encoder must release its surface references"
        );
        assert_eq!(report.recovery_count, 1);
        assert_eq!(
            report.video_encoder,
            crate::codec::exact_mp4_encoder(codec).0
        );
        let mut media = ffmpeg::format::input(&path)?;
        let stream = media.streams().best(ffmpeg::media::Type::Video).unwrap();
        let base = stream.time_base();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())?
            .decoder()
            .video()?;
        let mut decoded = 0;
        let mut end = 0;
        for (_, packet) in media.packets() {
            end = (packet.pts().unwrap() + packet.duration()).rescale(base, (1, 30));
            decoder.send_packet(&packet)?;
            while decoder
                .receive_frame(&mut ffmpeg::frame::Video::empty())
                .is_ok()
            {
                decoded += 1;
            }
        }
        decoder.send_eof()?;
        while decoder
            .receive_frame(&mut ffmpeg::frame::Video::empty())
            .is_ok()
        {
            decoded += 1;
        }
        assert!(decoded > 0);
        assert_eq!(end, endpoint as i64);
        Ok(())
    }

    #[test]
    fn failure_preservation_keeps_all_owned_segments_after_drop() {
        for recovered in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("source.mp4");
            let mut settings = config(path.clone());
            settings.audio.clear();
            let mut encoder = StreamingEncoder::builder(settings)
                .recoverable()
                .software_only()
                .create()
                .unwrap();
            encoder.retain_failed_output();
            // Exercise the real capture preset, including its lookahead. Only packets
            // already emitted by the failed encoder can survive a device loss.
            for pts in 0..64 {
                encoder
                    .push_raster_rgba_frame_at_pts(pts, vec![50; 32 * 32 * 4].into())
                    .unwrap();
            }
            if recovered {
                encoder.recover_to_software("injected device loss").unwrap();
                for pts in 64..128 {
                    encoder
                        .push_raster_rgba_frame_at_pts(pts, vec![150; 32 * 32 * 4].into())
                        .unwrap();
                }
            }
            let failure = encoder
                .preserve_failure("stop-time input write failed")
                .unwrap();
            let state = encoder.recovery.as_ref().unwrap();
            let retained = state.directory.clone();
            let segments: Vec<_> = state
                .segments
                .iter()
                .map(|segment| (segment.path.clone(), segment.start, segment.packets))
                .collect();
            assert_eq!(segments.len(), if recovered { 2 } else { 1 });
            drop(encoder);
            assert!(
                failure
                    .to_string()
                    .contains(&retained.display().to_string())
            );
            assert!(!path.exists());
            let manifest = fs::read_to_string(retained.join("timeline.txt")).unwrap();
            for (path, start, packets) in segments {
                assert!(packets > 0);
                assert!(
                    manifest.contains(&format!("video\t{start}\t{packets}\t{}", path.display()))
                );
                assert_eq!(
                    super::super::tests::decoded_video_frame_count(&path),
                    (packets as usize, 32, 32)
                );
            }
        }
    }

    #[test]
    fn failure_preservation_records_exact_capture_boundary_for_all_segments() {
        for recovered in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("source.mp4");
            let mut settings = config(path);
            settings.audio.clear();
            let mut encoder = StreamingEncoder::builder(settings)
                .recoverable()
                .software_only()
                .create()
                .unwrap();
            for pts in 0..8 {
                encoder
                    .push_raster_rgba_frame_at_pts(pts, vec![80; 32 * 32 * 4].into())
                    .unwrap();
            }
            if recovered {
                encoder.recover_to_software("injected device loss").unwrap();
                for pts in 8..16 {
                    encoder
                        .push_raster_rgba_frame_at_pts(pts, vec![160; 32 * 32 * 4].into())
                        .unwrap();
                }
            }
            let message = encoder
                .preserve_failure_at_duration(
                    "input sink failed",
                    std::time::Duration::from_millis(10_037),
                )
                .unwrap()
                .to_string();
            drop(encoder);
            let retained = PathBuf::from(
                message
                    .split("recoverable media is retained in ")
                    .nth(1)
                    .unwrap(),
            );
            let manifest = fs::read_to_string(retained.join("timeline.txt")).unwrap();
            assert!(
                manifest.lines().any(|line| line == "endpoint=101"),
                "{manifest}"
            );
            assert!(
                manifest.lines().any(|line| line == "duration_us=10037000"),
                "{manifest}"
            );
            assert_eq!(
                manifest
                    .lines()
                    .filter(|line| line.starts_with("video\t"))
                    .count(),
                if recovered { 2 } else { 1 }
            );
        }
    }

    #[test]
    fn failure_preservation_policy_still_discards_canceled_segments() {
        for recovered in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("source.mp4");
            let mut settings = config(path.clone());
            settings.audio.clear();
            let mut encoder = StreamingEncoder::builder(settings)
                .recoverable()
                .software_only()
                .create()
                .unwrap();
            for pts in 0..8 {
                encoder
                    .push_raster_rgba_frame_at_pts(pts, vec![50; 32 * 32 * 4].into())
                    .unwrap();
            }
            if recovered {
                encoder.recover_to_software("injected device loss").unwrap();
                encoder
                    .push_raster_rgba_frame_at_pts(8, vec![150; 32 * 32 * 4].into())
                    .unwrap();
            }
            encoder.retain_failed_output();
            let cancellation = snow_core::cancellation::CancellationToken::default();
            cancellation.cancel();
            assert!(matches!(
                encoder.finish_at_pts_cancelable(10, &cancellation),
                Err(RecordingExportError::ExportCanceled)
            ));
            assert!(!path.exists());
            assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
        }
    }

    #[test]
    fn live_failure_preserves_emitted_media_and_manifest() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("unpublished.mp4");
        let mut encoder = StreamingEncoder::builder(config(path.clone()))
            .recoverable()
            .create()
            .unwrap();
        // Run past software lookahead so this failure exercises retained media,
        // independently of the selected preset's initial buffering delay.
        for pts in 0..48 {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![50; 32 * 32 * 4].into())
                .unwrap();
        }
        let emitted = encoder.report.video_packets;
        assert!(emitted > 0);
        encoder.push_audio_pcm_i16(0, &vec![300; 19_200]).unwrap();
        let failure = encoder
            .preserve_failure("CPU capture could not reopen")
            .unwrap();
        let retained = encoder.recovery.as_ref().unwrap().directory.clone();
        drop(encoder);
        assert!(
            failure
                .to_string()
                .contains("recoverable media is retained")
        );
        assert!(!path.exists());
        let manifest = fs::read_to_string(retained.join("timeline.txt")).unwrap();
        assert!(manifest.contains(&format!("video\t0\t{emitted}\t")));
        assert!(manifest.contains("audio\t"));
        assert!(
            ffmpeg::format::input(&retained.join("audio.mp4"))
                .unwrap()
                .packets()
                .next()
                .is_some()
        );
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn srgb_recovery_preserves_transfer_through_normalization() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("recovered.mp4");
        let mut settings = config(path.clone());
        settings.audio.clear();
        let mut encoder = StreamingEncoder::builder(settings)
            .srgb_input()
            .recoverable()
            .software_only()
            .create()
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[128; 32 * 32 * 4])
            .unwrap();
        encoder.recover_to_software("simulated failure").unwrap();
        encoder
            .push_rgba_frame_at_pts(1, &[64; 32 * 32 * 4])
            .unwrap();
        assert_eq!(encoder.finish_at_pts(2).unwrap().recovery_count, 1);
        let media = ffmpeg::format::input(&path).unwrap();
        let video = media.streams().best(ffmpeg::media::Type::Video).unwrap();
        assert_eq!(
            unsafe { (*video.parameters().as_ptr()).color_trc },
            ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_IEC61966_2_1
        );
    }

    #[test]
    fn recovery_before_first_packet_skips_empty_segment_and_fills_initial_gap() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("early.mp4");
        let mut settings = config(path.clone());
        settings.audio.clear();
        let mut encoder = StreamingEncoder::builder(settings)
            .recoverable()
            .create()
            .unwrap();
        encoder
            .push_raster_rgba_frame_at_pts(0, vec![50; 32 * 32 * 4].into())
            .unwrap();
        encoder
            .recover_to_software("failure before first packet")
            .unwrap();
        encoder
            .push_raster_rgba_frame_at_pts(5, vec![200; 32 * 32 * 4].into())
            .unwrap();
        let report = encoder.finish_at_pts(10).unwrap();
        assert_eq!(report.abandoned_frames, 1);
        assert_eq!(report.encoded_frames, 2);
        let mut media = ffmpeg::format::input(&path).unwrap();
        let points: Vec<_> = media
            .packets()
            .map(|(stream, packet)| {
                (
                    packet.pts().unwrap().rescale(stream.time_base(), (1, 10)),
                    packet.duration().rescale(stream.time_base(), (1, 10)),
                )
            })
            .collect();
        assert_eq!(points, [(0, 5), (5, 5)]);
    }

    #[test]
    fn healthy_remux_preserves_nonzero_first_pts_and_endpoint() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("late.mp4");
        let mut settings = config(path.clone());
        settings.audio.clear();
        let mut encoder = StreamingEncoder::builder(settings)
            .recoverable()
            .create()
            .unwrap();
        for pts in [3, 7] {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![50; 32 * 32 * 4].into())
                .unwrap();
        }
        let report = encoder.finish_at_pts(10).unwrap();
        assert_eq!(report.abandoned_frames, 0);
        let mut media = ffmpeg::format::input(&path).unwrap();
        let points: Vec<_> = media
            .packets()
            .map(|(stream, packet)| {
                (
                    packet.pts().unwrap().rescale(stream.time_base(), (1, 10)),
                    packet.duration().rescale(stream.time_base(), (1, 10)),
                )
            })
            .collect();
        assert_eq!(points, [(3, 4), (7, 3)]);
    }

    #[test]
    fn remux_preserves_variable_holds_with_and_without_recovery() {
        use snow_recording_model::VideoEncodingSpeed;

        let directory = tempfile::tempdir().unwrap();
        for recover in [false, true] {
            for speed in [VideoEncodingSpeed::VeryFast, VideoEncodingSpeed::UltraFast] {
                for count in [4, 17] {
                    for hold in [0, count / 2, count - 1] {
                        let case = format!("{recover}-{speed:?}-{count}-{hold}");
                        let path = directory.path().join(format!("{case}.mp4"));
                        let mut settings = config(path.clone());
                        settings.width = 64;
                        settings.height = 64;
                        settings.encode_threads = 2;
                        settings.video.speed = speed;
                        settings.audio.clear();
                        let mut encoder = StreamingEncoder::builder(settings)
                            .recoverable()
                            .create()
                            .unwrap();
                        if recover {
                            encoder.recover_to_software("injected device loss").unwrap();
                        }
                        let mut expected = Vec::new();
                        let mut endpoint = 0;
                        for index in 0..count {
                            expected.push(endpoint as i64);
                            // Similar images retain B-frames even across a long hold.
                            let mut pixels = vec![80; 64 * 64 * 4];
                            for pixel in pixels.chunks_exact_mut(4).skip(index).take(64) {
                                pixel.copy_from_slice(&[180, 180, 180, 255]);
                            }
                            encoder.push_rgba_frame_at_pts(endpoint, &pixels).unwrap();
                            endpoint += if index == hold { 100 } else { 1 };
                        }
                        let report = encoder.finish_at_pts(endpoint).unwrap();
                        assert_eq!(report.encoded_frames, count as u64, "{case}");
                        assert_eq!(report.recovery_count, u32::from(recover), "{case}");

                        let mut input = ffmpeg::format::input(&path).unwrap();
                        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
                        let base = stream.time_base();
                        assert_eq!(
                            stream.duration().rescale(base, (1, 10)),
                            endpoint as i64,
                            "track endpoint: {case}"
                        );
                        assert_eq!(
                            input.duration().rescale((1, 1_000_000), (1, 10)),
                            endpoint as i64,
                            "movie endpoint: {case}"
                        );
                        let mut decoder =
                            ffmpeg::codec::context::Context::from_parameters(stream.parameters())
                                .unwrap()
                                .decoder()
                                .video()
                                .unwrap();
                        let mut decoded = Vec::new();
                        let mut receive = |decoder: &mut ffmpeg::decoder::Video| {
                            let mut frame = ffmpeg::frame::Video::empty();
                            while decoder.receive_frame(&mut frame).is_ok() {
                                decoded.push(frame.pts().unwrap().rescale(base, (1, 10)));
                            }
                        };
                        let mut pts = Vec::new();
                        let mut last_dts = None;
                        for (_, packet) in input.packets() {
                            let dts = packet.dts().unwrap();
                            assert!(last_dts.is_none_or(|previous| dts > previous), "{case}");
                            assert!(dts <= packet.pts().unwrap(), "{case}");
                            last_dts = Some(dts);
                            pts.push(packet.pts().unwrap());
                            decoder.send_packet(&packet).unwrap();
                            receive(&mut decoder);
                        }
                        decoder.send_eof().unwrap();
                        receive(&mut decoder);
                        assert_eq!(decoded, expected, "decoded presentation timeline: {case}");
                        if speed == VideoEncodingSpeed::VeryFast {
                            assert!(
                                pts.windows(2).any(|pair| pair[0] > pair[1]),
                                "fixture must exercise B-frame reordering: {case}"
                            );
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn hevc_recovery_preserves_codec_audio_duration_and_sample_entry() {
        use ffmpeg::Rescale;
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("hevc-recovery.mp4");
        let mut settings = config(path.clone());
        settings.codec = VideoCodec::H265;
        settings.width = 64;
        settings.height = 64;
        settings.video.speed = snow_recording_model::VideoEncodingSpeed::UltraFast;
        let mut encoder = StreamingEncoder::builder(settings)
            .recoverable()
            .create()
            .unwrap();
        for pts in 0..48 {
            encoder
                .push_rgba_frame_at_pts(pts, &vec![40 + pts as u8; 64 * 64 * 4])
                .unwrap();
        }
        assert!(encoder.report.video_packets > 0);
        encoder
            .push_audio_pcm_i16(0, &vec![300; 48_000 * 2 * 5])
            .unwrap();
        encoder
            .recover_to_software("injected HEVC device loss")
            .unwrap();
        assert_eq!(encoder.opened_video_encoder(), ("libx265", false));
        for pts in [50, 52, 54] {
            encoder
                .push_rgba_frame_at_pts(pts, &vec![160; 64 * 64 * 4])
                .unwrap();
        }
        encoder
            .push_audio_pcm_i16(5000, &vec![300; 48_000 * 2])
            .unwrap();
        let report = encoder.finish_at_pts(60).unwrap();
        assert_eq!(report.recovery_count, 1);
        assert_eq!(report.video_encoder, "libx265");
        assert!(report.hardware_fallback && !report.used_hardware_video_encoder);
        let mut media = ffmpeg::format::input(&path).unwrap();
        assert_eq!(media.nb_streams(), 2);
        let stream = media.streams().best(ffmpeg::media::Type::Video).unwrap();
        assert_eq!(stream.parameters().id(), ffmpeg::codec::Id::HEVC);
        assert_eq!(
            unsafe { (*stream.parameters().as_ptr()).codec_tag },
            u32::from_le_bytes(*b"hvc1")
        );
        assert_eq!(stream.duration().rescale(stream.time_base(), (1, 10)), 60);
        let index = stream.index();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())
            .unwrap()
            .decoder()
            .video()
            .unwrap();
        let mut decoded = 0;
        let mut audio_pts = Vec::new();
        for (stream, packet) in media.packets() {
            if stream.index() == index {
                decoder.send_packet(&packet).unwrap();
                while decoder
                    .receive_frame(&mut ffmpeg::frame::Video::empty())
                    .is_ok()
                {
                    decoded += 1;
                }
            } else {
                audio_pts.push(packet.pts().unwrap());
            }
        }
        decoder.send_eof().unwrap();
        while decoder
            .receive_frame(&mut ffmpeg::frame::Video::empty())
            .is_ok()
        {
            decoded += 1;
        }
        assert_eq!(decoded, report.encoded_frames);
        assert!(decoded > 3);
        assert!(audio_pts.len() > 200);
        assert!(audio_pts.windows(2).all(|pair| pair[1] - pair[0] == 1024));
        drop(media);
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 1);
    }

    #[test]
    fn recovery_retains_video_timeline_and_one_continuous_audio_track() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("recovered.mp4");
        let mut settings = config(path.clone());
        // This offscreen fixture substitutes software for the failed GPU codec.
        // Match the GPU's no-lookahead/no-B-frame behavior before device loss.
        settings.video.speed = snow_recording_model::VideoEncodingSpeed::UltraFast;
        let mut encoder = StreamingEncoder::builder(settings)
            .recoverable()
            .create()
            .unwrap();
        for pts in [0, 2, 4] {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![50; 32 * 32 * 4].into())
                .unwrap();
        }
        encoder.push_audio_pcm_i16(0, &vec![300; 48_000]).unwrap();
        encoder.recover_to_software("injected device loss").unwrap();
        assert!(encoder.recover_to_software("second loss").is_err());
        for pts in [8, 10] {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![200; 32 * 32 * 4].into())
                .unwrap();
        }
        encoder.push_audio_pcm_i16(500, &vec![300; 67_200]).unwrap();
        let report = encoder.finish_at_pts(12).unwrap();
        assert_eq!(report.recovery_count, 1);
        // The fixture retains one frame in x264 and one deferred duration frame.
        assert_eq!(report.abandoned_frames, 2);
        assert_eq!(report.audio_encoder.as_deref(), Some("aac"));
        let mut media = ffmpeg::format::input(&path).unwrap();
        assert_eq!(media.nb_streams(), 2);
        let stream = media.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let base = stream.time_base();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())
            .unwrap()
            .decoder()
            .video()
            .unwrap();
        let mut points = Vec::new();
        let mut audio_pts = Vec::new();
        let mut decoded = 0;
        for (stream, packet) in media.packets() {
            if stream.index() == index {
                points.push((
                    packet.pts().unwrap().rescale(base, (1, 10)),
                    packet.duration().rescale(base, (1, 10)),
                ));
                decoder.send_packet(&packet).unwrap();
                while decoder
                    .receive_frame(&mut ffmpeg::frame::Video::empty())
                    .is_ok()
                {
                    decoded += 1;
                }
            } else {
                audio_pts.push(packet.pts().unwrap());
            }
        }
        decoder.send_eof().unwrap();
        while decoder
            .receive_frame(&mut ffmpeg::frame::Video::empty())
            .is_ok()
        {
            decoded += 1;
        }
        assert_eq!(points, [(0, 8), (8, 2), (10, 2)]);
        assert_eq!(decoded, 3);
        assert!(audio_pts.len() > 50);
        assert!(audio_pts.windows(2).all(|pair| pair[1] - pair[0] == 1024));
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 1);
    }

    #[test]
    fn cancellation_removes_session_resources_and_publication_failure_preserves_them() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("existing.mp4");
        let make = || {
            StreamingEncoder::builder(config(path.clone()))
                .recoverable()
                .create()
                .unwrap()
        };
        drop(make());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
        let mut encoder = make();
        encoder
            .push_raster_rgba_frame_at_pts(0, vec![50; 32 * 32 * 4].into())
            .unwrap();
        fs::write(&path, b"existing file").unwrap();
        let failure = encoder.finish_at_pts(2).unwrap_err().to_string();
        assert!(
            failure.contains("recoverable media is retained"),
            "{failure}"
        );
        assert_eq!(fs::read(&path).unwrap(), b"existing file");
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 2);
    }
}
