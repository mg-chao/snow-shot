use std::time::Instant;

use crate::capture_session::CaptureTargetInfo;
use crate::error::CaptureError;
use crate::error::CaptureResult;
use crate::frame::{CapturePixelFormat, DirtyRect, Frame};
use crate::monitor::MonitorId;
use crate::region::MonitorLayout;
use crate::window::WindowId;
use snow_core::timestamp::TickFormat;
use snow_cursor::CursorSnapshot;

/// Capture workload used to tune backend behavior for latency/throughput.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum CaptureWorkload {
    /// Favor low-overhead single-shot behavior for snapshots.
    #[default]
    Snapshot,
    /// Favor sustained throughput for continuous recording pipelines.
    Continuous,
}

pub(crate) type CaptureMode = CaptureWorkload;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SnapshotOperation {
    Prepare,
    Frame,
    Region,
    DesktopRegion,
}

/// WGC surface update strategy.
///
/// WGC's `ReportOnly` mode supplies complete surfaces and therefore permits
/// frame coalescing. `ReportAndRender` supplies ordered deltas and therefore
/// requires a retained complete baseline and lossless in-order processing.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum WgcUpdateMode {
    /// Select the production-safe complete-surface path. Future platform
    /// capability probes may select a faster proven contract without
    /// changing callers.
    #[default]
    Auto,
    /// Always request complete WGC surfaces. This is the deterministic
    /// compatibility and diagnostic mode.
    CompleteOnly,
    /// Prefer ordered WGC deltas and automatically resynchronize from a
    /// complete surface whenever continuity is uncertain.
    OrderedIncremental,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum CaptureBackendKind {
    #[default]
    Auto,

    DxgiDuplication,

    WindowsGraphicsCapture,

    Gdi,

    ScreenCaptureKit,
}

/// Resource-free automatic selection, scoped to the display topology that produced it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct CaptureBackendSelection {
    pub kind: CaptureBackendKind,
    pub display_generation: Option<u64>,
}

impl CaptureBackendKind {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::DxgiDuplication => "dxgi",
            Self::WindowsGraphicsCapture => "wgc",
            Self::Gdi => "gdi",
            Self::ScreenCaptureKit => "sck",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AutoBackendPolicy {
    pub priority: Vec<CaptureBackendKind>,
}

impl AutoBackendPolicy {
    /// Try a requested backend first, preserving the platform's remaining fallback order.
    pub fn prefer(kind: CaptureBackendKind) -> Self {
        let mut policy = Self::default();
        if kind != CaptureBackendKind::Auto {
            policy.priority.retain(|candidate| *candidate != kind);
            policy.priority.insert(0, kind);
        }
        policy
    }

    pub fn normalized_priority(&self) -> Vec<CaptureBackendKind> {
        let mut normalized = Vec::new();
        for kind in &self.priority {
            if *kind == CaptureBackendKind::Auto {
                continue;
            }
            if !normalized.contains(kind) {
                normalized.push(*kind);
            }
        }
        if normalized.is_empty() {
            normalized.extend(DEFAULT_AUTO_BACKEND_PRIORITY);
        }
        normalized
    }
}

impl Default for AutoBackendPolicy {
    fn default() -> Self {
        Self {
            priority: DEFAULT_AUTO_BACKEND_PRIORITY.to_vec(),
        }
    }
}

#[cfg(not(target_os = "macos"))]
pub const DEFAULT_AUTO_BACKEND_PRIORITY: [CaptureBackendKind; 3] = [
    CaptureBackendKind::WindowsGraphicsCapture,
    CaptureBackendKind::DxgiDuplication,
    CaptureBackendKind::Gdi,
];

#[cfg(target_os = "macos")]
pub const DEFAULT_AUTO_BACKEND_PRIORITY: [CaptureBackendKind; 1] =
    [CaptureBackendKind::ScreenCaptureKit];

/// Source/destination rectangle pair used for partial monitor capture writes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct CaptureBlitRegion {
    pub src_x: u32,
    pub src_y: u32,
    pub width: u32,
    pub height: u32,
    pub dst_x: u32,
    pub dst_y: u32,
}

/// Timing and duplicate metadata produced by a capture operation.
#[derive(Clone, Debug)]
pub(crate) struct CaptureSampleMetadata {
    pub capture_time: Option<Instant>,
    pub raw_os_ticks: Option<i64>,
    pub tick_format: TickFormat,
    pub is_duplicate: bool,
    /// Changed rectangles in coordinates local to the captured target.
    pub dirty_rects: Vec<DirtyRect>,
}

impl Default for CaptureSampleMetadata {
    fn default() -> Self {
        Self {
            capture_time: None,
            raw_os_ticks: None,
            tick_format: TickFormat::RawQpc,
            is_duplicate: false,
            dirty_rects: Vec::new(),
        }
    }
}

/// A first picture is still fallible until the consumer publishes it. Keep
/// that one-use permission out of cloneable frame metadata and recycled pixels.
#[must_use]
pub(crate) struct PendingFrame {
    pub frame: Frame,
    #[cfg(windows)]
    pub startup: Option<crate::first_frame::FirstFrameDeadline>,
    #[cfg(target_os = "macos")]
    pub startup: Option<snow_macos::startup::CaptureStartup>,
}

impl From<Frame> for PendingFrame {
    fn from(frame: Frame) -> Self {
        Self {
            frame,
            #[cfg(any(windows, target_os = "macos"))]
            startup: None,
        }
    }
}

impl PendingFrame {
    pub fn publish<T>(self, publish: impl FnOnce(Frame) -> T) -> CaptureResult<T> {
        #[cfg(windows)]
        if let Some(deadline) = self.startup {
            return deadline.publish(|| publish(self.frame));
        }
        #[cfg(target_os = "macos")]
        if let Some(startup) = self.startup {
            return startup
                .commit(|| publish(self.frame))
                .map_err(crate::platform::macos::map_error);
        }
        Ok(publish(self.frame))
    }

    pub fn into_frame(self) -> CaptureResult<Frame> {
        self.publish(std::convert::identity)
    }
}

pub(crate) trait MonitorCapturer: Send {
    #[cfg(windows)]
    fn set_acquisition(&mut self, _acquisition: crate::first_frame::Acquisition) {}

    /// Geometry already resolved by the native producer and still valid for preparation.
    /// Only persistent windows also use it for explicit inspection during minimization.
    fn retained_target_info(&self) -> Option<crate::CaptureTargetInfo> {
        None
    }
    fn set_cancellation(&mut self, _token: snow_core::cancellation::CancellationToken) {}
    /// Match a native producer's rate to the stream's effective acquisition rate.
    /// Zero leaves the producer uncapped within its supported native limits.
    fn set_target_fps(&mut self, _fps: u32) -> CaptureResult<()> {
        Ok(())
    }
    fn set_cursor_visible(&mut self, _visible: bool) -> CaptureResult<()> {
        Ok(())
    }
    fn set_screen_color_transform(
        &mut self,
        _transform: Option<crate::color_effect::ScreenColorTransform>,
    ) -> CaptureResult<()> {
        Ok(())
    }
    /// A request-scoped matrix sampled concurrently with raw acquisition.
    /// Backends whose pixels exclude the Magnifier effect can ignore it.
    fn set_pending_screen_color_transform(
        &mut self,
        _snapshot: Option<crate::color_effect::PendingScreenColorTransform>,
    ) -> CaptureResult<()> {
        Ok(())
    }
    /// Identifies the backend that will service the next capture.
    ///
    /// Automatic capturers update this value after selecting a concrete
    /// candidate, allowing callers to report the backend that actually
    /// produced a frame rather than the configured `auto` policy.
    fn backend_kind(&self) -> CaptureBackendKind {
        CaptureBackendKind::Auto
    }

    /// Remember only a successful automatic choice when the capturer is dropped.
    /// Preparing a candidate alone must not establish a successful selection.
    fn backend_selection(&self) -> Option<CaptureBackendSelection> {
        None
    }

    /// Try the remembered choice first, retaining the normal fallback policy.
    fn restore_backend_selection(&mut self, _selection: CaptureBackendSelection) {}

    /// Prepare resources that are safe to retain while no capture is active.
    /// Implementations must not leave DXGI duplication or a WGC capture
    /// session open when this method returns.
    fn prewarm_environment(&mut self) -> CaptureResult<()> {
        Ok(())
    }

    fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame>;

    /// Native streams can defer committing the first picture until delivery.
    fn capture_pending(
        &mut self,
        reuse: Option<Frame>,
        _desktop: Option<&crate::capture_session::DesktopSnapshotContext>,
    ) -> CaptureResult<PendingFrame> {
        self.capture(reuse).map(PendingFrame::from)
    }

    /// Capture a frame with an explicit hint about whether `reuse`
    /// contains the previous output from this same capture target.
    ///
    /// Backends can use this to safely enable incremental conversion
    /// paths that only update changed rows/tiles.
    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        _destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        self.capture(reuse)
    }

    /// Optional accelerated path for writing only a source sub-rectangle
    /// into an already-allocated destination frame.
    ///
    /// Returns `Ok(Some(..))` when the backend handled the partial write
    /// directly, or `Ok(None)` to request the caller fall back to full-frame
    /// capture plus CPU blit.
    fn capture_region_into(
        &mut self,
        _blit: CaptureBlitRegion,
        _destination: &mut Frame,
        _destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        Ok(None)
    }

    /// Optional accelerated path for capturing a desktop-space region
    /// directly into an already-allocated destination frame.
    ///
    /// Coordinates are in virtual desktop space. The captured pixels are
    /// written starting at destination origin (0,0) for `width x height`.
    fn capture_desktop_region_into(
        &mut self,
        _x: i32,
        _y: i32,
        _width: u32,
        _height: u32,
        _destination: &mut Frame,
        _destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        Ok(None)
    }

    /// Set capture mode so backends can tune buffering/conversion policy.
    fn set_capture_mode(&mut self, _mode: CaptureMode) -> CaptureResult<()> {
        Ok(())
    }

    /// Sample cursor state associated with the most recently captured frame.
    ///
    /// Backends with native pointer metadata can return an absolute cursor
    /// snapshot here. Returning `Ok(None)` asks the caller to use a fallback
    /// path.
    fn sample_cursor(&mut self) -> CaptureResult<Option<CursorSnapshot>> {
        Ok(None)
    }

    /// Enable/disable GPU-assisted HDR/F16 conversion paths.
    ///
    /// When disabled, backends should prefer CPU conversion for HDR/F16
    /// surfaces when possible.
    fn set_gpu_hdr_conversion(&mut self, _enabled: bool) -> CaptureResult<()> {
        Ok(())
    }

    /// Enable/disable LUT-approximated HDR tone mapping.
    ///
    /// When disabled, backends should prefer precise HDR->SDR mapping.
    fn set_hdr_tonemap_lut(&mut self, _enabled: bool) -> CaptureResult<()> {
        Ok(())
    }

    /// Select the packed 8-bit layout returned by this capturer.
    fn set_output_pixel_format(&mut self, _format: CapturePixelFormat) -> CaptureResult<()> {
        Ok(())
    }

    /// Select the WGC source update contract. Other backends ignore this.
    fn set_wgc_update_mode(&mut self, _mode: WgcUpdateMode) -> CaptureResult<()> {
        Ok(())
    }

    /// Enable/disable per-stage timing recording onto frame metadata.
    ///
    /// When enabled, backends attach a `backend.stage`-labelled breakdown of
    /// the capture call to each produced frame. Other capture behavior is
    /// unchanged. Only present in builds with the `stage-timing` feature.
    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, _enabled: bool) -> CaptureResult<()> {
        Ok(())
    }

    /// Close active access to the capture source. Snapshot backends may also
    /// discard capture-time pixel surfaces that are expensive to retain while
    /// idle. This method is idempotent.
    fn release_capture_access(&mut self) {}

    /// Close all source access now, allowing only passive handles to be
    /// destroyed after the frame has been sent to the caller.
    #[cfg(windows)]
    fn close_snapshot(&mut self) -> crate::capture_session::SnapshotCleanup {
        self.release_capture_access();
        Default::default()
    }

    /// Close capture access and keep only preparation safe for the next snapshot.
    /// Returning None leaves cleanup and preparation to the session.
    #[cfg(windows)]
    fn park_after_snapshot(&mut self) -> Option<crate::capture_session::SnapshotCleanup> {
        None
    }

    /// Whether this capturer currently owns active OS capture access.
    fn capture_access_active(&self) -> bool {
        false
    }
}

pub(crate) trait CaptureBackend: Send + Sync {
    #[cfg(windows)]
    fn fixed_snapshot_backend(&self) -> Option<CaptureBackendKind> {
        None
    }

    /// Native target composition bypasses the legacy physical-pixel region planner.
    fn create_target_capturer(
        &self,
        _target: &crate::CaptureTarget,
        _options: crate::CaptureOptions,
    ) -> CaptureResult<Option<Box<dyn MonitorCapturer>>> {
        Ok(None)
    }
    fn inspect_target(
        &self,
        _target: &crate::CaptureTarget,
    ) -> CaptureResult<Option<CaptureTargetInfo>> {
        Ok(None)
    }

    fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>>;
    fn primary_monitor(&self) -> CaptureResult<MonitorId>;
    fn monitor_layout(&self) -> CaptureResult<MonitorLayout>;
    fn inspect_window(&self, _window: &WindowId) -> CaptureResult<CaptureTargetInfo> {
        Err(CaptureError::BackendUnavailable(
            "window inspection is not supported by this backend".into(),
        ))
    }
    fn inspect_window_for_backend(
        &self,
        window: &WindowId,
        _backend_kind: CaptureBackendKind,
    ) -> CaptureResult<CaptureTargetInfo> {
        self.inspect_window(window)
    }
    fn display_generation(&self) -> Option<u64> {
        None
    }
    /// Validate display-cache freshness before reusing geometry or a region plan.
    /// Backends with optional notification listeners can refresh on demand here;
    /// an unavailable display must propagate an error instead of validating stale data.
    fn checked_display_generation(&self) -> CaptureResult<Option<u64>> {
        Ok(self.display_generation())
    }
    fn refresh_display_configuration(&self) -> CaptureResult<()> {
        Ok(())
    }
    fn create_monitor_capturer(
        &self,
        monitor: &MonitorId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>>;
    fn create_monitor_capturer_for_mode(
        &self,
        monitor: &MonitorId,
        _mode: CaptureMode,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        self.create_monitor_capturer(monitor)
    }
    fn create_window_capturer(
        &self,
        _window: &WindowId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        Err(CaptureError::BackendUnavailable(
            "window capture is not supported by this backend".into(),
        ))
    }
}
