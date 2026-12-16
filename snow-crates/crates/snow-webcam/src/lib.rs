//! One asynchronous camera owner shared by preview and recording. No callback enters the UI.
pub mod ffi;
#[cfg(target_os = "macos")]
mod macos;
mod resize;
#[cfg(test)]
mod tests;
#[cfg(windows)]
mod windows;

use crossbeam_channel::{Sender, bounded};
pub use snow_recording_model::{WebcamOrientation, WebcamShape, WebcamStyle};
use std::collections::VecDeque;
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, Ordering},
};
use std::time::{Duration, Instant};

const STALE_AFTER: Duration = Duration::from_secs(2);
const STARTUP_TIMEOUT: Duration = Duration::from_secs(5);
// Negotiate once for the full editable range. Software crop/resize and admission
// handle presentation changes without reopening the device or its permission flow.
const CAPTURE_CAPACITY: CaptureOptions = CaptureOptions { size: 500, fps: 30 };

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CaptureOptions {
    pub size: u32,
    pub fps: u32,
}
impl CaptureOptions {
    pub fn validate(self) -> Result<(), String> {
        WebcamStyle {
            size: self.size,
            ..Default::default()
        }
        .validate()?;
        if !(1..=30).contains(&self.fps) {
            return Err("webcam frame rate must be 1..=30".into());
        }
        Ok(())
    }
}

/// Backends deliver top-down, unmirrored, opaque RGBA; row padding is explicit.
pub struct RawFrame {
    pub width: u32,
    pub height: u32,
    pub stride: usize,
    pub rgba: Vec<u8>,
    pub at: Instant,
}

/// Injectable hardware boundary. Poll must honor its timeout, including device failure.
pub trait CameraBackend {
    fn starting(&self) -> bool {
        false
    }
    fn poll(&mut self, timeout: Duration) -> Result<Option<RawFrame>, String>;
}

// Keep a native sample alive only until the worker has decided whether to
// admit its timestamp. Injected RGBA cameras use the same scheduling path.
trait Capture {
    type Sample;
    fn starting(&self) -> bool {
        false
    }
    fn poll_sample(&mut self, timeout: Duration)
    -> Result<Option<(Instant, Self::Sample)>, String>;
    fn convert(
        &mut self,
        sample: Self::Sample,
        filter: &mut resize::CropResize,
        size: u32,
        pixels: &mut Vec<u8>,
    ) -> Result<(), String>;
}

impl Capture for Box<dyn CameraBackend> {
    type Sample = RawFrame;
    fn starting(&self) -> bool {
        self.as_ref().starting()
    }
    fn poll_sample(&mut self, timeout: Duration) -> Result<Option<(Instant, RawFrame)>, String> {
        Ok(self.poll(timeout)?.map(|frame| (frame.at, frame)))
    }
    fn convert(
        &mut self,
        sample: RawFrame,
        filter: &mut resize::CropResize,
        size: u32,
        pixels: &mut Vec<u8>,
    ) -> Result<(), String> {
        filter.convert(&sample, size, pixels)
    }
}

#[derive(Debug)]
pub struct Frame {
    /// Pixel identity. Consecutive identical images retain this even as `at` advances.
    pub revision: u64,
    pub at: Instant,
    pub size: u32,
    pub rgba: Arc<Vec<u8>>,
}

#[derive(Clone, Debug)]
pub struct Snapshot {
    pub revision: u64,
    pub frame: Option<Arc<Frame>>,
    pub error: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Config {
    pub source: Source,
    pub style: WebcamStyle,
}

/// Decode the shared C configuration, retaining the source rather than its borrowed handle.
///
/// # Safety
/// A non-null source must point to a live Source for the duration of this call.
pub unsafe fn config_from_raw(
    source: *const Source,
    size: u32,
    shape: u32,
) -> Result<Option<Config>, String> {
    let Some(source) = (unsafe { source.as_ref() }) else {
        return Ok(None);
    };
    let shape = match shape {
        0 => WebcamShape::Square,
        1 => WebcamShape::Circle,
        _ => return Err("invalid webcam shape".into()),
    };
    let style = WebcamStyle {
        size,
        shape,
        ..Default::default()
    };
    style.validate()?;
    Ok(Some(Config {
        source: source.clone(),
        style,
    }))
}

struct State {
    options: CaptureOptions,
    recording: Option<CaptureOptions>,
    preview_cutoff: Option<Instant>,
    active: bool,
    generation: u64,
    revision: u64,
    frames: VecDeque<Arc<Frame>>,
    #[cfg(feature = "bench-timing")]
    timings: Vec<SampleTiming>,
    error: Option<String>,
}
#[cfg(feature = "bench-timing")]
pub struct SampleTiming {
    /// Synthetic backends already supply a packed RGBA sample.
    pub native_copy: Option<Duration>,
    pub resize: Duration,
}

impl State {
    fn effective_options(&self) -> CaptureOptions {
        match self.recording {
            Some(recording) => CaptureOptions {
                size: recording.size,
                fps: self.options.fps.min(recording.fps),
            },
            None => self.options,
        }
    }
}

struct Shared {
    state: Mutex<State>,
    stopped: AtomicBool,
}
struct Owner {
    shared: Arc<Shared>,
    wake: Sender<()>,
}
impl Drop for Owner {
    fn drop(&mut self) {
        self.shared.stopped.store(true, Ordering::Release);
        let _ = self.wake.try_send(());
        // The worker owns only Shared, never Owner. Hardware teardown stays off the UI thread.
    }
}

#[derive(Clone)]
pub struct Source(Arc<Owner>);
impl PartialEq for Source {
    fn eq(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.0, &other.0)
    }
}
impl Eq for Source {}
impl std::fmt::Debug for Source {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_tuple("WebcamSource")
            .field(&Arc::as_ptr(&self.0))
            .finish()
    }
}

impl Source {
    pub fn new(options: CaptureOptions) -> Result<Self, String> {
        #[cfg(windows)]
        {
            Self::start(options, windows::open)
        }
        #[cfg(target_os = "macos")]
        {
            Self::start(options, macos::open)
        }
        #[cfg(not(any(windows, target_os = "macos")))]
        {
            Self::with_backend(options, |_| {
                Err("webcam capture is unsupported on this platform".into())
            })
        }
    }

    pub fn with_backend(
        options: CaptureOptions,
        factory: impl Fn(CaptureOptions) -> Result<Box<dyn CameraBackend>, String> + Send + 'static,
    ) -> Result<Self, String> {
        Self::start(options, factory)
    }

    fn start<B: Capture>(
        options: CaptureOptions,
        factory: impl Fn(CaptureOptions) -> Result<B, String> + Send + 'static,
    ) -> Result<Self, String> {
        options.validate()?;
        let shared = Arc::new(Shared {
            state: Mutex::new(State {
                options,
                recording: None,
                preview_cutoff: None,
                active: false,
                generation: 0,
                revision: 0,
                frames: VecDeque::with_capacity(4),
                #[cfg(feature = "bench-timing")]
                timings: Vec::new(),
                error: None,
            }),
            stopped: AtomicBool::new(false),
        });
        let (wake, receiver) = bounded(1);
        let worker = Arc::clone(&shared);
        std::thread::Builder::new()
            .name("snow-webcam".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let mut backend = None;
                let mut generation = u64::MAX;
                let mut converter = resize::CropResize::default();
                let mut pixels = Vec::new();
                let mut started = Instant::now();
                let mut last = None;
                let mut next_admission = None;
                let mut admission_fps = 0;
                while !worker.stopped.load(Ordering::Acquire) {
                    let (active, next) = {
                        let state = worker.state.lock().unwrap_or_else(|e| e.into_inner());
                        (state.active, state.generation)
                    };
                    if generation != next {
                        backend = None;
                        generation = next;
                        last = None;
                        next_admission = None;
                        started = Instant::now();
                        if active {
                            match factory(CAPTURE_CAPACITY) {
                                Ok(camera) => backend = Some(camera),
                                Err(error) => fail(&worker, generation, error),
                            }
                        }
                    }
                    let Some(camera) = backend.as_mut() else {
                        let _ = receiver.recv_timeout(Duration::from_millis(50));
                        continue;
                    };
                    let result = camera.poll_sample(Duration::from_millis(25));
                    match result {
                        Ok(Some((at, sample))) => {
                            // Read the latest processing options after polling: a resize may
                            // have arrived while the backend was waiting for this sample.
                            let (options, previous, first_recording_sample) = {
                                let mut state =
                                    worker.state.lock().unwrap_or_else(|e| e.into_inner());
                                if state.generation != generation || !state.active {
                                    continue;
                                }
                                // A sample queued before the handoff cannot start the new cadence.
                                if state.preview_cutoff.is_some_and(|cutoff| at < cutoff) {
                                    continue;
                                }
                                (
                                    state.effective_options(),
                                    state.frames.back().cloned(),
                                    state.preview_cutoff.take().is_some(),
                                )
                            };
                            let interval = Duration::from_secs_f64(1.0 / f64::from(options.fps));
                            if first_recording_sample {
                                next_admission = None;
                                admission_fps = options.fps;
                            } else if admission_fps != options.fps {
                                admission_fps = options.fps;
                                next_admission = last.map(|at| at + interval);
                            }
                            // Keep the phase across ordinary camera jitter; comparing each interval
                            // directly can accidentally halve a nominal 30 fps stream.
                            if next_admission.is_some_and(|next| at + interval / 10 < next) {
                                continue;
                            }
                            next_admission = Some(
                                next_admission
                                    .map_or(at + interval, |next| (next + interval).max(at)),
                            );
                            #[cfg(feature = "bench-timing")]
                            let copy_started = Instant::now();
                            if let Err(error) =
                                camera.convert(sample, &mut converter, options.size, &mut pixels)
                            {
                                fail(&worker, generation, error);
                                backend = None;
                                continue;
                            }
                            #[cfg(feature = "bench-timing")]
                            let timing = {
                                let copied = converter.native_copy_finished.take();
                                SampleTiming {
                                    native_copy: copied.map(|end| end.duration_since(copy_started)),
                                    resize: copied.unwrap_or(copy_started).elapsed(),
                                }
                            };
                            last = Some(at);
                            // Compare the compact square outside the shared lock. Keep
                            // separate timestamps for historical recording-slot lookups.
                            let duplicate = previous
                                .filter(|prev| prev.size == options.size && *prev.rgba == pixels);
                            let mut state = worker.state.lock().unwrap_or_else(|e| e.into_inner());
                            if state.generation != generation || !state.active {
                                continue;
                            }
                            #[cfg(feature = "bench-timing")]
                            if state.recording.is_some() {
                                state.timings.push(timing);
                            }
                            state.revision += 1;
                            let frame = Arc::new(Frame {
                                revision: duplicate
                                    .as_ref()
                                    .map_or(state.revision, |prev| prev.revision),
                                at,
                                size: options.size,
                                rgba: duplicate.map_or_else(
                                    || Arc::new(std::mem::take(&mut pixels)),
                                    |prev| prev.rgba.clone(),
                                ),
                            });
                            let retired = (state.frames.len() == 4)
                                .then(|| state.frames.pop_front().unwrap());
                            state.frames.push_back(frame);
                            drop(state);
                            // Never overwrite a retained preview or encoder snapshot.
                            if pixels.is_empty()
                                && let Some(frame) = retired.and_then(Arc::into_inner)
                                && let Some(storage) = Arc::into_inner(frame.rgba)
                            {
                                pixels = storage;
                            }
                        }
                        Ok(None) => {
                            let now = Instant::now();
                            if camera.starting() {
                                started = now;
                                continue;
                            }
                            if last
                                .is_some_and(|at| now.saturating_duration_since(at) > STALE_AFTER)
                                || (last.is_none()
                                    && !camera.starting()
                                    && now.duration_since(started) > STARTUP_TIMEOUT)
                            {
                                fail(
                                    &worker,
                                    generation,
                                    "The webcam stopped delivering video frames.".into(),
                                );
                                backend = None;
                            }
                        }
                        Err(error) => {
                            fail(&worker, generation, error);
                            backend = None;
                        }
                    }
                }
            })
            .map_err(|e| e.to_string())?;
        Ok(Self(Arc::new(Owner { shared, wake })))
    }

    pub fn configure(&self, options: CaptureOptions) -> Result<(), String> {
        options.validate()?;
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if state.options != options {
            state.options = options;
            // Retain a fresh image for preview resampling until the next processed
            // sample arrives. Only activation/retry changes the hardware generation.
        }
        let _ = self.0.wake.try_send(());
        Ok(())
    }
    /// Limit the configured webcam cadence to the output rate for this
    /// recording only. Pause and resume retain both limits.
    pub fn set_recording_options(&self, options: Option<CaptureOptions>) -> Result<(), String> {
        if let Some(options) = options {
            options.validate()?;
        }
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if options.is_some() && state.recording.is_none() {
            // An active preview keeps the device open but its last sample may
            // predate the recording clock, even when both rates are identical.
            state.preview_cutoff = state.active.then(Instant::now);
            #[cfg(feature = "bench-timing")]
            state.timings.clear();
        } else if options.is_none() {
            state.preview_cutoff = None;
        }
        state.recording = options;
        Ok(())
    }

    #[cfg(feature = "bench-timing")]
    pub fn take_timings(&self) -> Vec<SampleTiming> {
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        std::mem::take(&mut state.timings)
    }

    pub fn set_active(&self, active: bool) {
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if state.active != active {
            state.active = active;
            reset(&mut state);
        }
        let _ = self.0.wake.try_send(());
    }
    /// Pausing never grants permission to retry a failed camera in the same recording.
    pub fn set_recording_active(&self, active: bool) {
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if active && state.error.is_some() {
            return;
        }
        if state.active != active {
            let error = state.error.take();
            state.active = active;
            reset(&mut state);
            state.error = error;
        }
        let _ = self.0.wake.try_send(());
    }
    pub fn retry_failed(&self) {
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if state.error.is_some() {
            reset(&mut state);
        }
        let _ = self.0.wake.try_send(());
    }
    /// A bounded historical lookup: never admits a camera sample from the future.
    pub fn snapshot(&self, at: Instant) -> Snapshot {
        let state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let frame = state
            .frames
            .iter()
            .rev()
            .find(|frame| frame.at <= at && at.duration_since(frame.at) <= STALE_AFTER)
            .cloned();
        Snapshot {
            revision: state.revision,
            frame,
            error: state.error.clone(),
        }
    }
    pub fn recording_snapshot(
        &self,
        clock: &snow_core::recording_clock::RecordingClock,
        slot: Duration,
    ) -> Snapshot {
        let state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let now = Instant::now();
        let frame = state
            .frames
            .iter()
            .rev()
            .find(|frame| {
                frame.at <= now
                    && frame.size == state.effective_options().size
                    && now.saturating_duration_since(frame.at) <= STALE_AFTER
                    && clock.is_active_at(frame.at)
                    && clock.active_elapsed_duration(frame.at) <= slot
            })
            .cloned();
        Snapshot {
            revision: state.revision,
            frame,
            error: state.error.clone(),
        }
    }
    pub fn report_error(&self, error: String) {
        let mut state = self
            .0
            .shared
            .state
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        state.active = false;
        reset(&mut state);
        state.error = Some(error);
        let _ = self.0.wake.try_send(());
    }
}

fn reset(state: &mut State) {
    state.generation += 1;
    state.revision += 1;
    state.frames.clear();
    state.error = None;
}
fn fail(shared: &Shared, generation: u64, error: String) {
    let mut state = shared.state.lock().unwrap_or_else(|e| e.into_inner());
    if state.generation == generation && state.active {
        state.frames.clear();
        state.revision += 1;
        state.error = Some(error);
    }
}
