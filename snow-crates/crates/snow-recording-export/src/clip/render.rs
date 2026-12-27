//! Execute a prepared clip export. Media-specific encoders own the frame and audio buffers.
use super::options::{ClipExportAction, EncodedVideo};
use super::{
    ClipExportArtifact, ClipExportOutcome, ClipExportPlan, VideoReader, check_cancel, media_error,
};
use crate::error::{RecordingExportError as Error, Result};
use crate::presets::SourceVideoEncoding;
use crate::{StreamingEncoder, StreamingEncoderConfig, StreamingEncoderReport};
use ffmpeg::{Rescale, Rounding};
use ffmpeg_next as ffmpeg;
use snow_core::cancellation::CancellationToken;
use snow_memory::RasterBuffer;
use snow_recording_effects::playback::{PlaybackRenderer, playback_content_key};
use snow_recording_effects::surface::RgbaSurface;
use snow_recording_model::FinalizedTimeline;
use snow_recording_model::{PlaybackOverlay, PlaybackSpeed, VideoEncodingSpeed};
use std::path::{Path, PathBuf};
use std::sync::Arc;

struct OriginalVideoTiming {
    start: i64,
    end: i64,
    last_pts: i64,
    pictures: i64,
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
        Ok(stream.frames() == self.pictures
            && start.rescale(time_base, self.time_base) == self.start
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

impl EncodedVideo {
    fn from_encoder(encoder: &StreamingEncoder) -> Self {
        let (name, hardware) = encoder.opened_video_encoder();
        Self {
            name: name.to_owned(),
            hardware,
            applied_preset: encoder.applied_preset.clone(),
        }
    }
}

impl ClipExportPlan {
    /// Publish the clip and report whether the file was copied or encoded.
    pub fn export(
        self,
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
                if self.source.capture_file.is_some() {
                    self.source.open_verified_capture()?;
                }
                // Keep in-progress media private. The final rename publishes it
                // directly from the destination filesystem without copying it.
                let staging =
                    crate::streaming::ClipStaging::create(destination_parent(destination))?;
                config.output_path = staging
                    .path()
                    .join("clip")
                    .with_extension(config.format.file_extension());
                let mut report =
                    |done: u64, total: u64| progress(98.0 * done as f32 / total.max(1) as f32);
                let (ready, video) = if config.format == crate::ExportFormat::M4a {
                    self.export_audio(&config, token, report)?;
                    (config.output_path, None)
                } else {
                    // Unedited audio keeps its AAC packets, track offsets and disposition.
                    let copy_audio = self.can_copy_audio();
                    if copy_audio {
                        config.audio.clear();
                    }
                    let video = self.export_file_video(config.clone(), token, &mut report)?;
                    let ready = if copy_audio {
                        let muxed = staging.path().join("complete.mp4");
                        let duration = self.timing.duration_us().map_err(Error::InvalidConfig)?;
                        crate::streaming::remux(
                            &config.output_path,
                            Some(&self.source.path),
                            &muxed,
                            (0, (1, 1_000_000).into()),
                            (
                                i64::try_from(duration)
                                    .map_err(|_| media_error("recording duration overflow"))?,
                                (1, 1_000_000).into(),
                            ),
                            None,
                            Some(token),
                        )?;
                        muxed
                    } else {
                        config.output_path
                    };
                    (ready, Some(video))
                };
                let ready = tempfile::TempPath::try_from_path(ready)?;
                if self.source.capture_file.is_some() {
                    self.source.open_verified_capture()?;
                }
                token
                    .commit(|| publish_clip(ready, destination, replace))
                    .map_err(|_| Error::ExportCanceled)??;
                self.written(video)
            }
        };
        progress(100.0);
        Ok(outcome)
    }

    fn written(&self, video: Option<EncodedVideo>) -> ClipExportOutcome {
        ClipExportOutcome::Written(Arc::new(ClipExportArtifact {
            plan: self.clone(),
            video,
        }))
    }

    /// Re-encode at the capture's configured quality and replace it only when
    /// the finalized, timeline-checked file is smaller.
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
        self.source.open_verified_capture()?;
        let staging = crate::streaming::ClipStaging::create(destination_parent(&destination))?;
        video.output_path = staging.path().join("video.mp4");
        // Only apply a source bitrate budget when exporting a separate copy.
        let encoding = if destination == self.source.path {
            original.encoding()
        } else {
            original.compact_encoding(&video, original.bit_rate)
        };
        let (timing, encoded) =
            self.export_original_video(&video, encoding, preset, token, |done, total| {
                progress(95.0 * done as f32 / total.max(1) as f32)
            })?;
        self.source.open_verified_capture()?;
        let audio = (!self.config.audio.is_empty()).then_some(self.source.path.as_path());
        let ready = timing.restore_movie_clock(&video.output_path, audio, token)?;
        if ready.metadata()?.len() >= self.source.open_verified_capture()?.metadata()?.len() {
            check_cancel(token)?;
            return Ok(ClipExportOutcome::ReusedSource);
        }
        let ready = tempfile::TempPath::try_from_path(ready)?;
        token
            .commit(|| -> Result<()> {
                self.source.open_verified_capture()?;
                publish_clip(ready, &destination, replace)
            })
            .map_err(|_| Error::ExportCanceled)??;
        Ok(self.written(Some(encoded)))
    }

    fn export_original_video(
        &self,
        config: &StreamingEncoderConfig,
        encoding: SourceVideoEncoding,
        preset: VideoEncodingSpeed,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<(OriginalVideoTiming, EncodedVideo)> {
        let cores = crate::codec::auto_thread_count_from_physical_cores();
        let mut encoder = self.open_clip_encoder(config, Some(preset), Some(encoding))?;
        let mut reader = self.open_export_reader(config, cores, &mut encoder)?;
        // Upgrading a capture preserves the video track's position on the movie clock.
        // Encode each decoded picture once, with its original spacing. Shift the staged
        // video back to its original start during remux, alongside the untouched audio.
        let stream = reader
            .input
            .stream(reader.stream)
            .ok_or_else(|| media_error("missing original video track"))?;
        let encoded = EncodedVideo::from_encoder(&encoder);

        let time_base = stream.time_base();
        let expected_pictures = stream.frames();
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
        let mut last_slot = None;
        let mut pictures = 0;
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
            if can_submit_sdr_yuv(decoded, encoder.input_pixel_format()) {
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
            pictures += 1;
            progress((slot as u64 + 1).min(total), total);
        }
        let last_slot = last_slot.ok_or_else(|| media_error("recording has no decoded frames"))?;
        if expected_pictures > 0 && pictures != expected_pictures {
            return Err(media_error(
                "decoded picture count differs from the original MP4",
            ));
        }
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
                pictures,
                time_base,
            },
            encoded,
        ))
    }

    fn can_copy_audio(&self) -> bool {
        self.source.config.format == crate::ExportFormat::Mp4
            && self.config.format == crate::ExportFormat::Mp4
            && !self.config.audio.is_empty()
            && self.source.config.audio == self.config.audio
            && self.range.start_us == 0
            && self.range.end_us == self.source.duration_us
            && self.speed == PlaybackSpeed::default()
            && self.volume == super::ClipVolume::default()
    }

    fn export_file_video(
        &self,
        mut config: StreamingEncoderConfig,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<EncodedVideo> {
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
        let source_encoding = self.trim_encoding(&config, token)?;
        let mut encoder = self.open_clip_encoder(&config, self.render_preset(), source_encoding)?;
        let mut reader = self.open_export_reader(&config, cores, &mut encoder)?;
        let mut audio = (!config.audio.is_empty())
            .then(|| crate::tempo::RetimedAudioReader::for_export(self))
            .transpose()?;
        let sparse_trim = unity && config.format == crate::ExportFormat::Mp4;
        if sparse_trim {
            encoder.set_frame_reuse(crate::VideoFrameReuse::Coalesce);
        }
        let (source_width, source_height) = source.canvas();
        let resize = ((config.width, config.height) != (source_width, source_height)).then(|| {
            crate::resize::RecordingResizePlan::new(
                source_width,
                source_height,
                config.width,
                config.height,
            )
        });
        let resize_pool = resize.as_ref().and_then(|plan| plan.offline_pool(cores));
        // A same-size trim or retime can reuse the decoded chroma grid at any preset.
        let mp4 = source.config.format == crate::ExportFormat::Mp4
            && config.format == crate::ExportFormat::Mp4;
        let direct_sdr = mp4 && !self.playback_overlay.enabled() && resize.is_none();
        let compose_yuv = mp4 && !direct_sdr;
        let mut timer = super::yuv::Timer::default();
        let prepared_sdr = !self.playback_overlay.enabled()
            && !unity
            && !config.format.is_animated_image()
            && resize.is_none();
        let first = source.frame_at(range.start_us);
        let end = source.frame_at(range.end_us - 1) + 1;
        let mut pixels = RasterBuffer::new();
        let mut scaled = RasterBuffer::new();
        let mut scaled_background_pts = None;
        let mut yuv_background = None;
        let mut conversion = None;
        let mut yuv_frame = ffmpeg::frame::Video::empty();
        let mut spare_yuv = ffmpeg::frame::Video::empty();
        let mut previous_source = None;
        let mut previous_picture = None;
        let total = if variable_delays {
            end - first
        } else {
            timing
                .frame_count_at(output_fps)
                .map_err(Error::InvalidConfig)?
        };
        let output_size = (config.width, config.height);
        // Keyboard rows are already in the recording. Draw the timer in the
        // space reserved at capture and scale both together. Bar thickness
        // is specified in final output pixels.
        let resize_timer = resize.is_some()
            && matches!(self.playback_overlay, PlaybackOverlay::PlaybackTime { .. });
        let overlay_size = if resize_timer {
            source.canvas()
        } else {
            output_size
        };
        let mut playback = if self.playback_overlay.enabled() {
            Some((
                PlaybackRenderer::from_font(
                    self.playback_overlay,
                    overlay_size,
                    self.playback_font.clone(),
                )
                .map_err(Error::Export)?,
                FinalizedTimeline::for_output(timing, output_fps).map_err(Error::InvalidConfig)?,
            ))
        } else {
            None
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
            let frame = playback
                .as_ref()
                .and_then(|(_, timeline)| timeline.frame(output_index));
            let key = if let (Some(frame), Some((_, timeline))) = (frame, &playback) {
                playback_content_key(self.playback_overlay, output_size.0, frame, Some(*timeline))
                    .map_err(Error::Export)?
            } else {
                0
            };
            let (source_pts, decoded) = reader
                .current
                .as_ref()
                .ok_or_else(|| media_error("no current frame"))?;
            let source_pts = *source_pts;
            let picture = (source_pts, key);
            // Reuse requires the same source PTS. Lookahead only determines
            // whether to save the clean resize before drawing a changing bar.
            let hold_resize = resize.is_some()
                && matches!(self.playback_overlay, PlaybackOverlay::ProgressBar { .. })
                && output_index + 1 < total
                && reader.next.as_ref().is_none_or(|(next, _)| {
                    clock
                        .at(output_index + 1, 1_000_000)
                        .is_ok_and(|at| at < *next)
                });
            // A decoded MP4 picture can span many output slots. The encoder owns its
            // last submitted image and can extend the hold without converting it again.
            if !variable_delays && Some(picture) == previous_picture {
                let keep_pts = !unity && config.format == crate::ExportFormat::Mp4;
                encoder.repeat_video_frame_at_pts(pts, keep_pts)?;
            } else if compose_yuv
                && can_submit_sdr_yuv(decoded, encoder.input_pixel_format())
                && super::yuv::can_edit(decoded, source.canvas())
            {
                let target = encoder.input_pixel_format();
                // The encoder retains the pending picture until its duration is known.
                // Alternate destinations so the previous allocation can be reused.
                // resize_yuv still checks writability for longer-lived codec references.
                std::mem::swap(&mut yuv_frame, &mut spare_yuv);
                if hold_resize && !matches!(&yuv_background, Some((at, _)) if *at == source_pts) {
                    let mut clean = ffmpeg::frame::Video::empty();
                    reader
                        .scaler
                        .resize_yuv(decoded, &mut clean, target, output_size)?;
                    yuv_background = Some((source_pts, clean));
                }
                let background = match &yuv_background {
                    Some((at, clean)) if *at == source_pts => clean,
                    _ => decoded,
                };
                reader
                    .scaler
                    .resize_yuv(background, &mut yuv_frame, target, output_size)?;
                if let PlaybackOverlay::ProgressBar { height, rgba } = self.playback_overlay {
                    // For a progress bar the playback content key is its filled width.
                    super::yuv::draw_bar(&mut yuv_frame, height, key as usize, rgba);
                } else if let Some((renderer, timeline)) = playback.as_mut() {
                    // The time key is elapsed whole seconds, including the final endpoint.
                    let (badge, x, y) = renderer
                        .time_badge(key * 1000, timeline.duration_ms())
                        .map_err(Error::Export)?;
                    timer.draw(&mut yuv_frame, key, badge, (x, y), resize.as_ref());
                }
                encoder.push_prepared_video_frame_ref_at_pts(pts, &yuv_frame)?;
            } else if direct_sdr && can_submit_sdr_yuv(decoded, encoder.input_pixel_format()) {
                encode_sdr_yuv_frame(&mut encoder, &mut conversion, &mut yuv_frame, decoded, pts)?;
            } else if prepared_sdr {
                reader.prepare_rgba()?;
                let frame = encoder.prepare_rgba_video_frame(&reader.converted)?;
                encoder.push_prepared_video_frame_ref_at_pts(pts, &frame)?;
            } else {
                let mut draw_overlay = |pixels: &mut [u8]| -> Result<()> {
                    if let (Some(frame), Some((renderer, timeline))) = (frame, &mut playback) {
                        renderer
                            .draw_to(
                                &mut RgbaSurface {
                                    pixels,
                                    dimensions: overlay_size,
                                },
                                frame,
                                Some(*timeline),
                            )
                            .map_err(Error::Export)?;
                    }
                    Ok(())
                };
                // The decoded background stays clean when the overlay is drawn
                // on the output copy. A pre-resize timer paints the source itself.
                let clean_background = !resize_timer
                    && previous_picture.is_some_and(|(at, _)| at == source_pts)
                    && reader.converted.width() != 0;
                if !clean_background {
                    reader.prepare_rgba()?;
                }
                let buffer = if let Some(resize) = &resize {
                    scaled.resize_for_overwrite(config.width as usize * config.height as usize * 4);
                    if scaled_background_pts == Some(source_pts) {
                        scaled.copy_from_slice(&pixels);
                    } else {
                        let rgba = reader.packed_rgba(&mut pixels);
                        if resize_timer {
                            draw_overlay(rgba)?;
                        }
                        resize.resize_with_pool(rgba, &mut scaled, resize_pool.as_ref());
                        // The packed input scratch is now free to cache the clean resize.
                        scaled_background_pts = None;
                        if hold_resize {
                            pixels.resize_for_overwrite(scaled.len());
                            pixels.copy_from_slice(&scaled);
                            scaled_background_pts = Some(source_pts);
                        }
                    }
                    &mut scaled
                } else {
                    pixels.resize_for_overwrite(source_width as usize * source_height as usize * 4);
                    reader.copy_prepared_rgba(&mut pixels);
                    &mut pixels
                };
                if !resize_timer {
                    draw_overlay(buffer)?;
                }
                *buffer = encoder.push_raster_rgba_frame_at_pts(pts, std::mem::take(buffer))?;
            }
            previous_picture = Some(picture);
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
        let encoded = EncodedVideo::from_encoder(&encoder);
        if variable_delays {
            encoder.finish_at_duration_us_cancelable(output_duration_us, token)
        } else {
            encoder.finish_at_duration_us_with_end_pts_cancelable(output_duration_us, total, token)
        }?;
        Ok(encoded)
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

    fn open_export_reader(
        &self,
        config: &StreamingEncoderConfig,
        cores: usize,
        encoder: &mut StreamingEncoder,
    ) -> Result<VideoReader> {
        let (_, hardware) = encoder.opened_video_encoder();
        let workers = crate::frame_converter::offline_conversion_threads(
            config,
            self.source.config.format,
            self.source.canvas(),
            cores,
            hardware,
        );
        if workers.from_rgba > 1 {
            encoder.configure_conversion_threads(workers.from_rgba)?;
        }
        VideoReader::open_with_decoder(
            self.source.as_ref().clone(),
            workers.source_scaler,
            |source, codec| {
                offline_decoder_settings(codec, source.canvas(), workers.software_decode)
            },
        )
    }

    fn open_clip_encoder(
        &self,
        config: &StreamingEncoderConfig,
        preset: Option<VideoEncodingSpeed>,
        encoding: Option<SourceVideoEncoding>,
    ) -> Result<StreamingEncoder> {
        let builder = StreamingEncoder::builder(config.clone())
            .offline_output_with_preset(preset)
            .source_encoding(encoding)
            .audio_input_channels(2);
        // A resize or retime can discard the encoder preset without changing the source transfer.
        #[cfg(target_os = "macos")]
        let builder = if config.format == crate::ExportFormat::Mp4
            && self
                .source
                .original_video
                .as_ref()
                .is_some_and(|video| video.srgb)
        {
            builder.srgb_input()
        } else {
            builder
        };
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

fn offline_decoder_settings(
    codec: ffmpeg::codec::Id,
    (width, height): (u32, u32),
    software_workers: Option<u8>,
) -> (bool, u8) {
    let pixels = u64::from(width) * u64::from(height);
    // CPU export must read back hardware-decoded pictures. Use the actual
    // input codec and keep the source layouts where software decode won.
    let software = match codec {
        ffmpeg::codec::Id::H264 => pixels <= 4096 * 2160,
        ffmpeg::codec::Id::HEVC => pixels <= 1920 * 1080,
        _ => false,
    };
    if software {
        if let Some(workers) = software_workers {
            return (false, workers);
        }
        if cfg!(all(target_os = "macos", target_arch = "aarch64")) {
            return (false, 2);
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
    #[cfg(windows)]
    fn parallel_mp4_export_uses_the_source_codec_to_avoid_readback() {
        for workers in [2, 4] {
            for (codec, size) in [
                (Id::H264, (854, 480)),
                (Id::HEVC, (854, 480)),
                (Id::H264, (3840, 2160)),
                (Id::HEVC, (1920, 1080)),
            ] {
                assert_eq!(
                    offline_decoder_settings(codec, size, Some(workers)),
                    (false, workers)
                );
            }
            for (codec, size) in [
                (Id::H264, (5120, 2880)),
                (Id::HEVC, (3840, 2160)),
                (Id::VP9, (1920, 1080)),
            ] {
                assert_eq!(
                    offline_decoder_settings(codec, size, Some(workers)),
                    (true, 2)
                );
            }
        }
    }

    #[test]
    fn offline_decoder_selection_preserves_large_hevc_policy() {
        let apple_silicon = cfg!(all(target_os = "macos", target_arch = "aarch64"));
        for (codec, size, expected) in [
            (Id::H264, (3840, 2160), (false, 2)),
            (Id::HEVC, (1920, 1080), (false, 2)),
            (Id::HEVC, (3840, 2160), (true, 2)),
            (Id::VP9, (1920, 1080), (true, 2)),
        ] {
            assert_eq!(
                offline_decoder_settings(codec, size, None),
                if apple_silicon { expected } else { (true, 2) }
            );
        }
    }
}
