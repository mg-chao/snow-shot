use crate::{
    MacError, MacResult,
    content::{self, WindowScope},
    deadline::Deadline,
    display::desktop_rect,
    startup::StreamStatus,
};
use block2::RcBlock;
use crossbeam_channel::{Receiver, Sender};
use dispatch2::{DispatchQueue, DispatchRetained};
use objc2::{
    AnyThread, DefinedClass, define_class, msg_send,
    rc::Retained,
    runtime::{AnyObject, ProtocolObject},
};
use objc2_core_foundation::{CFRetained, CGPoint, CGRect, CGSize};
use objc2_core_graphics::{kCGColorSpaceExtendedLinearSRGB, kCGColorSpaceSRGB};
use objc2_core_media::{CMClock, CMSampleBuffer, CMTime, CMTimeFlags};
use objc2_core_video::{kCVPixelFormatType_32BGRA, kCVPixelFormatType_64RGBAHalf};
use objc2_foundation::{
    NSArray, NSDictionary, NSError, NSNumber, NSObject, NSObjectProtocol, NSString,
};
use objc2_screen_capture_kit::*;
use snow_media::{
    ColorDescription, CursorMode, DynamicRange, TransferFunction,
    geometry::{DesktopRect, DesktopSpace, PixelSize},
    macos::PixelBuffer,
    time::{ClockDomain, MediaTime},
};
use std::sync::{
    Arc, OnceLock,
    atomic::{AtomicBool, AtomicU64, Ordering},
};
use std::time::{Duration, Instant};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    Display(u32),
    Window(u32),
}

#[derive(Clone, Debug)]
pub struct CaptureConfig {
    pub cancellation: crate::CancellationToken,
    pub target: Target,
    /// Local source rectangle in points. None captures the complete target.
    pub source: Option<DesktopRect>,
    pub output: Option<PixelSize>,
    pub dynamic_range: DynamicRange,
    pub cursor: CursorMode,
    pub frames_per_second: u32,
    /// Retain independent-window capture while its source is offscreen or
    /// minimized. Source-state interpretation belongs to the window owner.
    pub persistent_window: bool,
    pub excluded_windows: Vec<u32>,
    pub excluded_processes: Vec<i32>,
    pub timeout: Duration,
}
impl CaptureConfig {
    fn window_scope(&self) -> WindowScope {
        WindowScope::for_capture(
            self.persistent_window,
            &self.excluded_windows,
            &self.excluded_processes,
        )
    }

    pub fn new(target: Target) -> Self {
        Self {
            target,
            cancellation: Default::default(),
            source: None,
            output: None,
            dynamic_range: DynamicRange::Sdr,
            cursor: CursorMode::Embedded,
            frames_per_second: 60,
            persistent_window: false,
            excluded_windows: Vec::new(),
            excluded_processes: Vec::new(),
            timeout: Duration::from_secs(5),
        }
    }
}
#[derive(Clone)]
pub struct NativeFrame {
    pub image: PixelBuffer,
    pub timestamp: MediaTime,
    pub acquired_at: Instant,
    pub(crate) point_pixel_scale: Option<f64>,
    observation_generation: u64,
}

#[cfg(test)]
impl NativeFrame {
    pub(crate) fn test_frame(image: PixelBuffer, timestamp: MediaTime) -> Self {
        Self {
            image,
            timestamp,
            acquired_at: Instant::now(),
            point_pixel_scale: None,
            observation_generation: 0,
        }
    }
}

fn sample_frame(sample: &CMSampleBuffer, color: ColorDescription) -> MacResult<NativeFrame> {
    unsafe {
        if !sample.is_valid() || !sample.data_is_ready() {
            return Err(MacError::Inactive);
        }
        let image = sample.image_buffer().ok_or(MacError::Inactive)?;
        let time = sample.presentation_time_stamp();
        if time.timescale <= 0
            || !time.flags.contains(CMTimeFlags::Valid)
            || time.flags.intersects(
                CMTimeFlags::PositiveInfinity
                    | CMTimeFlags::NegativeInfinity
                    | CMTimeFlags::Indefinite,
            )
        {
            return Err(MacError::InvalidConfig("invalid source timestamp".into()));
        }
        let image = PixelBuffer::from_retained(image, color)
            .map_err(|e| MacError::Unsupported(e.to_string()))?;
        Ok(NativeFrame {
            observation_generation: 0,
            point_pixel_scale: frame_point_pixel_scale(sample),
            image,
            timestamp: MediaTime {
                value: time.value,
                timescale: time.timescale as u32,
                domain: ClockDomain::MacHostTime,
                epoch: time.epoch,
            },
            acquired_at: {
                let now = Instant::now();
                let host = CMClock::host_time_clock().time();
                let delta = MediaTime {
                    value: host.value,
                    timescale: host.timescale as u32,
                    domain: ClockDomain::MacHostTime,
                    epoch: host.epoch,
                }
                .duration_since(MediaTime {
                    value: time.value,
                    timescale: time.timescale as u32,
                    domain: ClockDomain::MacHostTime,
                    epoch: time.epoch,
                });
                delta.and_then(|d| now.checked_sub(d)).unwrap_or(now)
            },
        })
    }
}

pub(crate) struct Prepared {
    pub(crate) filter: Retained<SCContentFilter>,
    pub(crate) config: Retained<SCStreamConfiguration>,
    color: ColorDescription,
}

pub(crate) struct SnapshotFilter(Retained<SCContentFilter>);
// SAFETY: These filters are constructed once for one-shot capture.
// Rust never mutates it or exposes it to a stream update. ScreenCaptureKit accepts
// the filter for asynchronous screenshot capture, so native work can outlive the
// caller's reference. Moving the wrapper transfers ownership of an immutable
// NSObject reference, including its final release, without moving an active stream.
unsafe impl Send for SnapshotFilter {}

impl SnapshotFilter {
    pub(crate) fn for_display(content: &SCShareableContent, display_id: u32) -> MacResult<Self> {
        display_filter(content, display_id, &[], &[]).map(Self)
    }

    /// The same independent-window filter describes backing geometry and
    /// captures the first frame. Its immutable ownership can cross workers.
    pub(crate) fn inspect_window(
        content: &SCShareableContent,
        id: u32,
    ) -> MacResult<(content::WindowInfo, Self)> {
        let (window, filter) = content::window_from(content, id)?;
        Ok((window, Self(filter)))
    }

    pub(crate) fn capture(
        &self,
        options: &CaptureConfig,
        deadline: Deadline,
    ) -> MacResult<NativeFrame> {
        if options.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        deadline.remaining()?;
        crate::permission::check_access()?;
        validate_stream_options(options)?;
        let prepared = prepare_configuration(options, self.0.clone())?;
        screenshot_prepared(options, prepared, deadline)
    }
}

fn excluded_window_is_exception(window_excluded: bool, application_excluded: bool) -> bool {
    window_excluded && !application_excluded
}

fn display_filter(
    content: &SCShareableContent,
    id: u32,
    excluded_windows: &[u32],
    excluded_processes: &[i32],
) -> MacResult<Retained<SCContentFilter>> {
    unsafe {
        let display = content
            .displays()
            .iter()
            .find(|display| display.displayID() == id)
            .ok_or(MacError::TargetUnavailable)?;
        let applications: Vec<_> = if excluded_processes.is_empty() {
            Vec::new()
        } else {
            content
                .applications()
                .iter()
                .filter(|app| excluded_processes.contains(&app.processID()))
                .collect()
        };
        // Exceptions toggle application membership. Excluding a window of an
        // already excluded application would otherwise include it.
        let exceptions: Vec<_> = if excluded_windows.is_empty() {
            Vec::new()
        } else {
            content
                .windows()
                .iter()
                .filter(|window| {
                    excluded_window_is_exception(
                        excluded_windows.contains(&window.windowID()),
                        window
                            .owningApplication()
                            .is_some_and(|app| excluded_processes.contains(&app.processID())),
                    )
                })
                .collect()
        };
        Ok(
            SCContentFilter::initWithDisplay_excludingApplications_exceptingWindows(
                SCContentFilter::alloc(),
                &display,
                &NSArray::from_retained_slice(&applications),
                &NSArray::from_retained_slice(&exceptions),
            ),
        )
    }
}

pub(crate) fn prepare(options: &CaptureConfig) -> MacResult<Prepared> {
    let content = content::shareable_content(
        Deadline::new(options.timeout)?,
        &options.cancellation,
        options.window_scope(),
    )?;
    prepare_with(options, &content)
}
pub(crate) fn prepare_with(
    options: &CaptureConfig,
    content: &SCShareableContent,
) -> MacResult<Prepared> {
    if options.excluded_windows.len() > 4096 || options.excluded_processes.len() > 4096 {
        return Err(MacError::InvalidConfig(
            "capture exclusions exceed 4096 entries".into(),
        ));
    }
    if matches!(options.target, Target::Window(_))
        && (!options.excluded_windows.is_empty() || !options.excluded_processes.is_empty())
    {
        return Err(MacError::InvalidConfig(
            "exclusions apply only to display capture".into(),
        ));
    }
    validate_stream_options(options)?;
    let filter = match options.target {
        Target::Display(id) => display_filter(
            content,
            id,
            &options.excluded_windows,
            &options.excluded_processes,
        )?,
        Target::Window(id) => window_filter(content, id, options.persistent_window)?,
    };
    prepare_configuration(options, filter)
}

fn window_filter(
    content: &SCShareableContent,
    id: u32,
    persistent: bool,
) -> MacResult<Retained<SCContentFilter>> {
    unsafe {
        let window = content
            .windows()
            .iter()
            .find(|window| window.windowID() == id && (persistent || window.isOnScreen()))
            .ok_or(MacError::TargetUnavailable)?;
        Ok(content::independent_window_filter(&window))
    }
}

fn validate_stream_options(options: &CaptureConfig) -> MacResult<()> {
    if options.frames_per_second == 0
        || options.frames_per_second > 240
        || options.timeout.is_zero()
    {
        return Err(MacError::InvalidConfig(
            "frame rate must be 1..=240 and timeout nonzero".into(),
        ));
    }
    if options.dynamic_range == DynamicRange::Hdr && !cfg!(target_arch = "aarch64") {
        return Err(MacError::Unsupported(
            "ScreenCaptureKit HDR requires Apple Silicon".into(),
        ));
    }
    Ok(())
}

fn prepare_configuration(
    options: &CaptureConfig,
    filter: Retained<SCContentFilter>,
) -> MacResult<Prepared> {
    unsafe {
        let scale = f64::from(filter.pointPixelScale());
        let mut bounds = desktop_rect(filter.contentRect());
        if let Some(source) = options.source {
            source
                .validate()
                .map_err(|e| MacError::InvalidConfig(e.to_string()))?;
            if source.space != DesktopSpace::Points
                || source.x < 0.0
                || source.y < 0.0
                || source.x + source.width > bounds.width
                || source.y + source.height > bounds.height
            {
                return Err(MacError::InvalidConfig(
                    "source must be inside the target, in local desktop points".into(),
                ));
            }
            bounds = source;
        }
        let output = match options.output {
            Some(size) => size,
            None => bounds
                .pixels_at_scale(scale)
                .map_err(|e| MacError::InvalidConfig(e.to_string()))?,
        };
        output
            .byte_len(8)
            .map_err(|e| MacError::InvalidConfig(e.to_string()))?;
        let config = SCStreamConfiguration::new();
        if !snow_core::raster_admission::allows(output.width, output.height) {
            return Err(MacError::InvalidConfig("raster admission rejected".into()));
        }
        config.setWidth(output.width as usize);
        config.setHeight(output.height as usize);
        config.setQueueDepth(3);
        config.setShowsCursor(options.cursor == CursorMode::Embedded);
        config.setShowMouseClicks(false);
        config.setIgnoreShadowsSingleWindow(true);
        // Live pins track a fixed region in source coordinates. Fitting a
        // resized source into the previous output would distort that region.
        config.setScalesToFit(!options.persistent_window);
        config.setMinimumFrameInterval(CMTime {
            value: 1,
            timescale: options.frames_per_second as i32,
            flags: CMTimeFlags::Valid,
            epoch: 0,
        });
        let mut color = ColorDescription::SRGB;
        if options.dynamic_range == DynamicRange::Hdr {
            config.setCaptureDynamicRange(SCCaptureDynamicRange::HDRCanonicalDisplay);
            config.setPixelFormat(kCVPixelFormatType_64RGBAHalf);
            config.setColorSpaceName(kCGColorSpaceExtendedLinearSRGB);
            color.transfer = TransferFunction::Linear;
        } else {
            config.setPixelFormat(kCVPixelFormatType_32BGRA);
            config.setColorSpaceName(kCGColorSpaceSRGB);
        }
        if let Some(source) = options.source {
            config.setSourceRect(CGRect {
                origin: CGPoint {
                    x: source.x,
                    y: source.y,
                },
                size: CGSize {
                    width: source.width,
                    height: source.height,
                },
            });
        }
        Ok(Prepared {
            filter,
            config,
            color,
        })
    }
}

pub fn screenshot(options: &CaptureConfig) -> MacResult<NativeFrame> {
    let deadline = Deadline::new(options.timeout)?;
    let content =
        content::shareable_content(deadline, &options.cancellation, options.window_scope())?;
    screenshot_with(options, &content, deadline)
}
pub(crate) fn screenshot_with(
    options: &CaptureConfig,
    content: &SCShareableContent,
    deadline: Deadline,
) -> MacResult<NativeFrame> {
    deadline.remaining()?;
    let prepared = prepare_with(options, content)?;
    screenshot_prepared(options, prepared, deadline)
}

fn screenshot_prepared(
    options: &CaptureConfig,
    prepared: Prepared,
    deadline: Deadline,
) -> MacResult<NativeFrame> {
    let (tx, rx) = crossbeam_channel::bounded(1);
    let color = prepared.color;
    let completion = RcBlock::new(move |sample: *mut CMSampleBuffer, error: *mut NSError| {
        let result = unsafe {
            if let Some(error) = error.as_ref() {
                Err(MacError::from_native(error))
            } else {
                sample
                    .as_ref()
                    .ok_or(MacError::Inactive)
                    .and_then(|s| sample_frame(s, color))
            }
        };
        let _ = tx.try_send(result);
    });
    if options.cancellation.is_canceled() {
        return Err(MacError::Canceled);
    }
    deadline.remaining()?;
    unsafe {
        SCScreenshotManager::captureSampleBufferWithFilter_configuration_completionHandler(
            &prepared.filter,
            &prepared.config,
            Some(&completion),
        );
    }
    options.cancellation.wait_for(&rx, deadline.remaining()?)?
}

struct OutputState {
    startup: crate::startup::StartupTrace,
    first_sample: OnceLock<()>,
    first_complete: OnceLock<()>,
    frames: Sender<NativeFrame>,
    discard: Receiver<NativeFrame>,
    errors: Sender<MacError>,
    status: Arc<StreamStatus>,
    closed: AtomicBool,
    cancellation: crate::CancellationToken,
    dropped: AtomicU64,
    color: ColorDescription,
    observation_generation: AtomicU64,
}

impl OutputState {
    fn start_completed(&self, result: MacResult<()>, stop_late_stream: impl FnOnce()) {
        let failed = result.is_err();
        if let Err(error) = result {
            // Native completion may follow the first GPU delivery.
            self.fail(error);
        } else if self.closed.load(Ordering::Acquire) {
            stop_late_stream();
        }
        self.startup.record(c"start_completed", i64::from(failed));
    }

    // The first terminal failure is sticky and has priority over lossy video
    // observations and coalesced inactive notifications. This is also the wakeup
    // path for a blocked consumer; a full error queue already provides a wakeup.
    fn fail(&self, error: MacError) {
        // Never store a retryable observation on a permanently closed stream.
        let error = match error {
            MacError::Inactive | MacError::Timeout => MacError::StreamStopped,
            other => other,
        };
        self.status.fail(error.clone());
        self.closed.store(true, Ordering::Release);
        let _ = self.errors.try_send(error);
    }
}

define_class!(
    #[unsafe(super(NSObject))]
    #[name = "SnowCaptureStreamOutput"]
    #[ivars = Arc<OutputState>]
    struct StreamOutput;
    unsafe impl NSObjectProtocol for StreamOutput {}
    unsafe impl SCStreamOutput for StreamOutput {
        #[unsafe(method(stream:didOutputSampleBuffer:ofType:))]
        unsafe fn receive(&self, _stream: &SCStream, sample: &CMSampleBuffer, kind: SCStreamOutputType) {
            let state = self.ivars();
            if kind != SCStreamOutputType::Screen || state.closed.load(Ordering::Acquire) || state.cancellation.is_canceled() { return; }
            let status = frame_status(sample);
            state.first_sample.get_or_init(|| {
                state.startup.record(c"first_sample", status.map_or(-1, |s| s.0 as i64));
            });
            match status {
                Some(status) if status == SCFrameStatus::Complete => {
                    state.first_complete.get_or_init(|| state.startup.record(c"first_complete", 0));
                },
                Some(SCFrameStatus::Stopped) => {
                    state.fail(MacError::StreamStopped);
                    return;
                },
                Some(status) if status == SCFrameStatus::Blank || status == SCFrameStatus::Suspended => {
                    state.observation_generation.fetch_add(1, Ordering::AcqRel);
                    let _ = state.discard.try_recv();
                    let _ = state.errors.try_send(MacError::Inactive);
                    return;
                },
                _ => return,
            }
            match sample_frame(sample, state.color) {
                Ok(mut frame) => {
                    frame.observation_generation = state.observation_generation.load(Ordering::Acquire);
                    if let Err(crossbeam_channel::TrySendError::Full(frame)) = state.frames.try_send(frame) {
                        let _ = state.discard.try_recv();
                        state.dropped.fetch_add(1, Ordering::Relaxed);
                        let _ = state.frames.try_send(frame);
                    }
                }
                Err(error) => { state.fail(error); }
            }
        }
    }
    unsafe impl SCStreamDelegate for StreamOutput {
        #[unsafe(method(stream:didStopWithError:))]
        unsafe fn stopped(&self, _stream: &SCStream, error: &NSError) {
            let state = self.ivars();
            if !state.closed.load(Ordering::Acquire) { state.fail(MacError::from_native(error)); }
        }
    }
);

fn frame_status(sample: &CMSampleBuffer) -> Option<SCFrameStatus> {
    unsafe {
        let attachments = sample.sample_attachments_array(false)?;
        // ScreenCaptureKit specifies an NSArray of NSDictionary objects, with an NSNumber status.
        let array = &*(CFRetained::as_ptr(&attachments).as_ptr()
            as *const NSArray<NSDictionary<NSString, AnyObject>>);
        if array.is_empty() {
            return None;
        }
        array
            .objectAtIndex(0)
            .objectForKey(SCStreamFrameInfoStatus)
            .and_then(|value| value.downcast::<NSNumber>().ok())
            .map(|status| SCFrameStatus(status.integerValue()))
    }
}

fn frame_point_pixel_scale(sample: &CMSampleBuffer) -> Option<f64> {
    unsafe {
        let attachments = sample.sample_attachments_array(false)?;
        let array = &*(CFRetained::as_ptr(&attachments).as_ptr()
            as *const NSArray<NSDictionary<NSString, AnyObject>>);
        if array.is_empty() {
            return None;
        }
        array
            .objectAtIndex(0)
            .objectForKey(SCStreamFrameInfoScaleFactor)
            .and_then(|value| value.downcast::<NSNumber>().ok())
            .map(|scale| scale.doubleValue())
            .filter(|scale| scale.is_finite() && *scale > 0.0)
    }
}

pub struct VideoStream {
    stream: Retained<SCStream>,
    output: Retained<StreamOutput>,
    _queue: DispatchRetained<DispatchQueue>,
    frames: Receiver<NativeFrame>,
    errors: Receiver<MacError>,
    worker: Option<std::thread::JoinHandle<()>>,
    worker_done: Receiver<()>,
    stop_requested: bool,
    timeout: Duration,
    pub(crate) config: Retained<SCStreamConfiguration>,
}
// SAFETY: session methods require exclusive ownership; SCStream supports calls
// from background threads, and output callbacks access only synchronized state.
unsafe impl Send for VideoStream {}

impl VideoStream {
    pub(crate) fn status(&self) -> Arc<StreamStatus> {
        self.output.ivars().status.clone()
    }

    /// Wait without consuming a frame, error, or cancellation signal. The
    /// caller drains every ready stream through `next_frame`, which owns the
    /// generation and terminal-state checks.
    pub(crate) fn wait_for_any(streams: &[Self], timeout: Duration) {
        wait_for_observations(
            streams.iter().map(|stream| {
                (
                    &stream.frames,
                    &stream.errors,
                    stream.output.ivars().cancellation.receiver(),
                )
            }),
            timeout,
        );
    }

    pub fn start(options: &CaptureConfig) -> MacResult<Self> {
        let deadline = Deadline::new(options.timeout)?;
        let startup = crate::startup::StartupTrace::new();
        let content =
            content::shareable_content(deadline, &options.cancellation, options.window_scope())?;
        let stream = Self::begin(options, &content, deadline, startup)?;
        // Readiness uses the same bounded channels as steady-state capture.
        // Leave the observation for the caller of next_frame.
        if !wait_for_observations(
            [(
                &stream.frames,
                &stream.errors,
                options.cancellation.receiver(),
            )],
            deadline.remaining()?,
        ) {
            return Err(MacError::Timeout);
        }
        if options.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        stream.output.ivars().status.check()?;
        Ok(stream)
    }
    pub(crate) fn begin(
        options: &CaptureConfig,
        content: &SCShareableContent,
        deadline: Deadline,
        startup: crate::startup::StartupTrace,
    ) -> MacResult<Self> {
        if options.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        deadline.remaining()?;
        let prepared = prepare_with(options, content)?;
        let (tx, source_frames) = crossbeam_channel::bounded(1);
        let (delivery, frames) = crossbeam_channel::bounded(1);
        let (done, worker_done) = crossbeam_channel::bounded(1);
        let (error_tx, errors) = crossbeam_channel::bounded(1);
        let state = Arc::new(OutputState {
            startup,
            first_sample: OnceLock::new(),
            first_complete: OnceLock::new(),
            frames: tx,
            discard: source_frames.clone(),
            errors: error_tx,
            status: Arc::default(),
            closed: AtomicBool::new(false),
            cancellation: options.cancellation.clone(),
            dropped: AtomicU64::new(0),
            color: prepared.color,
            observation_generation: AtomicU64::new(0),
        });
        let allocated = StreamOutput::alloc().set_ivars(state.clone());
        let output: Retained<StreamOutput> = unsafe { msg_send![super(allocated), init] };
        let queue = crate::qos::application_queue("app.snow.capture.frames");
        let stream = unsafe {
            SCStream::initWithFilter_configuration_delegate(
                SCStream::alloc(),
                &prepared.filter,
                &prepared.config,
                Some(ProtocolObject::from_ref(&*output)),
            )
        };
        unsafe {
            stream.addStreamOutput_type_sampleHandlerQueue_error(
                ProtocolObject::from_ref(&*output),
                SCStreamOutputType::Screen,
                Some(&queue),
            )
        }
        .map_err(|e| MacError::from_native(&e))?;
        let discard = frames.clone();
        let worker = std::thread::Builder::new()
            .name("snow-capture-metal".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                copy_frames(source_frames, delivery, discard, state);
                let _ = done.try_send(());
            })
            .map_err(|e| MacError::InvalidConfig(format!("capture worker creation failed: {e}")))?;
        let result = Self {
            stream,
            output,
            _queue: queue,
            frames,
            errors,
            worker: Some(worker),
            worker_done,
            stop_requested: false,
            timeout: options.timeout,
            config: prepared.config,
        };
        let pending_stream = result.stream.clone();
        let pending_state = result.output.ivars().clone();
        let completion = RcBlock::new(move |error: *mut NSError| {
            let result =
                unsafe { error.as_ref() }.map_or(Ok(()), |error| Err(MacError::from_native(error)));
            pending_state.start_completed(result, || unsafe {
                pending_stream.stopCaptureWithCompletionHandler(None);
            });
        });
        startup.record(c"start_requested", 0);
        unsafe {
            result
                .stream
                .startCaptureWithCompletionHandler(Some(&completion));
        }
        Ok(result)
    }
    pub fn next_frame(&self, timeout: Duration) -> MacResult<NativeFrame> {
        if self.output.ivars().cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        self.output.ivars().status.check()?;
        if let Ok(error) = self.errors.try_recv() {
            self.output.ivars().status.check()?;
            return Err(error);
        }
        if self.output.ivars().closed.load(Ordering::Acquire) {
            return Err(MacError::Canceled);
        }
        crossbeam_channel::select_biased! {
            recv(self.output.ivars().cancellation.receiver()) -> _ => Err(MacError::Canceled),
            recv(self.errors) -> error => {
                self.output.ivars().status.check()?;
                Err(error.unwrap_or(MacError::Canceled))
            },
            recv(self.frames) -> frame => frame.map_err(|_| MacError::Canceled).and_then(|frame| {
                self.output.ivars().status.check()?;
                if self.output.ivars().cancellation.is_canceled() { return Err(MacError::Canceled); }
                if frame.observation_generation == self.output.ivars().observation_generation.load(Ordering::Acquire) { Ok(frame) } else { Err(MacError::Inactive) }
            }),
            default(timeout) => Err(MacError::Timeout),
        }
    }
    pub fn set_cursor_visible(&mut self, visible: bool) -> MacResult<()> {
        unsafe { self.config.setShowsCursor(visible) };
        self.update_configuration()
    }
    pub fn set_fps(&mut self, fps: u32) -> MacResult<()> {
        if !(1..=240).contains(&fps) {
            return Err(MacError::InvalidConfig("frame rate must be 1..=240".into()));
        }
        unsafe {
            self.config.setMinimumFrameInterval(CMTime {
                value: 1,
                timescale: fps as i32,
                flags: CMTimeFlags::Valid,
                epoch: 0,
            });
        }
        self.update_configuration()
    }
    pub(crate) fn set_output_size(&mut self, size: PixelSize) -> MacResult<()> {
        if !snow_core::raster_admission::allows(size.width, size.height) {
            return Err(MacError::InvalidConfig("raster admission rejected".into()));
        }
        let state = self.output.ivars();
        state.observation_generation.fetch_add(1, Ordering::AcqRel);
        while state.discard.try_recv().is_ok() {}
        while self.frames.try_recv().is_ok() {}
        unsafe {
            self.config.setWidth(size.width as usize);
            self.config.setHeight(size.height as usize);
        }
        self.update_configuration()?;
        // No frame queued during the native mutation may escape with the
        // replacement geometry. Dimension checking also rejects late callbacks.
        self.output
            .ivars()
            .observation_generation
            .fetch_add(1, Ordering::AcqRel);
        while self.frames.try_recv().is_ok() {}
        Ok(())
    }
    fn update_configuration(&mut self) -> MacResult<()> {
        let (tx, rx) = crossbeam_channel::bounded(1);
        let completion = RcBlock::new(move |error: *mut NSError| {
            let _ = tx.try_send(unsafe {
                error
                    .as_ref()
                    .map_or(Ok(()), |e| Err(MacError::from_native(e)))
            });
        });
        unsafe {
            self.stream
                .updateConfiguration_completionHandler(&self.config, Some(&completion));
        }
        self.output
            .ivars()
            .cancellation
            .wait_for(&rx, self.timeout)?
    }
    /// Begin a native filter update without waiting on the encoding worker.
    pub(crate) fn update_exclusions(
        &self,
        options: &CaptureConfig,
        content: &SCShareableContent,
    ) -> MacResult<Receiver<MacResult<()>>> {
        let prepared = prepare_with(options, content)?;
        let state = self.output.ivars().clone();
        let delivered = self.frames.clone();
        let (tx, rx) = crossbeam_channel::bounded(1);
        let completion = RcBlock::new(move |error: *mut NSError| {
            let result = unsafe {
                error
                    .as_ref()
                    .map_or(Ok(()), |error| Err(MacError::from_native(error)))
            };
            if result.is_ok() {
                state.observation_generation.fetch_add(1, Ordering::AcqRel);
                while state.discard.try_recv().is_ok() {}
                while delivered.try_recv().is_ok() {}
            }
            let _ = tx.try_send(result);
        });
        unsafe {
            self.stream
                .updateContentFilter_completionHandler(&prepared.filter, Some(&completion));
        }
        Ok(rx)
    }
    pub fn dropped_frames(&self) -> u64 {
        self.output.ivars().dropped.load(Ordering::Relaxed)
    }
    fn request_stop(&mut self) -> Option<Receiver<MacResult<()>>> {
        if std::mem::replace(&mut self.stop_requested, true) {
            return None;
        }
        self.output.ivars().closed.store(true, Ordering::Release);
        let (tx, rx) = crossbeam_channel::bounded(1);
        let completion = RcBlock::new(move |error: *mut NSError| {
            let result = unsafe {
                error
                    .as_ref()
                    .map_or(Ok(()), |e| Err(MacError::from_native(e)))
            };
            let _ = tx.try_send(result);
        });
        unsafe {
            self.stream
                .stopCaptureWithCompletionHandler(Some(&completion));
        }
        while self.frames.try_recv().is_ok() {}
        Some(rx)
    }

    fn finish_stop(
        &mut self,
        stopped: Receiver<MacResult<()>>,
        deadline: Deadline,
    ) -> MacResult<()> {
        let result = stopped
            .recv_timeout(deadline.remaining()?)
            .map_err(|_| MacError::Timeout)?;
        if self.worker_done.recv_timeout(deadline.remaining()?).is_ok()
            && let Some(worker) = self.worker.take()
        {
            let _ = worker.join();
        }
        result
    }

    pub fn stop(&mut self) -> MacResult<()> {
        if let Some(stopped) = self.request_stop() {
            self.finish_stop(stopped, Deadline::new(self.timeout)?)?;
        }
        Ok(())
    }

    /// Stop all displays before waiting for any of them. A partial open or
    /// cancellation cannot add a fresh shutdown timeout per producer. A late
    /// callback and the Metal worker own their state and observe 'closed'.
    pub(crate) fn retire(streams: &mut Vec<Self>, deadline: Deadline) {
        let pending: Vec<_> = streams.iter_mut().map(Self::request_stop).collect();
        for (mut stream, stopped) in streams.drain(..).zip(pending) {
            if let Some(stopped) = stopped
                && !stream.output.ivars().cancellation.is_canceled()
            {
                let _ = stream.finish_stop(stopped, deadline);
            }
        }
    }
}

fn wait_for_observations<'a, T: 'a, E: 'a>(
    streams: impl IntoIterator<Item = (&'a Receiver<T>, &'a Receiver<E>, &'a Receiver<()>)>,
    timeout: Duration,
) -> bool {
    let mut ready = crossbeam_channel::Select::new();
    for (frames, errors, canceled) in streams {
        ready.recv(frames);
        ready.recv(errors);
        ready.recv(canceled);
    }
    ready.ready_timeout(timeout).is_ok()
}

#[cfg(test)]
mod readiness_tests {
    use super::*;

    #[test]
    fn any_display_can_wake_capture_without_consuming_its_observation() {
        let (first_tx, first) = crossbeam_channel::bounded::<u8>(1);
        let (second_tx, second) = crossbeam_channel::bounded::<u8>(1);
        let (_first_error_tx, first_errors) = crossbeam_channel::bounded::<u8>(1);
        let (error_tx, second_errors) = crossbeam_channel::bounded::<u8>(1);
        let (cancel_tx, canceled) = crossbeam_channel::bounded::<()>(1);
        let streams = [
            (&first, &first_errors, &canceled),
            (&second, &second_errors, &canceled),
        ];
        assert!(!wait_for_observations(streams, Duration::ZERO));
        second_tx.send(2).unwrap();
        assert!(wait_for_observations(streams, Duration::ZERO));
        assert_eq!(second.try_recv(), Ok(2));
        assert!(first.is_empty());
        first_tx.send(1).unwrap();
        assert!(wait_for_observations(streams, Duration::ZERO));
        assert_eq!(first.try_recv(), Ok(1));
        error_tx.send(3).unwrap();
        assert!(wait_for_observations(streams, Duration::ZERO));
        assert_eq!(second_errors.try_recv(), Ok(3));
        drop(cancel_tx);
        assert!(wait_for_observations(streams, Duration::ZERO));
    }
}
impl Drop for VideoStream {
    fn drop(&mut self) {
        if self.output.ivars().cancellation.is_canceled() {
            self.request_stop();
        } else {
            let _ = self.stop();
        }
    }
}

// Copy off the native callback queue into a bounded owned GPU pool. Retaining
// public leases therefore cannot exhaust ScreenCaptureKit's three-frame pool.
fn copy_frames(
    source: Receiver<NativeFrame>,
    delivery: Sender<NativeFrame>,
    discard: Receiver<NativeFrame>,
    state: Arc<OutputState>,
) {
    let mut compositor: Option<(
        PixelSize,
        snow_media::PixelFormat,
        crate::compositor::Compositor,
    )> = None;
    // A failed blit must not be retried in front of Core Image on every frame.
    let mut blit = true;
    let mut first_delivery = true;
    while !state.closed.load(Ordering::Acquire) && !state.cancellation.is_canceled() {
        let Ok(mut frame) = source.recv_timeout(Duration::from_millis(20)) else {
            continue;
        };
        if let Ok(latest) = source.try_recv() {
            frame = latest;
            state.dropped.fetch_add(1, Ordering::Relaxed);
        }
        let size = frame.image.size();
        let format = frame.image.format();
        if compositor
            .as_ref()
            .is_none_or(|(s, f, _)| *s != size || *f != format)
        {
            match crate::compositor::Compositor::new(size, format, 8) {
                Ok(value) => compositor = Some((size, format, value)),
                Err(error) => {
                    state.fail(error);
                    break;
                }
            }
        }
        // Release the queued output before allocation so latest delivery never
        // occupies a pool slot that could have been reused for this observation.
        if discard.try_recv().is_ok() {
            state.dropped.fetch_add(1, Ordering::Relaxed);
        }
        let rect = snow_media::geometry::PixelRect {
            x: 0,
            y: 0,
            width: size.width,
            height: size.height,
        };
        let copied = if blit {
            match compositor.as_mut().unwrap().2.copy_identical(&frame.image) {
                Err(MacError::Unsupported(_)) => {
                    blit = false;
                    compositor.as_mut().unwrap().2.compose(
                        &[crate::compositor::Layer {
                            image: &frame.image,
                            source: rect,
                            destination: rect,
                        }],
                        false,
                    )
                }
                other => other,
            }
        } else {
            compositor.as_mut().unwrap().2.compose(
                &[crate::compositor::Layer {
                    image: &frame.image,
                    source: rect,
                    destination: rect,
                }],
                false,
            )
        };
        match copied {
            Ok(image) => {
                frame.image = image;
                if state.closed.load(Ordering::Acquire)
                    || state.cancellation.is_canceled()
                    || frame.observation_generation
                        != state.observation_generation.load(Ordering::Acquire)
                {
                    continue;
                }
                if delivery.try_send(frame).is_ok() && first_delivery {
                    first_delivery = false;
                    state.startup.record(c"first_gpu_delivery", 0);
                }
            }
            Err(MacError::Timeout) => {
                state.dropped.fetch_add(1, Ordering::Relaxed);
            }
            Err(error) => {
                state.fail(error);
                break;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    #[ignore = "requires macOS screen capture permission and a live display"]
    fn native_stream_rate_updates_and_cancellation() {
        let display = crate::display::active_displays()
            .unwrap()
            .into_iter()
            .find(|display| display.primary)
            .unwrap();
        let options = CaptureConfig {
            target: Target::Display(display.id),
            frames_per_second: 1,
            cursor: CursorMode::Hidden,
            ..CaptureConfig::new(Target::Display(display.id))
        };
        let mut stream = VideoStream::start(&options).unwrap();
        let first = stream.next_frame(Duration::from_secs(5)).unwrap();
        assert!(!first.image.to_cpu().unwrap().bytes.is_empty());
        stream.set_fps(30).unwrap();
        let interval = unsafe { stream.config.minimumFrameInterval() };
        assert_eq!({ interval.value }, 1);
        assert_eq!(interval.timescale, 30);
        let frame = stream.next_frame(Duration::from_secs(5)).unwrap();
        assert!(!frame.image.to_cpu().unwrap().bytes.is_empty());
        stream.set_fps(5).unwrap();
        let interval = unsafe { stream.config.minimumFrameInterval() };
        assert_eq!(interval.timescale, 5);
        let cancellation = options.cancellation.clone();
        let (waiting, entered) = crossbeam_channel::bounded(1);
        let worker = std::thread::spawn(move || {
            while stream.next_frame(Duration::ZERO).is_ok() {}
            waiting.send(()).unwrap();
            let result = loop {
                match stream.next_frame(Duration::from_secs(60)) {
                    Ok(_) => continue,
                    result => break result,
                }
            };
            assert!(matches!(result, Err(MacError::Canceled)));
            stream.stop().unwrap();
        });
        entered.recv_timeout(Duration::from_secs(5)).unwrap();
        cancellation.cancel();
        worker.join().unwrap();
    }

    #[test]
    fn combined_application_and_window_filters_never_reinclude_excluded_windows() {
        assert!(!excluded_window_is_exception(false, false));
        assert!(excluded_window_is_exception(true, false));
        assert!(!excluded_window_is_exception(false, true));
        assert!(!excluded_window_is_exception(true, true));
    }
    fn output_fixture() -> (OutputState, Receiver<MacError>) {
        let (frames, discard) = crossbeam_channel::bounded(1);
        let (errors, receiver) = crossbeam_channel::bounded(1);
        let state = OutputState {
            startup: crate::startup::StartupTrace::new(),
            first_sample: OnceLock::new(),
            first_complete: OnceLock::new(),
            frames,
            discard,
            errors,
            status: Arc::default(),
            closed: AtomicBool::new(false),
            cancellation: Default::default(),
            dropped: AtomicU64::new(0),
            color: ColorDescription::SRGB,
            observation_generation: AtomicU64::new(0),
        };
        (state, receiver)
    }

    #[test]
    fn late_start_failure_is_terminal_even_if_a_display_is_ready() {
        let (state, errors) = output_fixture();
        let (delivery, frames) = crossbeam_channel::bounded(1);
        delivery.try_send(1).unwrap();
        assert!(wait_for_observations(
            [(&frames, &errors, state.cancellation.receiver())],
            Duration::ZERO
        ));
        // The picture has already left the channel and the consumer is
        // processing it when the second producer reports its startup error.
        assert_eq!(frames.try_recv(), Ok(1));
        let (other, _) = output_fixture();
        let startup =
            crate::startup::CaptureStartup::new(Duration::from_secs(5), state.cancellation.clone())
                .unwrap()
                .with_sources([other.status.clone(), state.status.clone()].into_iter());
        startup.remaining().unwrap();
        state.start_completed(Err(MacError::Inactive), || panic!("failed stream"));
        assert!(matches!(startup.remaining(), Err(MacError::StreamStopped)));
        assert!(matches!(
            startup.commit(|| panic!("failed producer must prevent publication")),
            Err(MacError::StreamStopped)
        ));
        assert!(matches!(errors.try_recv(), Ok(MacError::StreamStopped)));
        assert!(matches!(state.status.check(), Err(MacError::StreamStopped)));
        assert!(state.closed.load(Ordering::Acquire));
    }

    #[test]
    fn temporary_inactivity_does_not_close_a_live_stream() {
        let (state, errors) = output_fixture();
        state.start_completed(Ok(()), || panic!("live stream"));
        state.errors.try_send(MacError::Inactive).unwrap();
        assert!(matches!(errors.try_recv(), Ok(MacError::Inactive)));
        state.status.check().unwrap();
        assert!(!state.closed.load(Ordering::Acquire));
    }

    #[test]
    fn delayed_start_after_close_stops_the_native_producer() {
        let (state, _) = output_fixture();
        state.closed.store(true, Ordering::Release);
        let mut stopped = false;
        state.start_completed(Ok(()), || stopped = true);
        assert!(stopped);
    }

    #[test]
    fn terminal_error_survives_saturated_control_queue_and_remains_sticky() {
        let (state, receiver) = output_fixture();
        state.errors.try_send(MacError::Inactive).unwrap();
        state.fail(MacError::PermissionDenied);
        assert!(matches!(receiver.try_recv(), Ok(MacError::Inactive)));
        assert!(matches!(
            state.status.check(),
            Err(MacError::PermissionDenied)
        ));
        state.fail(MacError::Canceled);
        assert!(matches!(
            state.status.check(),
            Err(MacError::PermissionDenied)
        ));
        assert!(state.closed.load(Ordering::Acquire));
    }
}
