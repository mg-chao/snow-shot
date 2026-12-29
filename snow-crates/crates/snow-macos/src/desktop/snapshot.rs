//! One-shot acquisition. Only a verified whole-display filter can survive
//! multiple requests. Independent window filters are single-use.
use super::*;
use crate::capture::SnapshotFilter;

mod dispatch;
pub use dispatch::{DesktopSnapshotContext, DisplayFilterWarmup};

#[derive(Default)]
pub(super) enum SnapshotCache {
    #[default]
    Uncached,
    Display(DisplaySnapshotCache),
    Window {
        filter: SnapshotFilter,
        inspected_at: Instant,
    },
}

impl SnapshotCache {
    pub(super) fn prepare(prepared: &mut PreparedDesktop) -> Self {
        let config = &prepared.config;
        let layout = &mut prepared.layout;
        if prepared.startup.is_some() || config.persistent_window {
            return Self::Uncached;
        }
        if complete_display_snapshot(config, &layout.plan).is_some() {
            return Self::Display(DisplaySnapshotCache { entry: None });
        }
        if let Some(source) = layout.window.take() {
            return Self::Window {
                filter: source.filter,
                inspected_at: prepared.inspected_at,
            };
        }
        Self::Uncached
    }

    pub(super) fn discard_window(&mut self) {
        if matches!(self, Self::Window { .. }) {
            *self = Self::Uncached;
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
struct DisplaySnapshotKey {
    display_id: u32,
    topology: u64,
}

pub(super) struct DisplaySnapshotCache<F = SnapshotFilter> {
    entry: Option<(DisplaySnapshotKey, F)>,
}

impl<F> DisplaySnapshotCache<F> {
    fn capture<T>(
        &mut self,
        key: DisplaySnapshotKey,
        ready: impl FnOnce() -> Option<F>,
        mut capture: impl FnMut(&F) -> MacResult<T>,
        prepare: impl FnOnce() -> MacResult<F>,
    ) -> MacResult<T> {
        let verified = self.entry.take().filter(|(cached, _)| *cached == key);
        let was_verified = verified.is_some();
        if let Some(filter) = verified.map(|(_, filter)| filter).or_else(ready) {
            match capture(&filter) {
                // The display may be retired before its layout callback arrives.
                Err(MacError::Inactive | MacError::TargetUnavailable) => {}
                Ok(frame) => {
                    self.entry = Some((key, filter));
                    return Ok(frame);
                }
                Err(error) => {
                    // A request interrupted before acquisition cannot verify an
                    // idle filter. A previously successful filter is still usable.
                    if was_verified
                        && matches!(error, MacError::Canceled | MacError::PermissionDenied)
                    {
                        self.entry = Some((key, filter));
                    }
                    return Err(error);
                }
            }
        }

        // Only one fresh lookup, even when a speculative filter was rejected.
        let filter = prepare()?;
        let frame = capture(&filter)?;
        self.entry = Some((key, filter));
        Ok(frame)
    }
}

/// Keep the native monitor contract independent of the filter cache. This
/// covers captures with exclusions as well as prepared and cold displays.
fn capture_source(
    config: &DesktopConfig,
    mut options: CaptureConfig,
    acquire: impl FnOnce(&CaptureConfig) -> MacResult<NativeFrame>,
) -> MacResult<NativeFrame> {
    // Let ScreenCaptureKit derive the native size from the filter. Sending the
    // planned size as a resize request could conceal a change before delivery.
    let expected = if config.output.is_none()
        && matches!(
            config.target,
            DesktopTarget::Display(_) | DesktopTarget::PrimaryDisplay
        ) {
        options.output.take()
    } else {
        None
    };
    let frame = acquire(&options)?;
    if expected.is_some_and(|size| frame.image.size() != size) {
        return Err(MacError::DisplayChanged);
    }
    Ok(frame)
}

fn complete_display_snapshot(config: &DesktopConfig, plan: &Plan) -> Option<u32> {
    if !matches!(
        config.target,
        DesktopTarget::Display(_) | DesktopTarget::PrimaryDisplay
    ) || config.window_scope() != WindowScope::OnScreen
    {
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

impl DesktopSession {
    /// Pass the shared dispatch when acquiring a desktop. Direct targets own
    /// their deadline and look up fresh content only if the filter is missing.
    pub fn snapshot(
        &mut self,
        request: Option<&DesktopSnapshotContext>,
    ) -> MacResult<DesktopFrame> {
        let deadline = match request {
            Some(request) => request.deadline,
            None => Deadline::new(self.config.timeout)?,
        };
        self.run_snapshot(|session| session.snapshot_inner(deadline, request))
    }

    /// A stream error describes a producer that can no longer deliver frames.
    /// A one-shot failure belongs only to this request, even when the worker
    /// keeps its valid geometry and display filter for the next screenshot.
    fn run_snapshot<T>(&mut self, capture: impl FnOnce(&mut Self) -> MacResult<T>) -> MacResult<T> {
        let result = if self.config.cancellation.is_canceled() {
            Err(MacError::Canceled)
        } else if let Some(error) = &self.stream_failure {
            Err(error.clone())
        } else {
            capture(self)
        };
        if result.is_err() {
            self.release_capture_access();
            self.pending_content = None;
        }
        result
    }

    fn snapshot_inner(
        &mut self,
        deadline: Deadline,
        request: Option<&DesktopSnapshotContext>,
    ) -> MacResult<DesktopFrame> {
        deadline.remaining()?;
        self.refresh(deadline)?;
        self.capture_snapshot_sources(deadline, request)?;
        if topology()? != self.topology {
            return Err(MacError::DisplayChanged);
        }
        let result = self.compose()?;
        if self.config.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        deadline.remaining()?;
        Ok(result)
    }

    fn capture_snapshot_sources(
        &mut self,
        deadline: Deadline,
        request: Option<&DesktopSnapshotContext>,
    ) -> MacResult<()> {
        if let SnapshotCache::Display(cache) = &mut self.snapshots
            && let Some(display_id) = complete_display_snapshot(&self.config, &self.plan)
        {
            let pending = &mut self.pending_content;
            let config = &self.config;
            let key = DisplaySnapshotKey {
                display_id,
                topology: self.topology,
            };
            let frame = cache.capture(
                key,
                || request.and_then(|request| request.take_filter(key)),
                |filter| {
                    capture_source(config, self.plan.capture_config(config, 0), |options| {
                        filter.capture(options, deadline)
                    })
                },
                || {
                    let content = filter_content(pending, config, deadline, request)?;
                    SnapshotFilter::for_display(&content, display_id)
                },
            )?;
            self.latest[0] = Some(frame);
            return Ok(());
        }
        // refresh() just verified the window against the plan, discarding
        // this filter if the target had to be rediscovered.
        if let SnapshotCache::Window {
            filter,
            inspected_at,
        } = std::mem::take(&mut self.snapshots)
            && inspected_at.elapsed() < WINDOW_REINSPECTION_INTERVAL
        {
            match filter.capture(&self.capture_config(0), deadline) {
                Ok(frame) => {
                    self.latest[0] = Some(frame);
                    return Ok(());
                }
                // A rejected prepared filter can fall back within this deadline.
                Err(MacError::Inactive | MacError::TargetUnavailable) => {}
                Err(error) => return Err(error),
            }
        }
        let content = filter_content(&mut self.pending_content, &self.config, deadline, request)?;
        for i in 0..self.plan.sources.len() {
            self.latest[i] = Some(capture_source(
                &self.config,
                self.capture_config(i),
                |options| crate::capture::screenshot_with(options, &content, deadline),
            )?);
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::super::tests::{display, session_for_plan};
    use super::*;

    fn native_frame(size: PixelSize) -> NativeFrame {
        let mut producer = Compositor::new(size, PixelFormat::Bgra8, 2).unwrap();
        NativeFrame::test_frame(
            producer.compose(&[], true).unwrap(),
            MediaTime {
                value: 1,
                timescale: 1000,
                domain: snow_media::time::ClockDomain::MacHostTime,
                epoch: 0,
            },
        )
    }

    #[test]
    fn native_display_mismatch_is_rejected_before_composition_even_with_exclusions() {
        let display = display(1, 0.0, 200.0, 1.0);
        let rotated = PixelSize::new(100, 200).unwrap();
        for target in [
            DesktopTarget::PrimaryDisplay,
            DesktopTarget::Display(DisplayId(1)),
        ] {
            let mut config = DesktopConfig::new(target);
            let plan = Layout::for_display(&config, &display).unwrap().plan;
            for excluded in [false, true] {
                if excluded {
                    config.excluded_windows.push(42);
                }
                let source = |size| {
                    capture_source(&config, plan.capture_config(&config, 0), |options| {
                        assert_eq!(options.output, None);
                        assert_eq!(options.excluded_windows, config.excluded_windows);
                        Ok(native_frame(size))
                    })
                };
                assert!(matches!(source(rotated), Err(MacError::DisplayChanged)));
                assert_eq!(source(display.pixels).unwrap().image.size(), display.pixels);
            }
        }
    }

    #[test]
    fn explicit_display_outputs_and_region_layers_keep_their_planned_scaling() {
        let display = display(1, 0.0, 200.0, 2.0);
        let size = PixelSize::new(80, 40).unwrap();
        let mut config = DesktopConfig::new(DesktopTarget::Display(DisplayId(1)));
        config.output = Some(size);
        let plan = Layout::for_display(&config, &display).unwrap().plan;
        let check = |config: &DesktopConfig, plan: Plan| {
            capture_source(config, plan.capture_config(config, 0), |options| {
                assert_eq!(options.output, Some(plan.transform.output));
                Ok(native_frame(plan.transform.output))
            })
            .unwrap();
        };
        check(&config, plan);
        config.target = DesktopTarget::Region(display.bounds);
        config.output = None;
        check(
            &config,
            region_plan(display.bounds, &[display], None).unwrap(),
        );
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
    fn failed_snapshot_releases_access_and_a_new_request_can_use_the_same_plan() {
        let display = display(1, 0.0, 100.0, 2.0);
        let config = DesktopConfig::new(DesktopTarget::Display(DisplayId(1)));
        let mut session = session_for_plan(Layout::for_display(&config, &display).unwrap().plan);
        let initial = session.transform();
        let attempt: MacResult<()> = session.run_snapshot(|_| Err(MacError::TargetUnavailable));
        assert!(matches!(attempt, Err(MacError::TargetUnavailable)));
        session.release_capture_access();
        session.set_cancellation(Default::default());
        assert_eq!(
            session.run_snapshot(|s| Ok(s.transform())).unwrap(),
            initial
        );
        assert_eq!(session.active_sources(), 0);

        session.config.cancellation.cancel();
        let canceled =
            session.run_snapshot::<()>(|_| panic!("canceled screenshot acquired pixels"));
        assert!(matches!(canceled, Err(MacError::Canceled)));
        session.set_cancellation(Default::default());
        assert!(session.run_snapshot(|_| Ok(())).is_ok());
    }

    #[test]
    fn idle_filter_is_used_once_and_rejection_falls_back_to_request_discovery() {
        let key = DisplaySnapshotKey {
            display_id: 9,
            topology: 3,
        };
        let mut cache = DisplaySnapshotCache { entry: None };
        let frame = cache
            .capture(
                key,
                || Some(1),
                |filter| match *filter {
                    1 => Err(MacError::TargetUnavailable),
                    n => Ok(n),
                },
                || Ok(2),
            )
            .unwrap();
        assert_eq!(frame, 2);
        assert_eq!(
            cache
                .capture(
                    key,
                    || panic!("a proven filter outranks speculative work"),
                    |v| Ok(*v),
                    || panic!("warm capture looked up windows"),
                )
                .unwrap(),
            2
        );
    }

    #[test]
    fn failed_idle_filter_is_not_reused_by_the_next_request() {
        let key = DisplaySnapshotKey {
            display_id: 1,
            topology: 1,
        };
        for failure in [
            MacError::Native {
                domain: "SCStreamErrorDomain".into(),
                code: -3812,
                message: "invalid parameter".into(),
            },
            MacError::DisplayChanged,
            MacError::Timeout,
            MacError::Canceled,
            MacError::PermissionDenied,
        ] {
            let mut cache = DisplaySnapshotCache { entry: None };
            let result = cache.capture::<()>(
                key,
                || Some(1),
                |filter| {
                    assert_eq!(*filter, 1);
                    Err(failure.clone())
                },
                || panic!("a terminal error must not trigger a retry"),
            );
            assert!(result.is_err());
            let next = cache.capture(key, || None, |v| Ok(*v), || Ok(2));
            assert_eq!(next.unwrap(), 2);
        }
    }

    #[test]
    fn snapshot_filter_is_reused_until_the_display_or_topology_changes() {
        let initial = DisplaySnapshotKey {
            display_id: 1,
            topology: 1,
        };
        let mut cache = DisplaySnapshotCache { entry: None };
        for ready in [Some(10), None] {
            let frame = cache
                .capture(
                    initial,
                    || ready,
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
                .capture(key, || None, |filter| Ok(*filter), || Ok(expected))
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
                || None,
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
                cache
                    .capture(key, || None, |filter| Ok(*filter), || Ok(30))
                    .unwrap(),
                30
            );
            assert_eq!(
                cache
                    .capture(
                        key,
                        || None,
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
                || None,
                |_| Err(error.clone()),
                || panic!("permission and cancellation do not trigger rediscovery"),
            );
            assert_eq!(
                std::mem::discriminant(&result.unwrap_err()),
                std::mem::discriminant(&error)
            );
        }
    }
}
