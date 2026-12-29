//! ScreenCaptureKit state shared by the displays of one desktop screenshot.
use super::{DisplaySnapshotKey, SnapshotFilter, WindowScope, topology};
use crate::{
    CancellationToken, MacError, MacResult,
    content::{self, SharedSnapshot},
    deadline::Deadline,
};
use dispatch2::DispatchTime;
use std::{
    collections::HashMap,
    sync::{Arc, Mutex, OnceLock, Weak},
    time::Duration,
};

type Filters = HashMap<DisplaySnapshotKey, SnapshotFilter>;

// Give a shortcut already queued behind preparation a chance to cancel the
// lookup before it consumes WindowServer or ScreenCaptureKit time.
const IDLE_GRACE: Duration = Duration::from_millis(16);
// Speculative work has a shorter lifetime than a foreground capture. A late
// callback may finish, but it cannot publish a filter into a later request.
const IDLE_FILTER_BUDGET: Duration = Duration::from_millis(150);

/// An optional idle lookup. The callback owns no session, worker, or pixels.
/// Dropping this handle abandons the work without joining a native callback.
pub struct DisplayFilterWarmup {
    filters: Arc<Mutex<Filters>>,
}

impl DisplayFilterWarmup {
    pub fn start(display_ids: Vec<u32>) -> Option<Self> {
        if display_ids.is_empty() {
            return None;
        }
        let generation = topology().ok()?;
        let deadline = Deadline::new(IDLE_FILTER_BUDGET).ok()?;
        let (warmup, work) = Self::deferred(move |pending| {
            objc2::rc::autoreleasepool(|_| {
                start_lookup(display_ids, generation, deadline, pending);
            });
        });
        // Even the permission check and submission can block the capture
        // worker. This queue owns only immutable IDs and a weak destination.
        crate::qos::application_queue("app.snow.capture.idle")
            .after(DispatchTime::try_from(IDLE_GRACE).ok()?, work)
            .ok()?;
        Some(warmup)
    }

    fn deferred(
        lookup: impl FnOnce(Weak<Mutex<Filters>>) + Send + 'static,
    ) -> (Self, impl FnOnce() + Send + 'static) {
        let filters = Arc::new(Mutex::new(Filters::new()));
        let pending = Arc::downgrade(&filters);
        (Self { filters }, move || {
            if pending.strong_count() != 0 {
                lookup(pending);
            }
        })
    }

    fn take_ready(self) -> Filters {
        // Acquisition wins even when the callback is in the middle of publishing.
        Arc::into_inner(self.filters)
            .map(|slot| slot.into_inner().unwrap_or_else(|e| e.into_inner()))
            .unwrap_or_default()
    }
}

fn start_lookup(
    display_ids: Vec<u32>,
    generation: u64,
    deadline: Deadline,
    pending: Weak<Mutex<Filters>>,
) {
    if topology().ok() != Some(generation) {
        return;
    }
    // This is best effort. An expired budget, permission denial or lookup
    // failure leaves the ordinary acquisition path in charge.
    let _ = content::request_content(deadline, WindowScope::OnScreen, move |result| {
        let Ok(content) = result else { return };
        if pending.strong_count() == 0
            || deadline.remaining().is_err()
            || topology().ok() != Some(generation)
        {
            return;
        }
        // Only the filters survive the callback. Never retain an idle window inventory.
        let ready = display_ids
            .iter()
            .filter_map(|&display_id| {
                let filter = SnapshotFilter::for_display(&content, display_id).ok()?;
                let key = DisplaySnapshotKey {
                    display_id,
                    topology: generation,
                };
                Some((key, filter))
            })
            .collect();
        if deadline.remaining().is_ok()
            && let Some(slot) = pending.upgrade()
        {
            *slot.lock().unwrap_or_else(|e| e.into_inner()) = ready;
        }
    });
}

type Lookup = OnceLock<Mutex<MacResult<SharedSnapshot>>>;

/// All workers in this dispatch have the same cancellation and deadline.
/// A late sibling can still reuse a completed lookup, including its error.
/// Independent dispatches never contend on a process-wide lock.
pub struct DesktopSnapshotContext {
    pub(super) deadline: Deadline,
    cancellation: CancellationToken,
    on_screen: Lookup,
    all: Lookup,
    filters: Mutex<Filters>,
}

impl DesktopSnapshotContext {
    pub fn new(
        cancellation: CancellationToken,
        warmup: Option<DisplayFilterWarmup>,
    ) -> MacResult<Self> {
        Ok(Self {
            deadline: Deadline::new(super::DEFAULT_TIMEOUT)?,
            cancellation,
            on_screen: Lookup::new(),
            all: Lookup::new(),
            filters: Mutex::new(
                warmup
                    .map(DisplayFilterWarmup::take_ready)
                    .unwrap_or_default(),
            ),
        })
    }

    pub(super) fn take_filter(&self, key: DisplaySnapshotKey) -> Option<SnapshotFilter> {
        self.filters
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .remove(&key)
    }

    pub(in crate::desktop) fn content(&self, scope: WindowScope) -> MacResult<SharedSnapshot> {
        self.content_with(scope, || {
            content::shareable_content(self.deadline, &self.cancellation, scope)
        })
    }

    fn content_with(
        &self,
        scope: WindowScope,
        fetch: impl FnOnce() -> MacResult<SharedSnapshot>,
    ) -> MacResult<SharedSnapshot> {
        if self.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        self.deadline.remaining()?;
        let slot = match scope {
            WindowScope::OnScreen => &self.on_screen,
            WindowScope::All => &self.all,
        };
        // SharedSnapshot is Send. Clone its retained reference under the lock,
        // then let each worker construct and use its own filter independently.
        let result = slot
            .get_or_init(|| Mutex::new(fetch()))
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clone();
        if self.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        self.deadline.remaining()?;
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Barrier;

    fn request() -> DesktopSnapshotContext {
        DesktopSnapshotContext::new(CancellationToken::default(), None).unwrap()
    }

    #[test]
    fn overlapping_and_late_workers_share_only_their_own_scope_and_request() {
        let a = request();
        let b = request();
        let entered = Barrier::new(2);
        let finish = Barrier::new(2);
        let reuse = || {
            let result = a.content_with(WindowScope::OnScreen, || panic!("duplicate lookup"));
            assert!(matches!(result, Err(MacError::TargetUnavailable)));
        };
        std::thread::scope(|threads| {
            threads.spawn(|| {
                let result = a.content_with(WindowScope::OnScreen, || {
                    entered.wait();
                    finish.wait();
                    Err(MacError::TargetUnavailable)
                });
                assert!(matches!(result, Err(MacError::TargetUnavailable)));
            });
            entered.wait();
            let unrelated =
                b.content_with(WindowScope::OnScreen, || Err(MacError::PermissionDenied));
            let wider = a.content_with(WindowScope::All, || Err(MacError::Inactive));
            threads.spawn(reuse);
            finish.wait();
            assert!(matches!(unrelated, Err(MacError::PermissionDenied)));
            assert!(matches!(wider, Err(MacError::Inactive)));
        });
        reuse();
    }

    #[test]
    fn canceled_and_expired_requests_do_not_fetch_or_publish_shared_content() {
        let mut context = request();
        let result = context.content_with(WindowScope::OnScreen, || {
            context.cancellation.cancel();
            Err(MacError::TargetUnavailable)
        });
        assert!(matches!(result, Err(MacError::Canceled)));
        let result = context.content_with(WindowScope::All, || panic!("canceled request ran"));
        assert!(matches!(result, Err(MacError::Canceled)));
        context = request();
        context.deadline = Deadline::expired();
        let result = context.content_with(WindowScope::All, || panic!("expired request ran"));
        assert!(matches!(result, Err(MacError::Timeout)));
    }

    #[test]
    fn an_immediate_request_or_session_teardown_skips_queued_idle_work() {
        let (warmup, work) = DisplayFilterWarmup::deferred(|_| panic!("late lookup"));
        let request =
            DesktopSnapshotContext::new(CancellationToken::default(), Some(warmup)).unwrap();
        work();
        assert!(request.filters.lock().unwrap().is_empty());

        let (warmup, work) = DisplayFilterWarmup::deferred(|_| panic!("retired session"));
        drop(warmup);
        work();

        let (warmup, work) = DisplayFilterWarmup::deferred(|pending| {
            assert!(pending.upgrade().is_some());
        });
        work();
        assert!(warmup.take_ready().is_empty());
    }

    #[test]
    fn foreground_request_never_waits_for_pending_idle_work() {
        let filters = Arc::new(Mutex::new(Filters::new()));
        let callback = filters.clone();
        let pending = Arc::downgrade(&filters);
        let publishing = callback.lock().unwrap();
        let request = DesktopSnapshotContext::new(
            CancellationToken::default(),
            Some(DisplayFilterWarmup { filters }),
        )
        .unwrap();
        assert!(request.filters.lock().unwrap().is_empty());
        drop(publishing);
        drop(callback);
        assert!(pending.upgrade().is_none());
        assert!(request.on_screen.get().is_none() && request.all.get().is_none());
    }
}
