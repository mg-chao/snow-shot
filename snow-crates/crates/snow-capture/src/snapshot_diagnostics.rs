//! Diagnostics for Windows single-shot backend selection.

use std::cell::Cell;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

use crate::backend::CaptureBackendKind;
pub use crate::backend::SnapshotOperation as Operation;
use crate::error::{CaptureError, CaptureResult};

impl Operation {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Prepare => "prepare",
            Self::Frame => "frame",
            Self::Region => "region",
            Self::DesktopRegion => "desktop_region",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Initialization,
    Capture,
    FirstFrame,
    Readback,
    Conversion,
    Budget,
}

impl Stage {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Initialization => "initialization",
            Self::Capture => "capture",
            Self::FirstFrame => "first_frame",
            Self::Readback => "readback",
            Self::Conversion => "conversion",
            Self::Budget => "budget",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    Succeeded,
    Failed,
    Skipped,
}

impl Outcome {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Succeeded => "succeeded",
            Self::Failed => "failed",
            Self::Skipped => "skipped",
        }
    }
}

#[derive(Debug)]
pub struct BackendAttempt<'a> {
    pub group_id: u64,
    pub backend: CaptureBackendKind,
    pub operation: Operation,
    pub outcome: Outcome,
    pub stage: Option<Stage>,
    pub reason: Option<&'static str>,
    pub elapsed: Duration,
    pub hresult: Option<i32>,
    pub error: Option<&'a CaptureError>,
}

pub type BackendAttemptHandler = fn(&BackendAttempt<'_>);

static HANDLER: Mutex<Option<BackendAttemptHandler>> = Mutex::new(None);
static NEXT_GROUP_ID: AtomicU64 = AtomicU64::new(1);

/// Install a process-wide handler. It may be called concurrently on capture
/// threads and is invoked without the registration lock held.
pub fn set_backend_attempt_handler(handler: Option<BackendAttemptHandler>) {
    *HANDLER.lock().unwrap() = handler;
}

fn emit(record: BackendAttempt<'_>) {
    #[cfg(test)]
    TEST_RECORDS.with(|records| {
        if let Some(records) = records.borrow_mut().as_mut() {
            records.push(RecordedAttempt::from(&record));
        }
    });
    let handler = *HANDLER.lock().unwrap();
    if let Some(handler) = handler {
        handler(&record);
    }
}

#[derive(Clone, Copy)]
pub(crate) struct AttemptGroup {
    id: u64,
    operation: Operation,
}

impl AttemptGroup {
    pub(crate) fn new(operation: Operation) -> Self {
        Self {
            id: NEXT_GROUP_ID.fetch_add(1, Ordering::Relaxed),
            operation,
        }
    }

    pub(crate) fn begin(self, backend: CaptureBackendKind) -> Attempt {
        Attempt {
            group: self,
            backend,
            started: Instant::now(),
            scope: Scope::enter(Stage::Initialization),
        }
    }
}

pub(crate) struct Attempt {
    group: AttemptGroup,
    backend: CaptureBackendKind,
    started: Instant,
    scope: Scope,
}

impl Attempt {
    pub(crate) fn initialized(&self) {
        if self.group.operation != Operation::Prepare {
            set_stage(Stage::Capture);
        }
    }

    pub(crate) fn finish<T>(self, result: &CaptureResult<T>, handled: impl FnOnce(&T) -> bool) {
        let elapsed = self.started.elapsed();
        let context = self.scope.context();
        drop(self.scope);
        // The deadline owner reports a first-frame timeout after capture access closes.
        if matches!(result, Err(error) if error.first_frame_timeout_kind().is_some()) {
            return;
        }
        let (outcome, stage, reason, hresult, error) = match result {
            Ok(value) if handled(value) => (Outcome::Succeeded, None, None, None, None),
            Ok(_) => (
                Outcome::Skipped,
                None,
                Some("unsupported_operation"),
                None,
                None,
            ),
            Err(error) => (
                Outcome::Failed,
                Some(context.stage),
                Some(context.reason(error)),
                native_hresult(error).or(context.hresult),
                Some(error),
            ),
        };
        emit(BackendAttempt {
            group_id: self.group.id,
            backend: self.backend,
            operation: self.group.operation,
            outcome,
            stage,
            reason,
            elapsed,
            hresult,
            error,
        });
    }
}

pub(crate) fn finish_attempt<T>(
    attempt: Option<Attempt>,
    result: CaptureResult<T>,
    handled: impl FnOnce(&T) -> bool,
) -> CaptureResult<T> {
    if let Some(attempt) = attempt {
        attempt.finish(&result, handled);
    }
    result
}

#[derive(Clone, Copy, Debug)]
pub(super) struct FailureContext {
    stage: Stage,
    hresult: Option<i32>,
}

impl FailureContext {
    const fn new(stage: Stage) -> Self {
        Self {
            stage,
            hresult: None,
        }
    }

    fn reason(self, error: &CaptureError) -> &'static str {
        match (self.stage, error) {
            (_, CaptureError::UnsupportedFormat(_)) => "format_mismatch",
            (Stage::FirstFrame, CaptureError::Timeout) => "first_frame_timeout",
            (Stage::Initialization, _) => "initialization_failed",
            (Stage::Readback, _) => "readback_failed",
            (Stage::Conversion, _) => "conversion_failed",
            _ => "backend_error",
        }
    }
}

#[derive(Clone, Copy)]
struct State {
    failure: FailureContext,
}

thread_local! {
    static CURRENT: Cell<Option<State>> = const { Cell::new(None) };
}

fn update(f: impl FnOnce(&mut State)) {
    CURRENT.with(|current| {
        if let Some(mut state) = current.get() {
            f(&mut state);
            current.set(Some(state));
        }
    });
}

struct Scope(Option<State>);

impl Scope {
    fn enter(stage: Stage) -> Self {
        Self(CURRENT.replace(Some(State {
            failure: FailureContext::new(stage),
        })))
    }

    fn context(&self) -> FailureContext {
        CURRENT.get().expect("snapshot diagnostic scope").failure
    }
}

impl Drop for Scope {
    fn drop(&mut self) {
        CURRENT.set(self.0);
    }
}

pub(super) fn is_active() -> bool {
    CURRENT.get().is_some()
}

pub(super) fn set_stage(stage: Stage) {
    update(|state| state.failure = FailureContext::new(stage));
}

pub(super) fn note_hresult(code: windows::core::HRESULT) {
    update(|state| state.failure.hresult = Some(code.0));
}

pub(super) fn note_error_hresult(error: &CaptureError) {
    if let Some(code) = native_hresult(error) {
        note_hresult(windows::core::HRESULT(code));
    }
}

pub(super) fn native_hresult(error: &CaptureError) -> Option<i32> {
    if let CaptureError::Platform(error) = error {
        error
            .chain()
            .find_map(|cause| cause.downcast_ref::<windows::core::Error>())
            .map(|error| error.code().0)
    } else {
        None
    }
}

pub(super) fn with_failure_context<T>(
    enabled: bool,
    stage: Stage,
    capture: impl FnOnce() -> CaptureResult<T>,
) -> (CaptureResult<T>, Option<FailureContext>) {
    let scope = enabled.then(|| Scope::enter(stage));
    let result = capture();
    let failure = result
        .is_err()
        .then(|| scope.as_ref().map(Scope::context))
        .flatten();
    (result, failure)
}

pub(super) fn restore_failure_context<T>(
    (result, failure): (CaptureResult<T>, Option<FailureContext>),
) -> CaptureResult<T> {
    if let Some(failure) = failure {
        update(|state| state.failure = failure);
    }
    result
}

#[cfg(test)]
thread_local! {
    static TEST_RECORDS: std::cell::RefCell<Option<Vec<RecordedAttempt>>> = const {
        std::cell::RefCell::new(None)
    };
}

#[cfg(test)]
#[derive(Debug)]
pub(crate) struct RecordedAttempt {
    pub group_id: u64,
    pub backend: CaptureBackendKind,
    pub operation: Operation,
    pub outcome: Outcome,
    pub stage: Option<Stage>,
    pub reason: Option<&'static str>,
    pub hresult: Option<i32>,
    pub error: Option<String>,
}

#[cfg(test)]
impl From<&BackendAttempt<'_>> for RecordedAttempt {
    fn from(record: &BackendAttempt<'_>) -> Self {
        Self {
            group_id: record.group_id,
            backend: record.backend,
            operation: record.operation,
            outcome: record.outcome,
            stage: record.stage,
            reason: record.reason,
            hresult: record.hresult,
            error: record.error.map(ToString::to_string),
        }
    }
}

#[cfg(test)]
pub(crate) fn record_test_attempts<T>(capture: impl FnOnce() -> T) -> (T, Vec<RecordedAttempt>) {
    assert!(TEST_RECORDS.replace(Some(Vec::new())).is_none());
    let result = capture();
    (result, TEST_RECORDS.take().unwrap())
}
