//! Main-thread access to the backing sizes of the current NSScreens.
use crate::{CancellationToken, MacError, MacResult, deadline::Deadline};
use crossbeam_channel::Sender;
use objc2::MainThreadMarker;
use objc2_app_kit::NSScreen;
use objc2_core_foundation::CGSize;
use objc2_foundation::{NSNumber, ns_string};
use std::time::Duration;

// The GUI thread may be joining the capture worker during shutdown.
pub(super) const MAIN_THREAD_TIMEOUT: Duration = Duration::from_millis(250);

#[derive(Clone, Copy)]
pub(super) struct ScreenSize {
    pub id: u32,
    pub points: CGSize,
    pub pixels: CGSize,
}

fn read(main: MainThreadMarker) -> Vec<ScreenSize> {
    objc2::rc::autoreleasepool(|_| {
        NSScreen::screens(main)
            .iter()
            .filter_map(|screen| {
                // NSScreen.CGDirectDisplayID requires macOS 26. Snow Shot supports 15+.
                let number = screen
                    .deviceDescription()
                    .objectForKey(ns_string!("NSScreenNumber"))?
                    .downcast::<NSNumber>()
                    .ok()?;
                let frame = screen.frame();
                Some(ScreenSize {
                    id: number.unsignedIntValue(),
                    points: frame.size,
                    pixels: screen.convertRectToBacking(frame).size,
                })
            })
            .collect()
    })
}

pub(super) fn screen_sizes(
    deadline: Deadline,
    cancellation: &CancellationToken,
) -> MacResult<Vec<ScreenSize>> {
    if cancellation.is_canceled() {
        return Err(MacError::Canceled);
    }
    deadline.remaining()?;
    if let Some(main) = MainThreadMarker::new() {
        return Ok(read(main));
    }

    request_screens(deadline, cancellation, |tx| {
        // A late callback owns only its sender and can safely discard the result.
        dispatch2::DispatchQueue::main().exec_async(move || {
            if let Some(main) = MainThreadMarker::new() {
                let _ = tx.try_send(read(main));
            }
        });
    })
}

fn request_screens(
    deadline: Deadline,
    cancellation: &CancellationToken,
    enqueue: impl FnOnce(Sender<Vec<ScreenSize>>),
) -> MacResult<Vec<ScreenSize>> {
    let (tx, rx) = crossbeam_channel::bounded(1);
    enqueue(tx);
    // Charge time spent dispatching to the same deadline as the rest of discovery.
    let timeout = wait_limit(deadline.remaining()?);
    Ok(cancellation.wait_for(&rx, timeout)?)
}

fn wait_limit(remaining: Duration) -> Duration {
    remaining.min(MAIN_THREAD_TIMEOUT)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn worker_wait_is_bounded_by_both_capture_and_shutdown() {
        let short = Duration::from_millis(20);
        assert_eq!(wait_limit(short), short);
        assert_eq!(
            wait_limit(Duration::from_secs(5)),
            Duration::from_millis(250)
        );

        // Simulate a deadline expiring during dispatch, even with a ready reply.
        let result = request_screens(Deadline::expired(), &CancellationToken::default(), |tx| {
            tx.try_send(Vec::new()).unwrap();
        });
        assert!(matches!(result, Err(MacError::Timeout)));
    }

    #[test]
    fn cancellation_releases_the_worker_without_a_main_thread_reply() {
        let token = CancellationToken::default();
        let worker_token = token.clone();
        let (queued, pending) = crossbeam_channel::bounded(0);
        let worker = std::thread::spawn(move || {
            let deadline = Deadline::new(Duration::from_secs(5)).unwrap();
            request_screens(deadline, &worker_token, |tx| queued.send(tx).unwrap())
        });
        let reply = pending.recv_timeout(Duration::from_secs(5)).unwrap();
        token.cancel();
        assert!(matches!(worker.join().unwrap(), Err(MacError::Canceled)));
        assert!(matches!(
            reply.try_send(Vec::new()),
            Err(crossbeam_channel::TrySendError::Disconnected(_))
        ));
    }

    #[test]
    fn cancellation_wins_over_a_ready_reply() {
        let token = CancellationToken::default();
        let deadline = Deadline::new(Duration::from_secs(5)).unwrap();
        let result = request_screens(deadline, &token, |tx| {
            tx.try_send(Vec::new()).unwrap();
            token.cancel();
        });
        assert!(matches!(result, Err(MacError::Canceled)));
    }

    #[test]
    fn a_lost_callback_is_a_native_failure() {
        let deadline = Deadline::new(Duration::from_secs(5)).unwrap();
        assert!(matches!(
            request_screens(deadline, &CancellationToken::default(), drop),
            Err(MacError::Native { .. })
        ));
    }
}
