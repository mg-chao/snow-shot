use snow_media::follow_mouse::FollowSample;
use snow_media::geometry::{DesktopRect, DesktopTransform};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// Desktop rectangle of the latest frame accepted by the recording output.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CaptureViewport {
    pub revision: u64,
    pub source: DesktopRect,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FollowSnapshot {
    pub sequence: u64,
    pub sampled_at: Duration,
    pub crop: DesktopRect,
    pub target: (f64, f64),
    pub display_id: u64,
    pub display_bounds: DesktopRect,
}

#[derive(Default)]
struct Latest {
    viewport: Option<CaptureViewport>,
    follow: Option<FollowSnapshot>,
}

#[derive(Clone)]
pub(crate) struct CaptureViewportState {
    origin: Instant,
    latest: Arc<Mutex<Latest>>,
}

impl Default for CaptureViewportState {
    fn default() -> Self {
        Self {
            origin: Instant::now(),
            latest: Default::default(),
        }
    }
}

impl CaptureViewportState {
    /// Readers never wait for capture or encoder work, including during teardown.
    pub fn snapshot(&self) -> Option<CaptureViewport> {
        self.latest.try_lock().ok()?.viewport
    }

    pub fn follow_snapshot(&self) -> Option<FollowSnapshot> {
        self.latest.try_lock().ok()?.follow
    }

    /// Both values come from the same successfully submitted frame.
    pub fn publish(&self, transform: Option<DesktopTransform>, follow: Option<FollowSample>) {
        let Some(source) = transform.and_then(|value| value.source.validate().ok()) else {
            return;
        };
        let mut latest = self
            .latest
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        if latest.viewport.is_none_or(|value| value.source != source) {
            let revision = latest
                .viewport
                .map_or(1, |value| value.revision.saturating_add(1));
            latest.viewport = Some(CaptureViewport { revision, source });
        }
        if let Some(sample) = follow {
            let mut snapshot = FollowSnapshot {
                sequence: latest.follow.map_or(0, |previous| previous.sequence),
                sampled_at: sample.sampled_at.saturating_duration_since(self.origin),
                crop: source,
                target: sample.target,
                display_id: sample.display_id,
                display_bounds: sample.display_bounds,
            };
            if latest.follow != Some(snapshot) {
                snapshot.sequence = snapshot.sequence.saturating_add(1);
                latest.follow = Some(snapshot);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_media::geometry::{DesktopSpace, PixelSize};

    fn transform(x: f64) -> DesktopTransform {
        DesktopTransform::new(
            DesktopRect {
                space: DesktopSpace::Points,
                x,
                y: -20.25,
                width: 120.5,
                height: 80.75,
            },
            PixelSize::new(241, 162).unwrap(),
        )
        .unwrap()
    }

    #[test]
    fn capture_viewport_retains_only_valid_accepted_geometry() {
        let state = CaptureViewportState::default();
        assert_eq!(state.snapshot(), None);
        state.publish(None, None);
        assert_eq!(state.snapshot(), None);
        state.publish(Some(transform(-100.5)), None);
        let first = state.snapshot().unwrap();
        assert_eq!(first.revision, 1);
        assert_eq!(first.source, transform(-100.5).source);
        state.publish(Some(transform(-100.5)), None);
        state.publish(None, None);
        let mut invalid = transform(0.0);
        invalid.source.width = f64::NAN;
        state.publish(Some(invalid), None);
        assert_eq!(state.snapshot(), Some(first));
        state.clone().publish(Some(transform(500.25)), None);
        let second = state.snapshot().unwrap();
        assert_eq!(second.revision, 2);
        assert_eq!(second.source, transform(500.25).source);
    }

    #[test]
    fn follow_snapshot_retains_frame_time_and_orders_committed_display_handoffs() {
        let state = CaptureViewportState::default();
        let frame = transform(-100.5);
        let first = FollowSample {
            sampled_at: state.origin + Duration::from_millis(30),
            display_id: 11,
            display_bounds: DesktopRect {
                x: -500.0,
                y: -100.0,
                width: 800.0,
                height: 600.0,
                ..frame.source
            },
            target: (-60.0, -20.25),
        };
        assert!(state.follow_snapshot().is_none());
        state.publish(Some(frame), Some(first));
        let snapshot = state.follow_snapshot().unwrap();
        assert_eq!(snapshot.sequence, 1);
        assert_eq!(snapshot.sampled_at, Duration::from_millis(30));
        assert_eq!(snapshot.crop, frame.source);
        assert_eq!(state.snapshot().unwrap().source, snapshot.crop);
        assert_eq!(snapshot.target, first.target);
        state.publish(Some(frame), Some(first));
        state.publish(None, Some(first));
        assert_eq!(state.follow_snapshot(), Some(snapshot));

        // A prepared destination can have been sampled before the last active frame.
        let next = FollowSample {
            sampled_at: state.origin + Duration::from_millis(20),
            display_id: 12,
            ..first
        };
        state.publish(Some(frame), Some(next));
        let handoff = state.follow_snapshot().unwrap();
        assert_eq!(handoff.sequence, 2);
        assert_eq!(handoff.sampled_at, Duration::from_millis(20));
        assert_eq!(handoff.display_id, 12);
        assert_eq!(state.snapshot().unwrap().revision, 1);

        let moved = transform(100.5);
        state.publish(Some(moved), Some(next));
        let viewport = state.snapshot().unwrap();
        assert_eq!(viewport.revision, 2);
        assert_eq!(viewport.source, moved.source);
        assert_eq!(state.follow_snapshot().unwrap().crop, viewport.source);
    }

    #[test]
    fn capture_viewport_poll_does_not_wait_for_publisher() {
        let state = CaptureViewportState::default();
        state.publish(Some(transform(0.0)), None);
        let locked = state.latest.lock().unwrap();
        assert_eq!(state.snapshot(), None);
        assert_eq!(state.follow_snapshot(), None);
        drop(locked);
        assert_eq!(state.snapshot().unwrap().revision, 1);
    }
}
