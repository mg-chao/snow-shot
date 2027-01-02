//! One active full-display producer and one preparing/retiring producer. Native
//! discovery, startup, first-frame readiness and teardown never block encoding.
use super::*;
use crossbeam_channel::{Receiver, TryRecvError};
use snow_media::follow_mouse::{FollowMouseMotion, FollowSample, FollowViewport};

pub(super) struct Prepared {
    pub display: DisplayInfo,
    pub stream: VideoStream,
    pub frame: NativeFrame,
    topology: u64,
    exclusions: u64,
    layout: Vec<DisplayInfo>,
}

enum Flight {
    Preparing {
        result: Receiver<MacResult<Prepared>>,
        cancellation: crate::CancellationToken,
        topology: u64,
        exclusions: u64,
        destination: Option<DesktopRect>,
    },
    Retiring(Receiver<()>),
}

pub(super) struct FollowState {
    pub nominal: DesktopRect,
    pub display: DisplayInfo,
    pub viewport: FollowViewport,
    motion: Option<FollowMouseMotion>,
    motion_cadence: super::follow_policy::MotionCadence,
    pub changed_at: Instant,
    flight: Option<Flight>,
    retry_at: Instant,
    pub recover: bool,
    pub published: bool,
    layout: Vec<DisplayInfo>,
    layout_topology: u64,
}

pub(super) use crate::cursor::position as cursor_position;

pub(super) fn capture_config(config: &DesktopConfig, display: &DisplayInfo) -> CaptureConfig {
    CaptureConfig {
        cancellation: config.cancellation.clone(),
        target: Target::Display(display.id),
        source: None,
        output: Some(display.pixels),
        dynamic_range: config.dynamic_range,
        cursor: config.cursor,
        frames_per_second: config.fps,
        persistent_window: false,
        excluded_windows: config.excluded_windows.clone(),
        excluded_processes: config.excluded_processes.clone(),
        timeout: config.timeout,
    }
}

impl FollowState {
    pub fn new(
        config: &DesktopConfig,
        nominal_output: PixelSize,
        topology: u64,
        displays: Vec<DisplayInfo>,
    ) -> MacResult<(Self, DesktopTransform)> {
        let DesktopTarget::Region(nominal) = config.target else {
            return Err(geometry("follow mouse requires a desktop region"));
        };
        let point = cursor_position().unwrap_or((
            nominal.x + nominal.width * 0.5,
            nominal.y + nominal.height * 0.5,
        ));
        Self::from_layout(config, nominal, nominal_output, displays, topology, point)
    }

    fn from_layout(
        config: &DesktopConfig,
        nominal: DesktopRect,
        nominal_output: PixelSize,
        displays: Vec<DisplayInfo>,
        layout_topology: u64,
        point: (f64, f64),
    ) -> MacResult<(Self, DesktopTransform)> {
        let viewport = if config.follow_mouse_optimize_full_screen {
            FollowViewport::for_selection(
                config.follow_mouse_options,
                nominal,
                displays.iter().map(|display| display.bounds),
            )
        } else {
            FollowViewport::Region(config.follow_mouse_options)
        };
        let display = displays
            .iter()
            .find(|display| super::follow_policy::contains(display.bounds, point))
            .cloned()
            .ok_or(MacError::TargetUnavailable)?;
        let now = Instant::now();
        let mut follow = Self {
            nominal,
            display,
            viewport,
            motion: None,
            motion_cadence: super::follow_policy::MotionCadence::new(config.fps),
            changed_at: now,
            flight: None,
            retry_at: now,
            recover: false,
            published: false,
            layout: displays,
            layout_topology,
        };
        let source = follow.initialize_viewport(point, now)?;
        let output = follow.output_size(nominal_output);
        output.byte_len(8).map_err(geometry)?;
        let transform = DesktopTransform::new(source, output).map_err(geometry)?;
        Ok((follow, transform))
    }

    pub fn output_size(&self, nominal: PixelSize) -> PixelSize {
        match self.viewport {
            FollowViewport::FullDisplay => self.display.pixels,
            FollowViewport::Region(_) => nominal,
        }
    }

    pub fn advance_viewport(
        &mut self,
        cursor: (f64, f64),
        now: Instant,
    ) -> MacResult<Option<DesktopRect>> {
        let FollowViewport::Region(options) = self.viewport else {
            return Ok(Some(self.display.bounds));
        };
        let frame_due = self.motion_cadence.take_frame(now);
        if self.published
            && let Some(motion) = &mut self.motion
        {
            let motion_enabled = options != FollowMouseOptions::default();
            return Ok((frame_due || !motion_enabled).then(|| motion.advance(cursor, now)));
        }
        Ok(Some(self.initialize_viewport(cursor, now)?))
    }

    fn initialize_viewport(&mut self, cursor: (f64, f64), now: Instant) -> MacResult<DesktopRect> {
        let FollowViewport::Region(options) = self.viewport else {
            return Ok(self.display.bounds);
        };
        let viewport = super::follow_policy::viewport(self.nominal, self.display.bounds, cursor)
            .map_err(geometry)?;
        self.motion = Some(FollowMouseMotion::new(
            viewport,
            self.display.bounds,
            options,
            now,
        ));
        Ok(viewport)
    }

    pub fn sample(&self) -> Option<FollowSample> {
        if self.viewport == FollowViewport::FullDisplay {
            return Some(FollowSample::for_display(
                u64::from(self.display.id),
                self.display.bounds,
                self.changed_at,
            ));
        }
        self.motion
            .as_ref()
            .map(|motion| motion.sample(u64::from(self.display.id)))
    }

    pub fn set_display(&mut self, display: DisplayInfo) {
        self.display = display;
        self.motion = None;
        self.motion_cadence.restart();
    }

    pub fn restart_motion_clock(&mut self) {
        self.motion_cadence.restart();
        if let Some(motion) = &mut self.motion {
            motion.restart_clock();
        }
    }

    pub fn motion_wait_limit(&self, now: Instant, timeout: Duration) -> Duration {
        if self
            .motion
            .as_ref()
            .is_some_and(FollowMouseMotion::is_moving)
        {
            self.motion_cadence.wait_limit(now, timeout)
        } else {
            timeout
        }
    }

    pub fn poll(
        &mut self,
        config: &DesktopConfig,
        topology: u64,
        cursor: (f64, f64),
        exclusions: u64,
        filters_settled: bool,
    ) -> Option<Prepared> {
        let flight = self.flight.take()?;
        match flight {
            Flight::Retiring(result) => {
                if matches!(result.try_recv(), Err(TryRecvError::Empty)) {
                    self.flight = Some(Flight::Retiring(result));
                }
            }
            Flight::Preparing {
                result,
                cancellation,
                topology: requested_topology,
                exclusions: requested_exclusions,
                destination,
            } => {
                if topology != requested_topology
                    || exclusions != requested_exclusions
                    || !filters_settled
                    || super::follow_policy::contains(self.display.bounds, cursor) && !self.recover
                    || destination
                        .is_some_and(|bounds| !super::follow_policy::contains(bounds, cursor))
                {
                    cancellation.cancel();
                }
                match result.try_recv() {
                    Ok(Ok(prepared))
                        if !cancellation.is_canceled()
                            && super::follow_policy::can_commit(
                                prepared.topology,
                                topology,
                                prepared.exclusions,
                                exclusions,
                                filters_settled,
                                prepared.display.bounds,
                                cursor,
                            ) =>
                    {
                        self.layout.clone_from(&prepared.layout);
                        self.layout_topology = topology;
                        return Some(prepared);
                    }
                    Ok(Ok(prepared)) => self.retire(vec![prepared.stream]),
                    Ok(Err(_)) | Err(TryRecvError::Disconnected) => {
                        self.retry_at = Instant::now() + Duration::from_millis(250);
                    }
                    Err(TryRecvError::Empty) => {
                        if config.cancellation.is_canceled() {
                            cancellation.cancel();
                        }
                        self.flight = Some(Flight::Preparing {
                            result,
                            cancellation,
                            topology: requested_topology,
                            exclusions: requested_exclusions,
                            destination,
                        });
                    }
                }
            }
        }
        None
    }

    pub fn prepare(
        &mut self,
        config: &DesktopConfig,
        topology: u64,
        cursor: (f64, f64),
        exclusions: u64,
        required: &[u32],
    ) -> MacResult<()> {
        if self.flight.is_some() || Instant::now() < self.retry_at {
            return Ok(());
        }
        let cancellation = crate::CancellationToken::default();
        let mut worker_config = config.clone();
        worker_config.cancellation = cancellation.clone();
        let session_cancellation = config.cancellation.clone();
        let required = required.to_vec();
        let destination = (topology == self.layout_topology)
            .then(|| {
                self.layout
                    .iter()
                    .find(|display| super::follow_policy::contains(display.bounds, cursor))
                    .map(|display| display.bounds)
            })
            .flatten();
        let (sender, result) = crossbeam_channel::bounded(1);
        let worker = std::thread::Builder::new()
            .name("snow-follow-prepare".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let prepared = (|| {
                    if session_cancellation.is_canceled() {
                        return Err(MacError::Canceled);
                    }
                    let deadline = crate::deadline::Deadline::new(worker_config.timeout)?;
                    let displays = display::active_displays_for_capture(
                        deadline,
                        &worker_config.cancellation,
                    )?;
                    let display = displays
                        .iter()
                        .find(|display| super::follow_policy::contains(display.bounds, cursor))
                        .cloned()
                        .ok_or(MacError::TargetUnavailable)?;
                    let content = content::shareable_content_with_required_windows(
                        deadline,
                        &worker_config.cancellation,
                        worker_config.window_scope(),
                        &required,
                    )?;
                    let stream = VideoStream::begin(
                        &capture_config(&worker_config, &display),
                        &content,
                        deadline,
                        crate::startup::StartupTrace::new(),
                    )?;
                    let frame = stream.next_frame(deadline.remaining()?)?;
                    if session_cancellation.is_canceled()
                        || worker_config.cancellation.is_canceled()
                    {
                        return Err(MacError::Canceled);
                    }
                    if frame.image.size() != display.pixels || super::topology()? != topology {
                        return Err(MacError::Inactive);
                    }
                    Ok(Prepared {
                        display,
                        stream,
                        frame,
                        topology,
                        exclusions,
                        layout: displays,
                    })
                })();
                let _ = sender.send(prepared);
            });
        if worker.is_ok() {
            self.flight = Some(Flight::Preparing {
                result,
                cancellation,
                topology,
                exclusions,
                destination,
            });
        } else {
            self.retry_at = Instant::now() + Duration::from_millis(250);
        }
        Ok(())
    }

    pub fn retire(&mut self, streams: Vec<VideoStream>) {
        if streams.is_empty() {
            return;
        }
        debug_assert!(self.flight.is_none());
        let (sender, result) = crossbeam_channel::bounded(1);
        // Keep teardown in the same bounded resource slot as preparation. A
        // rapid crossing cannot accumulate old SCStreams waiting to stop.
        let streams = Arc::new(Mutex::new(Some(streams)));
        let retiring = streams.clone();
        if std::thread::Builder::new()
            .name("snow-follow-retire".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                drop(retiring.lock().unwrap_or_else(|e| e.into_inner()).take());
                let _ = sender.send(());
            })
            .is_ok()
        {
            self.flight = Some(Flight::Retiring(result));
        }
        // Only thread-creation failure falls back to local native teardown.
    }

    pub fn cancel_prepare(&mut self) {
        if let Some(Flight::Preparing { cancellation, .. }) = &self.flight {
            cancellation.cancel();
        }
    }

    pub fn wait_for_progress(&self, deadline: Instant, cancellation: &crate::CancellationToken) {
        // Merely wait for readiness: the next refresh owns the result and its
        // latest topology/filter/pointer checks. Do not drain it here.
        match &self.flight {
            Some(Flight::Preparing { result, .. }) => {
                super::follow_wait::wait_for_progress(
                    Some(result),
                    cancellation.receiver(),
                    deadline,
                    None,
                );
            }
            Some(Flight::Retiring(result)) => {
                super::follow_wait::wait_for_progress(
                    Some(result),
                    cancellation.receiver(),
                    deadline,
                    None,
                );
            }
            None => {
                super::follow_wait::wait_for_progress::<()>(
                    None,
                    cancellation.receiver(),
                    deadline,
                    Some(self.retry_at),
                );
            }
        }
    }
}
impl Drop for FollowState {
    fn drop(&mut self) {
        self.cancel_prepare();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn full_display_follow_starts_at_the_pointer_and_keeps_native_retina_pixels() {
        let landscape = DisplayInfo {
            topology: 1,
            id: 1,
            primary: true,
            bounds: DesktopRect {
                space: DesktopSpace::Points,
                x: 0.0,
                y: 0.0,
                width: 800.0,
                height: 600.0,
            },
            pixels: PixelSize::new(800, 600).unwrap(),
        };
        let portrait = DisplayInfo {
            topology: 1,
            id: 2,
            primary: false,
            bounds: DesktopRect {
                space: DesktopSpace::Points,
                x: -400.0,
                y: -40.0,
                width: 400.0,
                height: 600.0,
            },
            pixels: PixelSize::new(800, 1200).unwrap(),
        };
        let mut config = DesktopConfig::new(DesktopTarget::Region(landscape.bounds));
        config.follow_mouse = true;
        config.follow_mouse_optimize_full_screen = true;
        let (mut follow, transform) = FollowState::from_layout(
            &config,
            landscape.bounds,
            landscape.pixels,
            vec![landscape.clone(), portrait.clone()],
            1,
            (-2.0, 300.0),
        )
        .unwrap();
        assert_eq!(
            (transform.source, transform.output),
            (portrait.bounds, portrait.pixels)
        );
        let now = Instant::now();
        assert_eq!(
            follow.advance_viewport((-399.0, -39.0), now).unwrap(),
            Some(portrait.bounds)
        );
        assert_eq!(follow.sample().unwrap().display_id, 2);
        follow.set_display(landscape.clone());
        assert_eq!(
            follow.advance_viewport((799.0, 599.0), now).unwrap(),
            Some(landscape.bounds)
        );
        assert_eq!(follow.output_size(landscape.pixels), landscape.pixels);
        assert_eq!(follow.sample().unwrap().display_id, 1);
    }
}
