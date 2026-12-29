use crate::backend::{CaptureBackend, CaptureBackendKind, MonitorCapturer, PendingFrame};
use crate::error::{CaptureError, CaptureResult};
use crate::frame::{CapturePixelFormat, Frame};
use crate::region::{MonitorGeometry, MonitorLayout};
use crate::{
    CaptureOptions, CaptureTarget, CaptureTargetInfo, CaptureWorkload, MonitorId, WindowId,
};
use snow_macos::{
    MacError,
    desktop::{
        DesktopConfig, DesktopEvent, DesktopSession, DesktopTarget, DisplayId as MacDisplayId,
        WindowId as MacWindowId,
    },
};
use snow_media::{
    CursorMode,
    geometry::{DesktopRect, DesktopSpace, DesktopTransform},
};
use std::time::Duration;
pub(crate) struct MacBackend;
pub(crate) fn map_error(error: MacError) -> CaptureError {
    match error {
        MacError::PermissionDenied | MacError::MicrophonePermissionDenied => {
            CaptureError::PermissionDenied
        }
        MacError::TargetUnavailable => CaptureError::MonitorLost,
        MacError::DisplayChanged => CaptureError::DisplayChanged,
        MacError::Timeout | MacError::Inactive => CaptureError::Timeout,
        MacError::StartupTimeout => CaptureError::FirstFrameTimeout,
        MacError::Canceled => CaptureError::Canceled,
        MacError::UnsupportedOs | MacError::Unsupported(_) => {
            CaptureError::BackendUnavailable(error.to_string())
        }
        MacError::InvalidConfig(message) => CaptureError::InvalidConfig(message),
        other => CaptureError::platform(anyhow::anyhow!(other)),
    }
}
pub(crate) fn layout(selected: Option<&[MonitorId]>) -> CaptureResult<MonitorLayout> {
    let displays = crate::native::enumerate_displays()?;
    let monitors: Vec<_> = displays
        .into_iter()
        .filter(|d| {
            selected.is_none_or(|ids| ids.iter().any(|id| id.raw_handle() == d.id as isize))
        })
        .map(|d| MonitorGeometry {
            x: d.bounds.x.round() as i32,
            y: d.bounds.y.round() as i32,
            width: d.bounds.width.round() as u32,
            height: d.bounds.height.round() as u32,
            monitor: MonitorId::from_display(d),
        })
        .collect();
    let left = monitors
        .iter()
        .map(|m| i64::from(m.x))
        .min()
        .ok_or(CaptureError::NoPrimaryMonitor)?;
    let top = monitors
        .iter()
        .map(|m| i64::from(m.y))
        .min()
        .ok_or(CaptureError::NoPrimaryMonitor)?;
    let right = monitors
        .iter()
        .map(|m| i64::from(m.x) + i64::from(m.width))
        .max()
        .unwrap();
    let bottom = monitors
        .iter()
        .map(|m| i64::from(m.y) + i64::from(m.height))
        .max()
        .unwrap();
    Ok(MonitorLayout {
        monitors,
        virtual_left: left as i32,
        virtual_top: top as i32,
        virtual_width: u32::try_from(right - left).map_err(|_| CaptureError::BufferOverflow)?,
        virtual_height: u32::try_from(bottom - top).map_err(|_| CaptureError::BufferOverflow)?,
    })
}
impl CaptureBackend for MacBackend {
    fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>> {
        Ok(crate::native::enumerate_displays()?
            .into_iter()
            .map(MonitorId::from_display)
            .collect())
    }
    fn primary_monitor(&self) -> CaptureResult<MonitorId> {
        crate::native::enumerate_displays()?
            .into_iter()
            .find(|d| d.primary)
            .map(MonitorId::from_display)
            .ok_or(CaptureError::NoPrimaryMonitor)
    }
    fn monitor_layout(&self) -> CaptureResult<MonitorLayout> {
        layout(None)
    }
    fn inspect_window(&self, window: &WindowId) -> CaptureResult<CaptureTargetInfo> {
        target_info(&CaptureTarget::Window(*window))
    }
    fn inspect_target(&self, target: &CaptureTarget) -> CaptureResult<Option<CaptureTargetInfo>> {
        Ok(Some(target_info(target)?))
    }
    fn create_target_capturer(
        &self,
        target: &CaptureTarget,
        options: CaptureOptions,
    ) -> CaptureResult<Option<Box<dyn MonitorCapturer>>> {
        Ok(Some(Box::new(MacCapturer::new(target.clone(), options)?)))
    }
    fn create_monitor_capturer(
        &self,
        monitor: &MonitorId,
    ) -> CaptureResult<Box<dyn MonitorCapturer>> {
        Ok(Box::new(MacCapturer::new(
            CaptureTarget::Monitor(monitor.clone()),
            CaptureOptions::default(),
        )?))
    }
    fn create_window_capturer(&self, window: &WindowId) -> CaptureResult<Box<dyn MonitorCapturer>> {
        Ok(Box::new(MacCapturer::new(
            CaptureTarget::Window(*window),
            CaptureOptions::default(),
        )?))
    }
}
fn native_config(target: &CaptureTarget, options: &CaptureOptions) -> CaptureResult<DesktopConfig> {
    if options.excluded_windows.len() > crate::exclusions::MAX_EXCLUSIONS
        || options.excluded_processes.len() > crate::exclusions::MAX_EXCLUSIONS
    {
        return Err(CaptureError::InvalidConfig(
            "capture exclusions exceed 4096 entries".into(),
        ));
    }
    if matches!(target, CaptureTarget::Window(_))
        && (!options.excluded_windows.is_empty() || !options.excluded_processes.is_empty())
    {
        return Err(CaptureError::InvalidConfig(
            "window capture does not support exclusion filters".into(),
        ));
    }
    let native_id = |id| {
        u32::try_from(id)
            .map_err(|_| CaptureError::InvalidConfig("invalid macOS target identifier".into()))
    };
    let mut config = DesktopConfig::new(match target {
        CaptureTarget::PrimaryMonitor => DesktopTarget::PrimaryDisplay,
        CaptureTarget::Monitor(id) => {
            DesktopTarget::Display(MacDisplayId(native_id(id.raw_handle())?))
        }
        CaptureTarget::Window(id) => DesktopTarget::Window(MacWindowId(id.macos_id()?)),
        CaptureTarget::Region(region) => DesktopTarget::Region(DesktopRect {
            space: DesktopSpace::Points,
            x: f64::from(region.x),
            y: f64::from(region.y),
            width: f64::from(region.width),
            height: f64::from(region.height),
        }),
    });
    config.excluded_windows = options.excluded_windows.iter().copied().collect();
    config.excluded_processes = options.excluded_processes.iter().copied().collect();
    if let Some(fps) = options.live_window_fps {
        if !matches!(target, CaptureTarget::Window(_)) || !(1..=30).contains(&fps) {
            return Err(CaptureError::InvalidConfig(
                "live window capture requires a window and a frame rate of 1..=30".into(),
            ));
        }
        config.persistent_window = true;
        config.fps = fps;
        config.cursor = CursorMode::Hidden;
    }
    config.excluded_windows.sort_unstable();
    config.excluded_windows.dedup();
    config.excluded_processes.sort_unstable();
    config.excluded_processes.dedup();
    Ok(config)
}
fn target_info(target: &CaptureTarget) -> CaptureResult<CaptureTargetInfo> {
    let transform =
        snow_macos::desktop::inspect(&native_config(target, &CaptureOptions::default())?)
            .map_err(map_error)?;
    Ok(transform_info(transform))
}
fn transform_info(transform: DesktopTransform) -> CaptureTargetInfo {
    CaptureTargetInfo {
        origin_x: transform.source.x.round() as i32,
        origin_y: transform.source.y.round() as i32,
        width: transform.output.width,
        height: transform.output.height,
    }
}
struct MacCapturer {
    session: DesktopSession,
    options: CaptureOptions,
    transform: DesktopTransform,
    cached_frame: Option<Frame>,
}
impl MacCapturer {
    fn new(target: CaptureTarget, options: CaptureOptions) -> CaptureResult<Self> {
        if !matches!(
            options.backend_tuning,
            crate::tuning::BackendTuning::Default
        ) {
            return Err(CaptureError::BackendUnavailable(
                "Windows capture tuning is unavailable on macOS".into(),
            ));
        }
        let config = native_config(&target, &options)?;
        let session = if options.workload == CaptureWorkload::Snapshot {
            let display = match &target {
                CaptureTarget::Monitor(monitor) => monitor.macos_display(),
                _ => None,
            };
            DesktopSession::new_for_snapshots(config, display)
        } else {
            DesktopSession::new(config)
        }
        .map_err(map_error)?;
        let transform = session.transform();
        Ok(Self {
            session,
            options,
            transform,
            cached_frame: None,
        })
    }
}
impl MonitorCapturer for MacCapturer {
    fn retained_target_info(&self) -> Option<CaptureTargetInfo> {
        let reusable = match self.options.workload {
            CaptureWorkload::Snapshot => self.session.has_current_display_plan(),
            CaptureWorkload::Continuous => {
                matches!(self.session.config().target, DesktopTarget::Region(_))
                    || self.session.config().persistent_window
            }
        };
        reusable.then(|| transform_info(self.session.transform()))
    }
    fn set_cancellation(&mut self, token: snow_core::cancellation::CancellationToken) {
        self.session.set_cancellation(token);
    }
    fn set_target_fps(&mut self, fps: u32) -> CaptureResult<()> {
        // ScreenCaptureKit accepts 1..=240; an uncapped stream uses that ceiling.
        let maximum = if self.options.live_window_fps.is_some() {
            30
        } else {
            240
        };
        self.session
            .set_fps(if fps == 0 { maximum } else { fps.min(maximum) })
            .map_err(map_error)
    }
    fn set_cursor_visible(&mut self, visible: bool) -> CaptureResult<()> {
        self.session
            .set_cursor(if visible {
                CursorMode::Embedded
            } else {
                CursorMode::Hidden
            })
            .map_err(map_error)
    }
    fn backend_kind(&self) -> CaptureBackendKind {
        CaptureBackendKind::ScreenCaptureKit
    }
    fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
        self.capture_pending(reuse, None)?.into_frame()
    }
    fn capture_pending(
        &mut self,
        reuse: Option<Frame>,
        desktop: Option<&snow_macos::desktop::DesktopSnapshotContext>,
    ) -> CaptureResult<PendingFrame> {
        let (native, startup) = if self.options.workload == CaptureWorkload::Continuous {
            loop {
                let (event, startup) = self
                    .session
                    .next_cpu_event(Duration::from_millis(20))
                    .map_err(map_error)?;
                match event {
                    DesktopEvent::Frame(frame) => break (frame, startup),
                    DesktopEvent::Configuration { transform, .. } => {
                        if self.transform != transform {
                            self.transform = transform;
                            if !self.session.config().persistent_window {
                                return Err(CaptureError::ResolutionChanged(
                                    transform.output.width,
                                    transform.output.height,
                                ));
                            }
                        }
                    }
                }
            }
        } else {
            (self.session.snapshot(desktop).map_err(map_error)?, None)
        };
        let swap = self.options.output_pixel_format == CapturePixelFormat::Rgba8;
        let size = native.image.size();
        let mut frame;
        if let Some(cached) = take_duplicate_frame(
            &mut self.cached_frame,
            native.duplicate,
            native.generation,
            size,
        ) {
            // Only metadata changes for a new observation of unchanged pixels.
            // Frame clones share immutable storage and detach on future writes.
            frame = cached;
        } else {
            let pixels = if !swap && self.options.workload == CaptureWorkload::Snapshot {
                // The result owns the snapshot. Release the session's copy of
                // its lease before attempting to map the immutable native pixels.
                self.session.release_capture_access();
                native.image.try_into_mapped_bgra()
            } else {
                Err(native.image)
            };
            frame = match pixels {
                Ok(mapped) => Frame::from_mapped_bgra(size.width, size.height, mapped)?,
                Err(image) => {
                    let mut frame = reuse.unwrap_or_else(Frame::empty);
                    frame.prepare_for_overwrite(
                        size.width,
                        size.height,
                        self.options.output_pixel_format,
                    )?;
                    match image.copy_packed(frame.as_mut_bytes(), swap) {
                        Ok(()) => {}
                        Err(snow_media::macos::PixelBufferError::Conversion(_)) => {
                            let cpu = image
                                .to_cpu()
                                .map_err(|error| CaptureError::platform(anyhow::anyhow!(error)))?;
                            copy_cpu_pixels(&cpu, &mut frame)?;
                            if swap {
                                snow_media::convert::swap_red_blue(frame.as_mut_bytes());
                            }
                        }
                        Err(error) => return Err(CaptureError::platform(anyhow::anyhow!(error))),
                    }
                    frame
                }
            };
        }
        frame.metadata = Default::default();
        if let Some(time) = native.source_times.iter().max_by(|a, b| {
            (i128::from(a.value) * i128::from(b.timescale))
                .cmp(&(i128::from(b.value) * i128::from(a.timescale)))
        }) {
            frame.metadata.set_timing_with_format(
                Some(native.acquired_at),
                Some(time.value),
                snow_core::timestamp::TickFormat::Rational {
                    timescale: time.timescale,
                    domain: time.domain,
                    epoch: time.epoch,
                },
            );
        }
        frame.metadata.source_times = native.source_times;
        frame.metadata.configuration_generation = native.generation;
        frame.metadata.capture_transform = Some(native.transform);
        frame.metadata.follow_sample = native.follow_sample;
        frame.metadata.backend_kind = CaptureBackendKind::ScreenCaptureKit;
        frame.metadata.is_duplicate = native.duplicate;
        self.cached_frame = native.duplicate.then(|| frame.clone());
        Ok(PendingFrame { frame, startup })
    }
    fn release_capture_access(&mut self) {
        self.session.release_capture_access();
        self.cached_frame = None;
    }
    fn capture_access_active(&self) -> bool {
        self.session.active_sources() != 0
    }
}

fn take_duplicate_frame(
    cache: &mut Option<Frame>,
    duplicate: bool,
    generation: u64,
    size: snow_media::geometry::PixelSize,
) -> Option<Frame> {
    cache.take().filter(|frame| {
        duplicate
            && frame.metadata.configuration_generation == generation
            && frame.width() == size.width
            && frame.height() == size.height
    })
}

fn copy_cpu_pixels(cpu: &snow_media::CpuFrame, frame: &mut Frame) -> CaptureResult<()> {
    let [plane] = cpu.planes.as_slice() else {
        return Err(CaptureError::BufferOverflow);
    };
    let row_bytes = (frame.width() as usize)
        .checked_mul(4)
        .ok_or(CaptureError::BufferOverflow)?;
    if plane.width != frame.width() as usize
        || plane.row_bytes != row_bytes
        || plane.height != frame.height() as usize
        || plane.stride < row_bytes
        || cpu.plane_bytes(0).is_none()
    {
        return Err(CaptureError::BufferOverflow);
    }
    for (row, destination) in frame.as_mut_bytes().chunks_exact_mut(row_bytes).enumerate() {
        let offset = plane.offset + row * plane.stride;
        destination.copy_from_slice(&cpu.bytes[offset..offset + row_bytes]);
    }
    Ok(())
}

#[cfg(test)]
mod tuning_tests {
    use super::*;

    #[test]
    fn display_changes_require_a_new_layout_without_backend_fallback() {
        let error = map_error(MacError::DisplayChanged);
        assert!(matches!(error, CaptureError::DisplayChanged));
        assert!(error.is_retryable());
        assert!(error.requires_worker_reset());
        assert!(!error.allows_backend_fallback());
    }

    #[test]
    fn only_poll_timeouts_and_temporary_inactivity_are_retryable() {
        assert!(map_error(MacError::Timeout).is_retryable());
        assert!(map_error(MacError::Inactive).is_retryable());
        assert!(!map_error(MacError::StreamStopped).is_retryable());
        let timeout = map_error(MacError::StartupTimeout);
        assert!(!timeout.is_retryable());
        assert_eq!(
            timeout.first_frame_timeout_kind(),
            Some(crate::error::FirstFrameTimeoutKind::Exhausted)
        );
    }

    #[test]
    fn live_window_native_config_is_opt_in_and_retains_native_dimensions() {
        let target = CaptureTarget::Window(WindowId::from_macos_id(42));
        let ordinary = native_config(&target, &CaptureOptions::default()).unwrap();
        assert!(!ordinary.persistent_window);
        let config = native_config(
            &target,
            &CaptureOptions {
                workload: CaptureWorkload::Continuous,
                live_window_fps: Some(30),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(config.persistent_window);
        assert_eq!(config.fps, 30);
        assert_eq!(config.cursor, CursorMode::Hidden);
        assert!(config.output.is_none());
        assert!(
            native_config(
                &CaptureTarget::PrimaryMonitor,
                &CaptureOptions {
                    live_window_fps: Some(30),
                    ..Default::default()
                }
            )
            .is_err()
        );
    }
    #[test]
    fn duplicate_frames_share_pixels_without_sharing_observation_metadata() {
        let mut frame = Frame::from_bgra8(2, 2, (1..=16).collect()).unwrap();
        frame.metadata.configuration_generation = 7;
        frame.metadata.sequence = 10;
        let previous = frame.clone();
        let pointer = frame.as_bytes().as_ptr();
        let size = snow_media::geometry::PixelSize::new(2, 2).unwrap();
        let mut cache = Some(frame);
        let mut duplicate = take_duplicate_frame(&mut cache, true, 7, size).unwrap();
        assert_eq!(duplicate.as_bytes().as_ptr(), pointer);
        assert_eq!(duplicate.as_bytes(), previous.as_bytes());
        duplicate.metadata.sequence = 11;
        assert_eq!(previous.metadata.sequence, 10);
        duplicate
            .prepare_for_overwrite(2, 2, CapturePixelFormat::Bgra8)
            .unwrap();
        duplicate.as_mut_bytes().fill(99);
        assert_ne!(duplicate.as_bytes().as_ptr(), pointer);
        assert_eq!(previous.as_bytes(), &(1..=16).collect::<Vec<_>>());
        for (unchanged, generation, width) in [(false, 7, 2), (true, 8, 2), (true, 7, 3)] {
            let mut cache = Some(previous.clone());
            assert!(
                take_duplicate_frame(
                    &mut cache,
                    unchanged,
                    generation,
                    snow_media::geometry::PixelSize::new(width, 2).unwrap(),
                )
                .is_none()
            );
            assert!(cache.is_none());
        }
    }

    #[test]
    fn padded_cpu_frame_is_copied_without_padding_and_bad_layouts_are_rejected() {
        let mut cpu = snow_media::CpuFrame {
            size: snow_media::geometry::PixelSize::new(1, 2).unwrap(),
            format: snow_media::PixelFormat::Bgra8,
            color: snow_media::ColorDescription::SRGB,
            planes: vec![snow_media::PlaneLayout {
                offset: 1,
                width: 1,
                height: 2,
                stride: 5,
                row_bytes: 4,
            }],
            bytes: std::sync::Arc::new([99, 10, 20, 30, 40, 98, 50, 60, 70, 80].into()),
        };
        let mut frame = Frame::from_rgba8(1, 2, vec![0; 8]).unwrap();
        let previous = frame.clone();
        frame
            .prepare_for_overwrite(1, 2, CapturePixelFormat::Bgra8)
            .unwrap();
        copy_cpu_pixels(&cpu, &mut frame).unwrap();
        assert_eq!(frame.as_bytes(), &[10, 20, 30, 40, 50, 60, 70, 80]);
        assert_eq!(previous.as_bytes(), &[0; 8]);
        cpu.planes[0].offset = 2;
        assert!(matches!(
            copy_cpu_pixels(&cpu, &mut frame),
            Err(CaptureError::BufferOverflow)
        ));
        cpu.planes[0].offset = usize::MAX;
        assert!(copy_cpu_pixels(&cpu, &mut frame).is_err());
        cpu.planes[0].offset = 1;
        cpu.planes[0].stride = 3;
        assert!(copy_cpu_pixels(&cpu, &mut frame).is_err());
    }
    #[test]
    fn snapshot_and_continuous_filters_reach_native_configs() {
        for workload in [CaptureWorkload::Snapshot, CaptureWorkload::Continuous] {
            let options = CaptureOptions {
                workload,
                excluded_windows: vec![9, 7, 9].into(),
                excluded_processes: vec![5, 3, 5].into(),
                ..Default::default()
            };
            for target in [
                CaptureTarget::PrimaryMonitor,
                CaptureTarget::Region(crate::CaptureRegion::new(0, 0, 64, 64).unwrap()),
            ] {
                let config = native_config(&target, &options).unwrap();
                assert_eq!(config.excluded_windows, [7, 9]);
                assert_eq!(config.excluded_processes, [3, 5]);
            }
            assert!(
                native_config(
                    &CaptureTarget::Window(WindowId::from_macos_id(42)),
                    &options
                )
                .is_err()
            );
        }
        let options = CaptureOptions {
            excluded_windows: vec![1; 4097].into(),
            ..Default::default()
        };
        assert!(native_config(&CaptureTarget::PrimaryMonitor, &options).is_err());
    }
    #[test]
    fn explicit_windows_tuning_fails_before_native_acquisition() {
        let result = MacCapturer::new(
            CaptureTarget::PrimaryMonitor,
            CaptureOptions {
                backend_tuning: crate::tuning::BackendTuning::Windows(Default::default()),
                ..Default::default()
            },
        );
        assert!(matches!(result, Err(CaptureError::BackendUnavailable(_))));
    }
}
