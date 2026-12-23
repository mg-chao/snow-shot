//! The initial picture has one deadline from discovery through publication.
//! Its trace covers all displays, retries and the first muxed video packet.
use crate::{CancellationToken, MacError, MacResult, deadline::Deadline};
use dispatch2::{DispatchQueue, DispatchRetained};
use std::{
    ffi::{CStr, c_char},
    sync::{
        Arc, LazyLock, Mutex, OnceLock,
        atomic::{AtomicBool, AtomicU64, Ordering},
    },
    time::{Duration, Instant},
};

pub type Callback = extern "C" fn(*const c_char, u64, u32, u32, u64, i64);
static CALLBACK: Mutex<Option<Callback>> = Mutex::new(None);
static ENABLED: AtomicBool = AtomicBool::new(false);
static DIAGNOSTICS: LazyLock<DispatchRetained<DispatchQueue>> =
    LazyLock::new(|| DispatchQueue::new("app.snow.capture.diagnostics", None));

/// Registration and delivery run on one serial queue. Disconnect waits for
/// in-flight callbacks before the host shuts down its diagnostics service.
pub fn set_callback(callback: Option<Callback>) {
    DIAGNOSTICS.exec_sync(move || {
        *CALLBACK.lock().unwrap_or_else(|e| e.into_inner()) = callback;
        ENABLED.store(callback.is_some(), Ordering::Release);
    });
}

#[derive(Clone, Copy)]
pub struct StartupTrace {
    start: Instant,
    operation: u64,
    attempt: u32,
    source: u32,
}

impl StartupTrace {
    pub(crate) fn new() -> Self {
        static NEXT: AtomicU64 = AtomicU64::new(1);
        Self {
            start: Instant::now(),
            operation: NEXT.fetch_add(1, Ordering::Relaxed),
            attempt: 0,
            source: 0,
        }
    }

    pub(crate) fn next_attempt(&mut self) -> Self {
        self.attempt = self.attempt.saturating_add(1);
        *self
    }

    pub(crate) fn for_source(self, index: usize) -> Self {
        Self {
            source: index as u32 + 1,
            ..self
        }
    }

    pub fn record(self, stage: &'static CStr, value: i64) {
        if !ENABLED.load(Ordering::Acquire) {
            return;
        }
        let elapsed_ms = self.start.elapsed().as_millis() as u64;
        DIAGNOSTICS.exec_async(move || {
            let callback = *CALLBACK.lock().unwrap_or_else(|e| e.into_inner());
            if let Some(callback) = callback {
                callback(
                    stage.as_ptr(),
                    self.operation,
                    self.attempt,
                    self.source,
                    elapsed_ms,
                    value,
                );
            }
        });
    }
}

/// A terminal callback and first publication must have a definite order.
/// Ordinary frame reads only need the sticky error, never the publication lock.
#[derive(Default)]
pub(crate) struct StreamStatus {
    failure: OnceLock<MacError>,
    publication: Mutex<()>,
}

impl StreamStatus {
    pub(crate) fn fail(&self, error: MacError) {
        let _guard = self.publication.lock().unwrap_or_else(|e| e.into_inner());
        let _ = self.failure.set(error);
    }

    pub(crate) fn check(&self) -> MacResult<()> {
        self.failure.get().cloned().map_or(Ok(()), Err)
    }
}

/// A producer and its first consumer share the same absolute deadline. The
/// trace can outlive publication, e.g. when the encoder buffers its first packet.
#[must_use = "commit the first picture before publishing it"]
pub struct CaptureStartup {
    pub(crate) deadline: Deadline,
    pub(crate) cancellation: CancellationToken,
    pub(crate) trace: StartupTrace,
    sources: Vec<Arc<StreamStatus>>,
}

impl CaptureStartup {
    /// Begin one acquisition budget before starting any producer work.
    pub fn new(timeout: Duration, cancellation: CancellationToken) -> MacResult<Self> {
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        Ok(Self {
            deadline: Deadline::new(timeout)?,
            cancellation,
            trace: StartupTrace::new(),
            sources: Vec::new(),
        })
    }

    /// Bind only the producers that supplied the completed picture. A display
    /// may have been replaced during discovery or while following the cursor.
    pub(crate) fn with_sources(mut self, sources: impl Iterator<Item = Arc<StreamStatus>>) -> Self {
        self.sources = sources.collect();
        self
    }

    pub fn trace(&self) -> StartupTrace {
        self.trace
    }

    pub fn remaining(&self) -> MacResult<Duration> {
        if self.cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        for source in &self.sources {
            source.check()?;
        }
        self.deadline
            .remaining()
            .map_err(|_| MacError::StartupTimeout)
    }

    /// A full encoder or a temporarily blank source may need a short retry.
    pub fn wait_to_retry(&self, interval: Duration) -> MacResult<()> {
        let wait = interval.min(self.remaining()?);
        let _ = self.cancellation.receiver().recv_timeout(wait);
        self.remaining().map(|_| ())
    }

    /// Only publish a usable result. The closure must be short and must never
    /// enter the cancellation token or block on a native operation.
    pub fn commit<T>(self, publish: impl FnOnce() -> T) -> MacResult<T> {
        // Only the owner of this picture locks multiple sources. Each callback
        // locks its own source, and no lock is held during readback or encoding.
        let _guards: Vec<_> = self
            .sources
            .iter()
            .map(|source| source.publication.lock().unwrap_or_else(|e| e.into_inner()))
            .collect();
        self.cancellation.commit(|| {
            self.remaining()?;
            Ok(publish())
        })?
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cancellation_and_expiration_both_prevent_first_publication() {
        let mut expired = CaptureStartup::new(Duration::from_secs(5), Default::default()).unwrap();
        expired.deadline = Deadline::expired();
        assert!(matches!(
            expired.wait_to_retry(Duration::ZERO),
            Err(MacError::StartupTimeout)
        ));
        assert!(matches!(
            expired.commit(|| panic!("late publication")),
            Err(MacError::StartupTimeout)
        ));

        let canceled = CaptureStartup::new(Duration::from_secs(5), Default::default()).unwrap();
        canceled.cancellation.cancel();
        assert!(matches!(
            canceled.commit(|| panic!("canceled publication")),
            Err(MacError::Canceled)
        ));

        let ready = CaptureStartup::new(Duration::from_secs(5), Default::default()).unwrap();
        let token = ready.cancellation.clone();
        let value = ready.commit(|| 42).unwrap();
        token.cancel();
        assert_eq!(value, 42);
    }

    #[test]
    fn startup_publication_serializes_failure_from_an_active_source() {
        let active = Arc::new(StreamStatus::default());
        let startup = CaptureStartup::new(Duration::from_secs(5), Default::default())
            .unwrap()
            .with_sources(std::iter::once(active.clone()));
        let worker = startup
            .commit(|| {
                assert!(active.publication.try_lock().is_err());
                let producer = active.clone();
                let worker = std::thread::spawn(move || producer.fail(MacError::PermissionDenied));
                active.check().unwrap();
                worker
            })
            .unwrap();
        worker.join().unwrap();
        assert!(matches!(active.check(), Err(MacError::PermissionDenied)));
    }

    #[test]
    fn diagnostic_disconnect_drains_one_operation_in_order() {
        static EVENTS: Mutex<Vec<(u64, u32, u32, i64)>> = Mutex::new(Vec::new());
        extern "C" fn observe(
            _: *const c_char,
            operation: u64,
            attempt: u32,
            source: u32,
            _: u64,
            value: i64,
        ) {
            EVENTS
                .lock()
                .unwrap()
                .push((operation, attempt, source, value));
        }
        let mut trace = StartupTrace::new();
        set_callback(Some(observe));
        trace.record(c"layout_requested", 0);
        trace
            .next_attempt()
            .for_source(1)
            .record(c"start_requested", 1);
        trace
            .next_attempt()
            .for_source(0)
            .record(c"start_requested", 2);
        set_callback(None);
        let events: Vec<_> = EVENTS
            .lock()
            .unwrap()
            .iter()
            .copied()
            .filter(|entry| entry.0 == trace.operation)
            .collect();
        assert_eq!(
            events,
            [
                (trace.operation, 0, 0, 0),
                (trace.operation, 1, 2, 1),
                (trace.operation, 2, 1, 2)
            ]
        );
    }
}
