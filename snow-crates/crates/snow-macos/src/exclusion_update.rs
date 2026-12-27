//! Completion barriers for native filter mutations. A deadline reports failure;
//! only terminal callbacks release the barrier for the next native mutation.
use std::{collections::HashSet, sync::Arc, time::Instant};

pub(crate) struct ExclusionRequest {
    pub(crate) generation: u64,
    pub(crate) windows: Vec<u32>,
    pub(crate) processes: Vec<i32>,
    pub(crate) required: Vec<u32>,
}

/// The last applied filter and the latest list of live windows change independently.
/// A retired ID must not hold up a reopen, even during discovery or a native timeout.
#[derive(Default)]
pub(crate) struct ExclusionState {
    snapshot: ExclusionSnapshot,
    pending: Option<ExclusionRequest>,
    applied_required: Arc<[u32]>,
}

impl ExclusionState {
    /// The caller supplies sorted, unique window IDs and validated requirements.
    pub(crate) fn request(
        &mut self,
        windows: Vec<u32>,
        processes: Vec<i32>,
        required: Vec<u32>,
    ) -> Option<u64> {
        let generation = self.snapshot.requested.checked_add(1)?;
        self.snapshot.requested = generation;
        self.pending = Some(ExclusionRequest {
            generation,
            windows,
            processes,
            required,
        });
        self.refresh_requirements();
        Some(generation)
    }

    pub(crate) fn take_pending(&mut self) -> Option<ExclusionRequest> {
        self.pending.take()
    }

    pub(crate) fn complete(&mut self, generation: u64, applied_required: Option<Vec<u32>>) {
        if let Some(required) = applied_required {
            self.snapshot.applied = generation;
            self.applied_required = required.into();
            // A newer request can already be queued when this callback arrives.
            self.refresh_requirements();
        } else {
            self.snapshot.failed = generation;
        }
    }

    fn refresh_requirements(&mut self) {
        self.snapshot.required = match &self.pending {
            Some(latest) => self
                .applied_required
                .iter()
                .copied()
                .filter(|id| latest.windows.binary_search(id).is_ok())
                .collect(),
            None => self.applied_required.clone(),
        };
    }

    pub(crate) fn snapshot(&self) -> ExclusionSnapshot {
        self.snapshot.clone()
    }
}

/// Tracks the latest request independently of the filter safe to use on a new display.
#[derive(Clone, Default)]
pub(crate) struct ExclusionSnapshot {
    requested: u64,
    applied: u64,
    failed: u64,
    pub(crate) required: Arc<[u32]>,
}

impl ExclusionSnapshot {
    fn pending(&self) -> bool {
        self.applied != self.requested && self.failed != self.requested
    }

    pub(crate) fn status(&self) -> (u64, u64, u32) {
        // SnowRecordingExclusionStatus wire values.
        let status = if self.pending() {
            1
        } else if self.applied == self.requested {
            0
        } else {
            2
        };
        (self.requested, self.applied, status)
    }

    pub(crate) fn handoff_filter(&self, in_flight: bool) -> (u64, bool) {
        // Timeouts report failure before the final native callback arrives.
        (self.applied, !self.pending() && !in_flight)
    }
}

pub(crate) enum NativeUpdateProgress {
    Pending { report_timeout: bool },
    Settled { success: bool },
}

pub(crate) struct NativeUpdateBarrier {
    deadline: Instant,
    failed: bool,
    timed_out: bool,
}
impl NativeUpdateBarrier {
    pub(crate) fn new(deadline: Instant, failed: bool) -> Self {
        Self {
            deadline,
            failed,
            timed_out: false,
        }
    }
    pub(crate) fn stream_group_replaced(&mut self) {
        // A late acknowledgment from a retired stream cannot certify its replacement.
        self.failed = true;
    }
    pub(crate) fn poll(
        &mut self,
        outstanding: usize,
        failed: bool,
        now: Instant,
    ) -> NativeUpdateProgress {
        self.failed |= failed;
        let report_timeout = !self.timed_out && now >= self.deadline;
        self.timed_out |= report_timeout;
        if outstanding == 0 {
            NativeUpdateProgress::Settled {
                success: !self.failed && !self.timed_out,
            }
        } else {
            NativeUpdateProgress::Pending { report_timeout }
        }
    }
}

pub(crate) fn contains_required_windows(
    required: &[u32],
    available: impl Iterator<Item = u32>,
) -> bool {
    if required.is_empty() {
        return true;
    }
    let available: HashSet<u32> = available.collect();
    required.iter().all(|id| available.contains(id))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn handoff_uses_last_applied_filter_only_after_native_work_settles() {
        let mut filters = ExclusionState::default();
        assert_eq!(filters.snapshot().handoff_filter(false), (0, true));
        filters.request(vec![7, 9], vec![3], vec![7, 9]).unwrap();
        let first = filters.take_pending().unwrap();
        filters.request(vec![7, 11], vec![], vec![7, 11]).unwrap();
        filters.complete(first.generation, Some(first.required));
        let pending = filters.snapshot();
        assert_eq!(pending.status(), (2, 1, 1));
        assert_eq!(pending.handoff_filter(false), (1, false));
        assert_eq!(&*pending.required, &[7]);
        let second = filters.take_pending().unwrap();
        filters.complete(second.generation, None);
        let failed = filters.snapshot();
        assert_eq!(failed.status(), (2, 1, 2));
        assert_eq!(failed.handoff_filter(true), (1, false));
        assert_eq!(failed.handoff_filter(false), (1, true));
        assert_eq!(&*failed.required, &[7]);
        filters.request(vec![7, 11], vec![], vec![7, 11]).unwrap();
        let third = filters.take_pending().unwrap();
        filters.complete(third.generation, Some(third.required));
        assert_eq!(filters.snapshot().handoff_filter(false), (3, true));
        assert_eq!(&*filters.snapshot().required, &[7, 11]);
    }

    #[test]
    fn failed_removal_never_requires_a_retired_popup_on_resume() {
        let mut filters = ExclusionState::default();
        filters.request(vec![1, 7, 9], vec![3], vec![7, 9]).unwrap();
        let initial = filters.take_pending().unwrap();
        assert_eq!(initial.windows, [1, 7, 9]);
        assert_eq!(initial.processes, [3]);
        filters.complete(initial.generation, Some(initial.required));

        filters.request(vec![1, 7], vec![], vec![7]).unwrap();
        let removal = filters.take_pending().unwrap();
        assert_eq!(&*filters.snapshot().required, &[7]);
        filters.complete(removal.generation, None);
        let reopen = filters.snapshot();
        assert_eq!(reopen.status(), (2, 1, 2));
        assert!(contains_required_windows(&reopen.required, [7].into_iter()));
        assert!(!contains_required_windows(
            &reopen.required,
            [1].into_iter()
        ));

        // A superseded request must not permanently waive a live window's requirement.
        filters.request(vec![], vec![], vec![]).unwrap();
        filters.request(vec![7, 9], vec![], vec![7, 9]).unwrap();
        assert_eq!(&*filters.snapshot().required, &[7, 9]);
    }

    #[test]
    fn resume_before_acknowledgment_cannot_approve_the_new_stream_group() {
        let now = Instant::now();
        let mut barrier = NativeUpdateBarrier::new(now + Duration::from_secs(1), false);
        barrier.stream_group_replaced();
        assert!(matches!(
            barrier.poll(1, false, now),
            NativeUpdateProgress::Pending { .. }
        ));
        assert!(matches!(
            barrier.poll(0, false, now),
            NativeUpdateProgress::Settled { success: false }
        ));
    }

    #[test]
    fn timeout_retains_pending_native_operations_and_late_success_stays_failed() {
        let deadline = Instant::now();
        let mut barrier = NativeUpdateBarrier::new(deadline, false);
        assert!(matches!(
            barrier.poll(2, false, deadline),
            NativeUpdateProgress::Pending {
                report_timeout: true
            }
        ));
        assert!(matches!(
            barrier.poll(1, false, deadline + Duration::from_secs(1)),
            NativeUpdateProgress::Pending {
                report_timeout: false
            }
        ));
        assert!(matches!(
            barrier.poll(0, false, deadline + Duration::from_secs(2)),
            NativeUpdateProgress::Settled { success: false }
        ));
    }

    #[test]
    fn partial_failure_waits_for_all_callbacks_before_releasing_the_barrier() {
        let now = Instant::now();
        let mut barrier = NativeUpdateBarrier::new(now + Duration::from_secs(5), false);
        assert!(matches!(
            barrier.poll(1, true, now),
            NativeUpdateProgress::Pending {
                report_timeout: false
            }
        ));
        assert!(matches!(
            barrier.poll(0, false, now),
            NativeUpdateProgress::Settled { success: false }
        ));
        let mut successful = NativeUpdateBarrier::new(now + Duration::from_secs(5), false);
        assert!(matches!(
            successful.poll(0, false, now),
            NativeUpdateProgress::Settled { success: true }
        ));
    }

    #[test]
    fn replacement_snapshot_must_include_every_required_window() {
        assert!(contains_required_windows(&[], [].into_iter()));
        assert!(contains_required_windows(&[9, 7, 9], [7, 8, 9].into_iter()));
        assert!(!contains_required_windows(&[7, 9], [7, 8].into_iter()));
    }
}
