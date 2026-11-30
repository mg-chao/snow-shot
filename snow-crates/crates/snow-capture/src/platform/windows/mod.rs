pub(crate) mod com;
pub(crate) mod cursor;
pub(crate) mod d3d11;
pub(crate) mod dirty_rect;
pub(crate) mod display_change;
mod display_color;
pub(crate) mod duplication;
pub(crate) mod gdi;
pub(crate) mod gpu_tonemap;
pub(crate) mod monitor;
pub(crate) mod region_pipeline;
pub(crate) mod rotation;
pub(crate) mod surface;
pub(crate) mod wgc;

use std::sync::Arc;
use std::time::Duration;

use crate::backend::{
    AutoBackendPolicy, CaptureBackend, CaptureBackendKind, CaptureBackendSelection,
    CaptureBlitRegion, CaptureMode, CaptureSampleMetadata, MonitorCapturer, WgcUpdateMode,
};
use crate::capture_session::CaptureTargetInfo;
use crate::error::{CaptureError, CaptureResult};
use crate::frame::{CapturePixelFormat, Frame};
use crate::monitor::MonitorId;
use crate::region::MonitorLayout;
use crate::snapshot_diagnostics::{self, AttemptGroup, Operation};
use crate::window::WindowId;
use snow_cursor::CursorSnapshot;

use windows::Win32::Foundation::{HWND, RECT};

fn window_rect(hwnd: HWND, kind: CaptureBackendKind) -> CaptureResult<RECT> {
    // WGC captures the visible DWM frame. GetWindowRect can include invisible resize borders and
    // can be virtualized to the caller's DPI awareness, so it does not reliably locate WGC pixels.
    if matches!(
        kind,
        CaptureBackendKind::Auto | CaptureBackendKind::WindowsGraphicsCapture
    ) {
        use std::ffi::c_void;
        use std::mem;
        use windows::Win32::Graphics::Dwm::{DWMWA_EXTENDED_FRAME_BOUNDS, DwmGetWindowAttribute};

        let mut rect = RECT::default();
        let extended_frame = unsafe {
            DwmGetWindowAttribute(
                hwnd,
                DWMWA_EXTENDED_FRAME_BOUNDS,
                &mut rect as *mut RECT as *mut c_void,
                mem::size_of::<RECT>() as u32,
            )
        };
        if extended_frame.is_ok() && rect.right > rect.left && rect.bottom > rect.top {
            return Ok(rect);
        }
    }

    use windows::Win32::UI::WindowsAndMessaging::GetWindowRect;

    let mut rect = RECT::default();
    unsafe { GetWindowRect(hwnd, &mut rect) }.map_err(|error| {
        CaptureError::InvalidTarget(format!("failed to inspect window: {error}"))
    })?;
    Ok(rect)
}

const AUTO_KIND_ERROR: &str = "auto backend selection is handled separately";
const SNAPSHOT_ACQUISITION_BUDGET: Duration = Duration::from_millis(750);
const DEFAULT_WINDOW_AUTO_PRIORITY: [CaptureBackendKind; 3] = [
    CaptureBackendKind::WindowsGraphicsCapture,
    CaptureBackendKind::DxgiDuplication,
    CaptureBackendKind::Gdi,
];

#[derive(Clone)]
enum AutoTarget {
    Monitor(MonitorId),
    Window(WindowId),
}

struct AutoCandidate {
    kind: CaptureBackendKind,
    capturer: Option<Box<dyn MonitorCapturer>>,
}

fn auto_candidates(priority: impl IntoIterator<Item = CaptureBackendKind>) -> Vec<AutoCandidate> {
    priority
        .into_iter()
        .map(|kind| AutoCandidate {
            kind,
            capturer: None,
        })
        .collect()
}

fn desktop_screenshot_priority(hdr: bool) -> Vec<CaptureBackendKind> {
    let preferred = if hdr {
        CaptureBackendKind::WindowsGraphicsCapture
    } else {
        CaptureBackendKind::Gdi
    };
    AutoBackendPolicy::prefer(preferred).priority
}

struct AutomaticWindowsCapturer {
    resolver: Arc<monitor::MonitorResolver>,
    target: AutoTarget,
    candidates: Vec<AutoCandidate>,
    preferred: Option<CaptureBackendKind>,
    selected: Option<CaptureBackendKind>,
    last_successful: Option<CaptureBackendKind>,
    topology_generation: Option<u64>,
    desktop_screenshot_auto: bool,
    capture_mode: CaptureMode,
    #[cfg(test)]
    snapshot_budget: Duration,
    gpu_hdr_conversion_enabled: bool,
    hdr_tonemap_lut_enabled: bool,
    wgc_update_mode: WgcUpdateMode,
    output_pixel_format: CapturePixelFormat,
    screen_color_transform: Option<crate::color_effect::ScreenColorTransform>,
    pending_screen_color_transform: Option<crate::color_effect::PendingScreenColorTransform>,
    #[cfg(feature = "stage-timing")]
    record_stage_timings: bool,
}

impl AutomaticWindowsCapturer {
    fn new(
        resolver: Arc<monitor::MonitorResolver>,
        target: AutoTarget,
        priority: impl IntoIterator<Item = CaptureBackendKind>,
    ) -> Self {
        let topology_generation = resolver.display_generation();
        Self {
            resolver,
            target,
            candidates: auto_candidates(priority),
            preferred: None,
            selected: None,
            last_successful: None,
            topology_generation,
            desktop_screenshot_auto: false,
            capture_mode: CaptureMode::Snapshot,
            #[cfg(test)]
            snapshot_budget: SNAPSHOT_ACQUISITION_BUDGET,
            gpu_hdr_conversion_enabled: true,
            hdr_tonemap_lut_enabled: true,
            wgc_update_mode: WgcUpdateMode::Auto,
            output_pixel_format: CapturePixelFormat::Rgba8,
            screen_color_transform: None,
            pending_screen_color_transform: None,
            #[cfg(feature = "stage-timing")]
            record_stage_timings: false,
        }
    }

    fn for_desktop_screenshot(
        resolver: Arc<monitor::MonitorResolver>,
        monitor: MonitorId,
    ) -> CaptureResult<Self> {
        let (generation, hdr) = resolver.desktop_screenshot_configuration()?;
        let mut capturer = Self::new(
            resolver,
            AutoTarget::Monitor(monitor),
            desktop_screenshot_priority(hdr),
        );
        capturer.topology_generation = generation;
        capturer.desktop_screenshot_auto = true;
        Ok(capturer)
    }

    fn refresh_topology_state(&mut self) -> CaptureResult<()> {
        let (generation, screenshot_hdr) = if self.capture_mode == CaptureMode::Snapshot {
            let (generation, hdr) = self.resolver.desktop_screenshot_configuration()?;
            (generation, self.desktop_screenshot_auto.then_some(hdr))
        } else {
            (self.resolver.checked_display_generation()?, None)
        };
        if generation != self.topology_generation {
            self.discard_all_candidates();
            if let Some(hdr) = screenshot_hdr {
                self.candidates = auto_candidates(desktop_screenshot_priority(hdr));
            }
            self.preferred = None;
            self.selected = None;
            self.last_successful = None;
            self.topology_generation = generation;
        }
        Ok(())
    }

    fn create_candidate(
        &self,
        kind: CaptureBackendKind,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        match &self.target {
            AutoTarget::Monitor(monitor) => create_monitor_by_kind(&self.resolver, kind, monitor),
            AutoTarget::Window(window) => create_window_by_kind(&self.resolver, kind, window),
        }
    }

    fn ensure_candidate(&mut self, index: usize) -> CaptureResult<&mut Box<dyn MonitorCapturer>> {
        if self.candidates[index].capturer.is_none() {
            let kind = self.candidates[index].kind;
            let mut capturer = self.create_candidate(kind)?;
            capturer.set_wgc_update_mode(self.wgc_update_mode)?;
            capturer.set_gpu_hdr_conversion(self.gpu_hdr_conversion_enabled)?;
            capturer.set_hdr_tonemap_lut(self.hdr_tonemap_lut_enabled)?;
            capturer.set_output_pixel_format(self.output_pixel_format)?;
            capturer.set_capture_mode(self.capture_mode)?;
            #[cfg(feature = "stage-timing")]
            capturer.set_record_stage_timings(self.record_stage_timings)?;
            capturer.set_screen_color_transform(self.screen_color_transform)?;
            capturer
                .set_pending_screen_color_transform(self.pending_screen_color_transform.clone())?;
            self.candidates[index].capturer = Some(capturer);
        }
        self.candidates[index]
            .capturer
            .as_mut()
            .ok_or(CaptureError::WorkerDead)
    }

    fn attempt_order(&self) -> Vec<usize> {
        let mut order = Vec::with_capacity(self.candidates.len());
        if let Some(preferred) = self.preferred
            && let Some(index) = self
                .candidates
                .iter()
                .position(|candidate| candidate.kind == preferred)
        {
            order.push(index);
        }
        for index in 0..self.candidates.len() {
            if !order.contains(&index) {
                order.push(index);
            }
        }
        order
    }

    fn attempt_group(&self, operation: Operation) -> Option<AttemptGroup> {
        if self.capture_mode != CaptureMode::Snapshot {
            return None;
        }
        #[cfg(not(test))]
        let budget = SNAPSHOT_ACQUISITION_BUDGET;
        #[cfg(test)]
        let budget = self.snapshot_budget;
        Some(AttemptGroup::new(
            operation,
            (operation != Operation::Prepare).then_some(budget),
        ))
    }

    fn skip_expired_candidate(
        group: Option<AttemptGroup>,
        kind: CaptureBackendKind,
        errors: &mut Vec<(CaptureBackendKind, CaptureError)>,
    ) -> bool {
        if let Some(group) = group
            && group.budget_expired()
        {
            group.skip_for_budget(kind);
            errors.push((
                kind,
                CaptureError::BackendUnavailable("skipped: acquisition budget exhausted".into()),
            ));
            return true;
        }
        false
    }

    fn try_candidate<T>(
        &mut self,
        group: Option<AttemptGroup>,
        index: usize,
        capture: impl FnOnce(&mut dyn MonitorCapturer) -> CaptureResult<T>,
        handled: impl FnOnce(&T) -> bool,
    ) -> CaptureResult<T> {
        let attempt = group.map(|group| group.begin(self.candidates[index].kind));
        let result = self.ensure_candidate(index).and_then(|capturer| {
            if let Some(attempt) = &attempt {
                attempt.initialized();
            }
            capture(capturer.as_mut())
        });
        snapshot_diagnostics::finish_attempt(attempt, result, handled)
    }

    fn record_success(&mut self, index: usize) {
        let kind = self.candidates[index].kind;
        self.discard_other_candidates(index);
        self.preferred = Some(kind);
        self.selected = Some(kind);
    }

    fn record_prepared(&mut self, index: usize) {
        let kind = self.candidates[index].kind;
        self.discard_other_candidates(index);
        self.preferred = Some(kind);
        if self.selected != Some(kind) {
            self.selected = None;
        }
    }

    fn release_candidate_access(&mut self, index: usize) {
        if let Some(capturer) = self.candidates[index].capturer.as_mut() {
            capturer.release_capture_access();
        }
    }

    fn discard_candidate(&mut self, index: usize) {
        let kind = self.candidates[index].kind;
        if let Some(mut capturer) = self.candidates[index].capturer.take() {
            capturer.release_capture_access();
        }
        if self.preferred == Some(kind) {
            self.preferred = None;
        }
        if self.selected == Some(kind) {
            self.selected = None;
        }
    }

    fn discard_other_candidates(&mut self, retained_index: usize) {
        for index in 0..self.candidates.len() {
            if index != retained_index {
                self.discard_candidate(index);
            }
        }
    }

    fn discard_all_candidates(&mut self) {
        for index in 0..self.candidates.len() {
            self.discard_candidate(index);
        }
    }

    fn capture_frame(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        self.refresh_topology_state()?;
        let group = self.attempt_group(Operation::Frame);
        let continuous = self.capture_mode == CaptureMode::Continuous;
        let mut valid_history = destination_has_history;
        let mut reusable = reuse;
        let mut errors = Vec::new();

        for index in self.attempt_order() {
            let kind = self.candidates[index].kind;
            if Self::skip_expired_candidate(group, kind, &mut errors) {
                continue;
            }
            let attempt_frame = reusable.take();
            let rollback = (!continuous)
                .then(|| attempt_frame.as_ref().cloned())
                .flatten();
            let result = self.try_candidate(
                group,
                index,
                |capturer| capturer.capture_with_history_hint(attempt_frame, valid_history),
                |_| true,
            );
            match result {
                Ok(frame) => {
                    self.record_success(index);
                    self.last_successful = self.selected;
                    return Ok(frame);
                }
                Err(error) if error.allows_backend_fallback() => {
                    self.discard_candidate(index);
                    reusable = rollback;
                    if continuous {
                        valid_history = false;
                    }
                    errors.push((kind, error));
                }
                Err(error) => {
                    self.discard_all_candidates();
                    return Err(error);
                }
            }
        }

        self.discard_all_candidates();
        Err(all_backends_failed(&self.target, &errors))
    }

    fn capture_region(
        &mut self,
        blit: CaptureBlitRegion,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        self.refresh_topology_state()?;
        let group = self.attempt_group(Operation::Region);
        let continuous = self.capture_mode == CaptureMode::Continuous;
        let mut valid_history = destination_has_history;
        let mut errors = Vec::new();
        for index in self.attempt_order() {
            let kind = self.candidates[index].kind;
            if Self::skip_expired_candidate(group, kind, &mut errors) {
                continue;
            }
            // Snapshot retains transactional pixels. Continuous outputs are unpublished
            // until success, so a failed region only invalidates its incremental history.
            let rollback = (!continuous).then(|| destination.clone());
            let metadata = destination.metadata.clone();
            let result = self.try_candidate(
                group,
                index,
                |capturer| capturer.capture_region_into(blit, destination, valid_history),
                Option::is_some,
            );
            match result {
                Ok(sample) => {
                    self.record_success(index);
                    if sample.is_some() {
                        self.last_successful = self.selected;
                    }
                    return Ok(sample);
                }
                Err(error) if error.allows_backend_fallback() => {
                    if let Some(rollback) = rollback {
                        *destination = rollback;
                    } else {
                        destination.metadata = metadata;
                        valid_history = false;
                    }
                    self.discard_candidate(index);
                    errors.push((kind, error));
                }
                Err(error) => {
                    if let Some(rollback) = rollback {
                        *destination = rollback;
                    } else {
                        destination.metadata = metadata;
                    }
                    self.discard_all_candidates();
                    return Err(error);
                }
            }
        }
        self.discard_all_candidates();
        Err(all_backends_failed(&self.target, &errors))
    }

    fn capture_desktop_region(
        &mut self,
        x: i32,
        y: i32,
        width: u32,
        height: u32,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        self.refresh_topology_state()?;
        let group = self.attempt_group(Operation::DesktopRegion);
        let continuous = self.capture_mode == CaptureMode::Continuous;
        let mut valid_history = destination_has_history;
        let mut errors = Vec::new();
        for index in self.attempt_order() {
            let kind = self.candidates[index].kind;
            if Self::skip_expired_candidate(group, kind, &mut errors) {
                continue;
            }
            // Snapshot retains transactional pixels. Continuous outputs are unpublished
            // until success, so a failed region only invalidates its incremental history.
            let rollback = (!continuous).then(|| destination.clone());
            let metadata = destination.metadata.clone();
            let result = self.try_candidate(
                group,
                index,
                |capturer| {
                    capturer.capture_desktop_region_into(
                        x,
                        y,
                        width,
                        height,
                        destination,
                        valid_history,
                    )
                },
                Option::is_some,
            );
            match result {
                Ok(sample) => {
                    self.record_success(index);
                    if sample.is_some() {
                        self.last_successful = self.selected;
                    }
                    return Ok(sample);
                }
                Err(error) if error.allows_backend_fallback() => {
                    if let Some(rollback) = rollback {
                        *destination = rollback;
                    } else {
                        destination.metadata = metadata;
                        valid_history = false;
                    }
                    self.discard_candidate(index);
                    errors.push((kind, error));
                }
                Err(error) => {
                    if let Some(rollback) = rollback {
                        *destination = rollback;
                    } else {
                        destination.metadata = metadata;
                    }
                    self.discard_all_candidates();
                    return Err(error);
                }
            }
        }
        self.discard_all_candidates();
        Err(all_backends_failed(&self.target, &errors))
    }

    fn apply_to_prepared(
        &mut self,
        mut apply: impl FnMut(&mut dyn MonitorCapturer) -> CaptureResult<()>,
    ) -> CaptureResult<()> {
        for candidate in &mut self.candidates {
            if let Some(capturer) = candidate.capturer.as_mut() {
                apply(capturer.as_mut())?;
            }
        }
        Ok(())
    }
}

impl MonitorCapturer for AutomaticWindowsCapturer {
    fn backend_kind(&self) -> CaptureBackendKind {
        self.selected.unwrap_or(CaptureBackendKind::Auto)
    }

    fn backend_selection(&self) -> Option<CaptureBackendSelection> {
        self.last_successful.map(|kind| CaptureBackendSelection {
            kind,
            display_generation: self.topology_generation,
        })
    }

    fn restore_backend_selection(&mut self, selection: CaptureBackendSelection) {
        if selection.display_generation == self.topology_generation
            && self
                .candidates
                .iter()
                .any(|candidate| candidate.kind == selection.kind)
        {
            self.preferred = Some(selection.kind);
            self.last_successful = Some(selection.kind);
        }
    }

    fn prewarm_environment(&mut self) -> CaptureResult<()> {
        self.refresh_topology_state()?;
        let group = self.attempt_group(Operation::Prepare);
        let mut errors = Vec::new();
        for index in self.attempt_order() {
            let kind = self.candidates[index].kind;
            let result = self.try_candidate(
                group,
                index,
                |capturer| capturer.prewarm_environment(),
                |_| true,
            );
            match result {
                Ok(()) => {
                    self.release_candidate_access(index);
                    self.record_prepared(index);
                    return Ok(());
                }
                Err(error) if error.allows_backend_fallback() => {
                    self.discard_candidate(index);
                    errors.push((kind, error));
                }
                Err(error) => {
                    self.discard_all_candidates();
                    return Err(error);
                }
            }
        }
        self.discard_all_candidates();
        Err(all_backends_failed(&self.target, &errors))
    }

    fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
        self.capture_frame(reuse, false)
    }

    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        self.capture_frame(reuse, destination_has_history)
    }

    fn capture_region_into(
        &mut self,
        blit: CaptureBlitRegion,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        self.capture_region(blit, destination, destination_has_history)
    }

    fn capture_desktop_region_into(
        &mut self,
        x: i32,
        y: i32,
        width: u32,
        height: u32,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        self.capture_desktop_region(x, y, width, height, destination, destination_has_history)
    }

    fn set_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        self.capture_mode = mode;
        self.apply_to_prepared(|capturer| capturer.set_capture_mode(mode))
    }

    fn sample_cursor(&mut self) -> CaptureResult<Option<CursorSnapshot>> {
        let Some(selected) = self.selected else {
            return Ok(None);
        };
        let Some(candidate) = self
            .candidates
            .iter_mut()
            .find(|candidate| candidate.kind == selected)
        else {
            return Ok(None);
        };
        match candidate.capturer.as_mut() {
            Some(capturer) => capturer.sample_cursor(),
            None => Ok(None),
        }
    }

    fn set_gpu_hdr_conversion(&mut self, enabled: bool) -> CaptureResult<()> {
        self.gpu_hdr_conversion_enabled = enabled;
        self.apply_to_prepared(|capturer| capturer.set_gpu_hdr_conversion(enabled))
    }

    fn set_hdr_tonemap_lut(&mut self, enabled: bool) -> CaptureResult<()> {
        self.hdr_tonemap_lut_enabled = enabled;
        self.apply_to_prepared(|capturer| capturer.set_hdr_tonemap_lut(enabled))
    }

    fn set_wgc_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        self.wgc_update_mode = mode;
        self.apply_to_prepared(|capturer| capturer.set_wgc_update_mode(mode))
    }

    fn set_output_pixel_format(&mut self, format: CapturePixelFormat) -> CaptureResult<()> {
        self.output_pixel_format = format;
        self.apply_to_prepared(|capturer| capturer.set_output_pixel_format(format))
    }

    fn set_screen_color_transform(
        &mut self,
        transform: Option<crate::color_effect::ScreenColorTransform>,
    ) -> CaptureResult<()> {
        if self.screen_color_transform == transform {
            return Ok(());
        }
        self.screen_color_transform = transform;
        self.apply_to_prepared(|capturer| capturer.set_screen_color_transform(transform))
    }

    fn set_pending_screen_color_transform(
        &mut self,
        snapshot: Option<crate::color_effect::PendingScreenColorTransform>,
    ) -> CaptureResult<()> {
        self.pending_screen_color_transform = snapshot.clone();
        self.apply_to_prepared(|capturer| {
            capturer.set_pending_screen_color_transform(snapshot.clone())
        })
    }

    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, enabled: bool) -> CaptureResult<()> {
        self.record_stage_timings = enabled;
        self.apply_to_prepared(|capturer| capturer.set_record_stage_timings(enabled))
    }

    fn release_capture_access(&mut self) {
        for candidate in &mut self.candidates {
            if let Some(capturer) = candidate.capturer.as_mut() {
                capturer.release_capture_access();
            }
        }
    }

    fn capture_access_active(&self) -> bool {
        self.candidates.iter().any(|candidate| {
            candidate
                .capturer
                .as_ref()
                .is_some_and(|capturer| capturer.capture_access_active())
        })
    }
}

fn create_monitor_by_kind(
    resolver: &Arc<monitor::MonitorResolver>,
    kind: CaptureBackendKind,
    monitor: &MonitorId,
) -> CaptureResult<Box<dyn MonitorCapturer>> {
    match kind {
        CaptureBackendKind::ScreenCaptureKit => Err(CaptureError::BackendUnavailable(
            "ScreenCaptureKit requires macOS".into(),
        )),
        CaptureBackendKind::Auto => Err(auto_kind_error()),
        CaptureBackendKind::DxgiDuplication => Ok(Box::new(
            duplication::WindowsMonitorCapturer::new(monitor, resolver.clone())?,
        )),
        CaptureBackendKind::WindowsGraphicsCapture => Ok(Box::new(
            wgc::WindowsMonitorCapturer::new(monitor, resolver.clone())?,
        )),
        CaptureBackendKind::Gdi => Ok(Box::new(gdi::WindowsMonitorCapturer::new(
            monitor,
            resolver.clone(),
        )?)),
    }
}

fn create_window_by_kind(
    resolver: &Arc<monitor::MonitorResolver>,
    kind: CaptureBackendKind,
    window: &WindowId,
) -> CaptureResult<Box<dyn MonitorCapturer>> {
    match kind {
        CaptureBackendKind::ScreenCaptureKit => Err(CaptureError::BackendUnavailable(
            "ScreenCaptureKit requires macOS".into(),
        )),
        CaptureBackendKind::Auto => Err(auto_kind_error()),
        CaptureBackendKind::DxgiDuplication => Ok(Box::new(
            duplication::WindowsDxgiWindowCapturer::new(window, resolver.clone())?,
        )),
        CaptureBackendKind::WindowsGraphicsCapture => Ok(Box::new(
            wgc::WindowsWindowCapturer::new(window, resolver.clone())?,
        )),
        CaptureBackendKind::Gdi => Ok(Box::new(gdi::WindowsWindowCapturer::new(window)?)),
    }
}

fn all_backends_failed(
    target: &AutoTarget,
    errors: &[(CaptureBackendKind, CaptureError)],
) -> CaptureError {
    let target_name = match target {
        AutoTarget::Monitor(monitor) => monitor.name().to_owned(),
        AutoTarget::Window(window) => window.session_id(),
    };
    CaptureError::BackendUnavailable(format!(
        "all screenshot backends failed for {target_name}: {}",
        format_backend_errors(errors)
    ))
}

enum WindowsAutoPolicy {
    TargetDefault,
    Ordered(AutoBackendPolicy),
    DesktopScreenshot,
}

impl WindowsAutoPolicy {
    fn priority(&self, defaults: &[CaptureBackendKind]) -> Vec<CaptureBackendKind> {
        match self {
            Self::Ordered(policy) => policy.normalized_priority(),
            _ => defaults.to_vec(),
        }
    }
}

pub(crate) struct WindowsBackend {
    resolver: Arc<monitor::MonitorResolver>,
    kind: CaptureBackendKind,
    auto_policy: WindowsAutoPolicy,
}

impl WindowsBackend {
    pub(crate) fn with_kind_and_policy(
        kind: CaptureBackendKind,
        auto_policy: Option<AutoBackendPolicy>,
    ) -> CaptureResult<Self> {
        let cache = display_change::DisplayInfoCache::new()?;
        Ok(Self {
            resolver: Arc::new(monitor::MonitorResolver::with_display_cache(cache)),
            kind,
            auto_policy: auto_policy
                .map_or(WindowsAutoPolicy::TargetDefault, WindowsAutoPolicy::Ordered),
        })
    }

    pub(crate) fn for_screenshots(
        preference: crate::ScreenshotBackendPreference,
    ) -> CaptureResult<Self> {
        Ok(Self::with_screenshot_cache(
            preference,
            display_change::screenshot_display_cache()?,
        ))
    }

    fn with_screenshot_cache(
        preference: crate::ScreenshotBackendPreference,
        cache: Arc<display_change::DisplayInfoCache>,
    ) -> Self {
        use crate::ScreenshotBackendPreference::{Backend, DisplayAuto};
        Self {
            resolver: Arc::new(monitor::MonitorResolver::with_display_cache(cache)),
            kind: CaptureBackendKind::Auto,
            auto_policy: match preference {
                Backend(kind) if kind != CaptureBackendKind::Auto => {
                    WindowsAutoPolicy::Ordered(AutoBackendPolicy::prefer(kind))
                }
                DisplayAuto => WindowsAutoPolicy::DesktopScreenshot,
                Backend(_) => WindowsAutoPolicy::TargetDefault,
            },
        }
    }

    fn create_by_kind(
        &self,
        kind: CaptureBackendKind,
        monitor: &MonitorId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        create_monitor_by_kind(&self.resolver, kind, monitor)
    }

    fn create_window_by_kind(
        &self,
        kind: CaptureBackendKind,
        window: &WindowId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        create_window_by_kind(&self.resolver, kind, window)
    }

    fn create_auto_capturer(
        &self,
        monitor: &MonitorId,
        mode: CaptureMode,
    ) -> CaptureResult<AutomaticWindowsCapturer> {
        if matches!(self.auto_policy, WindowsAutoPolicy::DesktopScreenshot)
            && mode == CaptureMode::Snapshot
        {
            return AutomaticWindowsCapturer::for_desktop_screenshot(
                self.resolver.clone(),
                monitor.clone(),
            );
        }
        Ok(AutomaticWindowsCapturer::new(
            self.resolver.clone(),
            AutoTarget::Monitor(monitor.clone()),
            self.auto_policy
                .priority(&crate::backend::DEFAULT_AUTO_BACKEND_PRIORITY),
        ))
    }

    fn create_auto_window_capturer(
        &self,
        window: &WindowId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        let priority = self.auto_policy.priority(&DEFAULT_WINDOW_AUTO_PRIORITY);
        Ok(Box::new(AutomaticWindowsCapturer::new(
            self.resolver.clone(),
            AutoTarget::Window(*window),
            priority,
        )))
    }
}

fn auto_kind_error() -> CaptureError {
    CaptureError::InvalidConfig(AUTO_KIND_ERROR.to_string())
}

fn format_backend_errors(errors: &[(CaptureBackendKind, CaptureError)]) -> String {
    errors
        .iter()
        .map(|(kind, error)| format!("{}: {error}", kind.as_str()))
        .collect::<Vec<_>>()
        .join("; ")
}

impl CaptureBackend for WindowsBackend {
    fn fixed_snapshot_backend(&self) -> Option<CaptureBackendKind> {
        (self.kind != CaptureBackendKind::Auto).then_some(self.kind)
    }

    fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>> {
        self.resolver.enumerate_monitors()
    }

    fn primary_monitor(&self) -> CaptureResult<MonitorId> {
        self.resolver.primary_monitor()
    }

    fn monitor_layout(&self) -> CaptureResult<MonitorLayout> {
        let monitors = self.resolver.enumerate_monitors()?;
        MonitorLayout::snapshot_from_monitors(monitors)
    }

    fn inspect_window(&self, window: &WindowId) -> CaptureResult<CaptureTargetInfo> {
        self.inspect_window_for_backend(window, self.kind)
    }

    fn inspect_window_for_backend(
        &self,
        window: &WindowId,
        backend_kind: CaptureBackendKind,
    ) -> CaptureResult<CaptureTargetInfo> {
        let hwnd = HWND(window.windows_handle()? as *mut std::ffi::c_void);
        let rect = window_rect(hwnd, backend_kind)?;

        let width = (rect.right - rect.left).max(0) as u32;
        let height = (rect.bottom - rect.top).max(0) as u32;
        if width == 0 || height == 0 {
            return Err(CaptureError::InvalidTarget(window.session_id()));
        }

        Ok(CaptureTargetInfo {
            origin_x: rect.left,
            origin_y: rect.top,
            width,
            height,
        })
    }

    fn display_generation(&self) -> Option<u64> {
        self.resolver.display_generation()
    }

    fn checked_display_generation(&self) -> CaptureResult<Option<u64>> {
        self.resolver.checked_display_generation()
    }

    fn refresh_display_configuration(&self) -> CaptureResult<()> {
        self.resolver.refresh_display_configuration()
    }

    fn create_monitor_capturer(
        &self,
        monitor: &MonitorId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        self.create_monitor_capturer_for_mode(monitor, CaptureMode::Snapshot)
    }

    fn create_monitor_capturer_for_mode(
        &self,
        monitor: &MonitorId,
        mode: CaptureMode,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        match self.kind {
            CaptureBackendKind::Auto => Ok(Box::new(self.create_auto_capturer(monitor, mode)?)),
            other => self.create_by_kind(other, monitor),
        }
    }

    fn create_window_capturer(&self, window: &WindowId) -> CaptureResult<Box<dyn MonitorCapturer>> {
        match self.kind {
            CaptureBackendKind::Auto => self.create_auto_window_capturer(window),
            other => self.create_window_by_kind(other, window),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::snapshot_diagnostics::{Outcome, Stage, record_test_attempts};
    use std::collections::VecDeque;
    use std::sync::Mutex;

    #[derive(Default)]
    struct CandidateState {
        creations: usize,
        drops: usize,
        calls: usize,
        prewarm_calls: usize,
        releases: usize,
        active: bool,
        outcomes: VecDeque<CaptureResult<()>>,
        prewarm_outcomes: VecDeque<CaptureResult<()>>,
        failure_stage: Option<Stage>,
    }

    struct ScriptedCapturer {
        kind: CaptureBackendKind,
        state: Arc<Mutex<CandidateState>>,
    }

    impl Drop for ScriptedCapturer {
        fn drop(&mut self) {
            self.state.lock().unwrap().drops += 1;
        }
    }

    impl MonitorCapturer for ScriptedCapturer {
        fn backend_kind(&self) -> CaptureBackendKind {
            self.kind
        }

        fn prewarm_environment(&mut self) -> CaptureResult<()> {
            let mut state = self.state.lock().unwrap();
            state.prewarm_calls += 1;
            state.active = true;
            state.prewarm_outcomes.pop_front().unwrap_or(Ok(()))
        }

        fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
            let (outcome, stage) = {
                let mut state = self.state.lock().unwrap();
                state.calls += 1;
                state.active = true;
                (
                    state.outcomes.pop_front().unwrap_or(Ok(())),
                    state.failure_stage,
                )
            };
            if outcome.is_err()
                && let Some(stage) = stage
            {
                snapshot_diagnostics::set_stage(stage);
            }
            outcome?;
            let mut frame = reuse.unwrap_or_else(Frame::empty);
            frame.ensure_rgba_capacity(2, 2)?;
            Ok(frame)
        }

        fn release_capture_access(&mut self) {
            let mut state = self.state.lock().unwrap();
            state.active = false;
            state.releases += 1;
        }

        fn capture_access_active(&self) -> bool {
            self.state.lock().unwrap().active
        }

        fn capture_region_into(
            &mut self,
            _blit: CaptureBlitRegion,
            destination: &mut Frame,
            _destination_has_history: bool,
        ) -> CaptureResult<Option<CaptureSampleMetadata>> {
            *destination = self.capture(None)?;
            Ok(Some(CaptureSampleMetadata::default()))
        }

        fn capture_desktop_region_into(
            &mut self,
            _x: i32,
            _y: i32,
            _width: u32,
            _height: u32,
            destination: &mut Frame,
            _destination_has_history: bool,
        ) -> CaptureResult<Option<CaptureSampleMetadata>> {
            *destination = self.capture(None)?;
            Ok(Some(CaptureSampleMetadata::default()))
        }
    }

    fn scripted_auto(
        scripts: &[(CaptureBackendKind, Arc<Mutex<CandidateState>>)],
    ) -> AutomaticWindowsCapturer {
        let monitor = MonitorId::from_parts(101, 103, 0, "auto-test-monitor", true);
        let resolver = Arc::new(monitor::MonitorResolver::new(Duration::from_secs(60)));
        let mut capturer = AutomaticWindowsCapturer::new(
            resolver,
            AutoTarget::Monitor(monitor),
            scripts.iter().map(|(kind, _)| *kind),
        );
        for (candidate, (kind, state)) in capturer.candidates.iter_mut().zip(scripts) {
            state.lock().unwrap().creations += 1;
            candidate.capturer = Some(Box::new(ScriptedCapturer {
                kind: *kind,
                state: Arc::clone(state),
            }));
        }
        capturer
    }

    struct ScriptedAutoBackend {
        scripts: Vec<(CaptureBackendKind, Arc<Mutex<CandidateState>>)>,
        fixed: bool,
    }

    #[test]
    fn snapshot_attempt_log_keeps_initialization_and_conversion_failures_before_success() {
        use CaptureBackendKind::{DxgiDuplication as Dxgi, WindowsGraphicsCapture as Wgc};
        use windows::Win32::Foundation::E_FAIL;

        let cases = [
            (
                Operation::Frame,
                Stage::Initialization,
                "initialization_failed",
            ),
            (Operation::Region, Stage::FirstFrame, "first_frame_timeout"),
            (
                Operation::DesktopRegion,
                Stage::FirstFrame,
                "first_frame_timeout",
            ),
        ];
        for (operation, stage, reason) in cases {
            let script = [
                (
                    Wgc,
                    Arc::new(Mutex::new(CandidateState {
                        outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
                        failure_stage: Some(stage),
                        ..Default::default()
                    })),
                ),
                (
                    Dxgi,
                    Arc::new(Mutex::new(CandidateState {
                        outcomes: VecDeque::from([Err(CaptureError::platform(
                            anyhow::Error::from(windows::core::Error::from_hresult(E_FAIL))
                                .context("test conversion failure"),
                        ))]),
                        failure_stage: Some(Stage::Conversion),
                        ..Default::default()
                    })),
                ),
                (
                    CaptureBackendKind::Gdi,
                    Arc::new(Mutex::new(CandidateState::default())),
                ),
            ];
            let mut auto = scripted_auto(&script);
            let (result, records) = record_test_attempts(|| match operation {
                Operation::Frame => auto.capture(None).map(|_| ()),
                Operation::Region => auto
                    .capture_region_into(
                        CaptureBlitRegion {
                            src_x: 0,
                            src_y: 0,
                            width: 2,
                            height: 2,
                            dst_x: 0,
                            dst_y: 0,
                        },
                        &mut Frame::empty(),
                        false,
                    )
                    .map(|_| ()),
                Operation::DesktopRegion => auto
                    .capture_desktop_region_into(0, 0, 2, 2, &mut Frame::empty(), false)
                    .map(|_| ()),
                Operation::Prepare => unreachable!(),
            });
            result.unwrap();
            assert_eq!(records.len(), 3);
            assert!(
                records
                    .iter()
                    .all(|record| record.group_id == records[0].group_id
                        && record.operation == operation)
            );
            assert_eq!(records[0].backend, Wgc);
            assert_eq!(records[0].outcome, Outcome::Failed);
            assert_eq!(records[0].stage, Some(stage));
            assert_eq!(records[0].reason, Some(reason));
            assert_eq!(records[0].hresult, None);
            assert_eq!(records[1].backend, Dxgi);
            assert_eq!(records[1].outcome, Outcome::Failed);
            assert_eq!(records[1].stage, Some(Stage::Conversion));
            assert_eq!(records[1].reason, Some("conversion_failed"));
            assert_eq!(records[1].hresult, Some(E_FAIL.0));
            assert!(
                records[1]
                    .error
                    .as_deref()
                    .unwrap()
                    .contains("test conversion failure")
            );
            assert_eq!(records[2].backend, CaptureBackendKind::Gdi);
            assert_eq!(records[2].outcome, Outcome::Succeeded);
            assert_eq!(records[2].stage, None);
            assert_eq!(records[2].hresult, None);
        }
    }

    #[test]
    fn snapshot_attempt_log_marks_each_candidate_skipped_when_budget_is_exhausted() {
        let scripts = crate::backend::DEFAULT_AUTO_BACKEND_PRIORITY
            .map(|kind| (kind, Arc::new(Mutex::new(CandidateState::default()))));
        let mut auto = scripted_auto(&scripts);
        auto.snapshot_budget = Duration::ZERO;

        let (result, records) = record_test_attempts(|| auto.capture(None));
        let Err(error) = result else {
            panic!("expired capture must fail");
        };
        assert!(matches!(error, CaptureError::BackendUnavailable(_)));
        assert_eq!(
            error.to_string().matches("budget exhausted").count(),
            scripts.len()
        );
        assert_eq!(records.len(), scripts.len());
        for (attempt, (kind, state)) in records.iter().zip(scripts) {
            assert_eq!(state.lock().unwrap().calls, 0);
            assert_eq!(attempt.backend, kind);
            assert_eq!(attempt.outcome, Outcome::Skipped);
            assert_eq!(attempt.stage, Some(Stage::Budget));
            assert_eq!(attempt.reason, Some("budget_exhausted"));
            assert_eq!(attempt.elapsed, Duration::ZERO);
            assert_eq!(attempt.hresult, None);
        }
    }

    #[test]
    fn snapshot_attempt_log_preserves_format_mismatch_and_ignores_continuous_capture() {
        let state = Arc::new(Mutex::new(CandidateState {
            outcomes: VecDeque::from([Err(CaptureError::UnsupportedFormat("test format".into()))]),
            failure_stage: Some(Stage::Conversion),
            ..Default::default()
        }));
        let scripts = [(CaptureBackendKind::DxgiDuplication, state)];
        let mut auto = scripted_auto(&scripts);
        let (result, records) = record_test_attempts(|| auto.capture(None));
        assert!(result.is_err());
        assert_eq!(records[0].reason, Some("format_mismatch"));
        assert_eq!(records[0].stage, Some(Stage::Conversion));

        let mut auto = scripted_auto(&scripts);
        auto.set_capture_mode(CaptureMode::Continuous).unwrap();
        let (result, records) = record_test_attempts(|| auto.capture(None));
        assert!(result.is_ok());
        assert!(records.is_empty());
    }

    impl CaptureBackend for ScriptedAutoBackend {
        fn fixed_snapshot_backend(&self) -> Option<CaptureBackendKind> {
            self.fixed.then(|| self.scripts[0].0)
        }

        fn primary_monitor(&self) -> CaptureResult<MonitorId> {
            Ok(MonitorId::from_parts(
                101,
                103,
                0,
                "auto-test-monitor",
                true,
            ))
        }

        fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>> {
            Ok(vec![self.primary_monitor()?])
        }

        fn monitor_layout(&self) -> CaptureResult<MonitorLayout> {
            Ok(MonitorLayout {
                monitors: vec![crate::region::MonitorGeometry {
                    monitor: self.primary_monitor()?,
                    x: 0,
                    y: 0,
                    width: 2,
                    height: 2,
                }],
                virtual_left: 0,
                virtual_top: 0,
                virtual_width: 2,
                virtual_height: 2,
            })
        }

        fn inspect_window(&self, _window: &WindowId) -> CaptureResult<CaptureTargetInfo> {
            Ok(CaptureTargetInfo {
                origin_x: 0,
                origin_y: 0,
                width: 2,
                height: 2,
            })
        }

        fn create_monitor_capturer(
            &self,
            _monitor: &MonitorId,
        ) -> CaptureResult<Box<dyn MonitorCapturer>> {
            if self.fixed {
                let (kind, state) = &self.scripts[0];
                return Ok(Box::new(ScriptedCapturer {
                    kind: *kind,
                    state: Arc::clone(state),
                }));
            }
            Ok(Box::new(scripted_auto(&self.scripts)))
        }

        fn create_window_capturer(
            &self,
            _window: &WindowId,
        ) -> CaptureResult<Box<dyn MonitorCapturer>> {
            Ok(Box::new(scripted_auto(&self.scripts)))
        }
    }

    #[test]
    fn snapshot_attempt_log_reports_fixed_backend_preparation_and_capture() -> CaptureResult<()> {
        let state = Arc::new(Mutex::new(CandidateState {
            outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
            failure_stage: Some(Stage::FirstFrame),
            ..Default::default()
        }));
        let backend = Arc::new(ScriptedAutoBackend {
            scripts: vec![(CaptureBackendKind::DxgiDuplication, state)],
            fixed: true,
        });
        let mut session = crate::CaptureSession::open_with_backend(
            crate::CaptureTarget::PrimaryMonitor,
            backend,
            crate::CaptureOptions::default(),
        )?;
        let (result, records) = record_test_attempts(|| {
            session.prewarm_environment()?;
            session.capture()
        });
        assert!(matches!(result, Err(CaptureError::Timeout)));
        assert_eq!(records.len(), 2);
        assert_eq!(records[0].operation, Operation::Prepare);
        assert_eq!(records[0].outcome, Outcome::Succeeded);
        assert_eq!(records[1].operation, Operation::Frame);
        assert_eq!(records[1].stage, Some(Stage::FirstFrame));
        assert_eq!(records[1].reason, Some("first_frame_timeout"));
        Ok(())
    }

    #[test]
    fn snapshot_cleanup_retains_only_successful_selection_and_still_falls_back() -> CaptureResult<()>
    {
        use crate::{CaptureOptions, CaptureRegion, CaptureSession, CaptureTarget};
        use CaptureBackendKind::{DxgiDuplication, Gdi, WindowsGraphicsCapture};

        for target in [
            CaptureTarget::PrimaryMonitor,
            CaptureTarget::Window(WindowId::from_windows_handle(7)),
            CaptureTarget::Region(CaptureRegion::new(0, 0, 2, 2)?),
        ] {
            let wgc = Arc::new(Mutex::new(CandidateState {
                outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
                ..Default::default()
            }));
            let dxgi = Arc::new(Mutex::new(CandidateState::default()));
            let gdi = Arc::new(Mutex::new(CandidateState::default()));
            let backend = Arc::new(ScriptedAutoBackend {
                fixed: false,
                scripts: vec![
                    (WindowsGraphicsCapture, Arc::clone(&wgc)),
                    (DxgiDuplication, Arc::clone(&dxgi)),
                    (Gdi, Arc::clone(&gdi)),
                ],
            });
            let mut session =
                CaptureSession::open_with_backend(target, backend, CaptureOptions::default())?;

            let frame = session.capture_snapshot(false, Default::default())?;
            assert_eq!(frame.metadata().backend_kind(), DxgiDuplication);
            assert_eq!(session.active_capture_access_count(), 0);
            // Reset prewarms a fresh capturer for the successful API, dropping the old one.
            assert_eq!(dxgi.lock().unwrap().creations, 2);
            assert_eq!(dxgi.lock().unwrap().drops, 1);
            assert_eq!(dxgi.lock().unwrap().prewarm_calls, 1);
            assert_eq!(wgc.lock().unwrap().prewarm_calls, 0);

            session.release_idle_resources();
            session.release_idle_resources();
            let canceled = snow_core::cancellation::CancellationToken::default();
            canceled.cancel();
            assert!(matches!(
                session.capture_snapshot(false, canceled),
                Err(CaptureError::Canceled)
            ));
            for state in [&wgc, &dxgi, &gdi] {
                let state = state.lock().unwrap();
                assert_eq!(state.creations, state.drops);
                assert!(!state.active);
            }

            let frame = session.capture_snapshot(false, Default::default())?;
            assert_eq!(frame.metadata().backend_kind(), DxgiDuplication);
            assert_eq!(dxgi.lock().unwrap().calls, 2);
            assert_eq!(wgc.lock().unwrap().calls, 1);
            assert_eq!(gdi.lock().unwrap().calls, 0);

            // A remembered API can fail; the next successful fallback replaces it.
            session.release_idle_resources();
            dxgi.lock()
                .unwrap()
                .outcomes
                .push_back(Err(CaptureError::Timeout));
            let frame = session.capture_snapshot(false, Default::default())?;
            assert_eq!(frame.metadata().backend_kind(), WindowsGraphicsCapture);
            let frame = session.capture_snapshot(false, Default::default())?;
            assert_eq!(frame.metadata().backend_kind(), WindowsGraphicsCapture);
            assert_eq!(dxgi.lock().unwrap().calls, 3);
            assert_eq!(wgc.lock().unwrap().calls, 3);
            assert_eq!(gdi.lock().unwrap().calls, 0);
            assert_eq!(session.active_capture_access_count(), 0);
        }
        Ok(())
    }

    #[test]
    fn snapshot_selection_requires_success_and_matching_topology_and_policy() -> CaptureResult<()> {
        use CaptureBackendKind::{DxgiDuplication, Gdi, WindowsGraphicsCapture};
        let scripts = [
            (
                WindowsGraphicsCapture,
                Arc::new(Mutex::new(CandidateState::default())),
            ),
            (
                DxgiDuplication,
                Arc::new(Mutex::new(CandidateState::default())),
            ),
        ];
        let mut capturer = scripted_auto(&scripts);
        capturer.prewarm_environment()?;
        assert_eq!(capturer.backend_selection(), None);

        for selection in [
            CaptureBackendSelection {
                kind: Gdi,
                display_generation: None,
            },
            CaptureBackendSelection {
                kind: DxgiDuplication,
                display_generation: Some(1),
            },
        ] {
            let mut restored = scripted_auto(&scripts);
            restored.restore_backend_selection(selection);
            assert_eq!(restored.attempt_order(), [0, 1]);
            assert_eq!(restored.backend_selection(), None);
        }

        let selection = CaptureBackendSelection {
            kind: DxgiDuplication,
            display_generation: None,
        };
        let mut restored = scripted_auto(&scripts);
        restored.restore_backend_selection(selection);
        scripts[1]
            .1
            .lock()
            .unwrap()
            .prewarm_outcomes
            .push_back(Err(CaptureError::Timeout));
        restored.prewarm_environment()?;
        // Preparation of a fallback is not a successful screenshot.
        assert_eq!(restored.backend_selection(), Some(selection));
        restored.capture(None)?;
        assert_eq!(
            restored.backend_selection().unwrap().kind,
            WindowsGraphicsCapture
        );
        scripts[0]
            .1
            .lock()
            .unwrap()
            .outcomes
            .push_back(Err(CaptureError::InvalidConfig("test".into())));
        assert!(restored.capture(None).is_err());
        assert_eq!(
            restored.backend_selection().unwrap().kind,
            WindowsGraphicsCapture
        );
        assert!(retained_candidate_kinds(&restored).is_empty());
        Ok(())
    }

    fn retained_candidate_kinds(capturer: &AutomaticWindowsCapturer) -> Vec<CaptureBackendKind> {
        capturer
            .candidates
            .iter()
            .filter(|candidate| candidate.capturer.is_some())
            .map(|candidate| candidate.kind)
            .collect()
    }

    #[test]
    fn native_wgc_exception_falls_back_for_snapshots_and_continuous_regions() -> CaptureResult<()> {
        use CaptureBackendKind::{DxgiDuplication, Gdi, WindowsGraphicsCapture};

        for window in [false, true] {
            for mode in [CaptureMode::Snapshot, CaptureMode::Continuous] {
                for dxgi_fails in [false, true] {
                    let factory = wgc::interop::tests::factory(2);
                    let handle = 0x10003_usize as *mut std::ffi::c_void;
                    let native_error = if window {
                        wgc::interop::create_for_window(&factory, HWND(handle))
                    } else {
                        wgc::interop::create_for_monitor(
                            &factory,
                            windows::Win32::Graphics::Gdi::HMONITOR(handle),
                        )
                    }
                    .unwrap_err();
                    let error = wgc::map_platform_error(native_error, "WGC item creation failed");
                    assert!(error.to_string().contains("synthetic WGC server failure"));
                    let wgc = Arc::new(Mutex::new(CandidateState {
                        outcomes: VecDeque::from([Err(error)]),
                        ..Default::default()
                    }));
                    let dxgi = Arc::new(Mutex::new(CandidateState {
                        outcomes: VecDeque::from([if dxgi_fails {
                            Err(CaptureError::Timeout)
                        } else {
                            Ok(())
                        }]),
                        ..Default::default()
                    }));
                    let gdi = Arc::new(Mutex::new(CandidateState::default()));
                    let mut capturer = scripted_auto(&[
                        (WindowsGraphicsCapture, Arc::clone(&wgc)),
                        (DxgiDuplication, Arc::clone(&dxgi)),
                        (Gdi, Arc::clone(&gdi)),
                    ]);
                    if window {
                        capturer.target = AutoTarget::Window(WindowId::from_windows_handle(7));
                    }
                    capturer.set_capture_mode(mode)?;
                    let selected = if dxgi_fails { Gdi } else { DxgiDuplication };
                    for _ in 0..2 {
                        let mut destination = Frame::empty();
                        assert!(
                            capturer
                                .capture_region_into(
                                    CaptureBlitRegion {
                                        src_x: 0,
                                        src_y: 0,
                                        width: 2,
                                        height: 2,
                                        dst_x: 0,
                                        dst_y: 0,
                                    },
                                    &mut destination,
                                    false,
                                )?
                                .is_some()
                        );
                        assert_eq!(destination.dimensions(), (2, 2));
                        assert_eq!(capturer.backend_kind(), selected);
                    }
                    let wgc = wgc.lock().unwrap();
                    assert_eq!(wgc.calls, 1);
                    assert_eq!(wgc.drops, 1);
                    assert!(!wgc.active);
                    assert_eq!(dxgi.lock().unwrap().calls, if dxgi_fails { 1 } else { 2 });
                    assert_eq!(gdi.lock().unwrap().calls, if dxgi_fails { 2 } else { 0 });
                }
            }
        }
        Ok(())
    }

    #[test]
    fn acquisition_failure_falls_back_and_success_is_sticky() -> CaptureResult<()> {
        let dxgi = Arc::new(Mutex::new(CandidateState {
            outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
            ..CandidateState::default()
        }));
        let wgc = Arc::new(Mutex::new(CandidateState {
            outcomes: VecDeque::from([Ok(()), Ok(())]),
            ..CandidateState::default()
        }));
        let gdi = Arc::new(Mutex::new(CandidateState::default()));
        let mut capturer = scripted_auto(&[
            (CaptureBackendKind::DxgiDuplication, Arc::clone(&dxgi)),
            (CaptureBackendKind::WindowsGraphicsCapture, Arc::clone(&wgc)),
            (CaptureBackendKind::Gdi, Arc::clone(&gdi)),
        ]);

        let first = capturer.capture(None)?;
        assert_eq!((first.width(), first.height()), (2, 2));
        assert_eq!(
            capturer.backend_kind(),
            CaptureBackendKind::WindowsGraphicsCapture
        );
        assert_eq!(dxgi.lock().unwrap().calls, 1);
        assert_eq!(dxgi.lock().unwrap().releases, 1);
        assert_eq!(wgc.lock().unwrap().calls, 1);
        assert_eq!(gdi.lock().unwrap().calls, 0);
        assert_eq!(
            retained_candidate_kinds(&capturer),
            vec![CaptureBackendKind::WindowsGraphicsCapture]
        );

        capturer.release_capture_access();
        let _second = capturer.capture(None)?;
        assert_eq!(wgc.lock().unwrap().calls, 2);
        assert_eq!(dxgi.lock().unwrap().calls, 1);
        assert_eq!(gdi.lock().unwrap().calls, 0);
        capturer.release_capture_access();
        assert!(!capturer.capture_access_active());
        Ok(())
    }

    #[test]
    fn region_startup_timeout_falls_back_to_wgc_then_gdi() -> CaptureResult<()> {
        for wgc_fails in [false, true] {
            let dxgi = Arc::new(Mutex::new(CandidateState {
                outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
                ..Default::default()
            }));
            let wgc = Arc::new(Mutex::new(CandidateState {
                outcomes: VecDeque::from([if wgc_fails {
                    Err(CaptureError::Timeout)
                } else {
                    Ok(())
                }]),
                ..Default::default()
            }));
            let gdi = Arc::new(Mutex::new(CandidateState::default()));
            let mut capturer = scripted_auto(&[
                (CaptureBackendKind::DxgiDuplication, Arc::clone(&dxgi)),
                (CaptureBackendKind::WindowsGraphicsCapture, Arc::clone(&wgc)),
                (CaptureBackendKind::Gdi, Arc::clone(&gdi)),
            ]);
            let mut destination = Frame::empty();
            let sample = capturer.capture_region_into(
                CaptureBlitRegion {
                    src_x: 0,
                    src_y: 0,
                    width: 2,
                    height: 2,
                    dst_x: 0,
                    dst_y: 0,
                },
                &mut destination,
                false,
            )?;
            assert!(sample.is_some());
            assert_eq!(destination.dimensions(), (2, 2));
            assert_eq!(
                capturer.backend_kind(),
                if wgc_fails {
                    CaptureBackendKind::Gdi
                } else {
                    CaptureBackendKind::WindowsGraphicsCapture
                }
            );
            assert_eq!(dxgi.lock().unwrap().calls, 1);
            assert_eq!(dxgi.lock().unwrap().releases, 1);
            assert_eq!(wgc.lock().unwrap().calls, 1);
            assert_eq!(gdi.lock().unwrap().calls, usize::from(wgc_fails));
        }
        Ok(())
    }

    #[test]
    fn region_capture_fallback_respects_each_backend_preference() -> CaptureResult<()> {
        use CaptureBackendKind::{DxgiDuplication as Dxgi, Gdi, WindowsGraphicsCapture as Wgc};
        for order in [
            [Dxgi, Wgc, Gdi],
            [Wgc, Dxgi, Gdi],
            [Gdi, Dxgi, Wgc],
            [Gdi, Wgc, Dxgi],
        ] {
            for failures in 0..=3 {
                let scripts: Vec<_> = order
                    .into_iter()
                    .enumerate()
                    .map(|(index, kind)| {
                        (
                            kind,
                            Arc::new(Mutex::new(CandidateState {
                                outcomes: VecDeque::from([if index < failures {
                                    Err(CaptureError::BackendUnavailable(
                                        "unavailable fixture".into(),
                                    ))
                                } else {
                                    Ok(())
                                }]),
                                ..Default::default()
                            })),
                        )
                    })
                    .collect();
                let mut capturer = scripted_auto(&scripts);
                let mut destination = Frame::empty();
                let result = capturer.capture_region_into(
                    CaptureBlitRegion {
                        src_x: 0,
                        src_y: 0,
                        width: 2,
                        height: 2,
                        dst_x: 0,
                        dst_y: 0,
                    },
                    &mut destination,
                    false,
                );
                if failures == 3 {
                    assert!(matches!(result, Err(CaptureError::BackendUnavailable(_))));
                } else {
                    assert!(result?.is_some());
                    assert_eq!(capturer.backend_kind(), order[failures]);
                    assert_eq!(destination.dimensions(), (2, 2));
                }
                for (index, (_, state)) in scripts.iter().enumerate() {
                    let state = state.lock().unwrap();
                    assert_eq!(state.calls, usize::from(index <= failures));
                    if index < failures {
                        assert_eq!(state.releases, 1);
                    }
                }
            }
        }
        Ok(())
    }

    #[test]
    fn prewarm_stops_after_first_viable_backend_and_drops_the_rest() -> CaptureResult<()> {
        let dxgi = Arc::new(Mutex::new(CandidateState {
            prewarm_outcomes: VecDeque::from([Err(CaptureError::Timeout)]),
            ..CandidateState::default()
        }));
        let wgc = Arc::new(Mutex::new(CandidateState {
            prewarm_outcomes: VecDeque::from([Ok(())]),
            ..CandidateState::default()
        }));
        let gdi = Arc::new(Mutex::new(CandidateState::default()));
        let mut capturer = scripted_auto(&[
            (CaptureBackendKind::DxgiDuplication, Arc::clone(&dxgi)),
            (CaptureBackendKind::WindowsGraphicsCapture, Arc::clone(&wgc)),
            (CaptureBackendKind::Gdi, Arc::clone(&gdi)),
        ]);

        capturer.prewarm_environment()?;

        assert_eq!(dxgi.lock().unwrap().prewarm_calls, 1);
        assert_eq!(dxgi.lock().unwrap().releases, 1);
        assert_eq!(wgc.lock().unwrap().prewarm_calls, 1);
        assert_eq!(wgc.lock().unwrap().releases, 1);
        assert_eq!(gdi.lock().unwrap().prewarm_calls, 0);
        assert_eq!(
            retained_candidate_kinds(&capturer),
            vec![CaptureBackendKind::WindowsGraphicsCapture]
        );
        assert_eq!(
            capturer.preferred,
            Some(CaptureBackendKind::WindowsGraphicsCapture)
        );
        assert_eq!(capturer.selected, None);
        assert!(!capturer.capture_access_active());
        Ok(())
    }

    #[test]
    fn invalid_input_is_terminal_and_does_not_fall_back() {
        let dxgi = Arc::new(Mutex::new(CandidateState {
            outcomes: VecDeque::from([Err(CaptureError::InvalidConfig(
                "bad target configuration".to_owned(),
            ))]),
            ..CandidateState::default()
        }));
        let wgc = Arc::new(Mutex::new(CandidateState::default()));
        let mut capturer = scripted_auto(&[
            (CaptureBackendKind::DxgiDuplication, Arc::clone(&dxgi)),
            (CaptureBackendKind::WindowsGraphicsCapture, Arc::clone(&wgc)),
        ]);

        assert!(matches!(
            capturer.capture(None),
            Err(CaptureError::InvalidConfig(_))
        ));
        assert_eq!(dxgi.lock().unwrap().calls, 1);
        assert_eq!(wgc.lock().unwrap().calls, 0);
        assert_eq!(wgc.lock().unwrap().releases, 1);
        assert!(retained_candidate_kinds(&capturer).is_empty());
    }

    #[test]
    fn terminal_prewarm_error_releases_capture_access_before_returning() {
        let dxgi = Arc::new(Mutex::new(CandidateState {
            prewarm_outcomes: VecDeque::from([Err(CaptureError::InvalidConfig(
                "bad prewarm configuration".to_owned(),
            ))]),
            ..CandidateState::default()
        }));
        let mut capturer =
            scripted_auto(&[(CaptureBackendKind::DxgiDuplication, Arc::clone(&dxgi))]);

        assert!(matches!(
            capturer.prewarm_environment(),
            Err(CaptureError::InvalidConfig(_))
        ));
        let state = dxgi.lock().unwrap();
        assert_eq!(state.prewarm_calls, 1);
        assert_eq!(state.releases, 1);
        assert!(!state.active);
        drop(state);
        assert!(retained_candidate_kinds(&capturer).is_empty());
    }

    #[test]
    fn default_backend_orders_match_screenshot_policy() {
        assert_eq!(
            crate::backend::DEFAULT_AUTO_BACKEND_PRIORITY,
            [
                CaptureBackendKind::WindowsGraphicsCapture,
                CaptureBackendKind::DxgiDuplication,
                CaptureBackendKind::Gdi,
            ]
        );
        assert_eq!(
            DEFAULT_WINDOW_AUTO_PRIORITY,
            [
                CaptureBackendKind::WindowsGraphicsCapture,
                CaptureBackendKind::DxgiDuplication,
                CaptureBackendKind::Gdi,
            ]
        );
        assert_eq!(
            WindowsAutoPolicy::TargetDefault.priority(&DEFAULT_WINDOW_AUTO_PRIORITY),
            DEFAULT_WINDOW_AUTO_PRIORITY
        );
        assert_eq!(
            WindowsAutoPolicy::Ordered(AutoBackendPolicy::default())
                .priority(&DEFAULT_WINDOW_AUTO_PRIORITY),
            crate::backend::DEFAULT_AUTO_BACKEND_PRIORITY
        );
    }
    struct PartialWriteCapturer {
        fail: bool,
        history: Arc<Mutex<Vec<bool>>>,
        pointers: Arc<Mutex<Vec<usize>>>,
    }

    impl PartialWriteCapturer {
        fn write(
            &self,
            destination: &mut Frame,
            blit: CaptureBlitRegion,
            history: bool,
        ) -> CaptureResult<Option<CaptureSampleMetadata>> {
            self.history.lock().unwrap().push(history);
            self.pointers
                .lock()
                .unwrap()
                .push(destination.as_bytes().as_ptr() as usize);
            if self.fail {
                let offset =
                    (blit.dst_y as usize * destination.width() as usize + blit.dst_x as usize) * 4;
                destination.as_mut_bytes()[offset..offset + 4].fill(255);
                destination.metadata.sequence = 999;
                return Err(CaptureError::Timeout);
            }
            // A backend with valid dirty history may leave unchanged pixels untouched.
            if !history {
                let stride = destination.width() as usize * 4;
                for y in blit.dst_y..blit.dst_y + blit.height {
                    let start = y as usize * stride + blit.dst_x as usize * 4;
                    destination.as_mut_bytes()[start..start + blit.width as usize * 4].fill(42);
                }
            }
            Ok(Some(CaptureSampleMetadata {
                is_duplicate: history,
                ..Default::default()
            }))
        }
    }

    impl MonitorCapturer for PartialWriteCapturer {
        fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
            self.capture_with_history_hint(reuse, false)
        }
        fn capture_with_history_hint(
            &mut self,
            reuse: Option<Frame>,
            history: bool,
        ) -> CaptureResult<Frame> {
            let mut frame = reuse.unwrap_or_else(Frame::empty);
            frame.ensure_rgba_capacity(4, 4)?;
            self.write(
                &mut frame,
                CaptureBlitRegion {
                    src_x: 0,
                    src_y: 0,
                    width: 4,
                    height: 4,
                    dst_x: 0,
                    dst_y: 0,
                },
                history,
            )?;
            Ok(frame)
        }
        fn capture_region_into(
            &mut self,
            blit: CaptureBlitRegion,
            destination: &mut Frame,
            history: bool,
        ) -> CaptureResult<Option<CaptureSampleMetadata>> {
            self.write(destination, blit, history)
        }
        fn capture_desktop_region_into(
            &mut self,
            _x: i32,
            _y: i32,
            width: u32,
            height: u32,
            destination: &mut Frame,
            history: bool,
        ) -> CaptureResult<Option<CaptureSampleMetadata>> {
            self.write(
                destination,
                CaptureBlitRegion {
                    src_x: 0,
                    src_y: 0,
                    width,
                    height,
                    dst_x: 0,
                    dst_y: 0,
                },
                history,
            )
        }
    }

    #[test]
    fn continuous_fallback_invalidates_partial_pixels_for_every_capture_path() {
        for path in 0..3 {
            for snapshot in [false, true] {
                let history = Arc::new(Mutex::new(Vec::new()));
                let pointers = Arc::new(Mutex::new(Vec::new()));
                let state = Arc::new(Mutex::new(CandidateState::default()));
                let mut auto = scripted_auto(&[
                    (CaptureBackendKind::DxgiDuplication, state.clone()),
                    (CaptureBackendKind::WindowsGraphicsCapture, state),
                ]);
                auto.capture_mode = if snapshot {
                    CaptureMode::Snapshot
                } else {
                    CaptureMode::Continuous
                };
                for (index, candidate) in auto.candidates.iter_mut().enumerate() {
                    candidate.capturer = Some(Box::new(PartialWriteCapturer {
                        fail: index == 0,
                        history: history.clone(),
                        pointers: pointers.clone(),
                    }));
                }
                let mut destination = Frame::from_rgba8(4, 4, vec![7; 64]).unwrap();
                destination.metadata.sequence = 12;
                if path == 0 {
                    destination = auto.capture_frame(Some(destination), true).unwrap();
                } else if path == 1 {
                    auto.capture_region(
                        CaptureBlitRegion {
                            src_x: 2,
                            src_y: 3,
                            width: 2,
                            height: 2,
                            dst_x: 1,
                            dst_y: 1,
                        },
                        &mut destination,
                        true,
                    )
                    .unwrap();
                } else {
                    auto.capture_desktop_region(-10, 20, 2, 2, &mut destination, true)
                        .unwrap();
                }
                assert_eq!(*history.lock().unwrap(), vec![true, snapshot]);
                for y in 0..4 {
                    for x in 0..4 {
                        let selected = path == 0
                            || (path == 1 && (1..3).contains(&x) && (1..3).contains(&y))
                            || (path == 2 && x < 2 && y < 2);
                        let expected = if selected && !snapshot { 42 } else { 7 };
                        assert_eq!(
                            &destination.as_bytes()[(y * 4 + x) * 4..(y * 4 + x + 1) * 4],
                            &[expected; 4]
                        );
                    }
                }
                if path != 0 {
                    assert_eq!(destination.metadata.sequence, 12);
                }
                // The borrowed region succeeds in place, without copy-on-write.
                if !snapshot && path != 0 {
                    let pointers = pointers.lock().unwrap();
                    assert_eq!(pointers[0], pointers[1]);
                }
            }
        }
    }

    #[test]
    fn continuous_failure_never_publishes_candidate_metadata() {
        let state = Arc::new(Mutex::new(CandidateState::default()));
        let mut auto = scripted_auto(&[(CaptureBackendKind::DxgiDuplication, state)]);
        auto.capture_mode = CaptureMode::Continuous;
        auto.candidates[0].capturer = Some(Box::new(PartialWriteCapturer {
            fail: true,
            history: Default::default(),
            pointers: Default::default(),
        }));
        let mut destination = Frame::from_rgba8(4, 4, vec![7; 64]).unwrap();
        destination.metadata.sequence = 12;
        assert!(
            auto.capture_region(
                CaptureBlitRegion {
                    src_x: 0,
                    src_y: 0,
                    width: 2,
                    height: 2,
                    dst_x: 1,
                    dst_y: 1
                },
                &mut destination,
                true
            )
            .is_err()
        );
        assert_eq!(destination.metadata.sequence, 12);
        assert_eq!(&destination.as_bytes()[0..4], &[7; 4]);
        assert!(auto.selected.is_none());
    }
}
