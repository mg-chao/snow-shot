//! Clean recording followed by a retryable, deterministic rendering task.
#[cfg(any(not(target_os = "macos"), test))]
use snow_memory::RasterBuffer;
use std::collections::VecDeque;
use std::io::{BufWriter, Write};
use std::path::{Path, PathBuf};
use std::sync::{
    Arc, Mutex, OnceLock,
    atomic::{AtomicBool, AtomicU8, Ordering},
};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use crate::keyboard_hook::{KeyObservation, KeyboardInput};
use crate::mouse_hook::{MouseClickObservation, MouseHookObserver, ObservedMouseButton};
use crate::mouse_position::{FixedPointerTrail, MousePositionStream};
use crate::recording_canvas::fitted_rect;
use crate::{DirectRecordingConfig, RecordingState, ScreenRecorderError, error::Result};
use crossbeam_channel::{Receiver, Sender};
use snow_audio_recorder::{
    AudioControlHandle, AudioRecordingConfig, AudioRecordingSession, AudioSourceKind,
    AudioTrackConfig, RecordedAudioTrack,
};
use snow_core::recording_clock::RecordingClock;
#[cfg(test)]
use snow_media::geometry::PixelSize;
use snow_media::geometry::{DesktopRect, DesktopTransform, PixelRect};
#[cfg(not(target_os = "macos"))]
use snow_recording_export::StreamingEncoder;
#[cfg(test)]
use snow_recording_export::{ExportExecutionMode, ExportFormat, SoftwareH264Priority};
use snow_recording_export::{
    StreamingEncoderConfig, streaming::reencode_source_quality, write_deferred_output_profile,
};
#[cfg(not(target_os = "macos"))]
use snow_recording_model::CursorShapeCompositionMode;
use snow_recording_model::input::{DesktopPointerSample, PointerViewport};
use snow_recording_model::{
    BundleAssetKind, CursorFrameRecord, CursorShapeRecord, FinalizedTimeline, InputMouseButton,
    InputStoreWriter, KeyEventRecord, PlaybackOverlay, RecordedInput, RecordedInputEvent,
    RecordedMouseClick, RecordingBundleAsset, RenderConfig, RenderMetadata, SessionManifest,
    VideoCodec, VideoEncodeConfig, VideoEncodingSpeed, write_render_metadata,
};

pub use snow_recording_export::{DeferredRenderProgress, DeferredRenderState, DeferredRenderTask};

#[cfg(windows)]
#[path = "deferred_gpu.rs"]
mod gpu;

#[cfg(any(windows, test))]
fn can_use_gpu_source(config: &DirectRecordingConfig) -> bool {
    // Windows GPU capture requires a hardware encoder and cannot apply exclusion lists.
    // The intermediate is always MP4, including when replay targets an animated image.
    config.prefer_hardware_encoder
        && config.excluded_windows.is_empty()
        && config.excluded_processes.is_empty()
}

#[derive(Clone, Debug)]
pub struct DeferredRecordingOptions {
    pub working_directory: Option<PathBuf>,
    pub playback_overlay: PlaybackOverlay,
    pub export_preset: Option<VideoEncodingSpeed>,
}
impl Default for DeferredRecordingOptions {
    fn default() -> Self {
        Self {
            working_directory: None,
            playback_overlay: PlaybackOverlay::None,
            export_preset: None,
        }
    }
}

struct SourceInner {
    path: PathBuf,
    duration_ms: u64,
    config: StreamingEncoderConfig,
    active: Arc<AtomicBool>,
    discarded: AtomicBool,
    capture_report: snow_recording_export::StreamingEncoderReport,
}

/// A finalized self-contained bundle. Dropping handles preserves it for Keep/recovery.
#[derive(Clone)]
pub struct DeferredRecordingSource {
    inner: Arc<SourceInner>,
}
impl DeferredRecordingSource {
    pub fn path(&self) -> &Path {
        &self.inner.path
    }
    pub fn duration_ms(&self) -> u64 {
        self.inner.duration_ms
    }
    /// Actual source codec/fallback statistics, useful for performance diagnostics.
    pub fn capture_report(&self) -> &snow_recording_export::StreamingEncoderReport {
        &self.inner.capture_report
    }
    pub fn render_async(&self) -> Result<DeferredRenderTask> {
        if self.inner.discarded.load(Ordering::Acquire) {
            return Err(invalid("recording source was discarded"));
        }
        Ok(DeferredRenderTask::start(
            self.inner.path.clone(),
            self.inner.config.clone(),
            Arc::clone(&self.inner.active),
        )?)
    }
    pub fn discard(&self) -> Result<()> {
        if self
            .inner
            .active
            .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            return Err(invalid("recording source is in use by a render task"));
        }
        let result = if self.inner.discarded.load(Ordering::Acquire) {
            Ok(())
        } else {
            match std::fs::remove_file(&self.inner.path) {
                Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
                result => result,
            }
        };
        if result.is_ok() {
            self.inner.discarded.store(true, Ordering::Release);
        }
        self.inner.active.store(false, Ordering::Release);
        result.map_err(Into::into)
    }
}

pub(crate) enum Command {
    Pause(Instant),
    Resume(Instant),
    Stop(Instant),
    Cancel,
}
#[derive(Clone)]
pub(crate) struct DeferredCaptureControls {
    pub viewport: crate::capture_viewport::CaptureViewportState,
    pub audio: AudioControlHandle,
    #[cfg(target_os = "macos")]
    pub exclusions: snow_macos::desktop::ExclusionControl,
}
pub struct DeferredRecordingSession {
    config: DirectRecordingConfig,
    options: DeferredRecordingOptions,
    state: Arc<AtomicU8>,
    commands: Option<Sender<Command>>,
    stop_requested: AtomicBool,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<Mutex<Option<RecordingClock>>>,
    worker: Option<JoinHandle<Result<DeferredRecordingSource>>>,
    capture_controls: DeferredCaptureControls,
    #[cfg(not(target_os = "macos"))]
    exclusion_generation: std::sync::atomic::AtomicU64,
}
impl DeferredRecordingSession {
    pub fn create(
        config: DirectRecordingConfig,
        options: DeferredRecordingOptions,
    ) -> Result<Self> {
        config
            .validate()
            .map_err(ScreenRecorderError::InvalidConfig)?;
        if config.format == snow_recording_export::ExportFormat::M4a {
            return Err(invalid("M4A uses direct audio recording"));
        }
        if options
            .working_directory
            .as_ref()
            .is_some_and(|p| p.as_os_str().is_empty())
        {
            return Err(invalid(
                "deferred recording working directory must not be empty",
            ));
        }
        render_config(
            &config,
            config.output_dimensions(),
            options.playback_overlay,
        )
        .validate()
        .map_err(ScreenRecorderError::InvalidConfig)?;
        let audio = AudioControlHandle::new();
        audio.set_gain_db(AudioSourceKind::System, config.system_audio_gain_db)?;
        audio.set_gain_db(AudioSourceKind::Microphone, config.microphone_gain_db)?;
        Ok(Self {
            config,
            options,
            state: Arc::new(AtomicU8::new(0)),
            commands: None,
            worker: None,
            stop_requested: AtomicBool::new(false),
            stop_boundary: Default::default(),
            control_clock: Arc::new(Mutex::new(None)),
            capture_controls: DeferredCaptureControls {
                viewport: Default::default(),
                audio,
                #[cfg(target_os = "macos")]
                exclusions: Default::default(),
            },
            #[cfg(not(target_os = "macos"))]
            exclusion_generation: std::sync::atomic::AtomicU64::new(0),
        })
    }
    pub fn start(&mut self) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(invalid("deferred recording already started"));
        }
        // Control transitions are rare, but automated callers must not grow an
        // unbounded queue while a driver stalls. Stop has an independent signal.
        let (commands, receiver) = crossbeam_channel::bounded(64);
        let (ready, ready_rx) = crossbeam_channel::bounded(1);
        let config = self.config.clone();
        let options = self.options.clone();
        let state = Arc::clone(&self.state);
        let stop_boundary = Arc::clone(&self.stop_boundary);
        let control_clock = Arc::clone(&self.control_clock);
        let capture_controls = self.capture_controls.clone();
        let audio_control = capture_controls.audio.clone();
        let worker = std::thread::Builder::new()
            .name("snow-deferred-recording".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let result = run_recording(
                    config,
                    options,
                    receiver,
                    Arc::clone(&state),
                    ready,
                    stop_boundary,
                    control_clock,
                    capture_controls,
                );
                state.store(3, Ordering::Release);
                audio_control.mark_stopped();
                result
            })?;
        match crate::worker_startup::started_worker(
            worker,
            ready_rx.recv().is_ok(),
            "deferred recording",
        ) {
            Ok(worker) => {
                self.commands = Some(commands);
                self.worker = Some(worker);
                Ok(())
            }
            Err(error) => {
                self.state.store(3, Ordering::Release);
                self.capture_controls.audio.mark_stopped();
                self.control_clock
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .take();
                Err(error)
            }
        }
    }
    pub fn state(&self) -> RecordingState {
        match self.state.load(Ordering::Acquire) {
            1 => RecordingState::Running,
            2 => RecordingState::Paused,
            3 => RecordingState::Stopped,
            _ => RecordingState::Created,
        }
    }
    pub fn capture_viewport(&self) -> Option<crate::CaptureViewport> {
        self.capture_controls.viewport.snapshot()
    }

    pub fn follow_snapshot(&self) -> Option<crate::FollowSnapshot> {
        self.capture_controls.viewport.follow_snapshot()
    }

    pub fn audio_control(&self) -> AudioControlHandle {
        self.capture_controls.audio.clone()
    }
    pub fn request_exclusions(
        &self,
        windows: Vec<u32>,
        processes: Vec<i32>,
        required: Vec<u32>,
    ) -> Result<u64> {
        #[cfg(target_os = "macos")]
        {
            self.capture_controls
                .exclusions
                .request(windows, processes, required)
                .map_err(crate::macos::native_error)
        }
        #[cfg(not(target_os = "macos"))]
        {
            // Windows uses native display affinity for application-owned surfaces.
            if windows.len() > 4096
                || processes.len() > 4096
                || required.len() > 4096
                || required.iter().any(|id| !windows.contains(id))
            {
                return Err(invalid("invalid capture exclusions"));
            }
            Ok(self.exclusion_generation.fetch_add(1, Ordering::AcqRel) + 1)
        }
    }
    pub fn exclusion_status(&self) -> (u64, u64, u32) {
        #[cfg(target_os = "macos")]
        {
            self.capture_controls.exclusions.status()
        }
        #[cfg(not(target_os = "macos"))]
        {
            let generation = self.exclusion_generation.load(Ordering::Acquire);
            (generation, generation, 0)
        }
    }
    pub fn pause(&self) -> Result<()> {
        self.transition(1, 2)
    }
    pub fn resume(&self) -> Result<()> {
        self.transition(2, 1)
    }
    fn transition(&self, from: u8, to: u8) -> Result<()> {
        let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
        if self.stop_requested.load(Ordering::Acquire) {
            return Err(invalid("deferred recording is stopping"));
        }
        let sender = self
            .commands
            .as_ref()
            .ok_or_else(|| invalid("deferred recording has not started"))?;
        if sender.is_full() {
            return Err(invalid("deferred recording control queue is full"));
        }
        if self
            .state
            .compare_exchange(from, to, Ordering::AcqRel, Ordering::Acquire)
            .is_err()
        {
            return Err(invalid("invalid deferred recording state transition"));
        }
        let at = Instant::now();
        let command = if to == 2 {
            Command::Pause(at)
        } else {
            Command::Resume(at)
        };
        if let Some(clock) = control.as_ref() {
            match command {
                Command::Pause(at) => clock.controller().mark_pause(at),
                Command::Resume(at) => clock.controller().mark_resume(at),
                _ => {}
            }
        }
        self.send(command)?;
        if let Some(webcam) = &self.config.webcam {
            webcam.source.set_recording_active(to == 1);
        }
        Ok(())
    }
    fn send(&self, command: Command) -> Result<()> {
        self.commands
            .as_ref()
            .ok_or_else(|| invalid("deferred recording has not started"))?
            .try_send(command)
            .map_err(|_| ScreenRecorderError::Encode("deferred recording worker stopped".into()))
    }
    pub fn request_stop(&self) -> Result<()> {
        let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
        if self.commands.is_none() {
            return Err(invalid("deferred recording has not started"));
        }
        if !self.stop_requested.swap(true, Ordering::AcqRel) {
            let at = Instant::now();
            if let Some(clock) = control.as_ref() {
                clock.controller().mark_pause(at);
            }
            let _ = self.stop_boundary.set(at);
            let _ = self.send(Command::Stop(at));
        }
        Ok(())
    }
    pub fn stop(mut self) -> Result<DeferredRecordingSource> {
        self.request_stop()?;
        self.worker
            .take()
            .ok_or_else(|| invalid("deferred recording has not started"))?
            .join()
            .map_err(|_| ScreenRecorderError::Encode("deferred recording worker panicked".into()))?
    }
}
impl Drop for DeferredRecordingSession {
    fn drop(&mut self) {
        if let Some(worker) = self.worker.take() {
            self.state.store(3, Ordering::Release);
            let _ = self.send(Command::Cancel);
            let _ = worker.join();
        }
    }
}
fn invalid(message: impl Into<String>) -> ScreenRecorderError {
    ScreenRecorderError::InvalidConfig(message.into())
}

fn render_config(
    config: &DirectRecordingConfig,
    size: (u32, u32),
    overlay: PlaybackOverlay,
) -> RenderConfig {
    config.render_config(size, overlay)
}

pub(crate) struct CaptureProduct {
    pub duration_ms: u64,
    pub logical: (u32, u32),
    pub coded: (u32, u32),
    pub media: snow_recording_model::media::RecordedMedia,
    pub clock: RecordingClock,
    pub tracks: Vec<RecordedAudioTrack>,
    pub video: PathBuf,
    pub index: PathBuf,
    pub inputs: PathBuf,
    pub source_codec: VideoCodec,
    pub encoder_report: snow_recording_export::StreamingEncoderReport,
}

#[allow(clippy::too_many_arguments)]
fn run_recording(
    config: DirectRecordingConfig,
    options: DeferredRecordingOptions,
    commands: Receiver<Command>,
    state: Arc<AtomicU8>,
    ready: Sender<()>,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<Mutex<Option<RecordingClock>>>,
    capture_controls: DeferredCaptureControls,
) -> Result<DeferredRecordingSource> {
    let mut webcam_capture = crate::webcam::CaptureLease::new(&config);
    let parent = options.working_directory.unwrap_or_else(|| {
        config
            .output_path
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new("."))
            .to_path_buf()
    });
    std::fs::create_dir_all(&parent)?;
    let directory = tempfile::Builder::new()
        .prefix(".snow-deferred-")
        .tempdir_in(&parent)?;
    let accepted_stop = Arc::clone(&stop_boundary);
    let capture_state = Arc::clone(&state);
    #[cfg(not(target_os = "macos"))]
    let product = run_capture(
        &config,
        directory.path(),
        commands,
        state,
        ready,
        stop_boundary,
        control_clock,
        capture_controls,
    );
    #[cfg(target_os = "macos")]
    let product = crate::macos::deferred::run_capture(
        &config,
        directory.path(),
        commands,
        state,
        ready,
        stop_boundary,
        control_clock,
        capture_controls,
    );
    let stopping = accepted_stop.get().is_some();
    let (directory, product) = finish_capture(
        directory,
        product,
        stopping || capture_state.load(Ordering::Acquire) != 0,
    )?;
    webcam_capture.stop();
    finalize_source(
        directory,
        product,
        config,
        parent,
        options.playback_overlay,
        options.export_preset,
    )
}

fn finish_capture<T>(
    directory: tempfile::TempDir,
    result: Result<T>,
    preserve: bool,
) -> Result<(tempfile::TempDir, T)> {
    match result {
        Ok(product) => Ok((directory, product)),
        Err(error) if preserve && !matches!(error, ScreenRecorderError::ExportCanceled) => {
            // Active capture failures and failed teardown retain completed media.
            // Explicit cancellation and startup failures still clean their staging.
            Err(retain_source_failure(directory, error))
        }
        Err(error) => Err(error),
    }
}

fn retain_source_failure(
    directory: tempfile::TempDir,
    error: ScreenRecorderError,
) -> ScreenRecorderError {
    let path = directory.keep();
    let detail = format!(
        "{error}; recorded source files are retained in {}",
        path.display()
    );
    error.with_recovery(ScreenRecorderError::Export(detail))
}

fn finalize_source(
    directory: tempfile::TempDir,
    product: CaptureProduct,
    config: DirectRecordingConfig,
    parent: PathBuf,
    overlay: PlaybackOverlay,
    export_preset: Option<VideoEncodingSpeed>,
) -> Result<DeferredRecordingSource> {
    let result = pack_source(
        directory.path(),
        product,
        config,
        parent,
        overlay,
        export_preset,
    );
    match result {
        Ok(source) => Ok(source),
        Err(error) => Err(retain_source_failure(directory, error)),
    }
}

fn pack_source(
    directory: &Path,
    product: CaptureProduct,
    config: DirectRecordingConfig,
    parent: PathBuf,
    overlay: PlaybackOverlay,
    export_preset: Option<VideoEncodingSpeed>,
) -> Result<DeferredRecordingSource> {
    let timeline =
        FinalizedTimeline::new(product.duration_ms, config.output_fps).map_err(invalid)?;
    let render = render_config(&config, product.logical, overlay);
    let metadata = RenderMetadata {
        render,
        timeline,
        coded_width: product.coded.0,
        coded_height: product.coded.1,
    };
    let render_path = directory.join("render.bin");
    write_render_metadata(&render_path, &metadata)?;
    let mut output = config.streaming_config();
    output.width = product.logical.0;
    output.height = product.logical.1;
    let output_path = directory.join("output.bin");
    write_deferred_output_profile(&output_path, &output, export_preset)?;
    let mut assets = vec![
        RecordingBundleAsset {
            kind: BundleAssetKind::VideoIndex,
            asset_id: None,
            path: &product.index,
        },
        RecordingBundleAsset {
            kind: BundleAssetKind::InputEvents,
            asset_id: None,
            path: &product.inputs,
        },
        RecordingBundleAsset {
            kind: BundleAssetKind::RenderMetadata,
            asset_id: None,
            path: &render_path,
        },
        RecordingBundleAsset {
            kind: BundleAssetKind::OutputSettings,
            asset_id: None,
            path: &output_path,
        },
    ];
    let webcam_video = directory.join("webcam.mp4");
    let webcam_index = directory.join("webcam.index");
    let webcam_metadata = directory.join("webcam.bin");
    if webcam_metadata.is_file() {
        assets.extend([
            RecordingBundleAsset {
                kind: BundleAssetKind::WebcamVideo,
                asset_id: None,
                path: &webcam_video,
            },
            RecordingBundleAsset {
                kind: BundleAssetKind::WebcamIndex,
                asset_id: None,
                path: &webcam_index,
            },
            RecordingBundleAsset {
                kind: BundleAssetKind::WebcamMetadata,
                asset_id: None,
                path: &webcam_metadata,
            },
        ]);
    }
    for track in &product.tracks {
        assets.push(RecordingBundleAsset {
            kind: BundleAssetKind::AudioTrack,
            asset_id: Some(&track.manifest.asset_id),
            path: &track.path,
        });
    }
    let id = uuid::Uuid::new_v4().to_string();
    let path = parent.join(format!("{id}.snowrec"));
    let manifest = SessionManifest {
        media: product.media,
        video_codec: product.source_codec,
        session_id: id,
        output_dir: parent,
        keep_temp_files: false,
        fps: config.output_fps,
        intermediate_profile: snow_recording_model::IntermediateRecordingProfile::EditFast,
        recording_video: VideoEncodeConfig {
            quality: reencode_source_quality(output.video.quality),
            ..output.video
        },
        width: product.logical.0,
        height: product.logical.1,
        capture_origin_x: 0,
        capture_origin_y: 0,
        audio_tracks: product.tracks.iter().map(|t| t.manifest.clone()).collect(),
        pause_intervals: product
            .clock
            .pause_intervals()
            .into_iter()
            .map(|p| snow_recording_model::PauseInterval {
                start_ms: p.start_ms,
                end_ms: p.end_ms,
            })
            .collect(),
    };
    // Append directly to the source file, then rename on the same filesystem.
    snow_recording_model::write_recording_bundle_with_compact_audio(
        &product.video,
        &manifest,
        &assets,
    )?;
    std::fs::rename(&product.video, &path)?;
    Ok(DeferredRecordingSource {
        inner: Arc::new(SourceInner {
            path,
            duration_ms: product.duration_ms,
            config: output,
            active: Arc::new(AtomicBool::new(false)),
            discarded: AtomicBool::new(false),
            capture_report: product.encoder_report,
        }),
    })
}

pub(crate) fn start_audio(
    config: &DirectRecordingConfig,
    path: &Path,
    clock: &RecordingClock,
    audio_control: AudioControlHandle,
) -> Result<Option<AudioRecordingSession>> {
    if config.format.is_animated_image() {
        return Ok(None);
    }
    let mut tracks = Vec::new();
    if config.enable_system_audio {
        let mut track = AudioTrackConfig::system_default("system");
        track.required = cfg!(target_os = "macos");
        tracks.push(track);
    }
    if config.enable_microphone {
        let mut track = AudioTrackConfig::microphone_default("microphone");
        track.required = cfg!(target_os = "macos");
        tracks.push(track);
    }
    if tracks.is_empty() {
        return Ok(None);
    }
    Ok(Some(AudioRecordingSession::start_with_controls(
        AudioRecordingConfig {
            output_dir: path.join("audio"),
            tracks,
            ..Default::default()
        },
        clock.clone(),
        audio_control,
    )?))
}

#[cfg(not(target_os = "macos"))]
#[allow(clippy::too_many_arguments)]
fn run_capture(
    config: &DirectRecordingConfig,
    path: &Path,
    commands: Receiver<Command>,
    state: Arc<AtomicU8>,
    ready: Sender<()>,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<Mutex<Option<RecordingClock>>>,
    capture_controls: DeferredCaptureControls,
) -> Result<CaptureProduct> {
    use crate::direct::capture::{DirectCapture, DirectCaptureEvent, DirectFrame, follow_viewport};
    let follow = follow_viewport(config)?;
    let logical = config.output_dimensions();
    let coded = (logical.0.div_ceil(2) * 2, logical.1.div_ceil(2) * 2);
    let video = path.join("source.mp4");
    let inputs = path.join("inputs.bin");
    let index = path.join("video.index");
    let source = config.source_config(video.clone(), coded);
    let source_codec = source.codec;
    #[cfg(windows)]
    let mut negotiation = crate::gpu_startup::Negotiation::default();
    #[cfg(windows)]
    let native = {
        let result = gpu::prepare(config, follow, &source, logical, coded, &mut negotiation);
        negotiation.fallback(result)?
    };
    #[cfg(windows)]
    let (mut encoder, mut capture, mut gpu_canvas) = if let Some((capture, canvas, encoder)) =
        native
    {
        (encoder, DirectCapture::Gpu(capture), Some(canvas))
    } else {
        let capture = negotiation
            .take_capture_deadline()
            .map(|deadline| {
                DirectCapture::cpu_with_deadline(config, config.show_cursor, follow, Some(deadline))
            })
            .transpose()?;
        (
            StreamingEncoder::builder(source)
                .recording_source()
                .create()?,
            match capture {
                Some(capture) => capture,
                None => DirectCapture::cpu(config, config.show_cursor, follow)?,
            },
            None,
        )
    };
    #[cfg(not(windows))]
    let (mut encoder, capture) = (
        StreamingEncoder::builder(source)
            .recording_source()
            .create()?,
        DirectCapture::cpu(config, config.show_cursor, follow)?,
    );
    let clock = RecordingClock::new(Instant::now());
    clock.controller().mark_pause(clock.started_at());
    let mut audio = start_audio(config, path, &clock, capture_controls.audio)?;
    let mut input = InputRecorder::new(config, &inputs, logical)?;
    let origin = Instant::now();
    clock.controller().mark_resume(origin);
    input.reset(&clock, origin)?;
    let webcam = crate::webcam::DeferredWebcam::start(config, path, clock.clone());
    let mut paused = false;
    let mut fresh_since = origin;
    let mut stop = None;
    let mut queue = crate::capture_queue::CaptureQueue::default();
    let mut latest = None;
    let mut schedule = crate::output_schedule::OutputSchedule::new(config.output_fps);
    let mut canvas = CleanCanvas::new(logical, coded);
    let mut previous_generation = None;
    let mut source_changed = false;
    #[cfg(windows)]
    let mut recovery_reason: Option<String> = None;
    let mut admitted = false;
    let mut frame_index = FrameIndexWriter::new(&index, config.output_fps)?;
    let mut geometry = Vec::new();
    let mut geometry_generation = None;
    #[cfg(feature = "bench-pipeline-timing")]
    let mut source_trace = std::env::var_os("SNOW_BENCH_SOURCE_TRACE")
        .map(|path| -> std::io::Result<_> {
            let mut file = BufWriter::new(std::fs::File::create(path)?);
            writeln!(
                file,
                "pts,generation,duplicate,width,height,raw_marker,canvas_marker,raw_rgb,canvas_rgb"
            )?;
            Ok(file)
        })
        .transpose()?;
    *control_clock.lock().unwrap_or_else(|e| e.into_inner()) = Some(clock.clone());
    state.store(1, Ordering::Release);
    let _ = ready.send(());
    encoder.retain_failed_output();
    let capture_result = (|| -> Result<()> {
        while stop.is_none() {
            while let Ok(command) = commands.try_recv() {
                match command {
                    Command::Pause(at) if !paused => {
                        capture.pause();
                        input.reset(&clock, at)?;
                        queue.clear();
                        latest = None;
                        paused = true;
                    }
                    Command::Resume(at) if paused => {
                        fresh_since = at;
                        capture.resume();
                        input.reset(&clock, at)?;
                        paused = false;
                        previous_generation = None;
                    }
                    Command::Stop(at) => {
                        stop = Some(at);
                        break;
                    }
                    Command::Cancel => {
                        capture.stop();
                        return Err(ScreenRecorderError::ExportCanceled);
                    }
                    _ => {}
                }
            }
            if stop.is_some() {
                break;
            }
            // Stop is independent of the bounded control queue and must also wake
            // a source left paused by its last admitted command.
            if let Some(at) = stop_boundary.get().copied() {
                stop = Some(at);
                break;
            }
            if commands.is_empty() && state.load(Ordering::Acquire) == 3 {
                return Err(ScreenRecorderError::ExportCanceled);
            }
            #[cfg(windows)]
            if let Some(reason) = recovery_reason.take() {
                fresh_since = Instant::now();
                queue.clear();
                latest = None;
                previous_generation = None;
                geometry_generation = None;
                source_changed = false;
                gpu::recover(
                    &reason,
                    config,
                    follow,
                    &mut encoder,
                    &mut capture,
                    &mut gpu_canvas,
                    paused,
                )?;
                input.reset(&clock, fresh_since)?;
            }
            if paused {
                input.drain(&clock, true, fresh_since, None)?;
            }
            let wait = if paused {
                Duration::from_millis(10)
            } else {
                schedule.wait(clock.active_elapsed_duration(Instant::now()))
            };
            let first = match capture.recv_timeout(wait) {
                Ok(event) => Some(event),
                Err(snow_core::error::RecvTimeoutError::Timeout) => None,
                Err(snow_core::error::RecvTimeoutError::Disconnected) => {
                    #[cfg(windows)]
                    if gpu_canvas.is_some() {
                        recovery_reason = Some("clean GPU capture worker disconnected".into());
                        continue;
                    }
                    return Err(ScreenRecorderError::Encode(
                        "clean capture worker disconnected".into(),
                    ));
                }
            };
            for event in first
                .into_iter()
                .chain(std::iter::from_fn(|| capture.try_recv().ok()))
            {
                match event {
                    DirectCaptureEvent::Frame(frame)
                        if !paused
                            && frame
                                .metadata()
                                .observation_started_at()
                                .unwrap_or_else(|| {
                                    frame
                                        .metadata()
                                        .stream_timestamp()
                                        .map(|t| t.instant)
                                        .unwrap_or_else(Instant::now)
                                })
                                >= fresh_since =>
                    {
                        let observed =
                            frame
                                .metadata()
                                .observation_started_at()
                                .unwrap_or_else(|| {
                                    frame
                                        .metadata()
                                        .stream_timestamp()
                                        .map(|t| t.instant)
                                        .unwrap_or_else(Instant::now)
                                });
                        if !clock.is_active_at(observed) {
                            continue;
                        }
                        let at = frame.metadata().queued_at().unwrap_or_else(Instant::now);
                        queue.push((at, frame));
                    }
                    DirectCaptureEvent::Error(error) => {
                        #[cfg(windows)]
                        if gpu_canvas.is_some() && error.allows_backend_fallback() {
                            recovery_reason = Some(error.to_string());
                            break;
                        }
                        return Err(error.into());
                    }
                    DirectCaptureEvent::StreamEnded => {
                        #[cfg(windows)]
                        if gpu_canvas.is_some() {
                            recovery_reason =
                                Some("clean GPU capture stream ended unexpectedly".into());
                            break;
                        }
                        return Err(ScreenRecorderError::Encode(
                            "clean capture stream ended unexpectedly".into(),
                        ));
                    }
                    _ => {}
                }
            }
            #[cfg(windows)]
            if recovery_reason.is_some() {
                continue;
            }
            if paused {
                continue;
            }
            if let Some(at) = stop_boundary.get().copied() {
                stop = Some(at);
                break;
            }
            let Some(slot) =
                admit_source_slot(&mut schedule, &clock, &stop_boundary, &control_clock)
            else {
                continue;
            };
            #[cfg(windows)]
            if gpu_canvas.is_some()
                && let Err(cause) = encoder.poll_gpu_packets()
            {
                recovery_reason = Some(cause.to_string());
                continue;
            }
            while let Some((_, frame)) =
                queue.pop_if(|(at, _)| clock.active_elapsed_duration(*at) <= slot.at)
            {
                let generation = frame.metadata().content_generation();
                source_changed |= !admitted
                    || !frame.metadata().is_duplicate()
                    || previous_generation != generation;
                previous_generation = generation;
                latest = Some(frame);
            }
            if let Some(frame) = &latest {
                let now = Instant::now();
                let slot_ms = (u128::from(slot.pts) * 1000 / u128::from(config.output_fps)) as u64;
                input.write_pointer_samples(&clock, slot.at, None)?;
                input.begin_slot(slot_ms);
                input.update_geometry(
                    &clock,
                    now,
                    frame.dimensions(),
                    frame.metadata().capture_transform(),
                )?;
                if geometry_generation != Some(frame.metadata().configuration_generation()) {
                    // Moving viewports are streamed as PointerViewport input events.
                    // The encoded source is already a fixed canvas; retaining every
                    // pan in its footer would grow memory and the manifest without bound.
                    let retain_geometry = geometry_generation.is_none() || !config.follow_mouse;
                    geometry_generation = Some(frame.metadata().configuration_generation());
                    if retain_geometry && let Some(transform) = frame.metadata().capture_transform()
                    {
                        geometry.push(snow_recording_model::media::GeometryChange {
                            timestamp_ms: slot_ms,
                            generation: frame.metadata().configuration_generation(),
                            transform,
                            destination: fitted_rect(frame.dimensions(), logical)?,
                        });
                    }
                }
                input.drain(&clock, false, fresh_since, None)?;
                if let Some(cursor) = frame.metadata().cursor() {
                    input.cursor(&clock, now, cursor, frame.dimensions())?;
                }
                input.end_slot();
            }
            if encoder.needs_video_frame(source_changed)
                && let Some(frame) = &latest
            {
                match frame {
                    DirectFrame::Cpu(frame) => {
                        let pixels = canvas.compose(frame)?;
                        #[cfg(feature = "bench-pipeline-timing")]
                        if let Some(trace) = &mut source_trace {
                            let raw = source_pixel_probe(
                                frame.as_bytes(),
                                frame.dimensions(),
                                frame.pixel_format() == snow_capture::CapturePixelFormat::Bgra8,
                            );
                            let clean = source_pixel_probe(&pixels, coded, false);
                            writeln!(
                                trace,
                                "{},{:?},{},{},{},{:?},{:?},\"{:?}\",\"{:?}\"",
                                slot.pts,
                                frame.metadata().content_generation(),
                                frame.metadata().is_duplicate(),
                                frame.dimensions().0,
                                frame.dimensions().1,
                                raw.0,
                                clean.0,
                                raw.1,
                                clean.1,
                            )?;
                        }
                        canvas.pixels = encoder.push_raster_rgba_frame_at_pts(slot.pts, pixels)?;
                    }
                    #[cfg(windows)]
                    DirectFrame::Gpu(frame) => {
                        let submitted = (|| -> Result<bool> {
                            let Some(output) = encoder.allocate_gpu_frame()? else {
                                return Ok(false);
                            };
                            gpu_canvas
                                .as_mut()
                                .ok_or_else(|| invalid("missing clean GPU compositor"))?
                                .compose(frame, &output)?;
                            encoder.push_gpu_frame_at_pts(slot.pts, output)?;
                            Ok(true)
                        })();
                        match submitted {
                            Ok(true) => {}
                            Ok(false) => continue,
                            Err(cause) => {
                                recovery_reason = Some(cause.to_string());
                                continue;
                            }
                        }
                    }
                }
                capture_controls.viewport.publish(
                    frame.metadata().capture_transform(),
                    frame.metadata().follow_sample(),
                );
                source_changed = false;
                frame_index.push(slot.pts)?;
                admitted = true;
            }
        }
        Ok(())
    })();
    input.stop_pointer_samples();
    if let Err(cause) = capture_result {
        let failed_at = Instant::now();
        capture.stop();
        return Err(crate::capture_failure::preserve(
            &mut encoder,
            &clock,
            failed_at,
            cause,
        ));
    }
    let stop = stop.expect("stop boundary");
    let duration_ms = clock
        .active_elapsed_duration(stop)
        .as_nanos()
        .div_ceil(1_000_000)
        .max(1)
        .min(u128::from(u64::MAX)) as u64;
    let timeline = FinalizedTimeline::new(duration_ms, config.output_fps).map_err(invalid)?;
    clock.controller().mark_pause(stop);
    if let Some(audio) = &audio {
        audio.stop_at(stop);
    }
    if let Some(webcam) = webcam {
        webcam.finish(duration_ms);
    }
    capture.stop();
    encoder.retain_failed_output();
    if let Err(error) = input
        .write_pointer_samples(&clock, clock.active_elapsed_duration(stop), Some(stop))
        .and_then(|()| input.drain(&clock, true, fresh_since, Some(stop)))
    {
        return Err(crate::capture_failure::preserve(
            &mut encoder,
            &clock,
            stop,
            error,
        ));
    }
    if !admitted {
        return Err(ScreenRecorderError::Encode(
            "no screen frame was captured".into(),
        ));
    }
    let _ = timeline;
    let encoder_report = encoder.finish_at_duration_ms(duration_ms)?;
    #[cfg(windows)]
    let encoder_report = {
        let mut report = encoder_report;
        negotiation.apply(&mut report);
        report
    };
    let tracks = audio
        .take()
        .map(AudioRecordingSession::finish)
        .transpose()?
        .map(|a| a.tracks)
        .unwrap_or_default();
    input.finish()?;
    if encoder_report.recovery_count == 0 {
        frame_index.finish(duration_ms)?;
    } else {
        // Recovery can abandon submitted frames and insert a hold at zero.
        // Index decoded presentation order, including any offline reordering.
        drop(frame_index);
        rebuild_source_index(&video, &index, config.output_fps, duration_ms)?;
    }
    clock.controller().finalize(stop);
    let mut media = snow_recording_model::media::RecordedMedia::new(
        snow_media::ColorDescription::SRGB,
        snow_media::CursorMode::Separate,
        geometry,
    );
    media.discontinuities.extend(
        tracks
            .iter()
            .flat_map(|t| t.discontinuities.iter().cloned()),
    );
    Ok(CaptureProduct {
        duration_ms,
        logical,
        coded,
        media,
        clock,
        tracks,
        video,
        index,
        inputs,
        source_codec,
        encoder_report,
    })
}

#[cfg(all(not(target_os = "macos"), feature = "bench-pipeline-timing"))]
fn source_pixel_probe(pixels: &[u8], size: (u32, u32), bgra: bool) -> (Option<u32>, [u8; 3]) {
    let rgb_at = |x: u32, y: u32| -> [u8; 3] {
        let offset = (u64::from(y) * u64::from(size.0) + u64::from(x)) as usize * 4;
        let Some(pixel) = pixels.get(offset..offset + 4) else {
            return [0; 3];
        };
        if bgra {
            [pixel[2], pixel[1], pixel[0]]
        } else {
            [pixel[0], pixel[1], pixel[2]]
        }
    };
    let mut code = 0u32;
    if size.0 >= 528 && size.1 >= 96 {
        for bit in 0..32 {
            if rgb_at(24 + bit * 16, 80)[0] >= 128 {
                code |= 1 << bit;
            }
        }
    }
    (
        (code & 255 == 0xa5).then_some(code >> 8),
        rgb_at(size.0 / 2, size.1 / 2),
    )
}

/// Serialize only slot admission with accepted controls. A Stop that freezes
/// the clock at an exact grid boundary must not create an image at its exclusive end.
pub(crate) fn admit_source_slot(
    schedule: &mut crate::output_schedule::OutputSchedule,
    clock: &RecordingClock,
    stop_boundary: &OnceLock<Instant>,
    control_clock: &Mutex<Option<RecordingClock>>,
) -> Option<crate::output_schedule::OutputSlot> {
    let _admission = control_clock.lock().unwrap_or_else(|e| e.into_inner());
    if stop_boundary.get().is_some() {
        return None;
    }
    schedule.poll(clock.active_elapsed_duration(Instant::now()))
}

pub(crate) struct FrameIndexWriter {
    writer: BufWriter<std::fs::File>,
    fps: u32,
    last: Option<(u64, u64)>,
    count: u64,
}
impl FrameIndexWriter {
    pub fn new(path: &Path, fps: u32) -> Result<Self> {
        let mut writer = BufWriter::new(std::fs::File::create(path)?);
        writer.write_all(snow_recording_model::VIDEO_INDEX_MAGIC)?;
        Ok(Self {
            writer,
            fps,
            last: None,
            count: 0,
        })
    }
    fn write(&mut self, pts: u64, timestamp: u64, end: u64) -> Result<()> {
        self.writer.write_all(&self.count.to_le_bytes())?;
        self.writer.write_all(&timestamp.to_le_bytes())?;
        self.writer.write_all(
            &(end
                .saturating_sub(timestamp)
                .max(1)
                .min(u64::from(u32::MAX)) as u32)
                .to_le_bytes(),
        )?;
        self.count += 1;
        let _ = pts;
        Ok(())
    }
    pub fn push(&mut self, pts: u64) -> Result<()> {
        let timestamp = (u128::from(pts) * 1000 / u128::from(self.fps)) as u64;
        if let Some((last, at)) = self.last.replace((pts, timestamp)) {
            self.write(last, at, timestamp)?;
        }
        Ok(())
    }
    pub fn finish(mut self, duration: u64) -> Result<()> {
        if let Some((pts, at)) = self.last.take() {
            self.write(pts, at, duration)?;
        }
        self.writer.flush()?;
        Ok(())
    }
}

#[cfg(any(not(target_os = "macos"), test))]
fn rebuild_source_index(video: &Path, index: &Path, fps: u32, duration_ms: u64) -> Result<()> {
    use ffmpeg_next::{self as ffmpeg, Rescale};
    let error =
        |cause: String| ScreenRecorderError::Encode(format!("recovered source index: {cause}"));
    let mut input = ffmpeg::format::input(video).map_err(|e| error(e.to_string()))?;
    let stream = input
        .streams()
        .best(ffmpeg::media::Type::Video)
        .ok_or_else(|| error("missing video stream".into()))?;
    let stream_index = stream.index();
    let time_base = stream.time_base();
    let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())
        .and_then(|context| context.decoder().video())
        .map_err(|e| error(e.to_string()))?;
    let mut writer = FrameIndexWriter::new(index, fps)?;
    let mut last_pts = None;
    let mut receive = |decoder: &mut ffmpeg::decoder::Video| -> Result<()> {
        let mut frame = ffmpeg::frame::Video::empty();
        loop {
            match decoder.receive_frame(&mut frame) {
                Ok(()) => {}
                Err(ffmpeg::Error::Eof) => break,
                Err(ffmpeg::Error::Other { errno }) if errno == ffmpeg::error::EAGAIN => break,
                Err(cause) => return Err(error(cause.to_string())),
            }
            let pts = frame
                .timestamp()
                .or(frame.pts())
                .ok_or_else(|| error("missing frame timestamp".into()))?
                .rescale(time_base, (1, fps as i32));
            if pts < 0
                || last_pts.is_some_and(|last| pts <= last)
                || pts as u128 * 1000 >= u128::from(duration_ms) * u128::from(fps)
            {
                return Err(error(
                    "frame timestamps are outside the source timeline".into(),
                ));
            }
            writer.push(pts as u64)?;
            last_pts = Some(pts);
        }
        Ok(())
    };
    for (stream, packet) in input.packets() {
        if stream.index() == stream_index {
            decoder
                .send_packet(&packet)
                .map_err(|e| error(e.to_string()))?;
            receive(&mut decoder)?;
        }
    }
    decoder.send_eof().map_err(|e| error(e.to_string()))?;
    receive(&mut decoder)?;
    if last_pts.is_none() {
        return Err(error("no decoded video frames".into()));
    }
    writer.finish(duration_ms)
}

#[cfg(any(not(target_os = "macos"), test))]
struct CleanCanvas {
    logical: (u32, u32),
    coded: (u32, u32),
    pixels: RasterBuffer,
    scaled: RasterBuffer,
    resize: Option<snow_recording_export::resize::RecordingResizePlan>,
}
#[cfg(any(not(target_os = "macos"), test))]
impl CleanCanvas {
    fn new(logical: (u32, u32), coded: (u32, u32)) -> Self {
        Self {
            logical,
            coded,
            pixels: RasterBuffer::new(),
            scaled: RasterBuffer::new(),
            resize: None,
        }
    }
    fn compose(&mut self, frame: &snow_capture::CapturedFrame) -> Result<RasterBuffer> {
        let size = frame.dimensions();
        let destination = fitted_rect(size, self.logical)?;
        let bgra = frame.pixel_format() == snow_capture::CapturePixelFormat::Bgra8;
        if self
            .resize
            .as_ref()
            .is_none_or(|p| !p.matches(size, (destination.width, destination.height)))
        {
            self.resize = Some(snow_recording_export::resize::RecordingResizePlan::new(
                size.0,
                size.1,
                destination.width,
                destination.height,
            ));
        }
        self.pixels
            .resize(self.coded.0 as usize * self.coded.1 as usize * 4, 0);
        let fitted = (destination.width, destination.height);
        let plan = self.resize.as_ref().expect("source resize");
        if fitted == self.coded {
            // The common case writes directly into recycled encoder storage.
            // The area filter treats all channels independently, so BGRA can
            // be filtered before swizzling at the smaller output resolution.
            if size == fitted {
                crate::recording_canvas::copy_rgba(frame.as_bytes(), &mut self.pixels, bgra);
            } else {
                plan.resize_into(frame.as_bytes(), &mut self.pixels);
                if bgra {
                    for pixel in self.pixels.chunks_exact_mut(4) {
                        pixel.swap(0, 2);
                    }
                }
            }
            return Ok(std::mem::take(&mut self.pixels));
        }
        let source = if size == fitted {
            frame.as_bytes()
        } else {
            self.scaled
                .resize(fitted.0 as usize * fitted.1 as usize * 4, 0);
            plan.resize_into(frame.as_bytes(), &mut self.scaled);
            &self.scaled
        };
        crate::recording_canvas::place_rgba(
            source,
            destination,
            &mut self.pixels,
            self.coded.0 as usize * 4,
            bgra,
        );
        // 4:2:0 source padding replicates the last logical edge; final rendering crops it away.
        if self.coded.0 > self.logical.0 {
            for y in 0..self.logical.1 as usize {
                let edge = (y * self.coded.0 as usize + self.logical.0 as usize - 1) * 4;
                let color: [u8; 4] = self.pixels[edge..edge + 4].try_into().expect("pixel");
                self.pixels[edge + 4..edge + 8].copy_from_slice(&color);
            }
        }
        if self.coded.1 > self.logical.1 {
            let row = self.coded.0 as usize * 4;
            let from = (self.logical.1 as usize - 1) * row;
            self.pixels.copy_within(from..from + row, from + row);
        }
        Ok(std::mem::take(&mut self.pixels))
    }
}

/// Admission ordering is deterministic; original timestamps remain in each payload.
#[derive(Clone, Copy, PartialEq)]
struct InputGeometry {
    source: (u32, u32),
    desktop: DesktopRect,
    destination: PixelRect,
}
impl InputGeometry {
    fn pointer_view(self) -> PointerViewport {
        PointerViewport {
            desktop: self.desktop,
            content: self.destination,
        }
    }
}
fn project_canvas_point(
    point: (i32, i32),
    source: (u32, u32),
    destination: PixelRect,
) -> (i32, i32) {
    use snow_recording_effects::mouse_effects::scale_cursor_coordinate;
    let x = scale_cursor_coordinate(point.0, source.0, destination.width);
    let y = scale_cursor_coordinate(point.1, source.1, destination.height);
    (
        x.saturating_add(destination.x as i32),
        y.saturating_add(destination.y as i32),
    )
}
pub(crate) struct InputRecorder {
    follow_mouse: bool,
    fixed_pointer_trail: Option<FixedPointerTrail>,
    writer: InputStoreWriter,
    sequence: u64,
    last_ms: u64,
    logical: (u32, u32),
    region_origin: (i32, i32),
    geometry: InputGeometry,
    last_pointer_sample: Option<DesktopPointerSample>,
    mouse: Option<MouseHookObserver>,
    clicks: Receiver<MouseClickObservation>,
    mouse_positions: Option<MousePositionStream>,
    keyboard: Option<KeyboardInput>,
    style: Option<crate::KeyboardOverlayConfig>,
    include_modifiers: bool,
    keyboard_filter_config: snow_recording_effects::KeyboardFilterConfig,
    keyboard_filter: snow_recording_effects::keyboard_filter::KeyboardFilter,
    mouse_generation: u64,
    key_generation: u64,
    shapes: VecDeque<CursorShapeRecord>,
    last_shape: Option<u64>,
    #[cfg(not(target_os = "macos"))]
    raw_shapes: VecDeque<snow_cursor::CursorShape>,
    admission_ms: Option<u64>,
}
impl InputRecorder {
    pub fn new(config: &DirectRecordingConfig, path: &Path, logical: (u32, u32)) -> Result<Self> {
        let (click_tx, clicks) = crossbeam_channel::bounded(128);
        let mouse = (config.mouse_click_rgba[3] != 0
            || config.record_mouse_clicks
            || config.record_mouse_scrolling)
            .then(|| {
                if config.follow_mouse {
                    MouseHookObserver::start_desktop(click_tx)
                } else {
                    MouseHookObserver::start(
                        (
                            config.region.x,
                            config.region.y,
                            config.region.width,
                            config.region.height,
                        ),
                        click_tx,
                    )
                }
            })
            .transpose()
            .map_err(ScreenRecorderError::Encode)?;
        let keyboard = (config.show_keyboard && config.keyboard.is_some())
            .then(KeyboardInput::start)
            .transpose()
            .map_err(ScreenRecorderError::Encode)?;
        let mouse_positions = config
            .needs_mouse_positions()
            .then(|| MousePositionStream::start(config.effective_mouse_effects_fps()))
            .transpose()?;
        let mut recorder = Self {
            follow_mouse: config.follow_mouse,
            fixed_pointer_trail: (!config.follow_mouse && config.mouse_trail_rgba[3] != 0)
                .then(|| FixedPointerTrail::new(config.mouse_trail_duration_ms)),
            writer: InputStoreWriter::new(path)?,
            sequence: 0,
            last_ms: 0,
            logical,
            region_origin: if config.follow_mouse {
                (0, 0)
            } else {
                (config.region.x, config.region.y)
            },
            last_pointer_sample: None,
            geometry: InputGeometry {
                source: (config.region.width, config.region.height),
                desktop: config.region.desktop_rect(),
                destination: fitted_rect((config.region.width, config.region.height), logical)?,
            },
            mouse,
            clicks,
            mouse_positions,
            keyboard,
            style: config.keyboard.clone(),
            include_modifiers: config
                .keyboard_filter
                .include_mouse_modifiers(config.show_keyboard),
            keyboard_filter_config: config.keyboard_filter,
            keyboard_filter: Default::default(),
            mouse_generation: 0,
            key_generation: 0,
            shapes: VecDeque::new(),
            last_shape: None,
            #[cfg(not(target_os = "macos"))]
            raw_shapes: VecDeque::new(),
            admission_ms: None,
        };
        recorder.push_at(
            0,
            RecordedInput::DesktopPointerViewport(recorder.geometry.pointer_view()),
        )?;
        Ok(recorder)
    }
    pub fn push(
        &mut self,
        clock: &RecordingClock,
        at: Instant,
        event: RecordedInput,
    ) -> Result<()> {
        let timestamp_ms = self
            .admission_ms
            .unwrap_or_else(|| clock.active_elapsed_ms(at));
        self.push_at(timestamp_ms, event)
    }

    fn push_at(&mut self, timestamp_ms: u64, event: RecordedInput) -> Result<()> {
        let timestamp_ms = timestamp_ms.max(self.last_ms);
        self.writer.push(&RecordedInputEvent {
            timestamp_ms,
            sequence: self.sequence,
            event,
        })?;
        self.sequence = self
            .sequence
            .checked_add(1)
            .ok_or_else(|| invalid("input sequence overflow"))?;
        self.last_ms = timestamp_ms;
        Ok(())
    }
    pub fn reset(&mut self, clock: &RecordingClock, at: Instant) -> Result<()> {
        self.write_pointer_samples(clock, clock.active_elapsed_duration(at), Some(at))?;
        if let Some(mouse) = &self.mouse_positions {
            mouse.reset(clock.is_active_at(at).then_some(at));
        }
        self.keyboard_filter.reset();
        while self.clicks.try_recv().is_ok() {}
        if let Some(keyboard) = &self.keyboard {
            keyboard.reset();
        }
        self.last_shape = None;
        self.reset_pointer_history();
        self.push(clock, at, RecordedInput::Reset)
    }
    fn reset_pointer_history(&mut self) {
        self.last_pointer_sample = None;
        if let Some(trail) = &mut self.fixed_pointer_trail {
            trail.reset();
        }
    }
    pub fn begin_slot(&mut self, timestamp_ms: u64) {
        self.admission_ms = Some(timestamp_ms);
    }
    pub fn end_slot(&mut self) {
        self.admission_ms = None;
    }
    pub fn drain(
        &mut self,
        clock: &RecordingClock,
        paused: bool,
        since: Instant,
        end: Option<Instant>,
    ) -> Result<()> {
        let now = Instant::now();
        let generation = self.mouse.as_ref().map_or(0, MouseHookObserver::generation);
        let key_generation = self
            .keyboard
            .as_ref()
            .map_or(0, |k| k.generation.load(Ordering::Acquire));
        if generation != self.mouse_generation || key_generation != self.key_generation {
            self.mouse_generation = generation;
            self.key_generation = key_generation;
            self.keyboard_filter.reset();
            self.push(clock, now, RecordedInput::KeyboardReset)?;
        }
        let accept = |at: Instant| {
            !paused && at >= since && end.is_none_or(|end| at <= end) && clock.is_active_at(at)
        };
        while let Ok(event) = self.clicks.try_recv() {
            if !accept(event.at) {
                continue;
            }
            let at_ms = clock.active_elapsed_ms(event.at);
            let key = if let Some(style) = &self.style {
                key_record(event.event(at_ms, style, self.include_modifiers))
            } else {
                KeyEventRecord {
                    at_ms,
                    key: event.button.key(),
                    down: event.down,
                    label: event.button.label().into(),
                    modifiers: Vec::new(),
                }
            };
            if event.button.scroll_direction().is_some() {
                self.push(clock, now, RecordedInput::Scroll(key))?;
                continue;
            }
            let (x, y) = self.hook_point((event.x, event.y));
            let button = match event.button {
                ObservedMouseButton::Left => InputMouseButton::Left,
                ObservedMouseButton::Right => InputMouseButton::Right,
                ObservedMouseButton::Middle => InputMouseButton::Middle,
                ObservedMouseButton::Button4 => InputMouseButton::Button4,
                ObservedMouseButton::Button5 => InputMouseButton::Button5,
                ObservedMouseButton::ScrollUp | ObservedMouseButton::ScrollDown => {
                    unreachable!("scroll handled above")
                }
            };
            self.push(
                clock,
                now,
                RecordedInput::Click(RecordedMouseClick {
                    x,
                    y,
                    button,
                    down: event.down,
                    key,
                }),
            )?;
        }
        let events = self
            .keyboard
            .as_ref()
            .map(|k| k.receiver.try_iter().collect::<Vec<KeyObservation>>())
            .unwrap_or_default();
        for event in events {
            if !accept(event.at) || event.generation != self.key_generation {
                continue;
            }
            if let Some(style) = &self.style
                && let Some(key) = filtered_key_record(
                    &mut self.keyboard_filter,
                    self.keyboard_filter_config,
                    event.event(clock.active_elapsed_ms(event.at), style),
                )
            {
                self.push(clock, now, key)?;
            }
        }
        Ok(())
    }

    /// Publish every due sample before the next slot changes the viewport.
    pub fn write_pointer_samples(
        &mut self,
        clock: &RecordingClock,
        through: Duration,
        stop: Option<Instant>,
    ) -> Result<()> {
        if let Some(mouse) = &self.mouse_positions {
            let view = self.geometry.pointer_view();
            for mut sample in mouse.take_through(clock, through, stop) {
                if let Some(trail) = &mut self.fixed_pointer_trail {
                    for edge in trail.edges(view, sample).into_iter().flatten() {
                        // The crossing only becomes known when this observation arrives.
                        self.push_at(sample.at_ms, RecordedInput::PointerTrailEdge(edge))?;
                    }
                }
                if !self.follow_mouse && !sample.position.is_some_and(|p| view.contains(p)) {
                    sample.position = None;
                    sample.cursor_visible = false;
                }
                if self.last_pointer_sample.is_some_and(|last| {
                    (!sample.break_before || sample.position.is_none())
                        && last.position == sample.position
                        && last.cursor_visible == sample.cursor_visible
                }) {
                    continue;
                }
                self.push_at(sample.at_ms, RecordedInput::DesktopPointerSample(sample))?;
                self.last_pointer_sample = Some(sample);
            }
        }
        Ok(())
    }

    pub fn stop_pointer_samples(&mut self) {
        if let Some(mouse) = &mut self.mouse_positions {
            mouse.stop();
        }
    }
    fn point(&self, point: (i32, i32), source: (u32, u32)) -> (i32, i32) {
        project_canvas_point(point, source, self.geometry.destination)
    }
    fn hook_point(&self, point: (i32, i32)) -> (i32, i32) {
        let desktop = self.geometry.desktop;
        let x = (f64::from(point.0) + f64::from(self.region_origin.0) - desktop.x)
            * f64::from(self.geometry.source.0)
            / desktop.width;
        let y = (f64::from(point.1) + f64::from(self.region_origin.1) - desktop.y)
            * f64::from(self.geometry.source.1)
            / desktop.height;
        self.point((x.round() as i32, y.round() as i32), self.geometry.source)
    }
    pub fn update_geometry(
        &mut self,
        clock: &RecordingClock,
        at: Instant,
        source: (u32, u32),
        transform: Option<DesktopTransform>,
    ) -> Result<bool> {
        let geometry = InputGeometry {
            source,
            desktop: transform.map_or(self.geometry.desktop, |t| t.source),
            destination: fitted_rect(source, self.logical)?,
        };
        if self.geometry != geometry {
            if self.follow_mouse {
                // Native macOS records already include the scale in their shape identity.
                // Other backends reuse the source bitmap ID when changing raster sizes.
                #[cfg(not(target_os = "macos"))]
                if self.geometry.source != geometry.source
                    || self.geometry.destination != geometry.destination
                    || self.geometry.desktop.width != geometry.desktop.width
                    || self.geometry.desktop.height != geometry.desktop.height
                {
                    self.last_shape = None;
                    self.shapes.clear();
                }
            } else {
                self.keyboard_filter.reset();
                self.last_shape = None;
                self.shapes.clear();
                self.push(clock, at, RecordedInput::Reset)?;
                self.reset_pointer_history();
            }
            self.push(
                clock,
                at,
                RecordedInput::DesktopPointerViewport(geometry.pointer_view()),
            )?;
            self.geometry = geometry;
            return Ok(true);
        }
        Ok(false)
    }
    #[cfg(not(target_os = "macos"))]
    pub fn cursor(
        &mut self,
        clock: &RecordingClock,
        at: Instant,
        cursor: &snow_cursor::AttachedCursorSample,
        source: (u32, u32),
    ) -> Result<()> {
        let shape_id = cursor.shape_id().map(|id| id.get());
        if let Some(shape) = cursor.shape.embedded_shape()
            && !self.raw_shapes.iter().any(|s| s.shape_id == shape.shape_id)
        {
            if self.raw_shapes.len() == 8 {
                self.raw_shapes.pop_front();
            }
            self.raw_shapes.push_back(shape.clone());
        }
        if let Some(id) = shape_id
            && !self.shapes.iter().any(|shape| shape.shape_id == id)
        {
            let shape = self
                .raw_shapes
                .iter()
                .find(|s| s.shape_id.get() == id)
                .ok_or_else(|| {
                    ScreenRecorderError::Encode("captured cursor shape is unavailable".into())
                })?;
            let scale = (
                self.geometry.destination.width as f64 / source.0 as f64,
                self.geometry.destination.height as f64 / source.1 as f64,
            );
            let width = (u64::from(shape.width) * u64::from(self.geometry.destination.width)
                / u64::from(source.0))
            .max(1) as u32;
            let height = (u64::from(shape.height) * u64::from(self.geometry.destination.height)
                / u64::from(source.1))
            .max(1) as u32;
            let mut pixels = vec![0; width as usize * height as usize * 4];
            snow_recording_export::resize::NearestResizePlan::new(
                shape.width,
                shape.height,
                width,
                height,
            )
            .resize_into(&shape.shape_rgba, &mut pixels);
            let record = CursorShapeRecord {
                shape_id: shape.shape_id.get(),
                hotspot_x: ((shape.hotspot_x as f64 * scale.0).round() as u32).min(width - 1),
                hotspot_y: ((shape.hotspot_y as f64 * scale.1).round() as u32).min(height - 1),
                width,
                height,
                mode: match shape.composition_mode {
                    snow_cursor::CursorCompositionMode::AlphaBlend => {
                        CursorShapeCompositionMode::AlphaBlend
                    }
                    snow_cursor::CursorCompositionMode::MaskedColor => {
                        CursorShapeCompositionMode::MaskedColor
                    }
                },
                shape_rgba: pixels,
            };
            self.cache_shape(record);
        }
        if shape_id != self.last_shape
            && let Some(id) = shape_id
        {
            let shape = self
                .shapes
                .iter()
                .find(|s| s.shape_id == id)
                .cloned()
                .ok_or_else(|| {
                    ScreenRecorderError::Encode("captured cursor shape is unavailable".into())
                })?;
            self.push(clock, at, RecordedInput::CursorShape(shape))?;
        }
        self.last_shape = shape_id;
        let (x, y) = self.point((cursor.x, cursor.y), source);
        self.push(
            clock,
            at,
            RecordedInput::Cursor(CursorFrameRecord {
                timestamp_ms: self
                    .admission_ms
                    .unwrap_or_else(|| clock.active_elapsed_ms(at)),
                x,
                y,
                visible: cursor.visible,
                shape_id,
            }),
        )
    }
    pub fn cache_shape(&mut self, shape: CursorShapeRecord) {
        if let Some(index) = self
            .shapes
            .iter()
            .position(|s| s.shape_id == shape.shape_id)
        {
            self.shapes.remove(index);
        }
        if self.shapes.len() == 8 {
            self.shapes.pop_front();
        }
        self.shapes.push_back(shape);
    }
    #[cfg(target_os = "macos")]
    pub fn native_cursor(
        &mut self,
        clock: &RecordingClock,
        at: Instant,
        shape: Option<CursorShapeRecord>,
        frame: CursorFrameRecord,
    ) -> Result<()> {
        if let Some(shape) = shape {
            self.cache_shape(shape);
        }
        if frame.shape_id != self.last_shape
            && let Some(id) = frame.shape_id
        {
            let shape = self
                .shapes
                .iter()
                .find(|s| s.shape_id == id)
                .cloned()
                .ok_or_else(|| {
                    ScreenRecorderError::Encode("native cursor shape is unavailable".into())
                })?;
            self.push(clock, at, RecordedInput::CursorShape(shape))?;
        }
        self.last_shape = frame.shape_id;
        self.push(clock, at, RecordedInput::Cursor(frame))
    }
    pub fn finish(self) -> Result<()> {
        self.writer.finish()?;
        Ok(())
    }
}
fn filtered_key_record(
    filter: &mut snow_recording_effects::keyboard_filter::KeyboardFilter,
    config: snow_recording_effects::KeyboardFilterConfig,
    event: snow_recording_effects::keyboard_overlay::KeyEvent,
) -> Option<RecordedInput> {
    filter
        .event(config, event)
        .map(|key| RecordedInput::Key(key_record(key)))
}

fn key_record(event: snow_recording_effects::keyboard_overlay::KeyEvent) -> KeyEventRecord {
    KeyEventRecord {
        at_ms: event.at_ms,
        key: event.key,
        down: event.down,
        label: event.label,
        modifiers: event.modifiers,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn input_store_keeps_samples_before_viewport_changes_and_stop() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("sampled-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.follow_mouse = true;
        config.region = crate::RecordingRegion::new(-200, 10, 100, 100);
        let mut input = InputRecorder::new(&config, &path, (200, 200)).unwrap();
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let at = |ms| origin + Duration::from_millis(ms);
        input.mouse_positions = Some(MousePositionStream::from_test_positions([
            (at(8), Some((-175.0, 35.0))),
            (at(16), Some((-150.0, 35.0))),
            (at(18), Some((-150.0, 35.0))),
            (at(25), Some((-125.0, 60.0))),
            (at(26), Some((-115.0, 60.0))),
        ]));
        input
            .write_pointer_samples(&clock, Duration::from_millis(20), None)
            .unwrap();
        let mut source = config.region.desktop_rect();
        source.x += 50.0;
        input
            .update_geometry(
                &clock,
                at(20),
                (100, 100),
                Some(DesktopTransform::new(source, PixelSize::new(100, 100).unwrap()).unwrap()),
            )
            .unwrap();
        input
            .write_pointer_samples(&clock, Duration::from_millis(26), Some(at(26)))
            .unwrap();
        input.finish().unwrap();
        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        let read_view = |reader: &mut snow_recording_model::InputStoreReader| {
            let event = reader.next_event().unwrap().unwrap();
            let RecordedInput::DesktopPointerViewport(view) = event.event else {
                panic!("expected desktop viewport")
            };
            (event.timestamp_ms, view)
        };
        let (time, mut view) = read_view(&mut reader);
        assert_eq!(time, 0);
        for (ms, desktop, expected) in [
            (8, (-175.0, 35.0), (50, 50)),
            (16, (-150.0, 35.0), (100, 50)),
            (25, (-125.0, 60.0), (50, 100)),
        ] {
            if ms == 25 {
                let (time, next) = read_view(&mut reader);
                assert_eq!(time, 20);
                view = next;
            }
            let event = reader.next_event().unwrap().unwrap();
            let RecordedInput::DesktopPointerSample(sample) = event.event else {
                panic!("expected a desktop mouse sample")
            };
            assert_eq!(
                (event.timestamp_ms, sample.at_ms, sample.position),
                (ms, ms, Some(desktop))
            );
            assert_eq!(sample.in_view(view).position, Some(expected));
        }
        assert!(reader.next_event().unwrap().is_none());
    }

    #[test]
    fn follow_mouse_deferred_replays_the_pointer_on_the_first_panned_frame() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("sampled-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.follow_mouse = true;
        config.region = crate::RecordingRegion::new(0, 0, 100, 100);
        let size = (100, 100);
        let mut input = InputRecorder::new(&config, &path, size).unwrap();
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let at = |ms| origin + Duration::from_millis(ms);
        input.mouse_positions = Some(MousePositionStream::from_test_positions([(
            at(30),
            Some((150.0, 50.0)),
        )]));

        input
            .push(
                &clock,
                at(10),
                RecordedInput::Click(RecordedMouseClick {
                    x: 95,
                    y: 40,
                    button: InputMouseButton::Left,
                    down: true,
                    key: KeyEventRecord {
                        at_ms: 10,
                        key: 1,
                        down: true,
                        label: "Left".into(),
                        modifiers: Vec::new(),
                    },
                }),
            )
            .unwrap();
        input
            .write_pointer_samples(&clock, Duration::from_millis(33), None)
            .unwrap();
        input.begin_slot(33);
        let mut source = config.region.desktop_rect();
        source.x = 100.0;
        let transform = DesktopTransform::new(source, PixelSize::new(100, 100).unwrap()).unwrap();
        input
            .update_geometry(&clock, at(34), size, Some(transform))
            .unwrap();
        let cursor_rgba = [15, 35, 255, 255];
        for event in [
            RecordedInput::CursorShape(CursorShapeRecord {
                shape_id: 1,
                hotspot_x: 0,
                hotspot_y: 0,
                width: 1,
                height: 1,
                mode: snow_recording_model::CursorShapeCompositionMode::AlphaBlend,
                shape_rgba: cursor_rgba.to_vec(),
            }),
            RecordedInput::Cursor(CursorFrameRecord {
                timestamp_ms: 33,
                x: 60,
                y: 60,
                visible: true,
                shape_id: Some(1),
            }),
        ] {
            input.push(&clock, at(34), event).unwrap();
        }
        input.finish().unwrap();

        config.mouse_click_rgba = [255, 64, 64, 255];
        config.show_cursor = true;
        config.mouse_highlight_rgba = [255, 255, 0, 128];
        let mut effects = snow_recording_effects::recorded::RecordedEffects::new(
            config.render_config(size, PlaybackOverlay::None),
            size,
            None,
        )
        .unwrap();
        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        while let Some(event) = reader.next_event().unwrap() {
            if let RecordedInput::DesktopPointerSample(sample) = &event.event
                && sample.position.is_some()
            {
                assert_eq!((event.timestamp_ms, sample.at_ms), (30, 30));
            }
            effects.observe(&event).unwrap();
        }
        let click = effects.input_effects.clicks.front().unwrap();
        assert_eq!((click.x, click.y, click.timestamp_ms), (-5, 40, 10));
        let tiles = effects
            .render_tiles(snow_recording_model::RenderFrame {
                timestamp_ms: 33,
                index: 1,
                pts: 1,
                progress: 0.0,
            })
            .unwrap();
        let pixel = |x: usize, y: usize| &tiles[0].pixels[(y * 128 + x) * 4..][..4];
        assert_eq!(pixel(50, 50), cursor_rgba);
        assert_ne!(pixel(51, 50), [0; 4]);
    }

    #[test]
    fn follow_mouse_deferred_geometry_preserves_input_and_records_reprojection() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("follow-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.follow_mouse = true;
        config.region = crate::RecordingRegion::new(-200, 10, 100, 100);
        let mut input = InputRecorder::new(&config, &path, (200, 200)).unwrap();
        assert_eq!(input.hook_point((-150, 60)), (100, 100));
        let clock = RecordingClock::new(Instant::now());
        input
            .push_at(
                0,
                RecordedInput::Click(RecordedMouseClick {
                    x: 100,
                    y: 100,
                    button: InputMouseButton::Left,
                    down: true,
                    key: KeyEventRecord {
                        at_ms: 0,
                        key: 1,
                        down: true,
                        label: "Left".into(),
                        modifiers: vec![],
                    },
                }),
            )
            .unwrap();
        let source = DesktopRect {
            space: input.geometry.desktop.space,
            x: -150.0,
            y: 30.0,
            width: 50.0,
            height: 50.0,
        };
        let transform = DesktopTransform::new(source, PixelSize::new(50, 50).unwrap()).unwrap();
        assert!(
            input
                .update_geometry(&clock, Instant::now(), (50, 50), Some(transform))
                .unwrap()
        );
        assert_eq!(input.hook_point((-150, 60)), (0, 120));
        assert!(
            !input
                .update_geometry(&clock, Instant::now(), (50, 50), Some(transform))
                .unwrap()
        );
        input.writer.finish().unwrap();
        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        config.mouse_click_rgba = [255; 4];
        let mut replay = snow_recording_effects::RecordedEffects::new(
            config.render_config((200, 200), PlaybackOverlay::None),
            (200, 200),
            None,
        )
        .unwrap();
        for is_view in [true, false, true] {
            let event = reader.next_event().unwrap().unwrap();
            assert_eq!(
                matches!(event.event, RecordedInput::DesktopPointerViewport(_)),
                is_view
            );
            replay.observe(&event).unwrap();
        }
        let click = replay.input_effects.clicks.front().unwrap();
        assert_eq!((click.x, click.y, click.timestamp_ms), (0, 120, 0));
        assert!(reader.next_event().unwrap().is_none());
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn follow_mouse_deferred_retains_the_native_cursor_shape_across_backing_scale_changes() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("follow-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.follow_mouse = true;
        config.region = crate::RecordingRegion::new(0, 0, 80, 60);
        let mut input = InputRecorder::new(&config, &path, (80, 60)).unwrap();
        let at = Instant::now();
        let clock = RecordingClock::new(at);
        let shape = CursorShapeRecord {
            shape_id: 1,
            width: 1,
            height: 1,
            hotspot_x: 0,
            hotspot_y: 0,
            mode: snow_recording_model::CursorShapeCompositionMode::AlphaBlend,
            shape_rgba: vec![255; 4],
        };
        let cursor = CursorFrameRecord {
            timestamp_ms: 0,
            x: 40,
            y: 30,
            visible: true,
            shape_id: Some(shape.shape_id),
        };
        input
            .native_cursor(&clock, at, Some(shape), cursor.clone())
            .unwrap();

        let mut desktop = config.region.desktop_rect();
        desktop.x += desktop.width;
        let retina = DesktopTransform::new(desktop, PixelSize::new(160, 120).unwrap()).unwrap();
        assert!(
            input
                .update_geometry(&clock, at, (160, 120), Some(retina))
                .unwrap()
        );
        input.native_cursor(&clock, at, None, cursor).unwrap();
        input.finish().unwrap();

        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        let mut shapes = 0;
        let mut cursors = 0;
        while let Some(event) = reader.next_event().unwrap() {
            match event.event {
                RecordedInput::CursorShape(_) => shapes += 1,
                RecordedInput::Cursor(frame) => {
                    assert_eq!(frame.shape_id, Some(1));
                    cursors += 1;
                }
                _ => {}
            }
        }
        assert_eq!((shapes, cursors), (1, 2));
    }

    #[test]
    fn fixed_highlight_store_omits_off_crop_motion_and_restarts_after_reset() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("highlight-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.show_cursor = true;
        config.mouse_highlight_rgba = [255; 4];
        config.region = crate::RecordingRegion::new(-100, 0, 100, 100);
        let clock = RecordingClock::new(Instant::now());
        let at = |ms| clock.started_at() + Duration::from_millis(ms);
        let mut input = InputRecorder::new(&config, &path, (100, 100)).unwrap();
        input.mouse_positions = Some(MousePositionStream::from_test_positions([
            (at(1), Some((-10.5, 4.0))),
            (at(2), Some((20.0, 5.0))),
            (at(3), Some((800.0, 500.0))),
            (at(4), Some((-4.0, 7.0))),
        ]));
        input
            .write_pointer_samples(&clock, Duration::from_millis(4), None)
            .unwrap();
        input.reset(&clock, at(5)).unwrap();
        input.mouse_positions = Some(MousePositionStream::from_test_positions([(
            at(6),
            Some((-4.0, 7.0)),
        )]));
        input
            .write_pointer_samples(&clock, Duration::from_millis(6), None)
            .unwrap();
        input.finish().unwrap();
        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        let mut samples = Vec::new();
        let mut view_times = Vec::new();
        while let Some(event) = reader.next_event().unwrap() {
            match event.event {
                RecordedInput::DesktopPointerSample(sample) => {
                    samples.push((sample.at_ms, sample.position))
                }
                RecordedInput::DesktopPointerViewport(_) => view_times.push(event.timestamp_ms),
                RecordedInput::Reset => assert_eq!(event.timestamp_ms, 5),
                _ => panic!("unexpected highlight event"),
            }
        }
        assert_eq!(
            samples,
            [
                (1, Some((-10.5, 4.0))),
                (2, None),
                (4, Some((-4.0, 7.0))),
                (6, Some((-4.0, 7.0)))
            ]
        );
        assert_eq!(view_times, [0]);
    }

    #[test]
    fn fixed_trail_store_keeps_crossings_and_omits_off_crop_coordinates() {
        use snow_recording_effects::RecordedEffects;
        use snow_recording_model::{InputStoreReader, RenderFrame};

        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("trail-inputs");
        let mut config = test_config(directory.path().join("out.mp4"));
        config.show_cursor = false;
        config.mouse_trail_rgba = [255, 64, 80, 255];
        config.region = crate::RecordingRegion::new(-100, -50, 100, 100);
        let size = (100, 100);
        let clock = RecordingClock::new(Instant::now());
        let at = |ms| clock.started_at() + Duration::from_millis(ms);
        let desktop = |(x, y): (i32, i32)| (f64::from(x - 100), f64::from(y - 50));
        let stream = |positions: &[(u64, Option<(i32, i32)>)]| {
            MousePositionStream::from_test_positions(
                positions
                    .iter()
                    .map(|&(ms, point)| (at(ms), point.map(desktop))),
            )
        };
        let mut input = InputRecorder::new(&config, &path, size).unwrap();
        input.mouse_positions = Some(stream(&[
            (0, Some((20, 20))),
            (16, Some((70, 20))),
            (32, Some((140, 20))),
            (48, Some((150, 50))),
            (64, Some((140, 80))),
            (80, Some((70, 80))),
            (96, Some((20, 80))),
            (112, None),
            (128, Some((150, 50))),
            (160, Some((-50, 50))),
            (176, Some((-120, 65))),
            (192, Some((-150, 30))),
        ]));
        for ms in [32, 64, 96, 160] {
            input
                .write_pointer_samples(&clock, Duration::from_millis(ms), None)
                .unwrap();
        }
        input.reset(&clock, at(200)).unwrap();
        input.mouse_positions = Some(stream(&[
            (220, Some((150, 30))),
            (720, Some((150, 30))),
            (736, Some((-50, 30))),
        ]));
        input
            .write_pointer_samples(&clock, Duration::from_millis(736), None)
            .unwrap();
        input.finish().unwrap();

        let mut reader = InputStoreReader::open(&path).unwrap();
        let mut events = Vec::new();
        let mut positions = Vec::new();
        let mut edges = Vec::new();
        while let Some(event) = reader.next_event().unwrap() {
            match event.event {
                RecordedInput::DesktopPointerSample(sample) => {
                    if let Some(point) = sample.position {
                        positions.push((sample.at_ms, point));
                    }
                }
                RecordedInput::PointerTrailEdge(edge) => edges.push((
                    event.timestamp_ms,
                    edge.at_ms,
                    edge.position,
                    edge.break_before,
                )),
                RecordedInput::DesktopPointerViewport(_) | RecordedInput::Reset => {}
                _ => panic!("unexpected pointer event"),
            }
            events.push(event);
        }
        assert_eq!(
            positions,
            [
                (0, (20, 20)),
                (16, (70, 20)),
                (80, (70, 80)),
                (96, (20, 80))
            ]
            .map(|(at, point)| (at, desktop(point)))
        );
        assert_eq!(
            edges,
            [
                (32, 23, desktop((100, 20)), false),
                (80, 73, desktop((100, 80)), true),
                (160, 136, desktop((100, 50)), true),
                (160, 152, desktop((0, 50)), false),
            ]
        );

        let mut effects = RecordedEffects::new(
            config.render_config(size, PlaybackOverlay::None),
            size,
            None,
        )
        .unwrap();
        let mut events = events.iter().peekable();
        let mut render = |at_ms| {
            while events
                .peek()
                .is_some_and(|event| event.timestamp_ms <= at_ms)
            {
                effects.observe(events.next().unwrap()).unwrap();
            }
            let mut rgba = vec![0; 100 * 100 * 4];
            effects
                .apply_rgba(
                    &mut rgba,
                    RenderFrame {
                        index: at_ms,
                        pts: at_ms,
                        timestamp_ms: at_ms,
                        progress: 0.0,
                    },
                )
                .unwrap();
            rgba
        };
        let red = |rgba: &[u8], x: usize, y: usize| rgba[(y * 100 + x) * 4];
        let around_crop = render(96);
        assert!(red(&around_crop, 99, 20) > 0, "trail reaches the exit edge");
        assert!(
            red(&around_crop, 99, 80) > 0,
            "trail resumes at the entry edge"
        );
        assert!((0..100).all(|x| red(&around_crop, x, 50) == 0));

        let before_crossing = render(159);
        assert!((0..100).all(|x| red(&before_crossing, x, 50) == 0));
        let across_crop = render(160);
        assert!((0..100).all(|x| red(&across_crop, x, 50) > 0));
        assert!(render(220).iter().all(|&value| value == 0));
        assert!(render(736).iter().all(|&value| value == 0));
    }

    #[test]
    fn deferred_input_store_excludes_filtered_keys_and_keeps_complete_shortcuts() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("filtered-inputs");
        let mut writer = InputStoreWriter::new(&path).unwrap();
        let mut filter = snow_recording_effects::keyboard_filter::KeyboardFilter::default();
        let config = snow_recording_effects::KeyboardFilterConfig {
            record_number_keys: false,
            record_letters_and_symbols: false,
            ..Default::default()
        };
        let input = |at_ms, key, down, modifiers| KeyEventRecord {
            at_ms,
            key,
            down,
            label: format!("key {key}"),
            modifiers,
        };
        let events = [
            input(0, 0x41, true, vec![]),
            input(1, 0x41, false, vec![]),
            input(2, 0x31, true, vec![]),
            input(3, 0x31, false, vec![]),
            input(4, 0xa2, true, vec![(0xa2, "Left Ctrl".into())]),
            input(5, 0x43, true, vec![(0xa2, "Left Ctrl".into())]),
            input(6, 0xa2, false, vec![]),
            input(7, 0x43, false, vec![]),
            input(8, 0x32, true, vec![(0xa0, "Left Shift".into())]),
            input(9, 0x32, false, vec![]),
            input(10, 0x45, true, vec![(0xa5, "AltGr".into())]),
            input(11, 0x45, false, vec![]),
        ];
        for (sequence, event) in events.into_iter().enumerate() {
            let at_ms = event.at_ms;
            if let Some(event) = filtered_key_record(&mut filter, config, event) {
                writer
                    .push(&RecordedInputEvent {
                        timestamp_ms: at_ms,
                        sequence: sequence as u64,
                        event,
                    })
                    .unwrap();
            }
        }
        writer.finish().unwrap();
        let mut reader = snow_recording_model::InputStoreReader::open(&path).unwrap();
        let mut recorded = Vec::new();
        while let Some(event) = reader.next_event().unwrap() {
            let RecordedInput::Key(key) = event.event else {
                panic!("unexpected input")
            };
            recorded.push((key.at_ms, key.key, key.down));
        }
        assert_eq!(
            recorded,
            [
                (4, 0xa2, true),
                (5, 0x43, true),
                (6, 0xa2, false),
                (7, 0x43, false)
            ]
        );
    }

    #[test]
    fn recovered_source_index_matches_surviving_frames_and_initial_hold() {
        let directory = tempfile::tempdir().unwrap();
        let video = directory.path().join("source.mp4");
        let index = directory.path().join("video.index");
        let mut config = test_config(video.clone()).streaming_config();
        config.fps = 10;
        let mut encoder = snow_recording_export::StreamingEncoder::builder(config)
            .recording_source()
            .recoverable()
            .software_only()
            .create()
            .unwrap();
        encoder
            .push_raster_rgba_frame_at_pts(0, vec![50; 16 * 16 * 4].into())
            .unwrap();
        encoder
            .recover_to_software("injected capture loss")
            .unwrap();
        for pts in [5, 8] {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![pts as u8 * 20; 16 * 16 * 4].into())
                .unwrap();
        }
        let report = encoder.finish_at_duration_ms(1000).unwrap();
        assert_eq!(report.recovery_count, 1);
        assert_eq!(report.abandoned_frames, 1);
        // A stale submission index must be replaced, not appended.
        std::fs::write(&index, [255; 128]).unwrap();
        rebuild_source_index(&video, &index, 10, 1000).unwrap();
        let bytes = std::fs::read(index).unwrap();
        let records: Vec<_> = bytes[snow_recording_model::VIDEO_INDEX_MAGIC.len()..]
            .chunks_exact(snow_recording_model::VIDEO_INDEX_RECORD_BYTES)
            .map(|record| {
                (
                    u64::from_le_bytes(record[..8].try_into().unwrap()),
                    u64::from_le_bytes(record[8..16].try_into().unwrap()),
                    u32::from_le_bytes(record[16..].try_into().unwrap()),
                )
            })
            .collect();
        assert_eq!(records, [(0, 0, 500), (1, 500, 300), (2, 800, 200)]);
        assert_eq!(records.len() as u64, report.encoded_frames);
    }

    #[cfg(all(not(target_os = "macos"), feature = "bench-pipeline-timing"))]
    #[test]
    fn source_trace_reads_marker_and_rgb_before_compression() {
        let size = (528, 96);
        let mut pixels = vec![0; size.0 as usize * size.1 as usize * 4];
        let code = (123u32 << 8) | 0xa5;
        for bit in 0..32 {
            if code & (1 << bit) != 0 {
                let at = (80 * size.0 as usize + 24 + bit * 16) * 4;
                pixels[at..at + 4].fill(255);
            }
        }
        let center = (size.1 as usize / 2 * size.0 as usize + size.0 as usize / 2) * 4;
        pixels[center..center + 4].copy_from_slice(&[10, 20, 30, 255]);
        assert_eq!(
            source_pixel_probe(&pixels, size, false),
            (Some(123), [10, 20, 30])
        );
        assert_eq!(
            source_pixel_probe(&pixels, size, true),
            (Some(123), [30, 20, 10])
        );
        pixels.fill(0);
        assert_eq!(source_pixel_probe(&pixels, size, false), (None, [0; 3]));
    }
    fn test_config(output_path: PathBuf) -> DirectRecordingConfig {
        DirectRecordingConfig {
            follow_mouse: false,
            follow_mouse_optimize_full_screen: false,
            follow_mouse_options: Default::default(),
            keyboard_filter: Default::default(),
            webcam: None,
            loop_animated_images: false,
            region: crate::RecordingRegion::new(0, 0, 16, 16),
            capture_backend: crate::CaptureBackendKind::Auto,
            output_path,
            format: ExportFormat::Mp4,
            capture_fps: 30,
            output_fps: 30,
            mouse_effects_fps: 60,
            maximum_width: None,
            maximum_height: None,
            codec: VideoCodec::H264,
            preset: VideoEncodingSpeed::VeryFast,
            quality: 80,
            prefer_hardware_encoder: false,
            enable_microphone: false,
            enable_system_audio: false,
            audio_mode: Default::default(),
            audio_bitrate_kbps: 160,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            show_cursor: false,
            keyboard: None,
            mouse_trail_rgba: [0; 4],
            mouse_trail_duration_ms: 500,
            mouse_click_rgba: [0; 4],
            mouse_highlight_radius: snow_recording_model::render::DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
            mouse_highlight_rgba: [0; 4],
            record_mouse_clicks: false,
            record_mouse_scrolling: false,
            show_keyboard: false,
            excluded_windows: Default::default(),
            excluded_processes: Default::default(),
        }
    }
    #[test]
    fn gpu_source_skips_software_recording_and_excluded_content() {
        let mut config = test_config("output.gif".into());
        config.format = ExportFormat::Gif;
        for codec in [VideoCodec::H264, VideoCodec::H265] {
            config.codec = codec;
            config.prefer_hardware_encoder = false;
            assert!(!can_use_gpu_source(&config));
            config.prefer_hardware_encoder = true;
            assert!(can_use_gpu_source(&config));
        }
        config.excluded_windows = vec![123].into();
        assert!(!can_use_gpu_source(&config));
        config.excluded_windows = Default::default();
        config.excluded_processes = vec![456].into();
        assert!(!can_use_gpu_source(&config));
    }

    #[test]
    fn deferred_audio_controls_share_initial_and_live_gains_with_capture() {
        let mut config = test_config(PathBuf::from("output.mp4"));
        config.system_audio_gain_db = -9;
        config.microphone_gain_db = 6;
        let session = DeferredRecordingSession::create(config, Default::default()).unwrap();
        let capture = session.capture_controls.clone();
        assert_eq!(capture.audio.gain_db(AudioSourceKind::System), -9);
        assert_eq!(capture.audio.gain_db(AudioSourceKind::Microphone), 6);
        let control = session.audio_control();
        control.set_gain_db(AudioSourceKind::System, 12).unwrap();
        control
            .set_gain_db(AudioSourceKind::Microphone, -12)
            .unwrap();
        assert_eq!(capture.audio.gain_db(AudioSourceKind::System), 12);
        assert_eq!(capture.audio.gain_db(AudioSourceKind::Microphone), -12);
        let mut invalid = test_config(PathBuf::from("output.mp4"));
        invalid.system_audio_gain_db = 25;
        assert!(DeferredRecordingSession::create(invalid, Default::default()).is_err());
    }
    #[test]
    fn full_control_queue_rejects_transitions_without_changing_clock_and_cannot_block_stop() {
        let directory = tempfile::tempdir().unwrap();
        let mut session = DeferredRecordingSession::create(
            test_config(directory.path().join("output.mp4")),
            Default::default(),
        )
        .unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(64);
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        *session.control_clock.lock().unwrap() = Some(clock.clone());
        session.commands = Some(sender);
        session.state.store(1, Ordering::Release);
        for _ in 0..64 {
            session.send(Command::Pause(origin)).unwrap();
        }
        assert!(session.pause().is_err());
        assert_eq!(session.state(), RecordingState::Running);
        assert!(clock.is_active_at(Instant::now()));
        session.request_stop().unwrap();
        let stop = *session.stop_boundary.get().unwrap();
        assert!(!clock.is_active_at(stop));
        assert_eq!(receiver.len(), 64);
        assert!(session.resume().is_err());
    }

    #[test]
    fn concurrent_control_admissions_have_monotonic_accepted_timestamps() {
        let directory = tempfile::tempdir().unwrap();
        let mut session = DeferredRecordingSession::create(
            test_config(directory.path().join("output.mp4")),
            Default::default(),
        )
        .unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(64);
        session.commands = Some(sender);
        session.state.store(1, Ordering::Release);
        *session.control_clock.lock().unwrap() = Some(RecordingClock::new(Instant::now()));
        std::thread::scope(|scope| {
            for _ in 0..8 {
                let session = &session;
                scope.spawn(move || {
                    for _ in 0..16 {
                        let _ = session.pause();
                        let _ = session.resume();
                    }
                });
            }
        });
        session.request_stop().unwrap();
        let mut previous = None;
        for command in receiver.try_iter() {
            let at = match command {
                Command::Pause(at) | Command::Resume(at) | Command::Stop(at) => at,
                Command::Cancel => unreachable!(),
            };
            assert!(previous.is_none_or(|previous| at >= previous));
            previous = Some(at);
        }
        assert!(previous.is_some());
        assert!(*session.stop_boundary.get().unwrap() >= previous.unwrap());
    }

    #[test]
    fn accepted_stop_excludes_its_endpoint_from_source_admission_and_index() {
        for duration_ms in [1000, 1001] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("video.index");
            let origin = Instant::now() - std::time::Duration::from_secs(2);
            let clock = RecordingClock::new(origin);
            let control = Mutex::new(Some(clock.clone()));
            let stop = OnceLock::new();
            let mut schedule = crate::output_schedule::OutputSchedule::new(30);
            let mut index = FrameIndexWriter::new(&path, 30).unwrap();
            for at in [0, duration_ms - 1] {
                let slot = schedule.poll(std::time::Duration::from_millis(at)).unwrap();
                index.push(slot.pts).unwrap();
            }
            let admission = control.lock().unwrap();
            std::thread::scope(|scope| {
                let waiting =
                    scope.spawn(|| admit_source_slot(&mut schedule, &clock, &stop, &control));
                let at = origin + std::time::Duration::from_millis(duration_ms);
                clock.controller().mark_pause(at);
                stop.set(at).unwrap();
                drop(admission);
                assert!(waiting.join().unwrap().is_none());
            });
            index.finish(duration_ms).unwrap();
            let bytes = std::fs::read(path).unwrap();
            let records = &bytes[snow_recording_model::VIDEO_INDEX_MAGIC.len()..];
            assert_eq!(
                records.len(),
                2 * snow_recording_model::VIDEO_INDEX_RECORD_BYTES
            );
            let timeline = FinalizedTimeline::new(duration_ms, 30).unwrap();
            for record in records.chunks_exact(snow_recording_model::VIDEO_INDEX_RECORD_BYTES) {
                let timestamp = u64::from_le_bytes(record[8..16].try_into().unwrap());
                let duration = u32::from_le_bytes(record[16..].try_into().unwrap());
                assert!(timestamp + u64::from(duration) <= duration_ms);
                assert!(
                    (u128::from(timestamp) * 30).div_ceil(1000)
                        < u128::from(timeline.frame_count())
                );
            }
        }
    }

    #[test]
    #[cfg(not(target_os = "macos"))]
    fn stopped_capture_mux_failure_retains_video_inside_kept_staging() {
        let parent = tempfile::tempdir().unwrap();
        let directory = tempfile::tempdir_in(parent.path()).unwrap();
        let retained = directory.path().to_path_buf();
        let source = retained.join("source.mp4");
        let mut encoder = StreamingEncoder::builder(test_config(source.clone()).streaming_config())
            .recording_source()
            .software_only()
            .create()
            .unwrap();
        for pts in 0..96 {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![80; 16 * 16 * 4].into())
                .unwrap();
        }
        std::fs::create_dir(&source).unwrap();
        encoder.retain_failed_output();
        let result = encoder
            .finish_at_duration_ms(3200)
            .map_err(ScreenRecorderError::from);
        let error = finish_capture(directory, result, true).unwrap_err();
        assert!(error.to_string().contains("recoverable media is retained"));
        let recovery = std::fs::read_dir(&retained)
            .unwrap()
            .map(|entry| entry.unwrap().path())
            .find(|path| path.extension().is_some_and(|value| value == "recovery"))
            .expect("native mux failure must retain encoded media");
        assert!(recovery.join("source.mp4").is_file());
        assert!(recovery.join("timeline.txt").is_file());
    }

    #[test]
    fn stopped_capture_failure_preserves_staging_before_packing() {
        let parent = tempfile::tempdir().unwrap();
        let directory = tempfile::tempdir_in(parent.path()).unwrap();
        let retained = directory.path().to_path_buf();
        let video = retained.join("source.mp4");
        std::fs::write(&video, b"captured media before teardown failed").unwrap();
        let error = finish_capture::<()>(
            directory,
            Err(ScreenRecorderError::Encode(
                "encoder teardown failed".into(),
            )),
            true,
        )
        .unwrap_err();
        assert!(error.to_string().contains("encoder teardown failed"));
        assert!(error.to_string().contains(&retained.display().to_string()));
        assert_eq!(
            std::fs::read(video).unwrap(),
            b"captured media before teardown failed"
        );
    }

    #[test]
    fn capture_cancellation_and_startup_failure_keep_normal_staging_cleanup() {
        let parent = tempfile::tempdir().unwrap();
        for (stopping, error) in [
            (true, ScreenRecorderError::ExportCanceled),
            (false, ScreenRecorderError::ExportCanceled),
            (
                false,
                ScreenRecorderError::Encode("capture startup failed".into()),
            ),
        ] {
            let directory = tempfile::tempdir_in(parent.path()).unwrap();
            let path = directory.path().to_path_buf();
            std::fs::write(path.join("source.mp4"), b"discarded fixture").unwrap();
            let message = error.to_string();
            let error = finish_capture::<()>(directory, Err(error), stopping).unwrap_err();
            assert_eq!(error.to_string(), message);
            assert!(!path.exists());
        }
    }

    #[test]
    fn successful_capture_keeps_staging_scoped_until_packing() {
        let parent = tempfile::tempdir().unwrap();
        let directory = tempfile::tempdir_in(parent.path()).unwrap();
        let path = directory.path().to_path_buf();
        let (directory, product) = finish_capture(directory, Ok(7), true).unwrap();
        assert_eq!(product, 7);
        assert!(path.is_dir());
        drop(directory);
        assert!(!path.exists());
    }

    fn encode_test_source(
        config: &DirectRecordingConfig,
        export_preset: Option<VideoEncodingSpeed>,
    ) -> anyhow::Result<DeferredRecordingSource> {
        let parent = config.output_path.parent().unwrap();
        let directory = tempfile::tempdir_in(parent)?;
        let logical = config.output_dimensions();
        let coded = (logical.0.div_ceil(2) * 2, logical.1.div_ceil(2) * 2);
        let video = directory.path().join("source.mp4");
        let index = directory.path().join("video.index");
        let inputs = directory.path().join("inputs.bin");
        let settings = config.source_config(video.clone(), coded);
        let source_codec = settings.codec;
        let mut encoder = snow_recording_export::StreamingEncoder::builder(settings)
            .recording_source()
            .create()?;
        let mut frames = FrameIndexWriter::new(&index, config.output_fps)?;
        for (pts, value) in [(0, 80), (3, 160)] {
            encoder.push_rgba_frame_at_pts(pts, &vec![value; (coded.0 * coded.1 * 4) as usize])?;
            frames.push(pts)?;
        }
        let duration_ms = 250;
        let encoder_report = encoder.finish_at_duration_ms(duration_ms)?;
        frames.finish(duration_ms)?;
        InputStoreWriter::new(&inputs)?.finish()?;
        let product = CaptureProduct {
            logical,
            coded,
            duration_ms,
            media: snow_recording_model::media::RecordedMedia::new(
                snow_media::ColorDescription::SRGB,
                snow_media::CursorMode::Hidden,
                Vec::new(),
            ),
            clock: RecordingClock::new(Instant::now()),
            tracks: Vec::new(),
            video,
            index,
            inputs,
            source_codec,
            encoder_report,
        };
        Ok(finalize_source(
            directory,
            product,
            config.clone(),
            parent.to_path_buf(),
            PlaybackOverlay::None,
            export_preset,
        )?)
    }

    #[test]
    fn narrow_mp4_capture_can_choose_an_animation_at_export() -> anyhow::Result<()> {
        use snow_recording_export::clip::{ClipExportOptions, ClipExportTarget, ClipSource};
        for (height, preset) in [
            (10, VideoEncodingSpeed::VeryFast),
            (24, VideoEncodingSpeed::Placebo),
        ] {
            let parent = tempfile::tempdir()?;
            let config = DirectRecordingConfig {
                region: crate::RecordingRegion::new(0, 0, 320, height),
                codec: VideoCodec::H265,
                preset,
                ..test_config(parent.path().join("capture.mp4"))
            };
            let source = encode_test_source(&config, None)?;
            assert_eq!(source.capture_report().video_encoder, "libx264");
            let clip = ClipSource::open(source.path(), None)?;
            assert_eq!(clip.config.format, ExportFormat::Mp4);
            assert_eq!(clip.config.codec, VideoCodec::H265);
            let options = ClipExportOptions {
                target: Some(ClipExportTarget {
                    format: ExportFormat::Gif,
                    maximum_size: (320, height),
                    fps: 10,
                    codec: config.codec,
                    video: config.video_encoding(),
                    hardware: false,
                    loop_images: false,
                    audio_bitrate_kbps: config.audio_bitrate_kbps,
                }),
                ..Default::default()
            };
            let output = parent.path().join("animation.gif");
            clip.export_with_options(
                clip.range(0, clip.frame_count())?,
                &options,
                &output,
                &Default::default(),
                |_| {},
            )?;
            assert_video_dimensions(&output, (320, height))?;
        }
        Ok(())
    }

    fn assert_video_dimensions(path: &Path, expected: (u32, u32)) -> anyhow::Result<()> {
        let input = ffmpeg_next::format::input(path)?;
        let stream = input
            .streams()
            .best(ffmpeg_next::media::Type::Video)
            .unwrap();
        let decoder = ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())?
            .decoder()
            .video()?;
        assert_eq!((decoder.width(), decoder.height()), expected);
        Ok(())
    }

    #[test]
    fn narrow_animations_keep_their_canvas_at_hevc_size_limits() -> anyhow::Result<()> {
        use VideoCodec::{H264, H265};
        use VideoEncodingSpeed::{Placebo, VeryFast};
        for (format, width, height, preset, source_codec) in [
            (ExportFormat::Gif, 320, 10, VeryFast, H264),
            (ExportFormat::Apng, 13, 319, VeryFast, H264),
            (ExportFormat::Webp, 320, 30, Placebo, H264),
            // Odd sizes are rounded up by one pixel for the intermediate only.
            (ExportFormat::Gif, 15, 320, VeryFast, H265),
            (ExportFormat::Apng, 320, 31, Placebo, H265),
        ] {
            let parent = tempfile::tempdir()?;
            let output = parent
                .path()
                .join("output")
                .with_extension(format.file_extension());
            let config = DirectRecordingConfig {
                format,
                region: crate::RecordingRegion::new(0, 0, width, height),
                codec: H265,
                preset,
                ..test_config(output)
            };
            let source = encode_test_source(&config, None)?;
            let manifest =
                snow_recording_model::read_recording_bundle_footer(source.path())?.manifest;
            assert_eq!(manifest.video_codec, source_codec);
            let saved = snow_recording_export::read_deferred_output_settings(source.path())?;
            assert_eq!(saved.codec, H265);
            let result = source.render_async()?.wait()?;
            assert_eq!(result.format, format);
            assert_video_dimensions(&result.output_path, (width, height))?;
        }
        Ok(())
    }

    #[test]
    fn deferred_bundle_replays_input_without_a_legacy_mouse_store() -> anyhow::Result<()> {
        let parent = tempfile::tempdir()?;
        let config = test_config(parent.path().join("output.mp4"));
        let source = encode_test_source(&config, None)?;
        let footer = snow_recording_model::read_recording_bundle_footer(source.path())?;
        assert!(footer.asset(BundleAssetKind::MouseStore, None).is_none());
        assert!(footer.asset(BundleAssetKind::InputEvents, None).is_some());
        let clip = snow_recording_export::clip::ClipSource::open(source.path(), None)?;
        assert!(clip.frame_count() > 0);
        Ok(())
    }

    #[test]
    fn deferred_hevc_bundle_keeps_the_recording_and_export_presets_separate() -> anyhow::Result<()>
    {
        let parent = tempfile::tempdir()?;
        let config = DirectRecordingConfig {
            region: crate::RecordingRegion::new(0, 0, 96, 64),
            codec: VideoCodec::H265,
            quality: 58,
            preset: VideoEncodingSpeed::Medium,
            output_fps: 24,
            ..test_config(parent.path().join("output.mp4"))
        };
        let export_preset = VideoEncodingSpeed::VerySlow;
        let source = encode_test_source(&config, Some(export_preset))?;
        let manifest = snow_recording_model::read_recording_bundle_footer(source.path())?.manifest;
        assert_eq!(manifest.video_codec, config.codec);
        assert_eq!(manifest.recording_video.quality, 68);
        assert_eq!(manifest.recording_video.speed, config.preset);
        assert_eq!(manifest.fps, 24);
        let saved = snow_recording_export::read_deferred_output_settings(source.path())?;
        assert_eq!(saved.video, config.video_encoding());
        assert_eq!(saved.execution_mode, ExportExecutionMode::SoftwareOnly);

        let check_video = |path: &Path, speed: VideoEncodingSpeed| -> anyhow::Result<()> {
            let input = ffmpeg_next::format::input(path)?;
            let stream = input
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .unwrap();
            assert_eq!(stream.parameters().id(), ffmpeg_next::codec::Id::HEVC);
            let expected = format!("libx265:{}", speed as u8);
            assert_eq!(
                input.metadata().get("snow_video_encoding_preset"),
                Some(expected.as_str())
            );
            Ok(())
        };
        check_video(source.path(), manifest.recording_video.speed)?;
        let result = source.render_async()?.wait()?;
        check_video(&result.output_path, export_preset)
    }

    #[test]
    fn packing_failure_preserves_completed_source_files_for_recovery() {
        let parent = tempfile::tempdir().unwrap();
        let directory = tempfile::tempdir_in(parent.path()).unwrap();
        let retained = directory.path().to_path_buf();
        let video = retained.join("source.mp4");
        std::fs::write(&video, b"completed source video").unwrap();
        let config = test_config(parent.path().join("output.mp4"));
        let product = CaptureProduct {
            logical: (16, 16),
            coded: (16, 16),
            duration_ms: 1001,
            media: snow_recording_model::media::RecordedMedia::new(
                snow_media::ColorDescription::SRGB,
                snow_media::CursorMode::Hidden,
                Vec::new(),
            ),
            clock: RecordingClock::new(Instant::now()),
            tracks: Vec::new(),
            video: video.clone(),
            index: retained.join("missing.index"),
            inputs: retained.join("missing.inputs"),
            source_codec: VideoCodec::H264,
            encoder_report: Default::default(),
        };
        let error = finalize_source(
            directory,
            product,
            config,
            parent.path().to_path_buf(),
            PlaybackOverlay::None,
            None,
        )
        .err()
        .expect("missing asset must fail packing");
        assert!(error.to_string().contains(&retained.display().to_string()));
        assert_eq!(std::fs::read(video).unwrap(), b"completed source video");
        assert!(retained.join("render.bin").is_file());
        assert!(retained.join("output.bin").is_file());
    }

    #[test]
    fn discard_is_explicit_and_rejects_an_active_render() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("recording.snowrec");
        std::fs::write(&path, b"source").unwrap();
        let config = StreamingEncoderConfig {
            loop_animated_images: false,
            output_path: directory.path().join("final.mp4"),
            format: ExportFormat::Mp4,
            width: 16,
            height: 16,
            fps: 30,
            codec: VideoCodec::H264,
            prefer_hardware_h264: false,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            software_h264_priority: SoftwareH264Priority::X264First,
            video: Default::default(),
            encode_threads: 1,
            audio: Vec::new(),
        };
        let source = DeferredRecordingSource {
            inner: Arc::new(SourceInner {
                path: path.clone(),
                duration_ms: 100,
                config,
                active: Arc::new(AtomicBool::new(true)),
                discarded: AtomicBool::new(false),
                capture_report: Default::default(),
            }),
        };
        assert!(source.discard().is_err());
        assert!(path.exists());
        source.inner.active.store(false, Ordering::Release);
        let clone = source.clone();
        drop(source);
        assert!(path.exists());
        clone.discard().unwrap();
        assert!(!path.exists());
        clone.discard().unwrap();
    }
    #[test]
    fn deferred_source_downscale_keeps_thin_strokes_before_encoding_and_padding() {
        for phase in [0, 1] {
            let pixels = (0..24)
                .flat_map(|i| {
                    let value = if (i % 6) % 2 == phase { 0 } else { 255 };
                    [value, value, value, 255]
                })
                .collect();
            let frame = snow_capture::frame::Frame::from_rgba8(6, 4, pixels)
                .unwrap()
                .into();
            let mut canvas = CleanCanvas::new((3, 2), (4, 2));
            let output = canvas.compose(&frame).unwrap();
            assert_eq!(&*output, &[128, 128, 128, 255].repeat(8));
        }
    }

    #[test]
    fn deferred_source_fractional_downscale_keeps_edge_detail_inside_the_fitted_canvas() {
        let pixels = (0..35)
            .flat_map(|i| {
                let value = if i % 7 == 6 { 0 } else { 255 };
                [value, value, value, 255]
            })
            .collect();
        let frame = snow_capture::frame::Frame::from_rgba8(7, 5, pixels)
            .unwrap()
            .into();
        let mut canvas = CleanCanvas::new((3, 3), (4, 4));
        let output = canvas.compose(&frame).unwrap();
        // Fit produces a 3x2 picture. The last one-pixel source stroke covers
        // 3/7 of the final pixel and must survive; point sampling omitted it.
        for row in output.chunks_exact(16).take(2) {
            assert_eq!(
                row,
                &[
                    255, 255, 255, 255, 255, 255, 255, 255, 146, 146, 146, 255, 146, 146, 146, 255
                ]
            );
        }
        for row in output.chunks_exact(16).skip(2) {
            assert_eq!(row, &[0, 0, 0, 255].repeat(4));
        }
    }

    #[test]
    fn odd_source_canvas_pads_edges_without_stretching_logical_pixels() {
        let frame = snow_capture::frame::Frame::from_rgba8(
            3,
            1,
            vec![1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255],
        )
        .unwrap()
        .into();
        let mut canvas = CleanCanvas::new((3, 1), (4, 2));
        let pixels = canvas.compose(&frame).unwrap();
        assert_eq!(&pixels[..12], &[1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255]);
        assert_eq!(&pixels[12..16], &[7, 8, 9, 255]);
        assert_eq!(&pixels[..16], &pixels[16..]);
    }

    #[test]
    fn clean_canvas_preserves_channels_filtering_bars_and_recycled_padding() {
        use snow_capture::frame::Frame;
        use snow_recording_export::resize::RecordingResizePlan;

        // Compare against a canonical RGBA image, resized before mapping each
        // logical pixel. Include alpha and asymmetric colors to expose channel
        // swaps, incorrect strides and stale recycled letterbox pixels.
        for logical in [(8u32, 6u32), (7, 5), (1, 1)] {
            let coded = (logical.0.div_ceil(2) * 2, logical.1.div_ceil(2) * 2);
            let mut canvas = CleanCanvas::new(logical, coded);
            for source in [(8, 6), (17, 13), (3, 2), (2, 9), (9, 2), (1, 1), (7, 5)] {
                let rgba: Vec<_> = (0..source.0 * source.1)
                    .flat_map(|i| {
                        [
                            i as u8,
                            (i * 7 + 19) as u8,
                            (i * 31) as u8,
                            (i * 3 + 1) as u8,
                        ]
                    })
                    .collect();
                let fitted = fitted_rect(source, logical).unwrap();
                let mut scaled = vec![0; fitted.width as usize * fitted.height as usize * 4];
                RecordingResizePlan::new(source.0, source.1, fitted.width, fitted.height)
                    .resize_into(&rgba, &mut scaled);
                let mut expected = Vec::new();
                for y in 0..coded.1 {
                    for x in 0..coded.0 {
                        let x = x.min(logical.0 - 1);
                        let y = y.min(logical.1 - 1);
                        if x >= fitted.x
                            && x < fitted.x + fitted.width
                            && y >= fitted.y
                            && y < fitted.y + fitted.height
                        {
                            let offset =
                                ((y - fitted.y) * fitted.width + x - fitted.x) as usize * 4;
                            expected.extend_from_slice(&scaled[offset..offset + 4]);
                        } else {
                            expected.extend_from_slice(&[0, 0, 0, 255]);
                        }
                    }
                }
                for bgra in [false, true] {
                    let mut bytes = rgba.clone();
                    let frame = if bgra {
                        for pixel in bytes.chunks_exact_mut(4) {
                            pixel.swap(0, 2);
                        }
                        Frame::from_bgra8(source.0, source.1, bytes)
                    } else {
                        Frame::from_rgba8(source.0, source.1, bytes)
                    }
                    .unwrap()
                    .into();
                    canvas.pixels = canvas.compose(&frame).unwrap();
                    assert_eq!(
                        &*canvas.pixels, expected,
                        "{source:?} -> {logical:?}, BGRA={bgra}"
                    );
                    canvas.pixels.fill(0xAD);
                }
            }
        }
    }
    #[test]
    fn geometry_changes_project_input_into_the_same_fitted_canvas_as_video() {
        let landscape = fitted_rect((1920, 1080), (1920, 1080)).unwrap();
        assert_eq!(
            project_canvas_point((960, 540), (1920, 1080), landscape),
            (960, 540)
        );
        let portrait = fitted_rect((1080, 1920), (1920, 1080)).unwrap();
        assert_eq!(
            portrait,
            PixelRect {
                x: 656,
                y: 0,
                width: 607,
                height: 1080
            }
        );
        assert_eq!(
            project_canvas_point((0, 0), (1080, 1920), portrait),
            (656, 0)
        );
        let center = project_canvas_point((540, 960), (1080, 1920), portrait);
        assert!((center.0 - 960).abs() <= 1);
        assert_eq!(center.1, 540);

        let fitted = fitted_rect((1080, 1920), (1280, 720)).unwrap();
        assert_eq!(
            project_canvas_point((1079, 1919), (1080, 1920), fitted),
            (841, 719)
        );
        assert_eq!(
            project_canvas_point((1080, 1920), (1080, 1920), fitted),
            (842, 720)
        );
    }
}
