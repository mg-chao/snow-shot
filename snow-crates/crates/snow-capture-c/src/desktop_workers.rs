//! Per-monitor worker ownership, layout reconciliation and desktop snapshot collection.
use super::*;

pub(super) struct MonitorWorker {
    pub(super) prepared: bool,
    pub(super) entry: MonitorEntry,
    pub(super) tx: mpsc::Sender<WorkerCommand>,
    pub(super) join: Option<JoinHandle<()>>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum LayoutRefresh {
    Reconcile,
    Recover,
    #[cfg(windows)]
    Capture,
}

pub(super) enum WorkerCommand {
    Prepare(mpsc::Sender<Result<(), String>>),
    Capture {
        reply: mpsc::Sender<Result<Frame, CaptureFailure>>,
        snapshot: TargetSnapshot,
        #[cfg(windows)]
        desktop: Arc<DesktopSnapshotContext>,
    },
    ResetToPrepared(mpsc::Sender<Result<(), String>>),
    ActiveCaptureAccessCount(mpsc::Sender<Result<usize, String>>),
    Stop,
}

/// Lives on the monitor thread. A transient open failure can be retried by the next request.
struct MonitorSession {
    system: CaptureSystem,
    id: MonitorId,
    options: CaptureOptions,
    session: Option<CaptureSession>,
}

// The reply owns the complete frame. Only inactive native handles can be
// released in parallel with presentation, before this worker takes more work.
fn send_snapshot<T, E, C>(reply: mpsc::Sender<Result<T, E>>, result: Result<(T, C), E>) {
    match result {
        Ok((frame, _cleanup)) => {
            let _ = reply.send(Ok(frame));
        }
        Err(error) => {
            let _ = reply.send(Err(error));
        }
    }
}

impl MonitorSession {
    fn get(&mut self) -> Result<&mut CaptureSession, CaptureFailure> {
        match &mut self.session {
            Some(session) => Ok(session),
            slot @ None => {
                let started = Instant::now();
                let session = self
                    .system
                    .open_session(
                        CaptureTarget::Monitor(self.id.clone()),
                        self.options.clone(),
                    )
                    .map_err(|error| {
                        let message =
                            capture_stage_error("monitor session initialization", started, &error);
                        CaptureFailure::from(error).with_message(message)
                    })?;
                Ok(slot.insert(session))
            }
        }
    }

    fn handle(&mut self, command: WorkerCommand) -> bool {
        match command {
            WorkerCommand::Prepare(reply) => {
                let started = Instant::now();
                let result = self
                    .get()
                    .map_err(|error| error.message)
                    .and_then(|session| {
                        session.prewarm_environment().map(|_| ()).map_err(|error| {
                            capture_stage_error("monitor preparation", started, error)
                        })
                    });
                let _ = reply.send(result);
            }
            WorkerCommand::Capture {
                reply,
                snapshot,
                #[cfg(windows)]
                desktop,
            } => {
                let started = Instant::now();
                let result = snapshot
                    .open(|| self.get())
                    .and_then(|session| {
                        snapshot.capture_for_delivery(
                            session,
                            #[cfg(windows)]
                            Some(&desktop),
                        )
                    })
                    .map_err(|error| {
                        let message = capture_stage_error(
                            "monitor frame acquisition",
                            started,
                            &error.message,
                        );
                        error.with_message(message)
                    });
                send_snapshot(reply, result);
                // Release passive D3D handles after publishing, on the last
                // monitor worker, before taking another command.
                #[cfg(windows)]
                drop(desktop);
            }
            WorkerCommand::ResetToPrepared(reply) => {
                let result = self
                    .get()
                    .map_err(|error| error.message)
                    .and_then(|session| {
                        session
                            .reset_to_prepared()
                            .map_err(|error| error.to_string())
                    });
                let _ = reply.send(result);
            }
            WorkerCommand::ActiveCaptureAccessCount(reply) => {
                let count = self
                    .session
                    .as_ref()
                    .map_or(0, CaptureSession::active_capture_access_count);
                let _ = reply.send(Ok(count));
            }
            WorkerCommand::Stop => return false,
        }
        true
    }
}

impl MonitorWorker {
    fn start(
        system: CaptureSystem,
        options: CaptureOptions,
        entry: MonitorEntry,
    ) -> Result<Self, String> {
        let (tx, rx) = mpsc::channel::<WorkerCommand>();
        let id = entry.id.clone();
        let join = thread::Builder::new()
            .name("snow-capture-monitor".to_owned())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let mut monitor = MonitorSession {
                    system,
                    id,
                    options,
                    session: None,
                };
                while let Ok(command) = rx.recv() {
                    // The thread outlives individual screenshots. Drain Cocoa temporaries per request.
                    if !with_capture_autoreleasepool(|| monitor.handle(command)) {
                        break;
                    }
                }
            })
            .map_err(|err| format!("failed to spawn capture monitor worker: {err}"))?;

        Ok(Self {
            prepared: false,
            entry,
            tx,
            join: Some(join),
        })
    }

    fn request_prepare(&self) -> Result<mpsc::Receiver<Result<(), String>>, String> {
        let (tx, rx) = mpsc::channel();
        self.tx
            .send(WorkerCommand::Prepare(tx))
            .map_err(|_| "capture worker is not running".to_owned())?;
        Ok(rx)
    }

    fn request_capture(
        &self,
        snapshot: TargetSnapshot,
        #[cfg(windows)] desktop: Arc<DesktopSnapshotContext>,
    ) -> Result<mpsc::Receiver<Result<Frame, CaptureFailure>>, CaptureFailure> {
        let (tx, rx) = mpsc::channel();
        self.tx
            .send(WorkerCommand::Capture {
                reply: tx,
                snapshot,
                #[cfg(windows)]
                desktop,
            })
            .map_err(|_| "capture worker is not running")?;
        Ok(rx)
    }

    fn request_reset_to_prepared(&self) -> Result<mpsc::Receiver<Result<(), String>>, String> {
        let (tx, rx) = mpsc::channel();
        self.tx
            .send(WorkerCommand::ResetToPrepared(tx))
            .map_err(|_| "capture worker is not running".to_owned())?;
        Ok(rx)
    }

    fn request_active_capture_access_count(
        &self,
    ) -> Result<mpsc::Receiver<Result<usize, String>>, String> {
        let (tx, rx) = mpsc::channel();
        self.tx
            .send(WorkerCommand::ActiveCaptureAccessCount(tx))
            .map_err(|_| "capture worker is not running".to_owned())?;
        Ok(rx)
    }
}

impl Drop for MonitorWorker {
    fn drop(&mut self) {
        let _ = self.tx.send(WorkerCommand::Stop);
        if let Some(join) = self.join.take() {
            let _ = join.join();
        }
    }
}

impl MonitorEntry {
    pub(super) fn same_geometry(&self, other: &Self) -> bool {
        self.id == other.id
            && self.x == other.x
            && self.y == other.y
            && self.expected_width == other.expected_width
            && self.expected_height == other.expected_height
            && self.is_primary == other.is_primary
            && self.id.desktop_geometry() == other.id.desktop_geometry()
    }
}

impl SnowCaptureDesktopSessionImpl {
    pub(super) fn is_prepared(&self) -> bool {
        if self.workers.is_empty() {
            self.prepare_requested
        } else {
            self.workers.iter().all(|worker| worker.prepared)
        }
    }
}

type LifecycleReply = mpsc::Receiver<Result<(), String>>;

fn update_workers<'a>(
    workers: impl IntoIterator<Item = &'a mut MonitorWorker>,
    request: fn(&MonitorWorker) -> Result<LifecycleReply, String>,
) -> Result<(), String> {
    let pending: Vec<_> = workers
        .into_iter()
        .map(|worker| {
            let reply = request(worker);
            (worker, reply)
        })
        .collect();
    let mut errors = Vec::new();
    for (worker, reply) in pending {
        let result = reply.and_then(|rx| {
            rx.recv()
                .map_err(|_| "capture worker stopped during preparation".to_owned())?
        });
        worker.prepared = result.is_ok();
        if let Err(error) = result {
            errors.push(error);
        }
    }
    if errors.is_empty() {
        Ok(())
    } else {
        Err(errors.join("; "))
    }
}

pub(super) fn prepare_workers<'a>(
    workers: impl IntoIterator<Item = &'a mut MonitorWorker>,
) -> Result<(), String> {
    update_workers(workers, MonitorWorker::request_prepare)
}

pub(super) fn reconcile_workers(
    session: &mut SnowCaptureDesktopSessionImpl,
    entries: Vec<MonitorEntry>,
    refresh: LayoutRefresh,
) -> Result<(), String> {
    let recover = refresh == LayoutRefresh::Recover;
    if recover && entries.is_empty() {
        return Err("no active displays are available".into());
    }
    let mut created = HashMap::new();
    let prepare = session.is_prepared() || session.prepare_requested || recover;
    #[cfg(windows)]
    let prepare = prepare && refresh != LayoutRefresh::Capture;
    let existing: HashMap<_, _> = session
        .workers
        .iter()
        .map(|w| (&w.entry.id, &w.entry))
        .collect();
    for entry in &entries {
        if !existing
            .get(&entry.id)
            .is_some_and(|old| entry.same_geometry(old))
        {
            let worker = MonitorWorker::start(
                session.system.clone(),
                session.options.clone(),
                entry.clone(),
            )?;
            created.insert(entry.id.clone(), worker);
        }
    }
    // Only commit the new layout once all required workers have started and prepared.
    if prepare {
        let retained: HashMap<_, _> = entries.iter().map(|e| (&e.id, e)).collect();
        let revalidate = session.workers.iter_mut().filter(|w| {
            (recover || !w.prepared)
                && retained
                    .get(&w.entry.id)
                    .is_some_and(|entry| w.entry.same_geometry(entry))
        });
        prepare_workers(created.values_mut().chain(revalidate))?;
    }
    let mut workers: HashMap<_, _> = session
        .workers
        .drain(..)
        .map(|w| (w.entry.id.clone(), w))
        .collect();
    workers.extend(created);
    session.workers = entries
        .into_iter()
        .map(|entry| {
            let mut worker = workers
                .remove(&entry.id)
                .expect("one worker per enumerated display");
            worker.entry = entry;
            worker
        })
        .collect();
    session.prepare_requested |= recover;
    Ok(())
}

pub(super) fn rebuild_workers(
    session: &mut SnowCaptureDesktopSessionImpl,
    refresh: LayoutRefresh,
) -> Result<(), String> {
    let started = Instant::now();
    session
        .system
        .refresh_display_configuration()
        .map_err(|error| capture_stage_error("display configuration refresh", started, error))?;
    reconcile_current_layout(session, refresh)
}

// Creation and explicit refresh both validate the current snapshot before assigning workers.
pub(super) fn reconcile_current_layout(
    session: &mut SnowCaptureDesktopSessionImpl,
    refresh: LayoutRefresh,
) -> Result<(), String> {
    let started = Instant::now();
    let entries = build_monitor_entries(&session.system)
        .map_err(|error| capture_stage_error("display enumeration", started, error))?;
    reconcile_workers(session, entries, refresh)
}

pub(super) fn same_monitor_layout<'a>(
    left: &[MonitorEntry],
    right: impl IntoIterator<Item = &'a MonitorEntry>,
) -> bool {
    let right_by_id: HashMap<_, _> = right.into_iter().map(|entry| (&entry.id, entry)).collect();
    left.len() == right_by_id.len()
        && left.iter().all(|entry| {
            right_by_id
                .get(&entry.id)
                .is_some_and(|other| entry.same_geometry(other))
        })
}

#[derive(Default)]
struct DesktopAttempt {
    frames: HashMap<MonitorId, SnapshotFrame>,
    #[cfg(windows)]
    deadlines: HashMap<MonitorId, FirstFrameDeadline>,
}

impl DesktopAttempt {
    fn capture(
        &mut self,
        workers: &mut [MonitorWorker],
        correction: &Option<PendingScreenColorTransform>,
        include_cursor: bool,
        cancellation: &CancellationToken,
    ) -> Result<(), CaptureFailure> {
        if !self.frames.is_empty() {
            let displays: HashMap<_, _> = workers.iter().map(|w| (&w.entry.id, &w.entry)).collect();
            self.frames.retain(|id, frame| {
                displays
                    .get(id)
                    .is_some_and(|entry| frame.matches_display(entry))
            });
        }
        #[cfg(windows)]
        let desktop = Arc::new(DesktopSnapshotContext::default());
        let mut pending = Vec::with_capacity(workers.len());
        for worker in workers {
            if self.frames.contains_key(&worker.entry.id) {
                continue;
            }
            #[cfg(windows)]
            let deadline = self
                .deadlines
                .entry(worker.entry.id.clone())
                .or_insert_with(|| {
                    FirstFrameDeadline::snapshot(&CaptureTarget::Monitor(worker.entry.id.clone()))
                })
                .clone();
            let reply = worker.request_capture(
                TargetSnapshot {
                    correction: correction.clone(),
                    include_cursor,
                    cancellation: cancellation.clone(),
                    #[cfg(windows)]
                    deadline,
                },
                #[cfg(windows)]
                desktop.clone(),
            );
            pending.push((worker, reply));
        }
        #[cfg(windows)]
        drop(desktop);
        let mut errors = Vec::new();
        for (worker, reply) in pending {
            let result = reply.and_then(|rx| {
                rx.recv().map_err(|_| {
                    CaptureFailure::from("capture worker stopped before capture completed")
                })?
            });
            worker.prepared = result.is_ok();
            match result {
                Ok(frame) => {
                    self.frames.insert(
                        worker.entry.id.clone(),
                        SnapshotFrame {
                            entry: worker.entry.clone(),
                            frame: Arc::new(frame),
                        },
                    );
                }
                Err(mut error) => {
                    error.message = format!("{}: {}", worker.entry.id.name(), error.message);
                    errors.push(error);
                }
            }
        }
        CaptureFailure::aggregate(errors).map_or(Ok(()), Err)
    }

    fn finish(mut self, workers: &[MonitorWorker]) -> Result<Vec<SnapshotFrame>, CaptureFailure> {
        workers
            .iter()
            .map(|worker| {
                self.frames
                    .remove(&worker.entry.id)
                    .ok_or_else(|| "missing completed monitor capture".into())
            })
            .collect()
    }
}

pub(super) fn capture_all_frames_with_layout_retry(
    session: &mut SnowCaptureDesktopSessionImpl,
    correction: Option<PendingScreenColorTransform>,
    include_cursor: bool,
    cancellation: CancellationToken,
) -> Result<Vec<SnapshotFrame>, CaptureFailure> {
    let mut attempt = DesktopAttempt::default();
    let first = attempt.capture(
        &mut session.workers,
        &correction,
        include_cursor,
        &cancellation,
    );
    #[cfg(target_os = "macos")]
    first?;
    #[cfg(not(target_os = "macos"))]
    if let Err(mut failure) = first {
        if !failure.retry_layout || cancellation.is_canceled() {
            return Err(failure);
        }
        let retry = (|| {
            session.system.refresh_display_configuration()?;
            let entries = build_monitor_entries(&session.system)?;
            if same_monitor_layout(&entries, session.workers.iter().map(|worker| &worker.entry)) {
                return Ok(false);
            }
            #[cfg(windows)]
            let refresh = LayoutRefresh::Capture;
            #[cfg(not(windows))]
            let refresh = LayoutRefresh::Reconcile;
            reconcile_workers(session, entries, refresh)?;
            attempt.capture(
                &mut session.workers,
                &correction,
                include_cursor,
                &cancellation,
            )?;
            Ok(true)
        })();
        match retry {
            Ok(true) => {}
            Ok(false) => return Err(failure),
            Err(error) => {
                failure.append(error);
                return Err(failure);
            }
        }
    }
    attempt.finish(&session.workers)
}

pub(super) fn active_capture_access_count(
    session: &SnowCaptureDesktopSessionImpl,
) -> Result<usize, String> {
    let mut receivers = Vec::with_capacity(session.workers.len());
    let mut first_error = None;
    for worker in &session.workers {
        match worker.request_active_capture_access_count() {
            Ok(receiver) => receivers.push(receiver),
            Err(error) => {
                if first_error.is_none() {
                    first_error = Some(error);
                }
            }
        }
    }

    let mut total = 0usize;
    for receiver in receivers {
        match receiver.recv() {
            Ok(Ok(count)) => total = total.saturating_add(count),
            Ok(Err(error)) => {
                if first_error.is_none() {
                    first_error = Some(error);
                }
            }
            Err(_) => {
                if first_error.is_none() {
                    first_error =
                        Some("capture worker stopped before lifecycle state completed".to_owned());
                }
            }
        }
    }

    match first_error {
        Some(error) => Err(error),
        None => Ok(total),
    }
}

pub(super) fn reset_workers_to_prepared(
    session: &mut SnowCaptureDesktopSessionImpl,
) -> Result<(), String> {
    update_workers(
        &mut session.workers,
        MonitorWorker::request_reset_to_prepared,
    )?;
    session.prepare_requested = true;
    Ok(())
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;

    #[test]
    fn snapshot_delivery_precedes_cleanup_even_when_the_receiver_left() {
        struct OnDrop<F: FnOnce()>(Option<F>);
        impl<F: FnOnce()> Drop for OnDrop<F> {
            fn drop(&mut self) {
                self.0.take().unwrap()();
            }
        }

        let (tx, rx) = mpsc::channel::<Result<u8, ()>>();
        let cleanup = OnDrop(Some(|| assert_eq!(rx.try_recv(), Ok(Ok(42)))));
        send_snapshot(tx, Ok((42, cleanup)));

        let released = std::cell::Cell::new(false);
        let (tx, rx) = mpsc::channel::<Result<u8, ()>>();
        drop(rx);
        send_snapshot(tx, Ok((42, OnDrop(Some(|| released.set(true))))));
        assert!(released.get());

        let (tx, rx) = mpsc::channel();
        send_snapshot::<(), _, ()>(tx, Err("canceled"));
        assert_eq!(rx.try_recv(), Ok(Err("canceled")));
    }

    struct ObservedCapture {
        deadline: Instant,
        desktop: std::sync::Weak<DesktopSnapshotContext>,
    }

    fn worker(
        id: u32,
        fail_first: bool,
        observed: mpsc::Sender<(u32, ObservedCapture)>,
    ) -> MonitorWorker {
        let (tx, rx) = mpsc::channel();
        let mut entry = super::super::tests::test_entry();
        entry.id = MonitorId::from_name(id as isize, format!("monitor-{id}"), id == 1);
        let join = thread::spawn(move || {
            let mut fail = fail_first;
            while let Ok(WorkerCommand::Capture {
                snapshot,
                reply,
                desktop,
            }) = rx.recv()
            {
                observed
                    .send((
                        id,
                        ObservedCapture {
                            deadline: snapshot.deadline.expires_at(),
                            desktop: Arc::downgrade(&desktop),
                        },
                    ))
                    .unwrap();
                let frame = if std::mem::take(&mut fail) {
                    Err(CaptureError::MonitorLost.into())
                } else {
                    Ok(Frame::from_rgba8(2, 2, vec![id as u8; 16]).unwrap())
                };
                reply.send(frame).unwrap();
            }
        });
        MonitorWorker {
            entry,
            prepared: false,
            tx,
            join: Some(join),
        }
    }

    #[test]
    fn first_frame_layout_retry_preserves_completed_pixels_deadlines_and_display_order() {
        let (tx, observed) = mpsc::channel();
        let mut workers = vec![worker(1, false, tx.clone()), worker(2, true, tx.clone())];
        let mut request = DesktopAttempt::default();
        let token = CancellationToken::default();
        assert!(
            request
                .capture(&mut workers, &None, false, &token)
                .unwrap_err()
                .retry_layout
        );
        assert!(workers[0].prepared && !workers[1].prepared);
        let first_deadlines: HashMap<_, _> = observed.try_iter().collect();
        assert_eq!(first_deadlines.len(), 2);
        workers.insert(0, worker(3, false, tx));
        request.capture(&mut workers, &None, false, &token).unwrap();
        let retried: HashMap<_, _> = observed.try_iter().collect();
        assert_eq!(retried.len(), 2);
        assert_eq!(retried[&2].deadline, first_deadlines[&2].deadline);
        assert!(
            first_deadlines[&1]
                .desktop
                .ptr_eq(&first_deadlines[&2].desktop)
        );
        assert!(retried[&2].desktop.ptr_eq(&retried[&3].desktop));
        assert!(!retried[&2].desktop.ptr_eq(&first_deadlines[&2].desktop));
        let frames = request.finish(&workers).unwrap();
        assert_eq!(
            frames
                .iter()
                .map(|f| f.frame.as_bytes()[0])
                .collect::<Vec<_>>(),
            [3, 1, 2]
        );
    }

    #[test]
    fn retry_releases_removed_frames_and_recaptures_moved_displays_with_the_original_budget() {
        let (tx, observed) = mpsc::channel();
        let mut workers = vec![worker(1, false, tx.clone()), worker(2, false, tx)];
        let mut attempt = DesktopAttempt::default();
        let token = CancellationToken::default();
        attempt.capture(&mut workers, &None, false, &token).unwrap();
        let first: HashMap<_, _> = observed.try_iter().collect();
        let removed = Arc::downgrade(&attempt.frames[&workers[1].entry.id].frame);
        workers.pop();
        workers[0].entry.x += 1;
        attempt.capture(&mut workers, &None, false, &token).unwrap();
        assert!(removed.upgrade().is_none());
        let retried: HashMap<_, _> = observed.try_iter().collect();
        assert_eq!(retried.len(), 1);
        assert_eq!(retried[&1].deadline, first[&1].deadline);
        assert_eq!(
            attempt.finish(&workers).unwrap()[0].entry.x,
            workers[0].entry.x
        );
    }

    #[test]
    fn first_frame_mixed_failures_preserve_all_details_in_any_arrival_order() {
        use SnowCaptureErrorStatus::{BlockingFirstFrameTimeout, FirstFrameTimeout, Other};
        for order in [
            [0, 1, 2],
            [0, 2, 1],
            [1, 0, 2],
            [1, 2, 0],
            [2, 0, 1],
            [2, 1, 0],
        ] {
            let errors = order
                .into_iter()
                .map(|i| CaptureFailure {
                    status: [BlockingFirstFrameTimeout, FirstFrameTimeout, Other][i],
                    message: ["monitor blocked", "window expired", "monitor lost"][i].into(),
                    retry_layout: i == 2,
                })
                .collect();
            let failure = CaptureFailure::aggregate(errors).unwrap();
            assert_eq!(failure.status, BlockingFirstFrameTimeout);
            assert!(!failure.retry_layout);
            for detail in ["monitor blocked", "window expired", "monitor lost"] {
                assert!(failure.message.contains(detail));
            }
        }
    }
}
