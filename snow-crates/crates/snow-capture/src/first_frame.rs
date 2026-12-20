//! A Windows capture attempt shares one monotonic deadline across its native workers.
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use snow_core::cancellation::CancellationToken;

use crate::backend::CaptureBackendKind;
use crate::capture_session::DesktopSnapshotContext;
use crate::error::{CaptureError, CaptureResult, FirstFrameTimeoutKind};
use crate::{CaptureTarget, CaptureWorkload};

const SNAPSHOT_BUDGET: Duration = Duration::from_secs(1);
const STREAM_BUDGET: Duration = Duration::from_secs(3);

#[derive(Clone, Debug)]
pub struct FirstFrameDeadline(Arc<Attempt>);

#[derive(Debug)]
struct Attempt {
    start: Instant,
    budget: Duration,
    target: Arc<str>,
    backend: Mutex<CaptureBackendKind>,
    workload: CaptureWorkload,
    terminal: Mutex<Option<Arc<FirstFrameTimeout>>>,
    cancellation: std::sync::OnceLock<snow_core::cancellation::CancellationToken>,
    #[cfg(test)]
    clock: Option<Arc<Mutex<Instant>>>,
}

#[derive(Debug)]
pub struct FirstFrameTimeout {
    pub backend: CaptureBackendKind,
    pub target: Arc<str>,
    pub elapsed: Duration,
    pub budget: Duration,
    pub kind: FirstFrameTimeoutKind,
    reported: Arc<AtomicBool>,
}

impl FirstFrameDeadline {
    pub fn snapshot(target: &CaptureTarget) -> Self {
        Self::new(
            target,
            SNAPSHOT_BUDGET,
            CaptureWorkload::Snapshot,
            Instant::now(),
        )
    }

    pub fn continuous(target: &CaptureTarget) -> Self {
        Self::new(
            target,
            STREAM_BUDGET,
            CaptureWorkload::Continuous,
            Instant::now(),
        )
    }

    fn new(
        target: &CaptureTarget,
        budget: Duration,
        workload: CaptureWorkload,
        start: Instant,
    ) -> Self {
        let target = match target {
            CaptureTarget::PrimaryMonitor => "primary monitor".to_owned(),
            CaptureTarget::Monitor(monitor) => monitor.stable_id(),
            CaptureTarget::Window(window) => window.session_id(),
            CaptureTarget::Region(region) => format!(
                "region ({}, {}) {}x{}",
                region.x, region.y, region.width, region.height
            ),
        };
        Self::from_label(target.into(), budget, workload, start)
    }

    /// Start accounting before display discovery has resolved an external target identity.
    pub fn snapshot_named(target: impl Into<Arc<str>>, start: Instant) -> Self {
        Self::from_label(
            target.into(),
            SNAPSHOT_BUDGET,
            CaptureWorkload::Snapshot,
            start,
        )
    }

    fn from_label(
        target: Arc<str>,
        budget: Duration,
        workload: CaptureWorkload,
        start: Instant,
    ) -> Self {
        Self(Arc::new(Attempt {
            start,
            budget,
            target,
            backend: Mutex::new(CaptureBackendKind::Auto),
            workload,
            cancellation: Default::default(),
            terminal: Mutex::new(None),
            #[cfg(test)]
            clock: None,
        }))
    }

    pub fn expires_at(&self) -> Instant {
        self.0.start + self.0.budget
    }

    pub fn remaining(&self) -> Duration {
        self.expires_at().saturating_duration_since(self.now())
    }

    pub fn check(&self) -> CaptureResult<()> {
        self.check_at(self.now(), FirstFrameTimeoutKind::Exhausted)
    }

    fn check_at(&self, now: Instant, kind: FirstFrameTimeoutKind) -> CaptureResult<()> {
        if self
            .0
            .cancellation
            .get()
            .is_some_and(|token| token.is_canceled())
        {
            return Err(CaptureError::Canceled);
        }
        if now < self.expires_at() {
            return Ok(());
        }
        let mut terminal = self.0.terminal.lock().unwrap();
        if let Some(timeout) = terminal.as_ref()
            && (timeout.kind == FirstFrameTimeoutKind::BlockingCall
                || kind == FirstFrameTimeoutKind::Exhausted)
        {
            return Err(CaptureError::FirstFrameTimeout(timeout.clone()));
        }
        let timeout = Arc::new(FirstFrameTimeout {
            backend: *self.0.backend.lock().unwrap(),
            target: self.0.target.clone(),
            elapsed: now.saturating_duration_since(self.0.start),
            budget: self.0.budget,
            kind,
            reported: terminal
                .as_ref()
                .map_or_else(Default::default, |previous| previous.reported.clone()),
        });
        *terminal = Some(timeout.clone());
        Err(CaptureError::FirstFrameTimeout(timeout))
    }

    /// The first stream frame must still be in budget when it becomes observable.
    pub(crate) fn publish<T>(&self, publish: impl FnOnce() -> T) -> CaptureResult<T> {
        let checked = || {
            self.check()?;
            Ok(publish())
        };
        match self.0.cancellation.get() {
            Some(token) => token.commit(checked).map_err(|_| CaptureError::Canceled)?,
            None => checked(),
        }
    }

    pub(crate) fn bind_cancellation(&self, token: snow_core::cancellation::CancellationToken) {
        let _ = self.0.cancellation.set(token);
    }

    /// An in-flight native call can report its overrun while its owner is joining it.
    pub(crate) fn settle_error(&self, error: CaptureError) -> CaptureError {
        if error.first_frame_timeout_kind().is_some()
            && let Some(timeout) = self.0.terminal.lock().unwrap().as_ref()
        {
            return CaptureError::FirstFrameTimeout(timeout.clone());
        }
        error
    }

    fn now(&self) -> Instant {
        #[cfg(test)]
        if let Some(clock) = &self.0.clock {
            return *clock.lock().unwrap();
        }
        Instant::now()
    }

    #[cfg(test)]
    pub(crate) fn test_clock(
        target: &CaptureTarget,
        workload: CaptureWorkload,
        budget: Duration,
    ) -> (Self, Arc<Mutex<Instant>>) {
        let start = Instant::now();
        let clock = Arc::new(Mutex::new(start));
        let mut deadline = Self::new(target, budget, workload, start);
        Arc::get_mut(&mut deadline.0).unwrap().clock = Some(clock.clone());
        (deadline, clock)
    }
}

// A prepared capturer can retain an acquisition. Only the dispatch owns the
// shared resources, and a layout retry starts a new dispatch with the same deadline.
#[derive(Clone, Debug, Default)]
enum AcquisitionMode {
    #[default]
    Reusable,
    OneShot,
    Desktop(std::sync::Weak<DesktopSnapshotContext>),
}

/// The deadline belongs to the target. Ownership of snapshot pixels belongs to
/// one native source and is shared only with the worker serving that source.
#[derive(Clone, Debug, Default)]
pub(crate) struct Acquisition {
    deadline: Option<FirstFrameDeadline>,
    has_pixels: Option<Arc<AtomicBool>>,
    mode: AcquisitionMode,
    stream_stop: Option<CancellationToken>,
}

impl Acquisition {
    pub(crate) fn new(deadline: Option<FirstFrameDeadline>) -> Self {
        Self {
            deadline,
            ..Self::default()
        }
    }

    /// Keep the stream's stop signal after the first-frame deadline is retired.
    pub(crate) fn streaming(stop: &CancellationToken) -> Self {
        Self {
            stream_stop: Some(stop.clone()),
            ..Self::default()
        }
    }

    pub(crate) fn stream_stop(&self) -> Option<&CancellationToken> {
        self.stream_stop.as_ref()
    }

    pub(crate) fn one_shot(deadline: FirstFrameDeadline) -> Self {
        Self {
            mode: AcquisitionMode::OneShot,
            ..Self::new(Some(deadline))
        }
    }

    pub(crate) fn desktop_snapshot(
        deadline: FirstFrameDeadline,
        context: &Arc<DesktopSnapshotContext>,
    ) -> Self {
        Self {
            mode: AcquisitionMode::Desktop(Arc::downgrade(context)),
            ..Self::new(Some(deadline))
        }
    }

    pub(crate) fn is_one_shot(&self) -> bool {
        !matches!(self.mode, AcquisitionMode::Reusable)
    }

    pub(crate) fn is_desktop_snapshot(&self) -> bool {
        matches!(self.mode, AcquisitionMode::Desktop(_))
    }

    pub(crate) fn desktop_context(&self) -> Option<Arc<DesktopSnapshotContext>> {
        match &self.mode {
            AcquisitionMode::Desktop(context) => context.upgrade(),
            _ => None,
        }
    }

    pub(crate) fn deadline(&self) -> Option<&FirstFrameDeadline> {
        self.deadline.as_ref()
    }

    pub(crate) fn source(&self, backend: CaptureBackendKind) -> CaptureResult<Self> {
        let Some(deadline) = &self.deadline else {
            // Reopened sources still need to observe the stream's stop signal.
            return Ok(self.clone());
        };
        deadline.check()?;
        *deadline.0.backend.lock().unwrap() = backend;
        Ok(Self {
            deadline: Some(deadline.clone()),
            has_pixels: (deadline.0.workload == CaptureWorkload::Snapshot)
                .then(|| Arc::new(AtomicBool::new(false))),
            mode: self.mode.clone(),
            stream_stop: self.stream_stop.clone(),
        })
    }

    fn pending(&self) -> Option<&FirstFrameDeadline> {
        self.deadline.as_ref().filter(|_| {
            !self
                .has_pixels
                .as_ref()
                .is_some_and(|ready| ready.load(Ordering::Acquire))
        })
    }

    pub(crate) fn check(&self) -> CaptureResult<()> {
        self.pending().map_or(Ok(()), FirstFrameDeadline::check)
    }

    pub(crate) fn acquired_native_frame(&self) -> CaptureResult<()> {
        self.check()?;
        if let Some(ready) = &self.has_pixels {
            ready.store(true, Ordering::Release);
        }
        Ok(())
    }

    pub(crate) fn invalidate_native_frame(&self) {
        if let Some(ready) = &self.has_pixels {
            ready.store(false, Ordering::Release);
        }
    }

    pub(crate) fn finish<T>(&self, result: CaptureResult<T>) -> CaptureResult<T> {
        match result {
            Ok(value) => {
                self.check()?;
                Ok(value)
            }
            Err(error) => Err(self.after_error(error)),
        }
    }

    pub(crate) fn after_error(&self, error: CaptureError) -> CaptureError {
        if error.first_frame_timeout_kind().is_some() || matches!(error, CaptureError::Canceled) {
            error
        } else {
            self.check().err().unwrap_or(error)
        }
    }

    pub(crate) fn limit_wait(&self, wait: Duration) -> Duration {
        self.pending()
            .map_or(wait, |deadline| wait.min(deadline.remaining()))
    }

    pub(crate) fn initial_wait(&self, default: Duration) -> Duration {
        self.pending()
            .map_or(default, FirstFrameDeadline::remaining)
    }

    pub(crate) fn wait_for<T>(
        &self,
        receiver: &crossbeam_channel::Receiver<T>,
        wait: Duration,
    ) -> CaptureResult<T> {
        use snow_core::cancellation::WaitError;
        let wait = self.limit_wait(wait);
        if let Some(token) = self.deadline.as_ref().and_then(|d| d.0.cancellation.get()) {
            token.wait_for(receiver, wait).map_err(|error| match error {
                WaitError::Canceled => CaptureError::Canceled,
                WaitError::Timeout => self.after_error(CaptureError::Timeout),
                WaitError::Disconnected => CaptureError::WorkerDead,
            })
        } else {
            receiver.recv_timeout(wait).map_err(|error| match error {
                crossbeam_channel::RecvTimeoutError::Timeout => {
                    self.after_error(CaptureError::Timeout)
                }
                crossbeam_channel::RecvTimeoutError::Disconnected => CaptureError::WorkerDead,
            })
        }
    }

    /// A late native result (including an owned lease) drops on its owning thread.
    pub(crate) fn blocking_call<T>(
        &self,
        work: impl FnOnce() -> CaptureResult<T>,
    ) -> CaptureResult<T> {
        let Some(deadline) = self.pending() else {
            return work();
        };
        deadline.check()?;
        let result = work();
        deadline.check_at(deadline.now(), FirstFrameTimeoutKind::BlockingCall)?;
        result
    }
}

pub type TimeoutHandler = fn(&FirstFrameTimeout);
static TIMEOUT_HANDLER: Mutex<Option<TimeoutHandler>> = Mutex::new(None);

pub fn set_timeout_handler(handler: Option<TimeoutHandler>) {
    *TIMEOUT_HANDLER.lock().unwrap() = handler;
}

/// Call after releasing the capture access owned by the failed attempt.
pub fn report_timeout(error: &CaptureError) {
    if let CaptureError::FirstFrameTimeout(timeout) = error
        && !timeout.reported.swap(true, Ordering::AcqRel)
    {
        let handler = *TIMEOUT_HANDLER.lock().unwrap();
        if let Some(handler) = handler {
            handler(timeout);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn desktop_dispatch_is_independent_of_the_retry_deadline() {
        let deadline = FirstFrameDeadline::snapshot(&CaptureTarget::PrimaryMonitor);
        let desktop = Arc::new(DesktopSnapshotContext::default());
        let source = Acquisition::desktop_snapshot(deadline.clone(), &desktop)
            .source(CaptureBackendKind::Gdi)
            .unwrap();
        assert!(source.is_one_shot() && source.is_desktop_snapshot());
        assert!(Arc::ptr_eq(&source.desktop_context().unwrap(), &desktop));
        drop(desktop);
        assert!(source.desktop_context().is_none());

        let next = Arc::new(DesktopSnapshotContext::default());
        let retry = Acquisition::desktop_snapshot(deadline.clone(), &next);
        assert_eq!(
            retry.deadline().unwrap().expires_at(),
            deadline.expires_at()
        );
        assert!(Arc::ptr_eq(&retry.desktop_context().unwrap(), &next));
        assert!(!Acquisition::one_shot(deadline.clone()).is_desktop_snapshot());
        assert!(!Acquisition::new(Some(deadline)).is_one_shot());
    }

    #[test]
    fn first_frame_source_readiness_is_local_and_recovery_reuses_the_deadline() {
        let target = CaptureTarget::PrimaryMonitor;
        let (deadline, clock) =
            FirstFrameDeadline::test_clock(&target, CaptureWorkload::Snapshot, SNAPSHOT_BUDGET);
        let target = Acquisition::new(Some(deadline.clone()));
        let left = target.source(CaptureBackendKind::Gdi).unwrap();
        let right = target.source(CaptureBackendKind::Gdi).unwrap();
        *clock.lock().unwrap() = deadline.expires_at() - Duration::from_nanos(1);
        left.clone().acquired_native_frame().unwrap();
        *clock.lock().unwrap() = deadline.expires_at();
        left.check().unwrap();
        assert!(matches!(
            left.after_error(CaptureError::AccessLost),
            CaptureError::AccessLost
        ));
        let error = right.acquired_native_frame().unwrap_err();
        assert_eq!(
            error.first_frame_timeout_kind(),
            Some(FirstFrameTimeoutKind::Exhausted)
        );
        assert!(!error.allows_backend_fallback());
        left.invalidate_native_frame();
        assert!(left.check().is_err());
        assert!(
            target
                .source(CaptureBackendKind::WindowsGraphicsCapture)
                .is_err()
        );
    }

    #[test]
    fn first_frame_cancellation_wakes_the_source_and_wins_at_publication() {
        let deadline = FirstFrameDeadline::continuous(&CaptureTarget::PrimaryMonitor);
        let token = snow_core::cancellation::CancellationToken::default();
        deadline.bind_cancellation(token.clone());
        let acquisition = Acquisition::new(Some(deadline.clone()));
        let (_tx, rx) = crossbeam_channel::bounded::<()>(1);
        std::thread::scope(|scope| {
            let worker = scope.spawn(|| acquisition.wait_for(&rx, STREAM_BUDGET));
            token.cancel();
            assert!(matches!(
                worker.join().unwrap(),
                Err(CaptureError::Canceled)
            ));
        });
        assert!(matches!(
            deadline.publish(|| panic!("canceled frame was published")),
            Err(CaptureError::Canceled)
        ));
    }

    #[test]
    fn first_frame_blocking_overrun_discards_late_success_and_failure() {
        struct Lease<'a>(&'a AtomicBool);
        impl Drop for Lease<'_> {
            fn drop(&mut self) {
                self.0.store(true, Ordering::Release);
            }
        }
        for success in [false, true] {
            let (deadline, clock) = FirstFrameDeadline::test_clock(
                &CaptureTarget::PrimaryMonitor,
                CaptureWorkload::Continuous,
                STREAM_BUDGET,
            );
            let source = Acquisition::new(Some(deadline.clone()))
                .source(CaptureBackendKind::Gdi)
                .unwrap();
            source.acquired_native_frame().unwrap();
            let released = AtomicBool::new(false);
            let mut early = None;
            let error = source
                .blocking_call(|| {
                    let lease = Lease(&released);
                    *clock.lock().unwrap() = deadline.expires_at();
                    early = source.check().err();
                    if success {
                        Ok(lease)
                    } else {
                        Err(CaptureError::AccessLost)
                    }
                })
                .err()
                .unwrap();
            assert!(released.load(Ordering::Acquire));
            let CaptureError::FirstFrameTimeout(final_error) =
                deadline.settle_error(early.unwrap())
            else {
                panic!()
            };
            let CaptureError::FirstFrameTimeout(error) = error else {
                panic!()
            };
            assert!(Arc::ptr_eq(&error, &final_error));
            assert_eq!(error.backend, CaptureBackendKind::Gdi);
            assert_eq!(error.kind, FirstFrameTimeoutKind::BlockingCall);
        }
    }
}
