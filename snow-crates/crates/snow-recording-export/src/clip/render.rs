//! Execute a prepared clip export. Media-specific encoders own the frame and audio buffers.
use super::options::ClipExportAction;
use super::{
    ClipExportArtifact, ClipExportOutcome, ClipExportPlan, VideoReader, check_cancel, media_error,
};
use crate::error::{RecordingExportError as Error, Result};
use crate::presets::{AppliedPreset, SourceVideoEncoding};
use crate::{
    ExportResult, ExportRuntimeReport, ExportStage, StreamingEncoder, StreamingEncoderConfig,
    StreamingEncoderReport,
};
use ffmpeg::{Rescale, Rounding};
use ffmpeg_next as ffmpeg;
use snow_core::cancellation::CancellationToken;
use snow_memory::RasterBuffer;
use snow_recording_model::{PlaybackSpeed, VideoEncodingSpeed};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Instant;

struct OriginalVideoTiming {
    start: i64,
    end: i64,
    last_pts: i64,
    time_base: ffmpeg::Rational,
}

impl OriginalVideoTiming {
    fn matches(&self, path: &Path) -> Result<bool> {
        let input = ffmpeg::format::input(path).map_err(media_error)?;
        let stream = input
            .streams()
            .best(ffmpeg::media::Type::Video)
            .ok_or_else(|| media_error("missing upgraded video track"))?;
        let start = stream.start_time();
        let time_base = stream.time_base();
        Ok(start.rescale(time_base, self.time_base) == self.start
            && start
                .checked_add(stream.duration())
                .is_some_and(|end| end.rescale(time_base, self.time_base) == self.end))
    }

    fn restore_movie_clock(
        &self,
        video: &Path,
        audio: Option<&Path>,
        token: &CancellationToken,
    ) -> Result<PathBuf> {
        if audio.is_none() && self.start == 0 && self.matches(video)? {
            return Ok(video.to_owned());
        }
        let muxed = video.with_file_name("complete.mp4");
        crate::streaming::remux(
            video,
            audio,
            &muxed,
            (self.start, self.time_base),
            (self.end, self.time_base),
            Some((self.last_pts, self.time_base)),
            Some(token),
        )?;
        if !self.matches(&muxed)? {
            return Err(media_error("upgraded video changed the recording timeline"));
        }
        Ok(muxed)
    }
}

impl ClipExportPlan {
    pub fn export(
        self,
        destination: &Path,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<()> {
        self.materialize(destination, token, &mut progress)
            .map(|_| ())
    }

    // Legacy exports promise a new file at destination even for source reuse.
    pub(crate) fn materialize(
        &self,
        destination: &Path,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<ClipExportOutcome> {
        let outcome = self.deliver(destination, false, token, &mut progress)?;
        if matches!(outcome, ClipExportOutcome::ReusedSource) {
            let original = if self.is_preset_upgrade() {
                self.source.open_verified_capture()?
            } else {
                std::fs::File::open(&self.source.path)?
            };
            copy_source(
                original,
                destination,
                token,
                |_| {},
                |ready| {
                    if self.is_preset_upgrade() {
                        self.source.open_verified_capture()?;
                    }
                    publish_clip(ready, destination, false)
                },
            )?;
            progress(100.0);
        }
        Ok(outcome)
    }

    pub(crate) fn deliver(
        &self,
        destination: &Path,
        replace: bool,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<ClipExportOutcome> {
        check_cancel(token)?;
        if destination == self.source.path
            || (destination.exists()
                && (!replace || destination.canonicalize()? == self.source.path.canonicalize()?))
        {
            return Err(Error::InvalidConfig(
                "clip destination cannot be replaced or is the source".into(),
            ));
        }
        let mut config = self.config.clone();
        // The Save dialog may supply its own suffix. The staging file still needs
        // the extension that describes the selected encoder to FFmpeg.
        config.output_path = if replace {
            destination.with_extension(config.format.file_extension())
        } else {
            destination.into()
        };
        config.validate().map_err(Error::InvalidConfig)?;

        let outcome = match &self.action {
            ClipExportAction::ReuseSource => {
                std::fs::File::open(&self.source.path)?;
                return Ok(ClipExportOutcome::ReusedSource);
            }
            ClipExportAction::UpgradeVideo { preset } => {
                config.output_path = destination.into();
                self.write_upgrade(config, *preset, replace, token, &mut progress)?
            }
            ClipExportAction::Render { .. } => {
                // Keep in-progress media private. The final rename publishes it
                // directly from the destination filesystem without copying it.
                let staging =
                    crate::streaming::ClipStaging::create(destination_parent(destination))?;
                config.output_path = staging
                    .path()
                    .join("clip")
                    .with_extension(config.format.file_extension());
                let ready = tempfile::TempPath::try_from_path(config.output_path.clone())?;
                let mut staged = self.clone();
                staged.config = config;
                let (_, applied) = staged.render_output(token, |stage, done, total, _| {
                    progress(if stage == ExportStage::Finalize {
                        98.0
                    } else {
                        98.0 * done as f32 / total.max(1) as f32
                    });
                })?;
                token
                    .commit(|| publish_clip(ready, destination, replace))
                    .map_err(|_| Error::ExportCanceled)??;
                self.written(applied)
            }
        };
        progress(100.0);
        Ok(outcome)
    }

    fn written(&self, applied_preset: Option<AppliedPreset>) -> ClipExportOutcome {
        ClipExportOutcome::Written(Arc::new(ClipExportArtifact {
            plan: self.clone(),
            applied_preset,
        }))
    }

    /// Replace the capture only when the finalized, timeline-checked file is smaller.
    /// The published recording remains playable through cancellation and retry.
    pub fn upgrade_original(
        &self,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<()> {
        match &self.action {
            ClipExportAction::ReuseSource => {
                check_cancel(token)?;
                self.source.open_verified_capture()?;
                Ok(())
            }
            ClipExportAction::UpgradeVideo { preset } => {
                let mut config = self.config.clone();
                config.output_path = self.source.path.clone();
                self.write_upgrade(config, *preset, true, token, &mut progress)?;
                progress(100.0);
                Ok(())
            }
            ClipExportAction::Render { .. } => Err(Error::InvalidConfig(
                "only a full preset upgrade may replace the capture".into(),
            )),
        }
    }

    pub(crate) fn deliver_original(
        &self,
        destination: Option<&Path>,
        token: &CancellationToken,
        progress: impl FnMut(f32),
    ) -> Result<ClipExportOutcome> {
        if !self.is_preset_upgrade() {
            return Err(Error::InvalidConfig(
                "only a full preset upgrade may deliver the original as a fallback".into(),
            ));
        }
        check_cancel(token)?;
        let original = self.source.open_verified_capture()?;
        if let Some(destination) = destination {
            let check_destination = || -> Result<()> {
                if destination == self.source.path
                    || (destination.exists()
                        && destination.canonicalize()? == self.source.path.canonicalize()?)
                {
                    return Err(Error::InvalidConfig(
                        "clip destination is the source".into(),
                    ));
                }
                Ok(())
            };
            check_destination()?;
            copy_source(original, destination, token, progress, |ready| {
                self.source.open_verified_capture()?;
                check_destination()?;
                publish_clip(ready, destination, true)
            })?;
        }
        Ok(ClipExportOutcome::ReusedSource)
    }

    fn write_upgrade(
        &self,
        mut video: StreamingEncoderConfig,
        preset: VideoEncodingSpeed,
        replace: bool,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<ClipExportOutcome> {
        check_cancel(token)?;
        let destination = std::mem::take(&mut video.output_path);
        video.audio.clear();
        let original = self
            .source
            .original_video
            .as_ref()
            .expect("planned MP4 upgrade");
        if original
            .encoder
            .as_ref()
            .is_some_and(AppliedPreset::is_software)
        {
            video.prefer_hardware_h264 = false;
            video.execution_mode = crate::ExportExecutionMode::SoftwareOnly;
        }
        let mut encoding = original.encoding(&video, original.bit_rate);
        let search = original.searches_rates(preset, self.source.hdr);
        let rates = super::compact::candidate_rates(encoding.target_rate, search);
        let encode_share = if search { 0.8 } else { 1.0 };
        for (attempt, &rate) in rates.iter().enumerate() {
            check_cancel(token)?;
            self.source.open_verified_capture()?;
            let staging = crate::streaming::ClipStaging::create(destination_parent(&destination))?;
            video.output_path = staging.path().join("video.mp4");
            encoding.target_rate = rate;
            let mut report =
                |fraction: f32| progress(95.0 * (attempt as f32 + fraction) / rates.len() as f32);
            let encoded =
                self.export_original_video(&video, &encoding, preset, token, |done, total| {
                    report(encode_share * done as f32 / total.max(1) as f32)
                });
            let (timing, applied) = match encoded {
                Err(Error::Encode(_)) if attempt + 1 < rates.len() => continue,
                result => result?,
            };
            self.source.open_verified_capture()?;
            // Discard a failed trial before copying any audio into it.
            if search
                && !super::compact::meets_quality(
                    &self.source,
                    &video.output_path,
                    token,
                    |fraction| report(encode_share + (1.0 - encode_share) * fraction),
                )?
            {
                continue;
            }
            let audio = (!self.config.audio.is_empty()).then_some(self.source.path.as_path());
            let ready = timing.restore_movie_clock(&video.output_path, audio, token)?;
            if ready.metadata()?.len() >= self.source.open_verified_capture()?.metadata()?.len() {
                continue;
            }
            let ready = tempfile::TempPath::try_from_path(ready)?;
            token
                .commit(|| -> Result<()> {
                    self.source.open_verified_capture()?;
                    publish_clip(ready, &destination, replace)
                })
                .map_err(|_| Error::ExportCanceled)??;
            return Ok(self.written(applied));
        }
        check_cancel(token)?;
        self.source.open_verified_capture()?;
        Ok(ClipExportOutcome::ReusedSource)
    }

    fn export_original_video(
        &self,
        config: &StreamingEncoderConfig,
        encoding: &SourceVideoEncoding,
        preset: VideoEncodingSpeed,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<(OriginalVideoTiming, Option<AppliedPreset>)> {
        let source = self.source.as_ref();
        let hdr_output = crate::preserves_hdr_output(source.hdr, config.format, config.codec);
        let cores = crate::codec::auto_thread_count_from_physical_cores();
        let mut reader = VideoReader::open_with_decoder(source.clone(), |source, codec| {
            offline_decoder_settings(codec, source.canvas(), source.hdr, cores)
        })?;
        // Upgrading a capture preserves the video track's position on the movie clock.
        // Encode each decoded picture once, with its original spacing. Shift the staged
        // video back to its original start during remux, alongside the untouched audio.
        let stream = reader
            .input
            .stream(reader.stream)
            .ok_or_else(|| media_error("missing original video track"))?;
        let mut encoder =
            self.open_clip_encoder(config, Some(preset), Some(encoding.clone()), hdr_output)?;
        let applied = encoder.applied_preset.clone();
        let workers = crate::frame_converter::offline_conversion_threads(config, hdr_output, cores);
        if workers > 1 {
            encoder.configure_conversion_threads(workers)?;
        }

        let time_base = stream.time_base();
        let start = stream.start_time();
        let duration = stream.duration();
        let end = start
            .checked_add(duration)
            .filter(|_| {
                start >= 0
                    && duration > 0
                    && time_base.numerator() > 0
                    && time_base.denominator() > 0
            })
            .ok_or_else(|| media_error("invalid original video timing"))?;
        let frame_clock = (1, config.fps.min(i32::MAX as u32) as i32);
        let duration_overflow = || media_error("original video duration overflow");
        let total = u64::try_from(duration.rescale_with(time_base, frame_clock, Rounding::Up))
            .map_err(|_| duration_overflow())?;
        let duration_us = u64::try_from(duration.rescale(time_base, (1, 1_000_000)))
            .map_err(|_| duration_overflow())?;
        let mut pixels = RasterBuffer::new();
        let mut conversion = None;
        let mut yuv_frame = ffmpeg::frame::Video::empty();
        let mut hdr_frame = hdr_output.then(|| {
            ffmpeg::frame::Video::new(encoder.input_pixel_format(), config.width, config.height)
        });
        let mut last_slot = None;
        while let Some(timestamp) = reader.read_next(token)? {
            let relative = timestamp
                .checked_sub(start)
                .filter(|relative| (0..duration).contains(relative))
                .ok_or_else(|| media_error("decoded frame is outside the original video track"))?;
            let slot = relative.rescale(time_base, frame_clock);
            // Capture PTS are on the frame grid, allowing a tick of container rounding.
            if last_slot.map_or(slot != 0, |last| slot <= last)
                || slot.rescale(frame_clock, time_base).abs_diff(relative) > 1
            {
                return Err(media_error(
                    "decoded frame does not match the original frame clock",
                ));
            }
            let decoded = reader.current_frame()?;
            if let Some(hdr_frame) = &mut hdr_frame {
                encode_hdr_frame(
                    &mut encoder,
                    &mut conversion,
                    hdr_frame,
                    decoded,
                    slot as u64,
                )?;
            } else if !source.hdr && can_submit_sdr_yuv(decoded, encoder.input_pixel_format()) {
                encode_sdr_yuv_frame(
                    &mut encoder,
                    &mut conversion,
                    &mut yuv_frame,
                    decoded,
                    slot as u64,
                )?;
            } else {
                reader.copy_rgba_buffer(&mut pixels)?;
                pixels = encoder.push_raster_rgba_frame_at_pts(slot as u64, pixels)?;
            }
            last_slot = Some(slot);
            progress((slot as u64 + 1).min(total), total);
        }
        let last_slot = last_slot.ok_or_else(|| media_error("recording has no decoded frames"))?;
        encoder.finish_at_duration_us_with_end_pts_cancelable(
            duration_us,
            total.max(last_slot as u64 + 1),
            token,
        )?;
        Ok((
            OriginalVideoTiming {
                start,
                end,
                last_pts: start + last_slot.rescale(frame_clock, time_base),
                time_base,
            },
            applied,
        ))
    }

    pub(crate) fn render(
        &self,
        token: &CancellationToken,
        progress: impl FnMut(ExportStage, u64, u64, Instant),
    ) -> Result<ExportResult> {
        self.render_output(token, progress)
            .map(|(result, _)| result)
    }

    fn render_output(
        &self,
        token: &CancellationToken,
        mut progress: impl FnMut(ExportStage, u64, u64, Instant),
    ) -> Result<(ExportResult, Option<AppliedPreset>)> {
        let config = &self.config;
        check_cancel(token)?;
        if let Ok(output) = config.output_path.canonicalize()
            && output == self.source.path.canonicalize()?
        {
            return Err(Error::InvalidConfig(
                "render destination must differ from the recording source".into(),
            ));
        }
        let started = Instant::now();
        let (report, applied) = if config.format == crate::ExportFormat::M4a {
            progress(ExportStage::Plan, 0, 1, started);
            (
                self.export_audio(config, token, |done, total| {
                    progress(ExportStage::AudioEncode, done, total, started)
                })?,
                None,
            )
        } else if let Some(metadata) = &self.source.metadata {
            return crate::deferred::render_planned_video(self, metadata, token, progress);
        } else {
            progress(ExportStage::Plan, 0, 1, started);
            self.export_file_video(config.clone(), token, |done, total| {
                progress(ExportStage::VideoEncode, done, total, started)
            })?
        };
        progress(ExportStage::Finalize, 1, 1, started);
        Ok((
            ExportResult {
                output_path: config.output_path.clone(),
                format: config.format,
                duration_ms: self.timing.duration_us().map_err(Error::InvalidConfig)? / 1000,
                runtime_report: ExportRuntimeReport {
                    video_encoder: (!report.video_encoder.is_empty())
                        .then_some(report.video_encoder),
                    audio_encoder: report.audio_encoder,
                    used_hardware_encode: report.used_hardware_video_encoder,
                    ..Default::default()
                },
            },
            applied,
        ))
    }

    fn export_file_video(
        &self,
        mut config: StreamingEncoderConfig,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<(StreamingEncoderReport, Option<AppliedPreset>)> {
        let source = self.source.as_ref();
        let range = self.range;
        let speed = self.speed;
        let unity = speed == PlaybackSpeed::default();
        let variable_delays = self.variable_delays;
        let output_fps = config.fps;
        if variable_delays {
            // These containers store individual delays, not a fixed output rate.
            // Preserve both the source frame grid and millisecond/centisecond delays.
            fn gcd(a: u32, b: u32) -> u32 {
                if b == 0 { a } else { gcd(b, a % b) }
            }
            config.fps = (config.fps / gcd(config.fps, 1000))
                .checked_mul(1000)
                .ok_or_else(|| Error::InvalidConfig("animation time base overflow".into()))?;
            if !unity {
                config.fps = match config.format {
                    crate::ExportFormat::Gif => 100,
                    crate::ExportFormat::Webp => 1000,
                    // APNG can keep fractional delays. For an arbitrary editing-session rate,
                    // its exact denominator may exceed FFmpeg's signed time-base limit.
                    _ => config
                        .fps
                        .checked_mul(speed.ratio().0)
                        .filter(|fps| i32::try_from(*fps).is_ok())
                        .unwrap_or(1_000_000),
                };
            }
        }
        let timing = self.timing;
        let clock = timing
            .source_clock(output_fps)
            .map_err(Error::InvalidConfig)?;
        let mut output_duration_us = timing.duration_us().map_err(Error::InvalidConfig)?;
        if variable_delays && !unity {
            let endpoint = animation_pts(range.duration_us(), speed, config.fps).max(1);
            output_duration_us =
                u64::try_from((u128::from(endpoint) * 1_000_000).div_ceil(u128::from(config.fps)))
                    .map_err(|_| Error::InvalidConfig("animation duration overflow".into()))?;
        }
        let cores = crate::codec::auto_thread_count_from_physical_cores();
        let hdr_output = crate::preserves_hdr_output(source.hdr, config.format, config.codec);
        let source_encoding = self.trim_encoding(&config, token)?;
        let mut encoder =
            self.open_clip_encoder(&config, self.render_preset(), source_encoding, hdr_output)?;
        let mut reader = VideoReader::open_with_decoder(source.clone(), |source, codec| {
            offline_decoder_settings(codec, source.canvas(), source.hdr, cores)
        })?;
        let mut audio = (!config.audio.is_empty())
            .then(|| crate::tempo::RetimedAudioReader::for_export(self))
            .transpose()?;
        let workers =
            crate::frame_converter::offline_conversion_threads(&config, hdr_output, cores);
        if workers > 1 {
            encoder.configure_conversion_threads(workers)?;
        }
        let sparse_trim = unity && config.format == crate::ExportFormat::Mp4;
        if sparse_trim {
            encoder.set_frame_reuse(crate::VideoFrameReuse::Coalesce);
        }
        let resize = ((config.width, config.height) != (source.config.width, source.config.height)
            && !hdr_output)
            .then(|| {
                crate::resize::RecordingResizePlan::new(
                    source.config.width,
                    source.config.height,
                    config.width,
                    config.height,
                )
            });
        let resize_pool = resize.as_ref().and_then(|plan| plan.offline_pool(cores));
        // A same-size trim or retime can reuse the decoded chroma grid at any preset.
        let direct_sdr = !source.hdr
            && resize.is_none()
            && source.config.format == crate::ExportFormat::Mp4
            && config.format == crate::ExportFormat::Mp4;
        let prepared_sdr =
            !unity && !config.format.is_animated_image() && !hdr_output && resize.is_none();
        let first = source.frame_at(range.start_us);
        let end = source.frame_at(range.end_us - 1) + 1;
        let mut pixels = RasterBuffer::new();
        let mut scaled = RasterBuffer::new();
        let mut conversion = None;
        let mut yuv_frame = ffmpeg::frame::Video::empty();
        let mut hdr_frame = hdr_output.then(|| {
            ffmpeg::frame::Video::new(encoder.input_pixel_format(), config.width, config.height)
        });
        let mut previous_source = None;
        let mut previous_picture = None;
        let total = if variable_delays {
            end - first
        } else {
            timing
                .frame_count_at(output_fps)
                .map_err(Error::InvalidConfig)?
        };
        for output_index in 0..total {
            check_cancel(token)?;
            let index = if variable_delays {
                first + output_index
            } else if source.fixed_timeline.is_some() {
                clock
                    .at(output_index, source.config.fps)
                    .map_err(Error::InvalidConfig)?
            } else {
                source.frame_at(
                    clock
                        .at(output_index, 1_000_000)
                        .map_err(Error::InvalidConfig)?,
                )
            };
            let at = source.boundary(index);
            let pts = if !variable_delays {
                output_index
            } else if !unity {
                animation_pts(at.saturating_sub(range.start_us), speed, config.fps)
            } else {
                ((u128::from(at.saturating_sub(range.start_us)) * u128::from(config.fps) + 500_000)
                    / 1_000_000) as u64
            };
            if variable_delays
                && !unity
                && pts >= animation_pts(range.duration_us(), speed, config.fps).max(1)
            {
                continue;
            }
            if variable_delays && !unity && pts == 0 && previous_source.is_some() {
                // A sub-tick initial delay must not replace the selected first picture.
                continue;
            }
            if previous_source != Some(index) {
                reader.read(at, token)?;
                previous_source = Some(index);
            }
            let picture = reader.current.as_ref().map(|(pts, _)| *pts);
            // A decoded MP4 picture can span many output slots. The encoder owns its
            // last submitted image and can extend the hold without converting it again.
            if !variable_delays && picture == previous_picture {
                let keep_pts = !unity && config.format == crate::ExportFormat::Mp4;
                encoder.repeat_video_frame_at_pts(pts, keep_pts)?;
            } else if let Some(hdr_frame) = &mut hdr_frame {
                encode_hdr_frame(
                    &mut encoder,
                    &mut conversion,
                    hdr_frame,
                    reader.current_frame()?,
                    pts,
                )?;
            } else if direct_sdr
                && can_submit_sdr_yuv(reader.current_frame()?, encoder.input_pixel_format())
            {
                encode_sdr_yuv_frame(
                    &mut encoder,
                    &mut conversion,
                    &mut yuv_frame,
                    reader.current_frame()?,
                    pts,
                )?;
            } else if prepared_sdr {
                reader.prepare_rgba()?;
                let frame = encoder.prepare_rgba_video_frame(&reader.converted)?;
                encoder.push_prepared_video_frame_ref_at_pts(pts, &frame)?;
            } else if let Some(resize) = &resize {
                // A finalized file already contains the composited picture.
                reader.prepare_rgba()?;
                scaled.resize(config.width as usize * config.height as usize * 4, 0);
                let row_bytes = source.config.width as usize * 4;
                let len = row_bytes * source.config.height as usize;
                let rgba = if reader.converted.stride(0) == row_bytes {
                    &reader.converted.data(0)[..len]
                } else {
                    // Area filtering benefits from packed rows when the decoded frame is padded.
                    pixels.resize(len, 0);
                    reader.copy_prepared_rgba(&mut pixels);
                    &pixels
                };
                resize.resize_with_pool(rgba, &mut scaled, resize_pool.as_ref());
                scaled = encoder.push_raster_rgba_frame_at_pts(pts, scaled)?;
            } else {
                reader.copy_rgba_buffer(&mut pixels)?;
                pixels = encoder.push_raster_rgba_frame_at_pts(pts, pixels)?;
            }
            previous_picture = picture;
            if let Some(audio) = &mut audio {
                let audio_end = (u128::from(output_index + 1) * 48_000 / u128::from(config.fps))
                    .min(u128::from(audio.total_samples())) as u64;
                audio.encode_until(audio_end, &config.audio, &mut encoder, token, self.volume)?;
            }
            progress(output_index + 1, total);
        }
        if let Some(audio) = &mut audio {
            audio.encode_until(
                audio.total_samples(),
                &config.audio,
                &mut encoder,
                token,
                self.volume,
            )?;
        }
        let applied = encoder.applied_preset.clone();
        let report = if variable_delays {
            encoder.finish_at_duration_us_cancelable(output_duration_us, token)
        } else {
            encoder.finish_at_duration_us_with_end_pts_cancelable(output_duration_us, total, token)
        }?;
        Ok((report, applied))
    }

    fn export_audio(
        &self,
        config: &StreamingEncoderConfig,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<StreamingEncoderReport> {
        let timing = self.timing;
        let mut encoder = crate::streaming::AudioOnlyEncoder::create(config)?;
        if self.source.config.audio.is_empty() {
            let silence = [0i16; 2 * 960];
            let total = self.audio.output_count.max(1);
            let mut position = 0;
            while position < total {
                check_cancel(token)?;
                let count = (total - position).min(960);
                encoder.push(
                    &config.audio[0].track_id,
                    position,
                    &silence[..count as usize * 2],
                )?;
                position += count;
                progress(position, total);
            }
        } else {
            let mut reader = crate::tempo::RetimedAudioReader::for_export(self)?;
            let total = reader.total_samples();
            while reader.position() < total {
                let start = reader.position();
                let tracks = reader.read_with_volume(
                    (total - start).min(4096) as usize,
                    token,
                    self.volume,
                )?;
                for (track, pcm) in config.audio.iter().zip(tracks) {
                    encoder.push(&track.track_id, start, pcm)?;
                }
                progress(reader.position(), total);
            }
        }
        encoder.finish(
            timing.duration_us().map_err(Error::InvalidConfig)?,
            Some(token),
        )
    }

    fn open_clip_encoder(
        &self,
        config: &StreamingEncoderConfig,
        preset: Option<VideoEncodingSpeed>,
        encoding: Option<SourceVideoEncoding>,
        hdr_output: bool,
    ) -> Result<StreamingEncoder> {
        let mut builder = StreamingEncoder::builder(config.clone())
            .offline_output_with_preset(preset)
            .source_encoding(encoding)
            .audio_input_channels(2);
        if hdr_output {
            builder = builder.hdr10_cpu_input();
        }
        // A resize or retime can discard the encoder preset without changing the source transfer.
        #[cfg(target_os = "macos")]
        if !hdr_output
            && config.format == crate::ExportFormat::Mp4
            && (self.source.hdr
                || self
                    .source
                    .original_video
                    .as_ref()
                    .is_some_and(|video| video.srgb))
        {
            builder = builder.srgb_input();
        }
        builder.create()
    }
}

fn can_submit_sdr_yuv(decoded: &ffmpeg::frame::Video, target: ffmpeg::format::Pixel) -> bool {
    use crate::frame_converter::is_supported_yuv420;
    use ffmpeg::chroma::Location;
    is_supported_yuv420(decoded.format())
        && is_supported_yuv420(target)
        && matches!(
            decoded.chroma_location(),
            Location::Left | Location::Unspecified
        )
        && decoded.color_space() == ffmpeg::color::Space::BT709
        && decoded.color_range() != ffmpeg::color::Range::JPEG
}

fn encode_sdr_yuv_frame(
    encoder: &mut StreamingEncoder,
    conversion: &mut Option<ffmpeg::software::scaling::Context>,
    output: &mut ffmpeg::frame::Video,
    decoded: &ffmpeg::frame::Video,
    pts: u64,
) -> Result<()> {
    let target = encoder.input_pixel_format();
    if decoded.format() == target {
        return encoder.push_prepared_video_frame_ref_at_pts(pts, decoded);
    }
    // Convert layout or bit depth directly in limited-range YUV.
    if conversion
        .as_ref()
        .is_none_or(|context| context.input().format != decoded.format())
    {
        *output = ffmpeg::frame::Video::new(target, decoded.width(), decoded.height());
        *conversion = Some(
            ffmpeg::software::scaling::Context::get(
                decoded.format(),
                decoded.width(),
                decoded.height(),
                target,
                decoded.width(),
                decoded.height(),
                ffmpeg::software::scaling::Flags::POINT,
            )
            .map_err(media_error)?,
        );
    }
    crate::codec::ensure_video_frame_writable(output)?;
    conversion
        .as_mut()
        .expect("YUV layout conversion")
        .run(decoded, output)
        .map_err(media_error)?;
    encoder.push_prepared_video_frame_ref_at_pts(pts, output)
}

fn encode_hdr_frame(
    encoder: &mut StreamingEncoder,
    conversion: &mut Option<ffmpeg::software::scaling::Context>,
    output: &mut ffmpeg::frame::Video,
    decoded: &ffmpeg::frame::Video,
    pts: u64,
) -> Result<()> {
    if decoded.format() == output.format()
        && decoded.width() == output.width()
        && decoded.height() == output.height()
        && decoded.color_range() != ffmpeg::color::Range::JPEG
    {
        return encoder.push_prepared_video_frame_ref_at_pts(pts, decoded);
    }
    if conversion.is_none() {
        let mut scaler = ffmpeg::software::scaling::Context::get(
            decoded.format(),
            decoded.width(),
            decoded.height(),
            output.format(),
            output.width(),
            output.height(),
            ffmpeg::software::scaling::Flags::BICUBIC,
        )
        .map_err(media_error)?;
        crate::hdr::scaler_colors(&mut scaler, true, false)?;
        *conversion = Some(scaler);
    }
    crate::codec::ensure_video_frame_writable(output)?;
    conversion
        .as_mut()
        .unwrap()
        .run(decoded, output)
        .map_err(media_error)?;
    crate::hdr::frame(output, true);
    encoder.push_prepared_video_frame_ref_at_pts(pts, output)
}

fn offline_decoder_settings(
    codec: ffmpeg::codec::Id,
    (width, height): (u32, u32),
    hdr: bool,
    cores: usize,
) -> (bool, u8) {
    let pixels = u64::from(width) * u64::from(height);
    // CPU export must read back hardware-decoded pictures. Use the actual
    // input codec and keep the source layouts where software decode won.
    if cfg!(all(target_os = "macos", target_arch = "aarch64")) {
        match (codec, hdr) {
            (ffmpeg::codec::Id::H264, false) if pixels <= 4096 * 2160 => return (false, 2),
            (ffmpeg::codec::Id::HEVC, false) if pixels <= 1920 * 1080 => return (false, 2),
            (ffmpeg::codec::Id::HEVC, true) if pixels <= 4096 * 2160 && cores >= 6 => {
                return (false, 4);
            }
            _ => {}
        }
    }
    (true, 2)
}

fn destination_parent(destination: &Path) -> &Path {
    destination
        .parent()
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or(Path::new("."))
}

fn publish_clip(ready: tempfile::TempPath, destination: &Path, replace: bool) -> Result<()> {
    if replace {
        match std::fs::metadata(destination) {
            Ok(metadata) => {
                let permissions = metadata.permissions();
                if permissions.readonly() {
                    return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied).into());
                }
                if !metadata.is_file() {
                    return Err(Error::InvalidConfig(
                        "clip destination is not a regular file".into(),
                    ));
                }
                // Check write access without truncating the destination, including ACLs.
                std::fs::OpenOptions::new().write(true).open(destination)?;
                #[cfg(unix)]
                std::fs::set_permissions(&ready, permissions)?;
            }
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
            Err(error) => return Err(error.into()),
        }
        ready
            .persist(destination)
            .map_err(|failure| failure.error)?;
    } else {
        ready
            .persist_noclobber(destination)
            .map_err(|failure| failure.error)?;
    }
    Ok(())
}

#[cfg(all(test, unix))]
#[test]
fn publishing_a_replacement_preserves_private_file_permissions() {
    use std::fs;
    use std::os::unix::fs::PermissionsExt;

    let directory = tempfile::tempdir().unwrap();
    let previous = directory.path().join("recording.mp4");
    fs::write(&previous, b"previous recording").unwrap();
    fs::set_permissions(&previous, fs::Permissions::from_mode(0o600)).unwrap();

    let staged = tempfile::NamedTempFile::new_in(directory.path())
        .unwrap()
        .into_temp_path();
    fs::write(&staged, b"exported recording").unwrap();
    fs::set_permissions(&staged, fs::Permissions::from_mode(0o644)).unwrap();
    publish_clip(staged, &previous, true).unwrap();

    assert_eq!(fs::read(&previous).unwrap(), b"exported recording");
    assert_eq!(
        fs::metadata(&previous).unwrap().permissions().mode() & 0o777,
        0o600
    );
}

#[cfg(test)]
#[test]
fn publishing_a_replacement_rejects_a_read_only_destination() {
    use std::fs;
    use std::io::ErrorKind;

    let directory = tempfile::tempdir().unwrap();
    let destination = directory.path().join("recording.mp4");
    fs::write(&destination, b"previous recording").unwrap();
    let permissions = fs::metadata(&destination).unwrap().permissions();
    let mut read_only = permissions.clone();
    read_only.set_readonly(true);
    fs::set_permissions(&destination, read_only).unwrap();
    let staged = tempfile::NamedTempFile::new_in(directory.path())
        .unwrap()
        .into_temp_path();
    fs::write(&staged, b"exported recording").unwrap();

    let result = publish_clip(staged, &destination, true);
    let original = fs::read(&destination).unwrap();
    fs::set_permissions(&destination, permissions).unwrap();
    assert!(matches!(result, Err(Error::Io(error)) if error.kind() == ErrorKind::PermissionDenied));
    assert_eq!(original, b"previous recording");
}

fn copy_source(
    mut source: std::fs::File,
    destination: &Path,
    token: &CancellationToken,
    mut progress: impl FnMut(f32),
    publish: impl FnOnce(tempfile::TempPath) -> Result<()>,
) -> Result<()> {
    use std::io::{Read, Write};
    let mut temporary = tempfile::NamedTempFile::new_in(destination_parent(destination))?;
    let mut buffer = vec![0; 256 * 1024];
    let total = source.metadata()?.len().max(1);
    let mut copied = 0;
    loop {
        check_cancel(token)?;
        let count = source.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        temporary.write_all(&buffer[..count])?;
        copied += count as u64;
        progress(98.0 * copied.min(total) as f32 / total as f32);
    }
    temporary.flush()?;
    let ready = temporary.into_temp_path();
    token
        .commit(|| publish(ready))
        .map_err(|_| Error::ExportCanceled)?
}

fn animation_pts(elapsed_us: u64, speed: PlaybackSpeed, fps: u32) -> u64 {
    let (num, den) = speed.ratio();
    let denominator = u128::from(num) * 1_000_000;
    ((u128::from(elapsed_us) * u128::from(den) * u128::from(fps) + denominator / 2) / denominator)
        .min(u128::from(u64::MAX)) as u64
}

#[cfg(test)]
mod tests {
    use super::offline_decoder_settings;
    use ffmpeg_next::codec::Id;

    #[test]
    fn offline_decoder_selection_bounds_hdr_and_preserves_large_sdr_hevc_policy() {
        let apple_silicon = cfg!(all(target_os = "macos", target_arch = "aarch64"));
        for (codec, size, hdr, cores, expected) in [
            (Id::H264, (3840, 2160), false, 10, (false, 2)),
            (Id::HEVC, (1920, 1080), false, 10, (false, 2)),
            (Id::HEVC, (3840, 2160), false, 10, (true, 2)),
            (Id::HEVC, (3840, 2160), true, 10, (false, 4)),
            (Id::HEVC, (3840, 2160), true, 4, (true, 2)),
            (Id::HEVC, (5120, 2880), true, 10, (true, 2)),
            (Id::VP9, (1920, 1080), false, 10, (true, 2)),
        ] {
            assert_eq!(
                offline_decoder_settings(codec, size, hdr, cores),
                if apple_silicon { expected } else { (true, 2) }
            );
        }
    }
}
