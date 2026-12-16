//! Native clean sources preserve CoreVideo/VideoToolbox and the fixed output canvas.
use super::*;
use crate::DirectRecordingConfig;
use crate::deferred::{
    CaptureProduct, Command, DeferredCaptureControls, FrameIndexWriter, InputRecorder, start_audio,
};
use crossbeam_channel::{Receiver, Sender};
use snow_recording_model::CursorFrameRecord;
use std::path::Path;
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicU8, Ordering},
};

fn native_source_config(
    config: &DirectRecordingConfig,
    mut capture: DesktopConfig,
    coded: PixelSize,
    path: PathBuf,
) -> NativeRecordingConfig {
    let source = config.source_config(path, (coded.width, coded.height));
    capture.cursor = snow_media::CursorMode::Hidden;
    NativeRecordingConfig {
        capture,
        output: coded,
        output_path: source.output_path,
        format: source.format,
        loop_animated_images: false,
        fps: source.fps,
        video: source.video,
        codec: source.codec,
        execution: source.execution_mode,
        audio: None,
        audio_mode: config.audio_mode,
        audio_bitrate_kbps: config.audio_bitrate_kbps,
        effects: NativeEffectsConfig::default(),
        webcam: None,
    }
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn run_capture(
    config: &DirectRecordingConfig,
    path: &Path,
    commands: Receiver<Command>,
    state: Arc<AtomicU8>,
    ready: Sender<()>,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<Mutex<Option<RecordingClock>>>,
    capture_controls: DeferredCaptureControls,
) -> Result<CaptureProduct> {
    let (capture, logical) = super::direct::capture_geometry(config, Default::default())?;
    let coded = PixelSize::new(
        logical.width.div_ceil(2) * 2,
        logical.height.div_ceil(2) * 2,
    )
    .map_err(|e| ScreenRecorderError::InvalidConfig(e.to_string()))?;
    let video = path.join("source.mp4");
    let inputs = path.join("inputs.bin");
    let index = path.join("video.index");
    let native = native_source_config(config, capture, coded, video.clone());
    let source_codec = native.codec;
    let mut recording = NativeRecordingSession::start_source(native, logical)?;
    recording
        .capture
        .set_exclusion_control(capture_controls.exclusions);
    recording.set_stop_boundary(Arc::clone(&stop_boundary));
    let clock = recording.source_clock();
    clock.controller().mark_pause(clock.started_at());
    let mut audio = start_audio(config, path, &clock, capture_controls.audio)?;
    let mut input = InputRecorder::new(config, &inputs, (logical.width, logical.height))?;
    let mut cursor = config
        .show_cursor
        .then(snow_macos::cursor::CursorSampler::default);
    let mut last_cursor = None::<(snow_macos::cursor::CursorShape, (f64, f64), u64)>;
    let mut next_shape = 1u64;
    let mut frame_index = FrameIndexWriter::new(&index, config.output_fps)?;
    let origin = Instant::now();
    clock.controller().mark_resume(origin);
    input.reset(&clock, origin)?;
    let webcam = crate::webcam::DeferredWebcam::start(config, path, clock.clone());
    let mut paused = false;
    let mut since = origin;
    let mut stop = None;
    let mut admitted = false;
    let mut schedule = crate::output_schedule::OutputSchedule::new(config.output_fps);
    *control_clock.lock().unwrap_or_else(|e| e.into_inner()) = Some(clock.clone());
    state.store(1, Ordering::Release);
    let _ = ready.send(());
    let capture_result = (|| -> Result<()> {
        while stop.is_none() {
            let first = if paused {
                commands.recv_timeout(Duration::from_millis(10)).ok()
            } else {
                commands.try_recv().ok()
            };
            for command in first.into_iter().chain(commands.try_iter()) {
                match command {
                    Command::Pause(at) if !paused => {
                        recording.pause_capture_at(at);
                        input.reset(&clock, at)?;
                        paused = true;
                    }
                    Command::Resume(at) if paused => {
                        recording.resume_capture(at);
                        input.reset(&clock, at)?;
                        paused = false;
                        since = at;
                    }
                    Command::Stop(at) => {
                        stop = Some(at);
                        break;
                    }
                    Command::Cancel => return Err(ScreenRecorderError::ExportCanceled),
                    _ => {}
                }
            }
            if stop.is_some() {
                break;
            }
            if state.load(Ordering::Acquire) == 3 {
                return Err(ScreenRecorderError::ExportCanceled);
            }
            if let Some(at) = stop_boundary.get().copied() {
                stop = Some(at);
                break;
            }
            if paused {
                recording.capture.poll_exclusions().map_err(native_error)?;
                input.drain(&clock, true, since, None)?;
                continue;
            }
            let event =
                recording.step(schedule.wait(clock.active_elapsed_duration(Instant::now())))?;
            match event {
                NativeRecordingEvent::Frame { pts } => {
                    capture_controls.viewport.publish(
                        recording.accepted_transform,
                        recording.accepted_follow_sample,
                    );
                    frame_index.push(pts)?;
                    admitted = true;
                }
                NativeRecordingEvent::Interruption { .. } => {
                    input.reset(&clock, Instant::now())?;
                }
                NativeRecordingEvent::Configuration { .. } | NativeRecordingEvent::Idle => {}
            }
            if let Some(at) = stop_boundary.get().copied() {
                stop = Some(at);
                break;
            }
            if admitted
                && let Some(slot) = crate::deferred::admit_source_slot(
                    &mut schedule,
                    &clock,
                    &stop_boundary,
                    &control_clock,
                )
            {
                let slot_ms = (u128::from(slot.pts) * 1000 / u128::from(config.output_fps)) as u64;
                let at = Instant::now();
                input.write_pointer_samples(&clock, slot.at, None)?;
                input.begin_slot(slot_ms);
                let transform = recording.source_transform();
                if input.update_geometry(
                    &clock,
                    at,
                    (transform.output.width, transform.output.height),
                    Some(transform),
                )? && !config.follow_mouse
                {
                    // Fixed-region reconfiguration resets replay's shape cache.
                    // Follow mode preserves it; the scale/bitmap comparison below
                    // advertises a replacement only when the actual shape changes.
                    last_cursor = None;
                }
                input.drain(&clock, false, since, None)?;
                if let Some(cursor) = &mut cursor {
                    let sample = cursor.sample().map_err(native_error)?;
                    let transform = recording.source_transform();
                    let destination = aspect_fit(transform.output, logical)
                        .map_err(|e| ScreenRecorderError::InvalidConfig(e.to_string()))?;
                    let point =
                        crate::macos_effects::project(sample.x, sample.y, transform, destination);
                    let mut shape_record = None;
                    let mut shape_id = None;
                    if point.is_some() {
                        let shape = sample.shape.ok_or_else(|| {
                            ScreenRecorderError::UnsupportedFeature(
                        "public system cursor shape is unavailable for post-recording rendering".into())
                        })?;
                        let scale = (
                            destination.width as f64 / transform.source.width,
                            destination.height as f64 / transform.source.height,
                        );
                        let same = last_cursor
                            .as_ref()
                            .is_some_and(|(cached, cached_scale, _)| {
                                *cached_scale == scale
                                    && cached.width == shape.width
                                    && cached.height == shape.height
                                    && cached.point_width == shape.point_width
                                    && cached.point_height == shape.point_height
                                    && cached.hotspot_x == shape.hotspot_x
                                    && cached.hotspot_y == shape.hotspot_y
                                    && cached.rgba == shape.rgba
                            });
                        if same {
                            shape_id = last_cursor.as_ref().map(|(_, _, id)| *id);
                        } else {
                            let id = next_shape;
                            next_shape = next_shape.checked_add(1).ok_or_else(|| {
                                ScreenRecorderError::InvalidConfig(
                                    "cursor shape identifier overflow".into(),
                                )
                            })?;
                            shape_record =
                                Some(super::cursor_rasterizer::rasterize(&shape, scale, id)?);
                            shape_id = Some(id);
                            last_cursor = Some((shape, scale, id));
                        }
                    }
                    let (x, y) = point.unwrap_or((0, 0));
                    input.native_cursor(
                        &clock,
                        at,
                        shape_record,
                        CursorFrameRecord {
                            timestamp_ms: slot_ms,
                            x,
                            y,
                            visible: point.is_some(),
                            shape_id,
                        },
                    )?;
                }
                input.end_slot();
            }
        }
        Ok(())
    })();
    input.stop_pointer_samples();
    if let Err(error) = capture_result {
        return Err(recording.preserve_failure(error));
    }
    let stop = stop.expect("stop boundary");
    let duration_ms = clock
        .active_elapsed_duration(stop)
        .as_nanos()
        .div_ceil(1_000_000)
        .max(1) as u64;
    recording.freeze_source(stop);
    if let Some(audio) = &audio {
        audio.stop_at(stop);
    }
    if let Some(webcam) = webcam {
        webcam.finish(duration_ms);
    }
    input
        .write_pointer_samples(&clock, clock.active_elapsed_duration(stop), Some(stop))
        .and_then(|()| input.drain(&clock, true, since, Some(stop)))
        .map_err(|error| recording.preserve_failure(error))?;
    if !admitted {
        return Err(ScreenRecorderError::Encode(
            "no screen frame was captured".into(),
        ));
    }
    let mut report = recording.finish_source(duration_ms)?;
    report.media.cursor = snow_media::CursorMode::Separate;
    let tracks = audio
        .take()
        .map(snow_audio_recorder::AudioRecordingSession::finish)
        .transpose()?
        .map(|a| a.tracks)
        .unwrap_or_default();
    report.media.discontinuities.extend(
        tracks
            .iter()
            .flat_map(|t| t.discontinuities.iter().cloned()),
    );
    input.finish()?;
    frame_index.finish(duration_ms)?;
    clock.controller().finalize(stop);
    Ok(CaptureProduct {
        duration_ms,
        logical: (logical.width, logical.height),
        coded: (coded.width, coded.height),
        media: report.media,
        clock,
        tracks,
        video,
        index,
        inputs,
        source_codec,
        encoder_report: report.encoder,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_macos::desktop::DesktopTarget;
    use snow_recording_model::VideoEncodingSpeed;

    #[cfg(not(feature = "hdr-encoding"))]
    #[test]
    fn sdr_profile_rejects_hdr_before_starting_native_capture() {
        let directory = tempfile::tempdir().unwrap();
        let config = DirectRecordingConfig {
            codec: VideoCodec::H265,
            output_fps: 30,
            ..DirectRecordingConfig::audio_only("output.mp4".into())
        };
        let mut capture = DesktopConfig::new(DesktopTarget::PrimaryDisplay);
        capture.dynamic_range = DynamicRange::Hdr;
        let size = PixelSize::new(320, 240).unwrap();
        let native =
            native_source_config(&config, capture, size, directory.path().join("source.mp4"));
        assert!(matches!(
            NativeRecordingSession::start_source(native, size),
            Err(ScreenRecorderError::UnsupportedFeature(message)) if message.contains("HDR")
        ));
        assert_eq!(directory.path().read_dir().unwrap().count(), 0);
    }

    #[test]
    fn native_source_preserves_the_recording_profile() {
        let size = PixelSize::new(642, 360).unwrap();
        for (codec, hardware) in [(VideoCodec::H265, false), (VideoCodec::H264, true)] {
            let config = DirectRecordingConfig {
                format: ExportFormat::Gif,
                output_fps: 24,
                quality: 64,
                preset: VideoEncodingSpeed::Slow,
                codec,
                prefer_hardware_encoder: hardware,
                ..DirectRecordingConfig::audio_only("output.gif".into())
            };
            let capture = DesktopConfig::new(DesktopTarget::PrimaryDisplay);
            let native = native_source_config(&config, capture, size, "source.mp4".into());
            assert_eq!(native.capture.dynamic_range, DynamicRange::Sdr);
            assert_eq!(native.format, ExportFormat::Mp4);
            assert_eq!(native.codec, codec);
            assert_eq!(native.execution, config.encoder_mode());
            assert_eq!(native.video, config.video_encoding());
            assert_eq!(native.fps, 24);
            assert_eq!(native.capture.cursor, snow_media::CursorMode::Hidden);
            assert!(native.audio.is_none() && native.webcam.is_none());
        }
    }
}
