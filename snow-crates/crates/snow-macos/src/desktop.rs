//! Display/region orchestration over ScreenCaptureKit sources. Geometry is in
//! desktop points; native surfaces and per-source timestamps remain explicit.
use crate::{
    MacError, MacResult,
    capture::{CaptureConfig, NativeFrame, SnapshotFilter, Target, VideoStream},
    compositor::{Compositor, Layer},
    content::{self, DisplayInfo, SharedSnapshot, WindowProbe},
    deadline::Deadline,
    exclusion_update::{ExclusionGenerations, NativeUpdateBarrier, NativeUpdateProgress},
    startup::CaptureStartup,
};
use objc2::rc::Retained;
use objc2_screen_capture_kit::SCShareableContent;
use snow_media::{
    CursorMode, DynamicRange, PixelFormat,
    follow_mouse::{FollowMouseOptions, FollowViewport},
    geometry::{DesktopRect, DesktopSpace, DesktopTransform, PixelRect, PixelSize},
    macos::PixelBuffer,
    time::MediaTime,
};
use std::{
    sync::{
        Arc, Mutex, OnceLock,
        atomic::{AtomicU64, Ordering},
    },
    time::{Duration, Instant},
};

mod follow;
mod follow_policy;
mod follow_wait;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct DisplayId(pub u32);
/// A WindowServer session identifier; never persist it as a durable identity.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct WindowId(pub u32);

#[derive(Clone)]
struct ExclusionRequest {
    generation: u64,
    windows: Vec<u32>,
    processes: Vec<i32>,
    required: Vec<u32>,
}
#[derive(Default)]
struct ExclusionState {
    generations: ExclusionGenerations,
    pending: Option<ExclusionRequest>,
}
/// Latest-request mailbox. Native content discovery and update acknowledgments
/// are handled independently of recording commands and video encoding.
#[derive(Clone, Default)]
pub struct ExclusionControl(Arc<Mutex<ExclusionState>>);
impl ExclusionControl {
    pub fn request(
        &self,
        mut windows: Vec<u32>,
        mut processes: Vec<i32>,
        required: Vec<u32>,
    ) -> MacResult<u64> {
        if windows.len() > 4096 || processes.len() > 4096 || required.len() > 4096 {
            return Err(geometry("invalid capture exclusions"));
        }
        windows.sort_unstable();
        windows.dedup();
        if required.iter().any(|id| windows.binary_search(id).is_err()) {
            return Err(geometry("required window is not excluded"));
        }
        processes.sort_unstable();
        processes.dedup();
        let mut state = self.0.lock().unwrap_or_else(|error| error.into_inner());
        let generation = state
            .generations
            .request()
            .ok_or_else(|| geometry("exclusion generation overflow"))?;
        state.pending = Some(ExclusionRequest {
            generation,
            windows,
            processes,
            required,
        });
        Ok(generation)
    }
    pub fn status(&self) -> (u64, u64, u32) {
        self.generations().status()
    }
    fn generations(&self) -> ExclusionGenerations {
        self.0
            .lock()
            .unwrap_or_else(|error| error.into_inner())
            .generations
    }
    fn take_pending(&self) -> Option<ExclusionRequest> {
        self.0
            .lock()
            .unwrap_or_else(|error| error.into_inner())
            .pending
            .take()
    }
    fn complete(&self, generation: u64, success: bool) {
        let mut state = self.0.lock().unwrap_or_else(|error| error.into_inner());
        state.generations.complete(generation, success);
    }
}
enum ExclusionFlight {
    Preparing {
        request: ExclusionRequest,
        result: crossbeam_channel::Receiver<MacResult<SharedSnapshot>>,
    },
    Applying {
        request: ExclusionRequest,
        results: Vec<crossbeam_channel::Receiver<MacResult<()>>>,
        barrier: NativeUpdateBarrier,
    },
}
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum DesktopTarget {
    PrimaryDisplay,
    Display(DisplayId),
    Window(WindowId),
    Region(DesktopRect),
}
#[derive(Clone, Debug)]
pub struct DesktopConfig {
    pub cancellation: crate::CancellationToken,
    pub target: DesktopTarget,
    pub output: Option<PixelSize>,
    pub dynamic_range: DynamicRange,
    pub cursor: CursorMode,
    pub fps: u32,
    pub timeout: Duration,
    pub excluded_windows: Vec<u32>,
    pub excluded_processes: Vec<i32>,
    pub opaque: bool,
    /// Live-window policy; snapshot and recording callers keep the default.
    pub persistent_window: bool,
    /// Follow the pointer within a region or across entire monitors.
    pub follow_mouse: bool,
    pub follow_mouse_options: FollowMouseOptions,
    pub follow_mouse_optimize_full_screen: bool,
}
impl DesktopConfig {
    pub fn new(target: DesktopTarget) -> Self {
        Self {
            target,
            cancellation: Default::default(),
            output: None,
            dynamic_range: DynamicRange::Sdr,
            cursor: CursorMode::Embedded,
            fps: 60,
            timeout: Duration::from_secs(5),
            excluded_windows: Vec::new(),
            excluded_processes: Vec::new(),
            opaque: false,
            persistent_window: false,
            follow_mouse: false,
            follow_mouse_options: FollowMouseOptions::default(),
            follow_mouse_optimize_full_screen: false,
        }
    }
    fn stream_startup(&self) -> MacResult<Option<CaptureStartup>> {
        // A live pin can remain offscreen indefinitely. Its owner controls
        // availability, while discovery and each native operation stay bounded.
        if self.persistent_window {
            return Ok(None);
        }
        CaptureStartup::new(self.timeout, self.cancellation.clone()).map(Some)
    }
    fn validate(&self, support: crate::capabilities::CaptureSupport) -> MacResult<()> {
        if self.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        if self.excluded_windows.len() > 4096 || self.excluded_processes.len() > 4096 {
            return Err(geometry("capture exclusions exceed 4096 entries"));
        }
        if self.persistent_window
            && (!matches!(self.target, DesktopTarget::Window(_)) || self.output.is_some())
        {
            return Err(geometry(
                "persistent window capture requires a window at native output size",
            ));
        }
        if self.follow_mouse && !matches!(self.target, DesktopTarget::Region(_)) {
            return Err(geometry("follow mouse requires a desktop region"));
        }
        support.native_format(self.dynamic_range)?;
        if !support.metal_composition {
            return Err(MacError::Unsupported(
                "Metal composition is unavailable".into(),
            ));
        }
        if !(1..=240).contains(&self.fps) || self.timeout.is_zero() {
            return Err(geometry("frame rate must be 1..=240 and timeout nonzero"));
        }
        if matches!(self.target, DesktopTarget::Window(_))
            && (!self.excluded_windows.is_empty() || !self.excluded_processes.is_empty())
        {
            return Err(MacError::Unsupported(
                "window capture does not support exclusion filters".into(),
            ));
        }
        Ok(())
    }
    /// Resolve the requested geometry without acquiring pixels or creating a
    /// native stream. The result is a snapshot, not a reservation of the target.
    pub fn capabilities(&self) -> MacResult<TargetCapabilities> {
        if self.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        let support = crate::capabilities::CaptureSupport::current();
        self.validate(support)?;
        let plan = Plan::resolve(self)?;
        Ok(TargetCapabilities {
            support,
            transform: plan.transform,
            source_count: if self.follow_mouse {
                1
            } else {
                plan.sources.len()
            },
            native_format: support.native_format(self.dynamic_range)?,
            cpu_formats: support.cpu_formats(self.dynamic_range)?,
            exclusion_filters: !matches!(self.target, DesktopTarget::Window(_)),
        })
    }
}
#[derive(Clone, Debug)]
pub struct TargetCapabilities {
    pub support: crate::capabilities::CaptureSupport,
    pub transform: DesktopTransform,
    /// Sources are sampled independently, even when composed into one frame.
    pub source_count: usize,
    pub native_format: PixelFormat,
    pub cpu_formats: &'static [PixelFormat],
    pub exclusion_filters: bool,
}
#[derive(Clone)]
pub struct DesktopFrame {
    pub follow_sample: Option<snow_media::follow_mouse::FollowSample>,
    pub image: PixelBuffer,
    pub transform: DesktopTransform,
    pub generation: u64,
    pub source_times: Vec<MediaTime>,
    pub acquired_at: Instant,
    pub duplicate: bool,
}
pub enum DesktopEvent {
    Configuration {
        transform: DesktopTransform,
        generation: u64,
    },
    Frame(DesktopFrame),
}
#[derive(Clone, Debug, PartialEq)]
struct SourcePlan {
    target: Target,
    process_id: Option<i32>,
    source: Option<DesktopRect>,
    destination: PixelRect,
}
#[derive(Clone, Debug, PartialEq)]
struct Plan {
    transform: DesktopTransform,
    sources: Vec<SourcePlan>,
}
fn geometry(error: impl std::fmt::Display) -> MacError {
    MacError::InvalidConfig(error.to_string())
}
fn region_plan(
    bounds: DesktopRect,
    displays: &[DisplayInfo],
    output: Option<PixelSize>,
) -> MacResult<Plan> {
    if bounds.space != DesktopSpace::Points {
        return Err(geometry("macOS regions require desktop points"));
    }
    bounds.validate().map_err(geometry)?;
    let mut intersections = Vec::new();
    let mut scale = 1.0_f64;
    for display in displays {
        if let Some(rect) = bounds.intersection(display.bounds).map_err(geometry)? {
            scale = scale.max(f64::from(display.pixels.width) / display.bounds.width);
            intersections.push((display, rect));
        }
    }
    if intersections.is_empty() {
        return Err(MacError::TargetUnavailable);
    }
    let size = output.map_or_else(|| bounds.pixels_at_scale(scale).map_err(geometry), Ok)?;
    let transform = DesktopTransform::new(bounds, size).map_err(geometry)?;
    let mut sources = Vec::new();
    for (display, rect) in intersections {
        if let Some(destination) = transform.project(rect).map_err(geometry)? {
            sources.push(SourcePlan {
                target: Target::Display(display.id),
                process_id: None,
                source: Some(DesktopRect {
                    x: rect.x - display.bounds.x,
                    y: rect.y - display.bounds.y,
                    ..rect
                }),
                destination,
            });
        }
    }
    Ok(Plan { transform, sources })
}

fn persistent_window_plan(
    previous: &Plan,
    probe: WindowProbe,
    point_pixel_scale: Option<f64>,
) -> MacResult<Plan> {
    if previous.sources.len() != 1 || previous.sources[0].process_id != Some(probe.process_id) {
        return Err(MacError::TargetUnavailable);
    }
    let bounds = DesktopRect {
        space: DesktopSpace::Points,
        x: probe.x,
        y: probe.y,
        width: probe.width,
        height: probe.height,
    };
    // WindowServer geometry remains meaningful when a window is offscreen.
    // Visibility is deliberately not interpreted as minimization here.
    bounds.validate().map_err(|_| MacError::Inactive)?;
    let scale = point_pixel_scale.unwrap_or_else(|| {
        (f64::from(previous.transform.output.width) / previous.transform.source.width)
            .max(f64::from(previous.transform.output.height) / previous.transform.source.height)
    });
    let output = bounds.pixels_at_scale(scale).map_err(geometry)?;
    let mut plan = previous.clone();
    plan.transform = DesktopTransform::new(bounds, output).map_err(geometry)?;
    plan.sources[0].destination.width = output.width;
    plan.sources[0].destination.height = output.height;
    Ok(plan)
}
impl Plan {
    fn content(config: &DesktopConfig) -> MacResult<Retained<SCShareableContent>> {
        content::shareable_content_cancelable_filtered(
            Deadline::new(config.timeout)?,
            &config.cancellation,
            !config.persistent_window,
        )
    }
    fn resolve(config: &DesktopConfig) -> MacResult<Self> {
        let content = Self::content(config)?;
        Self::resolve_with(config, &content)
    }
    fn resolve_with(config: &DesktopConfig, content: &SCShareableContent) -> MacResult<Self> {
        let displays = if matches!(config.target, DesktopTarget::Window(_)) {
            Vec::new()
        } else {
            content::displays_from(content)?
        };
        if let DesktopTarget::Region(bounds) = config.target {
            return region_plan(bounds, &displays, config.output);
        }
        let (target, process_id, bounds, size) = match config.target {
            DesktopTarget::Window(WindowId(id)) => {
                let window = content::window_from(content, id)?;
                if !window.on_screen && !config.persistent_window {
                    return Err(MacError::TargetUnavailable);
                }
                let size = window.pixels.ok_or(MacError::TargetUnavailable)?;
                (
                    Target::Window(id),
                    Some(window.process_id),
                    window.bounds,
                    size,
                )
            }
            _ => {
                let display = displays
                    .iter()
                    .find(|d| match config.target {
                        DesktopTarget::Display(DisplayId(id)) => d.id == id,
                        _ => d.primary,
                    })
                    .ok_or(MacError::TargetUnavailable)?;
                (
                    Target::Display(display.id),
                    None,
                    display.bounds,
                    display.pixels,
                )
            }
        };
        let output = config.output.unwrap_or(size);
        Ok(Self {
            transform: DesktopTransform::new(bounds, output).map_err(geometry)?,
            sources: vec![SourcePlan {
                target,
                process_id,
                source: None,
                destination: PixelRect {
                    x: 0,
                    y: 0,
                    width: output.width,
                    height: output.height,
                },
            }],
        })
    }
    fn capture_config(&self, config: &DesktopConfig, index: usize) -> CaptureConfig {
        let source = &self.sources[index];
        CaptureConfig {
            cancellation: config.cancellation.clone(),
            target: source.target,
            source: source.source,
            output: Some(PixelSize {
                width: source.destination.width,
                height: source.destination.height,
            }),
            dynamic_range: config.dynamic_range,
            cursor: config.cursor,
            frames_per_second: config.fps,
            persistent_window: config.persistent_window,
            excluded_windows: config.excluded_windows.clone(),
            excluded_processes: config.excluded_processes.clone(),
            timeout: config.timeout,
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct DisplaySnapshotKey {
    display_id: u32,
    topology: u64,
}

struct DisplaySnapshotCache<F = SnapshotFilter> {
    entry: Option<(DisplaySnapshotKey, F)>,
}

impl<F> DisplaySnapshotCache<F> {
    fn capture<T>(
        &mut self,
        key: DisplaySnapshotKey,
        mut capture: impl FnMut(&F) -> MacResult<T>,
        prepare: impl FnOnce() -> MacResult<F>,
    ) -> MacResult<T> {
        if let Some((cached_key, filter)) = &self.entry
            && *cached_key == key
        {
            match capture(filter) {
                // The display may be retired before its layout callback arrives.
                Err(MacError::Inactive | MacError::TargetUnavailable) => {}
                result => return result,
            }
        }

        // A failed replacement must leave the cache empty so the next request
        // cannot reuse a filter already rejected by ScreenCaptureKit.
        self.entry = None;
        let filter = prepare()?;
        let frame = capture(&filter)?;
        self.entry = Some((key, filter));
        Ok(frame)
    }
}

fn complete_display_snapshot(config: &DesktopConfig, plan: &Plan) -> Option<u32> {
    if !matches!(
        config.target,
        DesktopTarget::Display(_) | DesktopTarget::PrimaryDisplay
    ) || !content::snapshot_uses_visible_windows(
        &config.excluded_windows,
        &config.excluded_processes,
    ) {
        return None;
    }
    match plan.sources.as_slice() {
        [
            SourcePlan {
                target: Target::Display(id),
                source: None,
                ..
            },
        ] => Some(*id),
        _ => None,
    }
}

fn snapshot_content(
    pending: &mut Option<SharedSnapshot>,
    config: &DesktopConfig,
    deadline: Deadline,
) -> MacResult<SharedSnapshot> {
    if let Some(content) = pending.take() {
        return Ok(content);
    }
    content::shareable_content_cancelable_filtered(
        deadline,
        &config.cancellation,
        content::snapshot_uses_visible_windows(
            &config.excluded_windows,
            &config.excluded_processes,
        ),
    )
    .map(SharedSnapshot::new)
}

static TOPOLOGY: AtomicU64 = AtomicU64::new(1);
fn topology() -> MacResult<u64> {
    static REGISTERED: OnceLock<bool> = OnceLock::new();
    unsafe extern "C-unwind" fn changed(
        _: u32,
        _: objc2_core_graphics::CGDisplayChangeSummaryFlags,
        _: *mut std::ffi::c_void,
    ) {
        TOPOLOGY.fetch_add(1, Ordering::AcqRel);
    }
    if !REGISTERED.get_or_init(|| unsafe {
        objc2_core_graphics::CGDisplayRegisterReconfigurationCallback(
            Some(changed),
            std::ptr::null_mut(),
        ) == objc2_core_graphics::CGError::Success
    }) {
        return Err(MacError::Unsupported(
            "display reconfiguration notifications unavailable".into(),
        ));
    }
    Ok(TOPOLOGY.load(Ordering::Acquire))
}

struct WindowSnapshot {
    filter: SnapshotFilter,
    probe: WindowProbe,
    topology: u64,
    inspected_at: Instant,
}

const WINDOW_REINSPECTION_INTERVAL: Duration = Duration::from_millis(250);

fn probe_matches_plan(probe: WindowProbe, plan: &Plan) -> bool {
    let source = plan.transform.source;
    probe.on_screen
        && plan.sources.first().and_then(|source| source.process_id) == Some(probe.process_id)
        && (probe.x, probe.y, probe.width, probe.height)
            == (source.x, source.y, source.width, source.height)
}

pub struct DesktopSession {
    startup: Option<CaptureStartup>,
    config: DesktopConfig,
    plan: Plan,
    streams: Vec<VideoStream>,
    latest: Vec<Option<NativeFrame>>,
    compositor: Option<Compositor>,
    previous: Option<DesktopFrame>,
    topology: u64,
    generation: u64,
    configuration_pending: bool,
    failure: Option<MacError>,
    inspected_at: Instant,
    window_probe: Option<WindowProbe>,
    pending_content: Option<SharedSnapshot>,
    display_snapshot: Option<DisplaySnapshotCache>,
    window_snapshot: Option<WindowSnapshot>,
    exclusion_control: Option<ExclusionControl>,
    exclusion_flight: Option<ExclusionFlight>,
    required_excluded_windows: Vec<u32>,
    follow: Option<follow::FollowState>,
}
/// A single desktop discovery supplies both native geometry and stream filters.
/// Only moving viewports render at the consumer's canvas size. Fixed captures
/// keep the backing resolution until the consumer scales them.
pub struct PreparedDesktop {
    config: DesktopConfig,
    topology: u64,
    inspected_at: Instant,
    layout_content: Retained<SCShareableContent>,
    plan: Plan,
    startup: Option<CaptureStartup>,
}

pub struct InitialFrame {
    pub frame: DesktopFrame,
    pub configurations: u64,
    pub startup: CaptureStartup,
}

impl PreparedDesktop {
    pub fn new(config: DesktopConfig) -> MacResult<Self> {
        let startup = config.stream_startup()?;
        Self::discover(config, startup)
    }

    fn discover(mut config: DesktopConfig, startup: Option<CaptureStartup>) -> MacResult<Self> {
        if config.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        config.validate(crate::capabilities::CaptureSupport::current())?;
        config.excluded_windows.sort_unstable();
        config.excluded_windows.dedup();
        config.excluded_processes.sort_unstable();
        config.excluded_processes.dedup();
        let topology = topology()?;
        // Reuse content once, within this session only. Exclusions can refer to windows
        // that are offscreen during startup. Snapshot and live-window policies are separate.
        let stream_region = startup.is_some() && matches!(config.target, DesktopTarget::Region(_));
        let needs_offscreen = config.follow_mouse
            || config.persistent_window
            || (stream_region
                && !content::snapshot_uses_visible_windows(
                    &config.excluded_windows,
                    &config.excluded_processes,
                ));
        let layout_content = if let Some(startup) = &startup {
            startup
                .trace
                .record(c"layout_requested", i64::from(needs_offscreen));
            let content = content::shareable_content_cancelable_filtered(
                startup.deadline,
                &config.cancellation,
                !needs_offscreen,
            )
            .map_err(|error| match error {
                MacError::Timeout => MacError::StartupTimeout,
                error => error,
            })?;
            startup.trace.record(c"layout_ready", 0);
            content
        } else {
            Plan::content(&config)?
        };
        let inspected_at = Instant::now();
        let plan = Plan::resolve_with(&config, &layout_content)?;
        Ok(Self {
            config,
            topology,
            inspected_at,
            layout_content,
            plan,
            startup,
        })
    }

    pub fn native_size(&self) -> PixelSize {
        self.plan.transform.output
    }

    pub fn open(self, canvas: PixelSize) -> MacResult<DesktopSession> {
        let Self {
            mut config,
            topology,
            inspected_at,
            layout_content,
            mut plan,
            startup,
        } = self;
        if let Some(startup) = &startup {
            startup.remaining()?;
        }
        let prepare_snapshot_filter = startup.is_none() && !config.persistent_window;
        let display_snapshot = if prepare_snapshot_filter {
            complete_display_snapshot(&config, &plan).map(|display_id| DisplaySnapshotCache {
                entry: SnapshotFilter::for_display(&layout_content, display_id)
                    .ok()
                    .map(|filter| {
                        (
                            DisplaySnapshotKey {
                                display_id,
                                topology,
                            },
                            filter,
                        )
                    }),
            })
        } else {
            None
        };
        let follow = if config.follow_mouse {
            let (follow, transform) =
                follow::FollowState::new(&config, canvas, topology, &layout_content)?;
            plan.transform = transform;
            plan.sources = vec![SourcePlan {
                target: Target::Display(follow.display.id),
                process_id: None,
                source: None,
                destination: PixelRect {
                    x: 0,
                    y: 0,
                    width: plan.transform.output.width,
                    height: plan.transform.output.height,
                },
            }];
            Some(follow)
        } else {
            None
        };
        // Primary is resolved once. Removing it must never silently retarget.
        if config.target == DesktopTarget::PrimaryDisplay
            && let Target::Display(id) = plan.sources[0].target
        {
            config.target = DesktopTarget::Display(DisplayId(id));
        }
        let window_probe = match config.target {
            DesktopTarget::Window(WindowId(id)) => content::probe_window(id),
            _ => None,
        };
        let window_snapshot = match (prepare_snapshot_filter, config.target, window_probe) {
            (true, DesktopTarget::Window(WindowId(id)), Some(probe))
                if !config.persistent_window && probe_matches_plan(probe, &plan) =>
            {
                SnapshotFilter::for_window(&layout_content, id)
                    .ok()
                    .map(|filter| WindowSnapshot {
                        filter,
                        probe,
                        topology,
                        inspected_at,
                    })
            }
            _ => None,
        };
        let pending_content = (startup.is_some()
            && matches!(config.target, DesktopTarget::Region(_)))
        .then(|| SharedSnapshot::new(layout_content));
        Ok(DesktopSession {
            startup,
            latest: vec![None; plan.sources.len()],
            config,
            plan,
            streams: Vec::new(),
            compositor: None,
            previous: None,
            topology,
            generation: 1,
            configuration_pending: true,
            failure: None,
            inspected_at,
            window_probe,
            pending_content,
            display_snapshot,
            window_snapshot,
            exclusion_control: None,
            exclusion_flight: None,
            required_excluded_windows: Vec::new(),
            follow,
        })
    }

    fn open_native(self) -> MacResult<DesktopSession> {
        let size = self.native_size();
        self.open(size)
    }
}

impl DesktopSession {
    pub fn new(config: DesktopConfig) -> MacResult<Self> {
        PreparedDesktop::new(config)?.open_native()
    }

    /// Snapshot filters can be retained between independent screenshot requests.
    pub fn new_for_snapshots(config: DesktopConfig) -> MacResult<Self> {
        PreparedDesktop::discover(config, None)?.open_native()
    }
    /// Assign cancellation before starting streams or between one-shot operations.
    /// Existing streams must be stopped before replacing their token.
    pub fn set_cancellation(&mut self, token: crate::CancellationToken) {
        debug_assert!(self.streams.is_empty());
        // A new request can follow a cancellation or a permission grant.
        // Binding the worker token to a prepared session keeps its deadline.
        if matches!(
            self.failure,
            Some(MacError::Canceled | MacError::PermissionDenied)
        ) {
            self.failure = None;
            self.startup = None;
        } else if let Some(startup) = &mut self.startup {
            startup.cancellation = token.clone();
        }
        self.config.cancellation = token;
    }
    pub fn transform(&self) -> DesktopTransform {
        self.plan.transform
    }
    pub fn config(&self) -> &DesktopConfig {
        &self.config
    }
    fn capture_config(&self, index: usize) -> CaptureConfig {
        if let Some(follow) = &self.follow {
            follow::capture_config(&self.config, &follow.display)
        } else {
            self.plan.capture_config(&self.config, index)
        }
    }
    pub fn set_exclusion_control(&mut self, control: ExclusionControl) {
        self.exclusion_control = Some(control);
    }
    fn finish_exclusions(
        &mut self,
        control: &ExclusionControl,
        request: ExclusionRequest,
        success: bool,
    ) {
        // The active streams may have applied only part of a failed update.
        // Reopens and handoffs must use the last fully acknowledged configuration.
        if success {
            self.config.excluded_windows = request.windows;
            self.config.excluded_processes = request.processes;
            self.required_excluded_windows = request.required;
        }
        control.complete(request.generation, success);
    }
    pub fn poll_exclusions(&mut self) -> MacResult<()> {
        let Some(control) = self.exclusion_control.clone() else {
            return Ok(());
        };
        if let Some(flight) = self.exclusion_flight.take() {
            match flight {
                ExclusionFlight::Preparing { request, result } => match result.try_recv() {
                    Ok(Ok(content)) => {
                        let mut failed = false;
                        let results = self
                            .streams
                            .iter()
                            .enumerate()
                            .filter_map(|(index, stream)| {
                                let mut candidate = self.capture_config(index);
                                candidate.excluded_windows.clone_from(&request.windows);
                                candidate.excluded_processes.clone_from(&request.processes);
                                match stream.update_exclusions(&candidate, &content) {
                                    Ok(result) => Some(result),
                                    Err(_) => {
                                        failed = true;
                                        None
                                    }
                                }
                            })
                            .collect::<Vec<_>>();
                        if self.streams.is_empty() {
                            // The update supersedes any initial or pre-pause filter snapshot.
                            self.pending_content = Some(content);
                            self.inspected_at = Instant::now();
                        }
                        if results.is_empty() {
                            self.finish_exclusions(&control, request, !failed);
                        } else {
                            self.exclusion_flight = Some(ExclusionFlight::Applying {
                                request,
                                results,
                                barrier: NativeUpdateBarrier::new(
                                    Instant::now() + self.config.timeout,
                                    failed,
                                ),
                            });
                        }
                    }
                    Ok(Err(_)) | Err(crossbeam_channel::TryRecvError::Disconnected) => {
                        control.complete(request.generation, false);
                    }
                    Err(crossbeam_channel::TryRecvError::Empty) => {
                        self.exclusion_flight =
                            Some(ExclusionFlight::Preparing { request, result });
                    }
                },
                ExclusionFlight::Applying {
                    request,
                    mut results,
                    mut barrier,
                } => {
                    let mut failed = false;
                    results.retain(|result| match result.try_recv() {
                        Ok(Ok(())) => false,
                        Ok(Err(_)) | Err(crossbeam_channel::TryRecvError::Disconnected) => {
                            failed = true;
                            false
                        }
                        Err(crossbeam_channel::TryRecvError::Empty) => true,
                    });
                    match barrier.poll(results.len(), failed, Instant::now()) {
                        NativeUpdateProgress::Pending { report_timeout } => {
                            if report_timeout {
                                control.complete(request.generation, false);
                            }
                            // A timeout cannot cancel a native mutation. Keep
                            // all unfinished callbacks before issuing a newer filter.
                            self.exclusion_flight = Some(ExclusionFlight::Applying {
                                request,
                                results,
                                barrier,
                            });
                        }
                        NativeUpdateProgress::Settled { success } => {
                            self.previous = None;
                            self.latest.fill(None);
                            self.generation += 1;
                            self.configuration_pending = true;
                            self.finish_exclusions(&control, request, success);
                        }
                    }
                }
            }
        }
        if self.exclusion_flight.is_none()
            && let Some(request) = control.take_pending()
        {
            let cancellation = self.config.cancellation.clone();
            let timeout = self.config.timeout;
            let required = request.required.clone();
            let (tx, result) = crossbeam_channel::bounded(1);
            match std::thread::Builder::new()
                .name("snow-capture-exclusions".into())
                .spawn(move || {
                    snow_core::qos::apply_current_thread();
                    let _ = tx.send(content::shareable_content_with_required_windows(
                        timeout,
                        &cancellation,
                        &required,
                    ));
                }) {
                Ok(_) => {
                    self.exclusion_flight = Some(ExclusionFlight::Preparing { request, result });
                }
                Err(_) => {
                    control.complete(request.generation, false);
                }
            }
        }
        Ok(())
    }
    pub fn set_cursor(&mut self, mode: CursorMode) -> MacResult<()> {
        if mode != self.config.cursor {
            for stream in &mut self.streams {
                stream.set_cursor_visible(mode == CursorMode::Embedded)?;
            }
            self.config.cursor = mode;
            self.previous = None;
            self.latest.fill(None);
        }
        Ok(())
    }
    /// Update the native producers as well as the configuration used on restart.
    pub fn set_fps(&mut self, fps: u32) -> MacResult<()> {
        if !(1..=240).contains(&fps) {
            return Err(geometry("frame rate must be 1..=240"));
        }
        if fps != self.config.fps {
            for stream in &mut self.streams {
                stream.set_fps(fps)?;
            }
            self.config.fps = fps;
        }
        Ok(())
    }
    fn refresh_persistent_window(&mut self) -> MacResult<()> {
        if self.inspected_at.elapsed() < Duration::from_secs_f64(1.0 / f64::from(self.config.fps)) {
            return Ok(());
        }
        let DesktopTarget::Window(WindowId(id)) = self.config.target else {
            return Err(geometry("persistent capture requires a window"));
        };
        let probe = content::probe_window(id).ok_or(MacError::TargetUnavailable)?;
        let scale = self
            .latest
            .first()
            .and_then(|frame| frame.as_ref())
            .and_then(|frame| frame.point_pixel_scale);
        let next = persistent_window_plan(&self.plan, probe, scale)?;
        if next != self.plan {
            if next.transform.output != self.plan.transform.output {
                for stream in &mut self.streams {
                    stream.set_output_size(next.transform.output)?;
                }
                self.latest.fill(None);
            }
            self.compositor = None;
            self.plan = next;
            self.previous = None;
            self.generation = self
                .generation
                .checked_add(1)
                .ok_or_else(|| geometry("configuration generation overflow"))?;
            self.configuration_pending = true;
        }
        self.window_probe = Some(probe);
        self.inspected_at = Instant::now();
        self.topology = topology()?;
        Ok(())
    }
    fn refresh(&mut self, deadline: Deadline) -> MacResult<()> {
        if self.follow.is_some() {
            return self.refresh_follow();
        }
        if self.config.persistent_window {
            // Native per-window geometry plus frame backing-scale metadata
            // avoids enumerating every desktop window on each resize frame.
            return self.refresh_persistent_window();
        }
        // An acknowledgment must describe the currently active streams. Do
        // not replace them while a native filter mutation is still in flight.
        if matches!(
            self.exclusion_flight,
            Some(ExclusionFlight::Applying { .. })
        ) {
            return Ok(());
        }
        let current = topology()?;
        let window_check = matches!(self.config.target, DesktopTarget::Window(_))
            && self.inspected_at.elapsed() >= WINDOW_REINSPECTION_INTERVAL;
        if current == self.topology && !window_check {
            return Ok(());
        }
        if window_check
            && current == self.topology
            && let DesktopTarget::Window(WindowId(id)) = self.config.target
            && content::probe_window(id)
                .is_some_and(|probe| self.window_probe.as_ref() == Some(&probe))
        {
            self.inspected_at = Instant::now();
            return Ok(());
        }
        let content = content::shareable_content_cancelable_filtered(
            deadline,
            &self.config.cancellation,
            false,
        )?;
        // A prepared popup can disappear temporarily from discovery. Retain
        // the existing verified streams until replacements can include every ID.
        if !content::has_required_windows(&content, &self.required_excluded_windows) {
            if self.streams.is_empty() {
                // A paused or new session has no verified stream to keep.
                self.pending_content = None;
                return Err(MacError::Inactive);
            }
            return Ok(());
        }
        let next = Plan::resolve_with(&self.config, &content)?;
        self.pending_content = Some(SharedSnapshot::new(content));
        if matches!(self.config.target, DesktopTarget::Window(_))
            && self.plan.sources.first().map(|s| s.process_id)
                != next.sources.first().map(|s| s.process_id)
        {
            return Err(MacError::TargetUnavailable);
        }
        self.inspected_at = Instant::now();
        self.window_probe = match self.config.target {
            DesktopTarget::Window(WindowId(id)) => content::probe_window(id),
            _ => None,
        };
        if current != self.topology || next != self.plan {
            VideoStream::retire(&mut self.streams, deadline);
            self.latest = vec![None; next.sources.len()];
            self.compositor = None;
            self.plan = next;
            self.previous = None;
            self.generation = self
                .generation
                .checked_add(1)
                .ok_or_else(|| geometry("configuration generation overflow"))?;
            self.configuration_pending = true;
        }
        self.topology = current;
        Ok(())
    }
    fn refresh_follow(&mut self) -> MacResult<()> {
        let Some(cursor) = follow::cursor_position() else {
            return Ok(());
        };
        let current_topology = topology()?;
        let (exclusions, settled) = self
            .exclusion_control
            .as_ref()
            .map(ExclusionControl::generations)
            .unwrap_or_default()
            .handoff_filter(self.exclusion_flight.is_some());
        let follow = self.follow.as_mut().unwrap();
        follow.recover |= current_topology != self.topology;
        if let Some(prepared) =
            follow.poll(&self.config, current_topology, cursor, exclusions, settled)
        {
            let previous = std::mem::replace(&mut self.streams, vec![prepared.stream]);
            self.latest = vec![Some(prepared.frame)];
            follow.set_display(prepared.display);
            follow.recover = false;
            self.topology = current_topology;
            // A destination can become ready before the original producer
            // starts. Never retain its older content snapshot for a later resume.
            self.pending_content = None;
            self.plan.sources[0].target = Target::Display(follow.display.id);
            self.previous = None;
            follow.changed_at = Instant::now();
            follow.retire(previous);
        }
        let output = follow.output_size(self.plan.transform.output);
        if let Some(source) = follow.advance_viewport(cursor, Instant::now())?
            && (source != self.plan.transform.source || output != self.plan.transform.output)
        {
            self.plan.transform = DesktopTransform::new(source, output).map_err(geometry)?;
            self.plan.sources[0].destination = PixelRect::from_size((output.width, output.height));
            self.generation = self
                .generation
                .checked_add(1)
                .ok_or_else(|| geometry("viewport generation overflow"))?;
            follow.changed_at = Instant::now();
        }
        if settled && (follow.recover || !follow_policy::contains(follow.display.bounds, cursor)) {
            follow.prepare(
                &self.config,
                current_topology,
                cursor,
                exclusions,
                &self.required_excluded_windows,
            )?;
        }
        Ok(())
    }
    fn complete<T>(&mut self, mut result: MacResult<T>) -> MacResult<T> {
        if self.config.cancellation.is_canceled() && result.is_ok() {
            result = Err(MacError::Canceled);
        }
        if let Err(error) = &result
            && latch_failure(&mut self.failure, error)
        {
            self.release_capture_access();
        }
        result
    }
    fn start_streams(&mut self, deadline: Deadline) -> MacResult<()> {
        // A caller may hold a prepared session (e.g. during encoder setup). Never
        // use an old list of windows to build a new exclusion filter.
        if self.inspected_at.elapsed() >= WINDOW_REINSPECTION_INTERVAL
            && !content::snapshot_uses_visible_windows(
                &self.config.excluded_windows,
                &self.config.excluded_processes,
            )
        {
            self.pending_content = None;
        }
        let trace = match &mut self.startup {
            Some(startup) => startup.trace.next_attempt(),
            None => crate::startup::StartupTrace::new().next_attempt(),
        };
        trace.record(
            c"filters_requested",
            i64::from(self.pending_content.is_some()),
        );
        let shared = match self.pending_content.take() {
            Some(content) => content,
            None => SharedSnapshot::new(content::shareable_content_cancelable_filtered(
                deadline,
                &self.config.cancellation,
                false,
            )?),
        };
        if !content::has_required_windows(&shared, &self.required_excluded_windows) {
            return Err(MacError::Inactive);
        }
        trace.record(c"filters_ready", self.plan.sources.len() as i64);
        // Submit the entire group before waiting. The normal event loop observes
        // any display's failure immediately and only composes complete groups.
        let mut group = Vec::with_capacity(self.plan.sources.len());
        for index in 0..self.plan.sources.len() {
            match VideoStream::begin(
                &self.capture_config(index),
                &shared,
                deadline,
                trace.for_source(index),
            ) {
                Ok(stream) => group.push(stream),
                Err(error) => {
                    VideoStream::retire(&mut group, deadline);
                    return Err(error);
                }
            }
        }
        // A pause can retire a group while its filter callbacks are pending.
        // This group opened with the previous, committed configuration.
        if let Some(ExclusionFlight::Applying { barrier, .. }) = &mut self.exclusion_flight {
            barrier.stream_group_replaced();
        }
        self.streams = group;
        Ok(())
    }

    /// Acquire a complete picture and transfer the original budget to the
    /// consumer for its first publication. Later polls have their own cadence.
    pub fn first_frame(&mut self) -> MacResult<InitialFrame> {
        let mut configurations = 0;
        loop {
            match self.startup_event()? {
                DesktopEvent::Configuration { .. } => configurations += 1,
                DesktopEvent::Frame(frame) => {
                    return Ok(InitialFrame {
                        frame,
                        configurations,
                        startup: self.take_startup().expect("pending first frame"),
                    });
                }
            }
        }
    }

    fn take_startup(&mut self) -> Option<CaptureStartup> {
        self.startup
            .take()
            .map(|startup| startup.with_sources(self.streams.iter().map(VideoStream::status)))
    }

    fn startup_event(&mut self) -> MacResult<DesktopEvent> {
        if let Some(error) = &self.failure {
            return Err(error.clone());
        }
        if self.startup.is_none() {
            self.startup = Some(CaptureStartup::new(
                self.config.timeout,
                self.config.cancellation.clone(),
            )?);
        }
        loop {
            match self.poll_event(Duration::from_millis(100)) {
                Ok(DesktopEvent::Frame(frame)) if frame.duplicate => {}
                Err(MacError::Inactive) => {}
                Err(MacError::Timeout) => continue,
                event => return event,
            }
            let startup = self.startup.as_ref().expect("pending first frame");
            let wait = startup.wait_to_retry(Duration::from_millis(20));
            self.complete(wait)?;
        }
    }

    /// A CPU stream has a short poll interval but region startup may need
    /// several displays. Always report new geometry before consuming its first
    /// picture, which can be the only update on a static desktop. The CPU
    /// consumer owns first publication, including readback and queue insertion.
    pub fn next_cpu_event(
        &mut self,
        timeout: Duration,
    ) -> MacResult<(DesktopEvent, Option<CaptureStartup>)> {
        let event = if matches!(self.config.target, DesktopTarget::Region(_))
            && (self.startup.is_some() || self.streams.is_empty())
        {
            self.startup_event()?
        } else {
            self.poll_event(timeout)?
        };
        let startup = match event {
            DesktopEvent::Frame(_) => self.take_startup(),
            DesktopEvent::Configuration { .. } => None,
        };
        Ok((event, startup))
    }

    pub fn next_event(&mut self, timeout: Duration) -> MacResult<DesktopEvent> {
        let event = self.poll_event(timeout)?;
        if matches!(event, DesktopEvent::Frame(_))
            && let Some(startup) = self.take_startup()
        {
            return self.complete(startup.commit(|| event));
        }
        Ok(event)
    }

    fn poll_event(&mut self, timeout: Duration) -> MacResult<DesktopEvent> {
        if self.config.cancellation.is_canceled() {
            return self.complete(Err(MacError::Canceled));
        }
        if let Some(error) = &self.failure {
            return Err(error.clone());
        }
        // Resume and topology replacement open a new group asynchronously.
        // All short polls for its first picture share a single deadline.
        if self.streams.is_empty() && self.startup.is_none() {
            self.startup = self.config.stream_startup()?;
        }
        let deadline = match &self.startup {
            Some(startup) => startup.deadline,
            None => Deadline::new(self.config.timeout)?,
        };
        let mut result = deadline
            .remaining()
            .and_then(|remaining| self.next_event_inner(timeout.min(remaining), deadline));
        // A transient poll timeout can be retried. Crossing the original
        // deadline, including inside composition, permanently ends this open.
        if let Some(startup) = &self.startup
            && matches!(result, Ok(_) | Err(MacError::Timeout | MacError::Inactive))
            && let Err(error) = startup.remaining()
        {
            result = Err(error);
        }
        self.complete(result)
    }
    fn next_event_inner(
        &mut self,
        timeout: Duration,
        deadline: Deadline,
    ) -> MacResult<DesktopEvent> {
        self.poll_exclusions()?;
        self.refresh(deadline)?;
        if std::mem::take(&mut self.configuration_pending) {
            return Ok(DesktopEvent::Configuration {
                transform: self.plan.transform,
                generation: self.generation,
            });
        }
        if self.streams.is_empty() {
            self.start_streams(deadline)?;
            if let Some(follow) = &mut self.follow {
                // Reopening a native stream after pause can take longer than
                // the motion interval. Resume from the first usable source.
                follow.restart_motion_clock();
            }
        }
        let timeout = timeout.min(deadline.remaining()?);
        let now = Instant::now();
        let timeout = self
            .follow
            .as_ref()
            .map_or(timeout, |follow| follow.motion_wait_limit(now, timeout));
        let deadline = now
            .checked_add(timeout)
            .ok_or_else(|| geometry("timeout overflow"))?;
        // A failed composition leaves the latest sources newer than the last
        // delivered frame. Retry them even if no further callback arrives.
        let mut changed = self.sources_changed();
        loop {
            let mut unavailable = false;
            // Drain every display before waiting. An idle first display must
            // not delay an already available frame from another display.
            for (index, stream) in self.streams.iter().enumerate() {
                match stream.next_frame(Duration::ZERO) {
                    Ok(frame) => {
                        if let Some(follow) = &mut self.follow
                            && follow.viewport == FollowViewport::FullDisplay
                            && frame.image.size() != follow.display.pixels
                        {
                            follow.recover = true;
                            unavailable = true;
                            continue;
                        }
                        if self.config.persistent_window
                            && frame.image.size() != self.plan.transform.output
                        {
                            // A callback from before a native size update is
                            // not a frame in the new source coordinate system.
                            continue;
                        }
                        if self.latest[index]
                            .as_ref()
                            .is_none_or(|f| f.timestamp != frame.timestamp)
                        {
                            self.latest[index] = Some(frame);
                            changed = true;
                        }
                    }
                    Err(MacError::Timeout) => {}
                    Err(error) => {
                        if let Some(follow) = &mut self.follow
                            && !matches!(error, MacError::Canceled | MacError::PermissionDenied)
                        {
                            follow.recover = true;
                            // Keep the last immutable source while replacement
                            // discovery/startup runs on the preparation worker.
                            unavailable = true;
                            continue;
                        }
                        self.previous = None;
                        self.latest.fill(None);
                        return Err(error);
                    }
                }
            }
            let complete = self.latest.iter().all(Option::is_some);
            if changed && complete {
                break;
            }
            if unavailable {
                // A failed source remains ready with the same terminal error.
                // Wait on replacement progress instead of its native channels
                // so returning a held frame still honors capture pacing.
                self.follow
                    .as_ref()
                    .unwrap()
                    .wait_for_progress(deadline, &self.config.cancellation);
                if complete {
                    break;
                }
                return Err(MacError::Timeout);
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                if !complete {
                    return Err(MacError::Timeout);
                }
                break;
            }
            VideoStream::wait_for_any(&self.streams, remaining);
        }
        if self.follow.is_none() && topology()? != self.topology {
            return Err(MacError::Inactive);
        }
        if self.follow.as_ref().is_some_and(|follow| !follow.published) {
            // Starting a native producer can take seconds. Resolve the pointer
            // again after its first usable frame, before publishing the initial
            // recording image or choosing an encoder-visible source.
            self.refresh_follow()?;
            if let Some(cursor) = follow::cursor_position() {
                let follow = self.follow.as_ref().unwrap();
                if !follow_policy::can_publish(
                    follow.published,
                    self.topology,
                    topology()?,
                    !follow.recover,
                    follow.display.bounds,
                    cursor,
                ) {
                    follow.wait_for_progress(deadline, &self.config.cancellation);
                    return Err(MacError::Timeout);
                }
            }
        }
        self.frame_from_latest().map(DesktopEvent::Frame)
    }
    fn sources_changed(&self) -> bool {
        self.previous.as_ref().is_none_or(|previous| {
            previous.transform != self.plan.transform
                || previous.generation != self.generation
                || !self
                    .latest
                    .iter()
                    .map(|frame| frame.as_ref().map(|frame| frame.timestamp))
                    .eq(previous.source_times.iter().copied().map(Some))
        })
    }
    fn frame_from_latest(&mut self) -> MacResult<DesktopFrame> {
        if !self.sources_changed()
            && let Some(previous) = &self.previous
        {
            return Ok(DesktopFrame {
                duplicate: true,
                ..previous.clone()
            });
        }
        let frame = self.compose()?;
        if let Some(follow) = &mut self.follow {
            follow.published = true;
        }
        self.previous = Some(frame.clone());
        Ok(frame)
    }
    pub fn snapshot(&mut self) -> MacResult<DesktopFrame> {
        if self.config.cancellation.is_canceled() {
            return self.complete(Err(MacError::Canceled));
        }
        if let Some(error) = &self.failure {
            return Err(error.clone());
        }
        let result = self.snapshot_inner();
        self.complete(result)
    }
    fn snapshot_inner(&mut self) -> MacResult<DesktopFrame> {
        let deadline = Deadline::new(self.config.timeout)?;
        self.refresh(deadline)?;
        self.capture_snapshot_sources(deadline)?;
        if topology()? != self.topology {
            return Err(MacError::Inactive);
        }
        let result = self.compose()?;
        if self.config.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        deadline.remaining()?;
        Ok(result)
    }
    fn capture_snapshot_sources(&mut self, deadline: Deadline) -> MacResult<()> {
        if let Some(cache) = &mut self.display_snapshot
            && let Some(display_id) = complete_display_snapshot(&self.config, &self.plan)
        {
            let options = self.plan.capture_config(&self.config, 0);
            let pending = &mut self.pending_content;
            let config = &self.config;
            let key = DisplaySnapshotKey {
                display_id,
                topology: self.topology,
            };
            let frame = cache.capture(
                key,
                |filter| filter.capture(&options, deadline),
                || {
                    let content = snapshot_content(pending, config, deadline)?;
                    SnapshotFilter::for_display(&content, display_id)
                },
            )?;
            self.latest[0] = Some(frame);
            return Ok(());
        }
        // A direct window request plans and captures back to back. The
        // retained filter carries no raster and is consumed on the first
        // attempt. Check the window identity and bounds before using it.
        if let Some(window) = self.window_snapshot.take()
            && let DesktopTarget::Window(WindowId(id)) = self.config.target
            && window.topology == self.topology
            && window.inspected_at.elapsed() < WINDOW_REINSPECTION_INTERVAL
            && content::probe_window(id) == Some(window.probe)
        {
            match window.filter.capture(&self.capture_config(0), deadline) {
                Ok(frame) => {
                    self.latest[0] = Some(frame);
                    return Ok(());
                }
                // A rejected prepared filter can fall back within this deadline.
                Err(MacError::Inactive | MacError::TargetUnavailable) => {}
                Err(error) => return Err(error),
            }
        }
        let content = snapshot_content(&mut self.pending_content, &self.config, deadline)?;
        for i in 0..self.plan.sources.len() {
            let options = self.capture_config(i);
            self.latest[i] = Some(crate::capture::screenshot_with(
                &options, &content, deadline,
            )?);
        }
        Ok(())
    }
    fn compose(&mut self) -> MacResult<DesktopFrame> {
        let size = self.plan.transform.output;
        if !snow_core::raster_admission::allows(size.width, size.height) {
            return Err(MacError::InvalidConfig("raster admission rejected".into()));
        }
        let frames: Vec<_> = self
            .latest
            .iter()
            .map(|f| f.as_ref().ok_or(MacError::Timeout))
            .collect::<MacResult<_>>()?;
        let layers: Vec<_> = frames
            .iter()
            .zip(&self.plan.sources)
            .map(|(frame, source)| Layer {
                image: &frame.image,
                source: PixelRect {
                    x: 0,
                    y: 0,
                    width: frame.image.size().width,
                    height: frame.image.size().height,
                },
                destination: source.destination,
            })
            .collect();
        let full = PixelRect {
            x: 0,
            y: 0,
            width: self.plan.transform.output.width,
            height: self.plan.transform.output.height,
        };
        let display = matches!(
            self.plan.sources.first().map(|source| source.target),
            Some(Target::Display(_))
        );
        let image = if self
            .follow
            .as_ref()
            .is_some_and(|follow| follow.viewport == FollowViewport::FullDisplay)
        {
            // The recording compositor fits this native buffer into its fixed output canvas.
            frames[0].image.clone()
        } else if let Some(follow) = &self.follow {
            if self.compositor.is_none() {
                self.compositor = Some(Compositor::new(
                    self.plan.transform.output,
                    output_format(&self.config),
                    4,
                )?);
            }
            let bounds = follow.display.bounds;
            let crop = self.plan.transform.source;
            let image = &frames[0].image;
            let sx = f64::from(image.size().width) / bounds.width;
            let sy = f64::from(image.size().height) / bounds.height;
            self.compositor.as_mut().unwrap().compose_viewport(
                image,
                [
                    (crop.x - bounds.x) * sx,
                    (crop.y - bounds.y) * sy,
                    crop.width * sx,
                    crop.height * sy,
                ],
            )?
        } else if layers.len() == 1
            && should_clone_source(
                layers[0].source,
                layers[0].destination,
                frames[0].image.size(),
                full,
                self.config.opaque,
                display,
            )
        {
            frames[0].image.clone()
        } else {
            if self.compositor.is_none() {
                self.compositor = Some(Compositor::new(
                    self.plan.transform.output,
                    output_format(&self.config),
                    4,
                )?);
            }
            self.compositor
                .as_mut()
                .unwrap()
                .compose(&layers, self.config.opaque)?
        };
        Ok(DesktopFrame {
            follow_sample: self.follow.as_ref().and_then(follow::FollowState::sample),
            image,
            transform: self.plan.transform,
            generation: self.generation,
            source_times: frames.iter().map(|f| f.timestamp).collect(),
            acquired_at: frames
                .iter()
                .map(|f| f.acquired_at)
                .max()
                .ok_or(MacError::Timeout)?
                .max(
                    self.follow
                        .as_ref()
                        .map_or_else(|| frames[0].acquired_at, |follow| follow.changed_at),
                ),
            duplicate: false,
        })
    }
    pub fn release_capture_access(&mut self) {
        if let Some(follow) = &mut self.follow {
            follow.cancel_prepare();
            follow.restart_motion_clock();
        }
        if !self.streams.is_empty() {
            // A pause can interrupt a pending reopen. Its budget belongs to the
            // retired group. Binding a prepared session before its first open
            // has no streams and must preserve the original discovery budget.
            self.retire_streams();
            self.startup = None;
        }
        self.latest.fill(None);
        self.previous = None;
        self.window_snapshot = None;
    }
    fn retire_streams(&mut self) {
        if self.streams.is_empty() {
            return;
        }
        let deadline = self.startup.as_ref().map_or_else(
            || Deadline::new(self.config.timeout).unwrap_or_else(|_| Deadline::expired()),
            |startup| startup.deadline,
        );
        VideoStream::retire(&mut self.streams, deadline);
    }
    pub fn active_sources(&self) -> usize {
        self.streams.len()
    }
}
impl Drop for DesktopSession {
    fn drop(&mut self) {
        self.retire_streams();
    }
}

fn latch_failure(slot: &mut Option<MacError>, error: &MacError) -> bool {
    if !matches!(error, MacError::Timeout | MacError::Inactive) {
        if slot.is_none() {
            *slot = Some(error.clone());
        }
        true
    } else {
        false
    }
}
fn should_clone_source(
    source: PixelRect,
    destination: PixelRect,
    image: PixelSize,
    output: PixelRect,
    opaque: bool,
    display: bool,
) -> bool {
    source.x == 0
        && source.y == 0
        && source.width == image.width
        && source.height == image.height
        && destination == output
        && image.width == output.width
        && image.height == output.height
        && (!opaque || display)
}
fn output_format(config: &DesktopConfig) -> PixelFormat {
    match config.dynamic_range {
        DynamicRange::Sdr => PixelFormat::Bgra8,
        DynamicRange::Hdr => PixelFormat::Rgba16Float,
    }
}
pub fn inspect(config: &DesktopConfig) -> MacResult<DesktopTransform> {
    Ok(Plan::resolve(config)?.transform)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn live_window_plan() -> Plan {
        let bounds = DesktopRect {
            space: DesktopSpace::Points,
            x: 10.25,
            y: 20.5,
            width: 100.0,
            height: 80.0,
        };
        let output = bounds.pixels_at_scale(2.0).unwrap();
        Plan {
            transform: DesktopTransform::new(bounds, output).unwrap(),
            sources: vec![SourcePlan {
                target: Target::Window(42),
                process_id: Some(7),
                source: None,
                destination: PixelRect {
                    x: 0,
                    y: 0,
                    width: output.width,
                    height: output.height,
                },
            }],
        }
    }
    #[test]
    fn a_prepared_window_must_match_the_planned_process_visibility_and_geometry() {
        let plan = live_window_plan();
        let probe = live_window_probe();
        assert!(probe_matches_plan(probe, &plan));
        assert!(!probe_matches_plan(
            WindowProbe {
                process_id: 8,
                ..probe
            },
            &plan
        ));
        assert!(!probe_matches_plan(
            WindowProbe {
                on_screen: false,
                ..probe
            },
            &plan
        ));
        assert!(!probe_matches_plan(
            WindowProbe {
                width: 101.0,
                ..probe
            },
            &plan
        ));
    }

    fn live_window_probe() -> WindowProbe {
        WindowProbe {
            process_id: 7,
            on_screen: true,
            x: 10.25,
            y: 20.5,
            width: 100.0,
            height: 80.0,
        }
    }
    #[test]
    fn live_window_motion_and_offscreen_state_keep_the_independent_source() {
        let original = live_window_plan();
        let moved = persistent_window_plan(
            &original,
            WindowProbe {
                x: -1000.5,
                y: 350.25,
                on_screen: false,
                ..live_window_probe()
            },
            None,
        )
        .unwrap();
        assert_eq!(moved.sources, original.sources);
        assert_eq!(moved.transform.output, original.transform.output);
        assert_eq!(
            (moved.transform.source.x, moved.transform.source.y),
            (-1000.5, 350.25)
        );
    }
    #[test]
    fn live_window_resize_and_frame_scale_use_native_pixel_dimensions() {
        let original = live_window_plan();
        let shrunk = persistent_window_plan(
            &original,
            WindowProbe {
                width: 30.0,
                height: 20.0,
                ..live_window_probe()
            },
            None,
        )
        .unwrap();
        assert_eq!(
            shrunk.transform.output,
            PixelSize {
                width: 60,
                height: 40
            }
        );
        assert_eq!(
            (
                shrunk.transform.source.width,
                shrunk.transform.source.height
            ),
            (30.0, 20.0)
        );
        let regrown = persistent_window_plan(&shrunk, live_window_probe(), Some(1.0)).unwrap();
        assert_eq!(
            regrown.transform.output,
            PixelSize {
                width: 100,
                height: 80
            }
        );
        assert_eq!(regrown.sources[0].target, original.sources[0].target);
        assert!(matches!(
            persistent_window_plan(
                &original,
                WindowProbe {
                    process_id: 8,
                    ..live_window_probe()
                },
                None
            ),
            Err(MacError::TargetUnavailable)
        ));
    }
    #[test]
    fn live_window_profile_requires_native_output_and_does_not_change_defaults() {
        let support = crate::capabilities::CaptureSupport {
            screen_capture_kit: true,
            metal_composition: true,
            hdr_capture: false,
        };
        let mut config = DesktopConfig::new(DesktopTarget::Window(WindowId(42)));
        assert!(!config.persistent_window);
        assert!(config.stream_startup().unwrap().is_some());
        config.persistent_window = true;
        assert!(config.stream_startup().unwrap().is_none());
        config.validate(support).unwrap();
        let plan = live_window_plan();
        assert!(plan.capture_config(&config, 0).persistent_window);
        config.output = Some(PixelSize {
            width: 20,
            height: 20,
        });
        assert!(config.validate(support).is_err());
        config.output = None;
        config.target = DesktopTarget::PrimaryDisplay;
        assert!(config.validate(support).is_err());
    }
    fn display(id: u32, x: f64, width: f64, scale: f64) -> DisplayInfo {
        let bounds = DesktopRect {
            space: DesktopSpace::Points,
            x,
            y: 0.0,
            width,
            height: 100.0,
        };
        DisplayInfo {
            id,
            bounds,
            pixels: bounds.pixels_at_scale(scale).unwrap(),
            primary: id == 1,
        }
    }
    fn session_for_plan(plan: Plan) -> DesktopSession {
        DesktopSession {
            startup: None,
            config: DesktopConfig::new(DesktopTarget::PrimaryDisplay),
            latest: vec![None; plan.sources.len()],
            plan,
            streams: Vec::new(),
            compositor: None,
            previous: None,
            topology: 1,
            generation: 1,
            configuration_pending: true,
            failure: None,
            inspected_at: Instant::now(),
            window_probe: None,
            pending_content: None,
            display_snapshot: None,
            window_snapshot: None,
            exclusion_control: None,
            exclusion_flight: None,
            required_excluded_windows: Vec::new(),
            follow: None,
        }
    }

    #[test]
    fn only_whole_display_snapshots_without_exclusions_use_a_cached_filter() {
        let display = display(1, 0.0, 100.0, 2.0);
        let mut plan = region_plan(display.bounds, std::slice::from_ref(&display), None).unwrap();
        let mut config = DesktopConfig::new(DesktopTarget::Display(DisplayId(1)));
        assert_eq!(complete_display_snapshot(&config, &plan), None);

        plan.sources[0].source = None;
        assert_eq!(complete_display_snapshot(&config, &plan), Some(1));
        config.excluded_windows.push(42);
        assert_eq!(complete_display_snapshot(&config, &plan), None);
        config.excluded_windows.clear();
        config.excluded_processes.push(7);
        assert_eq!(complete_display_snapshot(&config, &plan), None);
        config.excluded_processes.clear();
        config.target = DesktopTarget::Region(display.bounds);
        assert_eq!(complete_display_snapshot(&config, &plan), None);
        config.target = DesktopTarget::Window(WindowId(42));
        assert_eq!(complete_display_snapshot(&config, &plan), None);
    }

    #[test]
    fn snapshot_filter_is_reused_until_the_display_or_topology_changes() {
        let initial = DisplaySnapshotKey {
            display_id: 1,
            topology: 1,
        };
        let mut cache = DisplaySnapshotCache {
            entry: Some((initial, 10)),
        };
        for _ in 0..2 {
            let frame = cache
                .capture(
                    initial,
                    |filter| Ok(*filter),
                    || panic!("layout already prepared"),
                )
                .unwrap();
            assert_eq!(frame, 10);
        }

        let changed_topology = DisplaySnapshotKey {
            topology: 2,
            ..initial
        };
        let changed_display = DisplaySnapshotKey {
            display_id: 2,
            ..changed_topology
        };
        for (key, expected) in [(changed_topology, 20), (changed_display, 30)] {
            let frame = cache
                .capture(key, |filter| Ok(*filter), || Ok(expected))
                .unwrap();
            assert_eq!(frame, expected);
        }
    }

    #[test]
    fn rejected_snapshot_filter_is_discarded_even_when_replacement_fails() {
        let key = DisplaySnapshotKey {
            display_id: 1,
            topology: 1,
        };
        for rejection in [MacError::Inactive, MacError::TargetUnavailable] {
            let mut cache = DisplaySnapshotCache {
                entry: Some((key, 10)),
            };
            let mut submitted = Vec::new();
            let result: MacResult<()> = cache.capture(
                key,
                |filter| {
                    submitted.push(*filter);
                    if *filter == 10 {
                        Err(rejection.clone())
                    } else {
                        Err(MacError::Inactive)
                    }
                },
                || Ok(20),
            );
            assert!(matches!(result, Err(MacError::Inactive)));
            assert_eq!(submitted, [10, 20]);
            assert_eq!(
                cache.capture(key, |filter| Ok(*filter), || Ok(30)).unwrap(),
                30
            );
            assert_eq!(
                cache
                    .capture(
                        key,
                        |filter| Ok(*filter),
                        || panic!("replacement is reusable")
                    )
                    .unwrap(),
                30
            );
        }
    }

    #[test]
    fn snapshot_filter_does_not_retry_permission_or_cancellation_errors() {
        let key = DisplaySnapshotKey {
            display_id: 1,
            topology: 1,
        };
        let mut cache = DisplaySnapshotCache {
            entry: Some((key, 10)),
        };
        for error in [MacError::PermissionDenied, MacError::Canceled] {
            let result = cache.capture::<()>(
                key,
                |_| Err(error.clone()),
                || panic!("permission and cancellation do not trigger rediscovery"),
            );
            assert_eq!(
                std::mem::discriminant(&result.unwrap_err()),
                std::mem::discriminant(&error)
            );
        }
    }
    #[test]
    fn final_source_update_retries_after_compositor_backpressure() {
        let display = display(1, 0.0, 100.0, 1.0);
        let mut plan = region_plan(display.bounds, &[display], None).unwrap();
        // Opaque windows require composition rather than the display lease shortcut.
        plan.sources[0].target = Target::Window(123);
        let size = plan.transform.output;
        let mut session = session_for_plan(plan);
        session.config.opaque = true;
        session.compositor = Some(Compositor::new(size, PixelFormat::Bgra8, 2).unwrap());
        let mut producer = Compositor::new(size, PixelFormat::Bgra8, 2).unwrap();
        let image = producer.compose(&[], true).unwrap();
        let timestamp = |value| MediaTime {
            value,
            timescale: 1000,
            domain: snow_media::time::ClockDomain::MacHostTime,
            epoch: 0,
        };
        session.latest[0] = Some(NativeFrame::test_frame(image.clone(), timestamp(1)));
        let held = session.frame_from_latest().unwrap();
        session.latest[0] = Some(NativeFrame::test_frame(image.clone(), timestamp(2)));
        session.frame_from_latest().unwrap();
        session.latest[0] = Some(NativeFrame::test_frame(image, timestamp(3)));
        assert!(matches!(
            session.frame_from_latest(),
            Err(MacError::Timeout)
        ));
        assert!(session.sources_changed());
        drop(held);
        let final_frame = session.frame_from_latest().unwrap();
        assert!(!final_frame.duplicate);
        assert_eq!(final_frame.source_times, vec![timestamp(3)]);
        assert!(!session.sources_changed());
        let duplicate = session.frame_from_latest().unwrap();
        assert!(duplicate.duplicate);
        assert_eq!(duplicate.source_times, final_frame.source_times);
    }
    #[test]
    fn stream_rate_is_retained_for_initial_start_and_restart() {
        let display = display(1, 0.0, 100.0, 1.0);
        let plan = region_plan(display.bounds, &[display], None).unwrap();
        let mut session = session_for_plan(plan);
        session.set_fps(30).unwrap();
        assert_eq!(
            session
                .plan
                .capture_config(&session.config, 0)
                .frames_per_second,
            30
        );
        session.release_capture_access();
        session.set_fps(1).unwrap();
        assert_eq!(
            session
                .plan
                .capture_config(&session.config, 0)
                .frames_per_second,
            1
        );
        assert!(session.set_fps(0).is_err());
        assert!(session.set_fps(241).is_err());
        assert_eq!(
            session
                .plan
                .capture_config(&session.config, 0)
                .frames_per_second,
            1
        );
        let cancellation = crate::CancellationToken::default();
        session.set_cancellation(cancellation.clone());
        cancellation.cancel();
        assert!(
            session
                .plan
                .capture_config(&session.config, 0)
                .cancellation
                .is_canceled()
        );
    }
    #[test]
    fn capability_validation_rejects_requests_before_target_enumeration() {
        let support = crate::capabilities::CaptureSupport {
            screen_capture_kit: true,
            metal_composition: true,
            hdr_capture: false,
        };
        let mut config = DesktopConfig::new(DesktopTarget::Window(WindowId(123)));
        assert!(config.validate(support).is_ok());
        config.excluded_windows.push(456);
        assert!(matches!(
            config.validate(support),
            Err(MacError::Unsupported(_))
        ));
        config.excluded_windows.clear();
        config.dynamic_range = DynamicRange::Hdr;
        assert!(matches!(
            config.validate(support),
            Err(MacError::Unsupported(_))
        ));
        config.dynamic_range = DynamicRange::Sdr;
        config.fps = 0;
        assert!(matches!(
            config.validate(support),
            Err(MacError::InvalidConfig(_))
        ));
        config.cancellation.cancel();
        assert!(matches!(config.capabilities(), Err(MacError::Canceled)));
    }
    #[test]
    fn pre_canceled_session_does_not_enter_native_acquisition() {
        let config = DesktopConfig::new(DesktopTarget::PrimaryDisplay);
        config.cancellation.cancel();
        assert!(matches!(
            DesktopSession::new(config),
            Err(MacError::Canceled)
        ));
    }
    #[test]
    fn exclusions_acknowledge_only_the_applied_generation() {
        let control = ExclusionControl::default();
        assert_eq!(control.status(), (0, 0, 0));
        assert_eq!(
            control.request(vec![9, 7, 9], vec![4, 4], vec![9]).unwrap(),
            1
        );
        let first = control.take_pending().unwrap();
        assert_eq!(first.windows, vec![7, 9]);
        assert_eq!(first.processes, vec![4]);
        assert_eq!(control.request(vec![10], vec![], vec![10]).unwrap(), 2);
        control.complete(first.generation, true);
        assert_eq!(control.status(), (2, 1, 1));
        let second = control.take_pending().unwrap();
        control.complete(second.generation, false);
        assert_eq!(control.status(), (2, 1, 2));
        assert!(control.request(vec![10], vec![], vec![11]).is_err());
        assert_eq!(control.status(), (2, 1, 2));
        assert_eq!(control.request(vec![10], vec![], vec![10]).unwrap(), 3);
        let third = control.take_pending().unwrap();
        control.complete(third.generation, true);
        assert_eq!(control.status(), (3, 3, 0));
    }
    #[test]
    fn failed_native_filter_never_becomes_the_reopen_configuration() {
        let display = display(1, 0.0, 100.0, 1.0);
        let mut session = session_for_plan(region_plan(display.bounds, &[display], None).unwrap());
        let control = ExclusionControl::default();
        control.request(vec![7], vec![3], vec![7]).unwrap();
        session.finish_exclusions(&control, control.take_pending().unwrap(), true);
        control.request(vec![7, 9], vec![4], vec![7, 9]).unwrap();
        session.finish_exclusions(&control, control.take_pending().unwrap(), false);
        assert_eq!(session.capture_config(0).excluded_windows, [7]);
        assert_eq!(session.capture_config(0).excluded_processes, [3]);
        assert_eq!(session.required_excluded_windows, [7]);
        assert_eq!(control.generations().handoff_filter(false), (1, true));
    }
    #[test]
    fn exclusions_keep_only_the_latest_unstarted_request() {
        let control = ExclusionControl::default();
        control.request(vec![1], vec![], vec![1]).unwrap();
        control.request(vec![2], vec![], vec![2]).unwrap();
        let latest = control.take_pending().unwrap();
        assert_eq!(latest.generation, 2);
        assert_eq!(latest.windows, vec![2]);
        assert!(control.take_pending().is_none());
    }
    #[test]
    fn region_configuration_precedes_the_first_frame_without_spending_it() {
        let display = display(1, 0.0, 100.0, 1.0);
        let mut session = session_for_plan(region_plan(display.bounds, &[display], None).unwrap());
        session.config.target = DesktopTarget::Region(session.plan.transform.source);
        session.topology = topology().unwrap();
        session.generation = 2;
        let (event, startup) = session.next_cpu_event(Duration::ZERO).unwrap();
        assert!(startup.is_none());
        assert!(
            matches!(event, DesktopEvent::Configuration { generation: 2, transform }
            if transform == session.transform())
        );
        assert!(session.startup.is_some());
        assert_eq!(session.active_sources(), 0);
        assert!(session.previous.is_none());
    }

    #[test]
    fn reopened_group_keeps_one_deadline_across_recording_polls() {
        let display = display(1, 0.0, 100.0, 1.0);
        let mut session = session_for_plan(region_plan(display.bounds, &[display], None).unwrap());
        session.config.target = DesktopTarget::Region(session.plan.transform.source);
        session.topology = topology().unwrap();
        // Recording has consumed its initial startup. After a pause there are
        // no active sources and the worker only calls next_event, never first_frame.
        session.release_capture_access();
        assert!(session.startup.is_none());
        assert!(matches!(
            session.next_event(Duration::ZERO),
            Ok(DesktopEvent::Configuration { .. })
        ));
        let startup = session
            .startup
            .as_mut()
            .expect("reopen must arm a deadline");
        startup.deadline = Deadline::expired();
        for _ in 0..2 {
            assert!(matches!(
                session.next_event(Duration::from_millis(10)),
                Err(MacError::StartupTimeout)
            ));
        }
        assert!(matches!(session.failure, Some(MacError::StartupTimeout)));
    }

    #[test]
    fn expired_preparation_is_terminal_across_region_reads_and_retries() {
        let display = display(1, 0.0, 100.0, 1.0);
        let mut session = session_for_plan(region_plan(display.bounds, &[display], None).unwrap());
        session.config.target = DesktopTarget::Region(session.plan.transform.source);
        let mut startup = CaptureStartup::new(session.config.timeout, Default::default()).unwrap();
        startup.deadline = Deadline::expired();
        session.startup = Some(startup);
        // The CPU streaming adapter binds cancellation after layout discovery.
        session.release_capture_access();
        session.set_cancellation(Default::default());
        for _ in 0..3 {
            assert!(matches!(
                session.next_cpu_event(Duration::from_millis(20)),
                Err(MacError::StartupTimeout)
            ));
            assert!(matches!(session.failure, Some(MacError::StartupTimeout)));
            assert_eq!(session.active_sources(), 0);
        }
    }

    #[test]
    fn target_loss_is_sticky_but_temporary_interruptions_are_not() {
        let mut state = None;
        assert!(!latch_failure(&mut state, &MacError::Inactive));
        assert!(!latch_failure(&mut state, &MacError::Timeout));
        assert!(state.is_none());
        assert!(latch_failure(&mut state, &MacError::StreamStopped));
        assert!(matches!(state.take(), Some(MacError::StreamStopped)));
        assert!(latch_failure(&mut state, &MacError::TargetUnavailable));
        assert!(latch_failure(&mut state, &MacError::Canceled));
        assert!(matches!(state, Some(MacError::TargetUnavailable)));
    }
    #[test]
    #[ignore = "requires screen capture permission and a live macOS display"]
    fn two_native_sources_start_together_and_reopen_without_stale_frames() {
        // Split one real display into two independent streams. This exercises the
        // multi-display producer group even on a single-display development Mac.
        let bounds = DesktopRect {
            space: DesktopSpace::Points,
            x: 0.0,
            y: 0.0,
            width: 128.0,
            height: 64.0,
        };
        let mut config = DesktopConfig::new(DesktopTarget::Region(bounds));
        config.output = Some(PixelSize::new(128, 64).unwrap());
        let mut session = DesktopSession::new(config).unwrap();
        assert!(session.pending_content.is_some());
        let mut left = session.plan.sources[0].clone();
        left.source.as_mut().unwrap().width = 64.0;
        left.destination.width = 64;
        let mut right = left.clone();
        right.source.as_mut().unwrap().x += 64.0;
        right.destination.x = 64;
        session.plan.sources = vec![left, right];
        session.latest = vec![None, None];
        for expected_configurations in [1, 0] {
            let InitialFrame {
                frame,
                configurations,
                ..
            } = session.first_frame().unwrap();
            assert_eq!(configurations, expected_configurations);
            assert!(!frame.duplicate);
            assert_eq!(frame.source_times.len(), 2);
            assert_eq!(frame.image.size(), session.transform().output);
            assert_eq!(session.active_sources(), 2);
            assert!(session.pending_content.is_none());
            session.release_capture_access();
            assert!(session.previous.is_none());
            assert!(session.latest.iter().all(Option::is_none));
        }
    }

    #[test]
    fn mixed_retina_scales_and_negative_origins_share_edges() {
        let displays = [display(1, -100.0, 100.0, 1.0), display(2, 0.0, 100.0, 2.0)];
        let bounds = DesktopRect {
            width: 200.0,
            ..displays[0].bounds
        };
        let plan = region_plan(bounds, &displays, None).unwrap();
        assert_eq!(plan.transform.output, PixelSize::new(400, 200).unwrap());
        assert_eq!(
            plan.sources[0].destination.width,
            plan.sources[1].destination.x
        );
        assert_eq!(plan.sources[1].destination.width, 200);
        let mut session = session_for_plan(plan);
        session.config.excluded_windows = vec![22, 44];
        session.config.excluded_processes = vec![42];
        for index in 0..2 {
            let config = session.capture_config(index);
            assert_eq!(config.excluded_windows, [22, 44]);
            assert_eq!(config.excluded_processes, [42]);
        }
        session.config.cancellation.cancel();
        assert!(matches!(session.first_frame(), Err(MacError::Canceled)));
        assert_eq!(session.active_sources(), 0);
    }
    #[test]
    fn explicit_dimensions_preserve_gaps_and_invalid_space_is_rejected() {
        let displays = [display(1, 0.0, 100.0, 1.0), display(2, 150.0, 100.0, 2.0)];
        let mut bounds = DesktopRect {
            width: 250.0,
            ..displays[0].bounds
        };
        let plan = region_plan(bounds, &displays, Some(PixelSize::new(500, 200).unwrap())).unwrap();
        assert_eq!(plan.sources[0].destination.width, 200);
        assert_eq!(plan.sources[1].destination.x, 300);
        bounds.space = DesktopSpace::PhysicalPixels;
        assert!(region_plan(bounds, &displays, None).is_err());
    }
    #[test]
    fn opaque_display_frames_reuse_the_source_and_windows_do_not() {
        let full = PixelRect {
            x: 0,
            y: 0,
            width: 20,
            height: 10,
        };
        let image = PixelSize::new(20, 10).unwrap();
        assert!(should_clone_source(full, full, image, full, true, true));
        assert!(should_clone_source(full, full, image, full, false, false));
        assert!(!should_clone_source(full, full, image, full, true, false));
        assert!(!should_clone_source(
            PixelRect {
                width: 10,
                height: 10,
                ..full
            },
            full,
            image,
            full,
            false,
            true
        ));
    }
}
