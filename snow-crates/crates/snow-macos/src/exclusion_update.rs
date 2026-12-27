//! Completion barriers for native filter mutations. A deadline reports failure;
//! only terminal callbacks release the barrier for the next native mutation.
use std::{collections::HashSet, time::Instant};

/// Tracks the latest request independently of the filter safe to use on a new display.
#[derive(Clone, Copy, Default)]
pub(crate) struct ExclusionGenerations {
    requested: u64,
    applied: u64,
    failed: u64,
}

impl ExclusionGenerations {
    pub(crate) fn request(&mut self) -> Option<u64> {
        self.requested = self.requested.checked_add(1)?;
        Some(self.requested)
    }

    pub(crate) fn complete(&mut self, generation: u64, success: bool) {
        if success {
            self.applied = generation;
        } else {
            self.failed = generation;
        }
    }

    fn pending(self) -> bool {
        self.applied != self.requested && self.failed != self.requested
    }

    pub(crate) fn status(self) -> (u64, u64, u32) {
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

    pub(crate) fn handoff_filter(self, in_flight: bool) -> (u64, bool) {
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
        let mut filters = ExclusionGenerations::default();
        assert_eq!(filters.handoff_filter(false), (0, true));
        let first = filters.request().unwrap();
        let second = filters.request().unwrap();
        filters.complete(first, true);
        assert_eq!(filters.status(), (2, 1, 1));
        assert_eq!(filters.handoff_filter(false), (1, false));
        filters.complete(second, false);
        assert_eq!(filters.status(), (2, 1, 2));
        assert_eq!(filters.handoff_filter(true), (1, false));
        assert_eq!(filters.handoff_filter(false), (1, true));
        let third = filters.request().unwrap();
        filters.complete(third, true);
        assert_eq!(filters.handoff_filter(false), (3, true));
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
