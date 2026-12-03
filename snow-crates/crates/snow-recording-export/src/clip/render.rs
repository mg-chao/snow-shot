//! Execute a prepared clip export. Media-specific encoders own the frame and audio buffers.
use super::{ClipExportPlan, VideoReader, check_cancel, media_error};
use crate::error::{RecordingExportError as Error, Result};
use crate::{
    ExportResult, ExportRuntimeReport, ExportStage, StreamingEncoder, StreamingEncoderConfig,
    StreamingEncoderReport,
};
use ffmpeg_next as ffmpeg;
use snow_core::cancellation::CancellationToken;
use snow_memory::RasterBuffer;
use snow_recording_model::PlaybackSpeed;
use std::path::Path;
use std::time::Instant;

impl ClipExportPlan {
    pub fn export(
        mut self,
        destination: &Path,
        token: &CancellationToken,
        mut progress: impl FnMut(f32),
    ) -> Result<()> {
        if destination.exists() || destination == self.source.path {
            return Err(Error::InvalidConfig(
                "clip destination already exists or is the source".into(),
            ));
        }
        self.config.output_path = destination.into();
        self.config.validate().map_err(Error::InvalidConfig)?;
        if self.reuses_source() {
            copy_source(&self.source.path, destination, token)?;
        } else {
            self.render(token, |stage, done, total, _| {
                progress(if stage == ExportStage::Finalize {
                    98.0
                } else {
                    98.0 * done as f32 / total.max(1) as f32
                });
            })?;
        }
        progress(100.0);
        Ok(())
    }

    pub(crate) fn render(
        &self,
        token: &CancellationToken,
        mut progress: impl FnMut(ExportStage, u64, u64, Instant),
    ) -> Result<ExportResult> {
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
        let report = if config.format == crate::ExportFormat::M4a {
            progress(ExportStage::Plan, 0, 1, started);
            self.export_audio(config, token, |done, total| {
                progress(ExportStage::AudioEncode, done, total, started)
            })?
        } else if let Some(metadata) = &self.source.metadata {
            return crate::deferred::render_planned_video(self, metadata, token, progress);
        } else {
            progress(ExportStage::Plan, 0, 1, started);
            self.export_file_video(config.clone(), token, |done, total| {
                progress(ExportStage::VideoEncode, done, total, started)
            })?
        };
        progress(ExportStage::Finalize, 1, 1, started);
        Ok(ExportResult {
            output_path: config.output_path.clone(),
            format: config.format,
            duration_ms: self.timing.duration_us().map_err(Error::InvalidConfig)? / 1000,
            runtime_report: ExportRuntimeReport {
                video_encoder: (!report.video_encoder.is_empty()).then_some(report.video_encoder),
                audio_encoder: report.audio_encoder,
                used_hardware_encode: report.used_hardware_video_encoder,
                ..Default::default()
            },
        })
    }

    fn export_file_video(
        &self,
        mut config: StreamingEncoderConfig,
        token: &CancellationToken,
        mut progress: impl FnMut(u64, u64),
    ) -> Result<StreamingEncoderReport> {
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
        let mut reader = VideoReader::open_with_decoder(source.clone(), |source, codec| {
            offline_decoder_settings(codec, source.canvas(), source.hdr, cores)
        })?;
        let mut audio = (!config.audio.is_empty())
            .then(|| crate::tempo::RetimedAudioReader::for_export(self))
            .transpose()?;
        let mut builder = StreamingEncoder::builder(config.clone())
            .offline_output()
            .audio_input_channels(2);
        let hdr_output = crate::preserves_hdr_output(source.hdr, config.format, config.codec);
        if hdr_output {
            builder = builder.hdr10_cpu_input();
        }
        let mut encoder = builder.create()?;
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
        let prepared_sdr =
            !unity && !config.format.is_animated_image() && !hdr_output && resize.is_none();
        let first = source.frame_at(range.start_us);
        let end = source.frame_at(range.end_us - 1) + 1;
        let mut pixels = RasterBuffer::new();
        let mut scaled = RasterBuffer::new();
        let mut hdr_conversion = None;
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
            } else if hdr_output {
                let decoded = reader.current_frame()?;
                if hdr_conversion.is_none() {
                    let mut scaler = ffmpeg::software::scaling::Context::get(
                        decoded.format(),
                        decoded.width(),
                        decoded.height(),
                        encoder.input_pixel_format(),
                        config.width,
                        config.height,
                        ffmpeg::software::scaling::Flags::BICUBIC,
                    )
                    .map_err(media_error)?;
                    crate::hdr::scaler_colors(&mut scaler, true, false)?;
                    hdr_conversion = Some(scaler);
                }
                let hdr_frame = hdr_frame.as_mut().unwrap();
                crate::codec::ensure_video_frame_writable(hdr_frame)?;
                hdr_conversion
                    .as_mut()
                    .unwrap()
                    .run(decoded, hdr_frame)
                    .map_err(media_error)?;
                crate::hdr::frame(hdr_frame, true);
                encoder.push_prepared_video_frame_ref_at_pts(pts, hdr_frame)?;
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
        if variable_delays {
            encoder.finish_at_duration_us_cancelable(output_duration_us, token)
        } else {
            encoder.finish_at_duration_us_with_end_pts_cancelable(output_duration_us, total, token)
        }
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

fn copy_source(path: &Path, destination: &Path, token: &CancellationToken) -> Result<()> {
    use std::io::{Read, Write};
    let mut source = std::fs::File::open(path)?;
    let mut temporary = tempfile::NamedTempFile::new_in(
        destination
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new(".")),
    )?;
    let mut buffer = vec![0; 256 * 1024];
    loop {
        check_cancel(token)?;
        let count = source.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        temporary.write_all(&buffer[..count])?;
    }
    temporary.flush()?;
    token
        .commit(|| {
            temporary
                .persist_noclobber(destination)
                .map_err(|e| e.error)
        })
        .map_err(|_| Error::ExportCanceled)??;
    Ok(())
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
