use std::collections::VecDeque;
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use smallvec::SmallVec;
use snow_core::recording_clock::RecordingClock;
use snow_media::geometry::{DesktopRect, PixelRect};
use snow_recording_model::PointerSample;

use crate::output_schedule::OutputSchedule;

const MAX_BACKLOG: Duration = Duration::from_secs(2);
const MAX_PENDING: usize = 2048;
const MAX_CONFIGURED_FPS: u32 = 120;
// Samples have millisecond timestamps.
const MAX_SAMPLING_FPS: u32 = 1000;

pub(crate) fn effective_fps(configured: u32, capture: u32, output: u32) -> u32 {
    let configured = if configured == 0 {
        crate::DirectRecordingConfig::DEFAULT_MOUSE_EFFECTS_FPS
    } else {
        configured
    };
    configured
        .min(MAX_CONFIGURED_FPS)
        .max(capture)
        .max(output)
        .min(MAX_SAMPLING_FPS)
}

#[derive(Clone, Copy)]
struct DesktopPosition {
    x: f64,
    y: f64,
    visible: bool,
}

struct Observation {
    at: Instant,
    position: Option<DesktopPosition>,
}

pub(crate) struct MousePositionSample {
    at_ms: u64,
    position: Option<DesktopPosition>,
    break_before: bool,
}

impl MousePositionSample {
    fn project(&self, source: DesktopRect, destination: PixelRect) -> PointerSample {
        PointerSample {
            position: self
                .position
                .and_then(|point| project(point.x, point.y, source, destination)),
            at_ms: self.at_ms,
            cursor_visible: self.position.is_some_and(|point| point.visible),
            break_before: self.break_before,
        }
    }
}

/// Retains the latest desktop point if the current viewport clips it.
#[derive(Default)]
pub(crate) struct MousePositionProjection {
    clipped: Option<MousePositionSample>,
}

impl MousePositionProjection {
    pub(crate) fn observe(
        &mut self,
        sample: MousePositionSample,
        source: DesktopRect,
        destination: PixelRect,
    ) -> PointerSample {
        let projected = sample.project(source, destination);
        self.clipped =
            (projected.position.is_none() && sample.position.is_some()).then_some(sample);
        projected
    }

    pub(crate) fn recover_clipped(
        &mut self,
        source: DesktopRect,
        destination: PixelRect,
    ) -> Option<PointerSample> {
        let projected = self.clipped.as_ref()?.project(source, destination);
        projected.position?;
        self.clipped = None;
        Some(projected)
    }

    pub(crate) fn clear(&mut self) {
        self.clipped = None;
    }
}

pub(crate) fn project(
    x: f64,
    y: f64,
    source: DesktopRect,
    destination: PixelRect,
) -> Option<(i32, i32)> {
    if !x.is_finite()
        || !y.is_finite()
        || x < source.x
        || y < source.y
        || x >= source.right()
        || y >= source.bottom()
    {
        return None;
    }
    Some((
        (f64::from(destination.x) + (x - source.x) / source.width * f64::from(destination.width))
            .floor() as i32,
        (f64::from(destination.y) + (y - source.y) / source.height * f64::from(destination.height))
            .floor() as i32,
    ))
}

#[derive(Default)]
struct Samples {
    since: Option<Instant>,
    stopped: bool,
    pending: VecDeque<Observation>,
    overflowed: bool,
}

impl Samples {
    fn reset(&mut self, since: Option<Instant>) {
        self.since = since;
        self.pending.clear();
        self.overflowed = false;
    }

    fn push(&mut self, observation: Observation) {
        while self.pending.len() >= MAX_PENDING
            || self.pending.front().is_some_and(|oldest| {
                observation.at.saturating_duration_since(oldest.at) >= MAX_BACKLOG
            })
        {
            self.pending.pop_front();
            self.overflowed = true;
        }
        self.pending.push_back(observation);
    }

    fn take_through(
        &mut self,
        clock: &RecordingClock,
        through: Duration,
        stop: Option<Instant>,
    ) -> SmallVec<[MousePositionSample; 8]> {
        let mut due = SmallVec::new();
        while let Some(next) = self.pending.front() {
            let elapsed = clock.active_elapsed_duration(next.at);
            if elapsed > through {
                break;
            }
            let next = self.pending.pop_front().unwrap();
            if stop.is_none_or(|stop| next.at < stop) && clock.is_active_at(next.at) {
                due.push(MousePositionSample {
                    at_ms: elapsed.as_millis() as u64,
                    position: next.position,
                    break_before: std::mem::take(&mut self.overflowed),
                });
            }
        }
        due
    }
}

pub(crate) struct MousePositionStream {
    samples: Arc<Mutex<Samples>>,
    worker: Option<JoinHandle<()>>,
    #[cfg(windows)]
    wake: Arc<std::os::windows::io::OwnedHandle>,
}

impl MousePositionStream {
    pub(crate) fn start(fps: u32) -> std::io::Result<Self> {
        let samples = Arc::new(Mutex::new(Samples::default()));
        let shared = Arc::clone(&samples);
        #[cfg(windows)]
        let timer = windows_wait::Timer::new()?;
        #[cfg(windows)]
        let wake = Arc::clone(&timer.wake);
        let worker = thread::Builder::new()
            .name("snow-mouse-position".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                sample_loop(fps, &shared, |delay| {
                    #[cfg(windows)]
                    timer.wait(delay);
                    #[cfg(not(windows))]
                    match delay {
                        Some(delay) => thread::park_timeout(delay),
                        None => thread::park(),
                    }
                });
            })?;
        Ok(Self {
            samples,
            worker: Some(worker),
            #[cfg(windows)]
            wake,
        })
    }

    #[cfg(test)]
    pub(crate) fn from_test_positions(
        positions: impl IntoIterator<Item = (Instant, Option<(f64, f64)>)>,
    ) -> Self {
        let mut samples = Samples::default();
        for (at, position) in positions {
            samples.push(Observation {
                at,
                position: position.map(|(x, y)| DesktopPosition {
                    x,
                    y,
                    visible: true,
                }),
            });
        }
        Self {
            samples: Arc::new(Mutex::new(samples)),
            worker: None,
            #[cfg(windows)]
            wake: windows_wait::Timer::new().unwrap().wake,
        }
    }

    fn wake(&self) {
        #[cfg(windows)]
        windows_wait::signal(&self.wake);
        #[cfg(not(windows))]
        if let Some(worker) = &self.worker {
            worker.thread().unpark();
        }
    }

    pub(crate) fn reset(&self, since: Option<Instant>) {
        self.samples.lock().unwrap().reset(since);
        self.wake();
    }

    pub(crate) fn take_through(
        &self,
        clock: &RecordingClock,
        through: Duration,
        stop: Option<Instant>,
    ) -> SmallVec<[MousePositionSample; 8]> {
        self.samples
            .lock()
            .unwrap()
            .take_through(clock, through, stop)
    }

    pub(crate) fn stop(&mut self) {
        if self.worker.is_some() {
            self.samples.lock().unwrap().stopped = true;
            self.wake();
            if let Some(worker) = self.worker.take() {
                let _ = worker.join();
            }
        }
    }
}

impl Drop for MousePositionStream {
    fn drop(&mut self) {
        self.stop();
    }
}

fn sample_loop(fps: u32, shared: &Mutex<Samples>, wait: impl Fn(Option<Duration>)) {
    let mut origin = None;
    let mut schedule = OutputSchedule::new(fps);
    // Leave time to publish the observation before the video deadline when
    // both rates match. Observations still carry their actual sampling time.
    let lead = Duration::from_nanos(500_000_000 / u64::from(fps.max(1)));
    loop {
        let since = {
            let samples = shared.lock().unwrap();
            if samples.stopped {
                return;
            }
            samples.since
        };
        if origin != since {
            origin = since;
            schedule = OutputSchedule::new(fps);
        }
        let Some(since) = since else {
            wait(None);
            continue;
        };
        let phase = since.checked_sub(lead).unwrap_or(since);
        if schedule.poll(phase.elapsed()).is_some() {
            let position = probe();
            let at = Instant::now();
            let mut samples = shared.lock().unwrap();
            if !samples.stopped && samples.since == Some(since) {
                samples.push(Observation { at, position });
            }
        }
        wait(Some(schedule.until_next(phase.elapsed())));
    }
}

#[cfg(windows)]
fn probe() -> Option<DesktopPosition> {
    use windows::Win32::Foundation::POINT;
    use windows::Win32::UI::WindowsAndMessaging::{
        CURSOR_SHOWING, CURSORINFO, GetCursorInfo, GetPhysicalCursorPos,
    };

    let mut point = POINT::default();
    unsafe { GetPhysicalCursorPos(&mut point) }.ok()?;
    let mut cursor = CURSORINFO {
        cbSize: std::mem::size_of::<CURSORINFO>() as u32,
        ..Default::default()
    };
    let visible =
        unsafe { GetCursorInfo(&mut cursor) }.is_ok() && cursor.flags.0 & CURSOR_SHOWING.0 != 0;
    Some(DesktopPosition {
        x: f64::from(point.x),
        y: f64::from(point.y),
        visible,
    })
}

#[cfg(target_os = "macos")]
fn probe() -> Option<DesktopPosition> {
    let (x, y) = snow_macos::cursor::position()?;
    Some(DesktopPosition {
        x,
        y,
        visible: snow_macos::cursor::cursor_visible(),
    })
}

#[cfg(not(any(windows, target_os = "macos")))]
fn probe() -> Option<DesktopPosition> {
    None
}

#[cfg(windows)]
mod windows_wait {
    use std::io;
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use std::sync::Arc;
    use std::time::Duration;
    use windows::Win32::Foundation::HANDLE;
    use windows::Win32::System::Threading::{
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, CreateEventW, CreateWaitableTimerExW, INFINITE,
        SetEvent, SetWaitableTimer, TIMER_ALL_ACCESS, WaitForMultipleObjects, WaitForSingleObject,
    };

    pub(super) struct Timer {
        pub wake: Arc<OwnedHandle>,
        timer: Option<OwnedHandle>,
    }

    impl Timer {
        pub fn new() -> io::Result<Self> {
            let wake =
                unsafe { CreateEventW(None, false, false, None) }.map_err(io::Error::other)?;
            let timer = unsafe {
                CreateWaitableTimerExW(
                    None,
                    None,
                    CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                    TIMER_ALL_ACCESS.0,
                )
            };
            Ok(Self {
                wake: Arc::new(unsafe { OwnedHandle::from_raw_handle(wake.0) }),
                timer: timer
                    .ok()
                    .map(|timer| unsafe { OwnedHandle::from_raw_handle(timer.0) }),
            })
        }

        pub fn wait(&self, delay: Option<Duration>) {
            let wake = HANDLE(self.wake.as_raw_handle());
            let Some(delay) = delay else {
                unsafe { WaitForSingleObject(wake, INFINITE) };
                return;
            };
            if delay.is_zero() {
                return;
            }
            if let Some(timer) = &self.timer {
                let timer = HANDLE(timer.as_raw_handle());
                let due = -(delay.as_nanos().div_ceil(100) as i64);
                if unsafe { SetWaitableTimer(timer, &due, 0, None, None, false) }.is_ok() {
                    unsafe { WaitForMultipleObjects(&[wake, timer], false, INFINITE) };
                    return;
                }
            }
            let millis = delay.as_nanos().div_ceil(1_000_000) as u32;
            unsafe { WaitForSingleObject(wake, millis) };
        }
    }

    pub(super) fn signal(wake: &OwnedHandle) {
        let _ = unsafe { SetEvent(HANDLE(wake.as_raw_handle())) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rate_follows_the_configured_floor_and_both_video_rates() {
        assert_eq!(effective_fps(60, 24, 24), 60);
        assert_eq!(effective_fps(30, 120, 120), 120);
        assert_eq!(effective_fps(120, 144, 24), 144);
        assert_eq!(effective_fps(120, 24, 144), 144);
        assert_eq!(effective_fps(0, 24, 24), 60);
    }

    #[test]
    fn sampling_rate_limits_api_requests_and_video_floors() {
        assert_eq!(effective_fps(u32::MAX, 30, 30), 120);
        assert_eq!(effective_fps(u32::MAX, 240, 30), 240);
        assert_eq!(effective_fps(60, 30, 1000), 1000);
        assert_eq!(effective_fps(60, u32::MAX, u32::MAX), 1000);
    }

    #[test]
    fn samples_are_admitted_at_their_own_times_with_a_pause_and_stop_cutoff() {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let at = |ms| origin + Duration::from_millis(ms);
        clock.controller().mark_pause(at(20));
        clock.controller().mark_resume(at(40));
        let mut queue = Samples::default();
        for ms in [2, 10, 19, 20, 30, 40, 48, 56, 64] {
            queue.push(Observation {
                at: at(ms),
                position: None,
            });
        }
        let elapsed = |end| clock.active_elapsed_duration(at(end));
        let before = queue.take_through(&clock, elapsed(16), None);
        assert_eq!(before.iter().map(|s| s.at_ms).collect::<Vec<_>>(), [2, 10]);
        let rest = queue.take_through(&clock, elapsed(60), Some(at(56)));
        assert_eq!(
            rest.iter().map(|s| s.at_ms).collect::<Vec<_>>(),
            [19, 20, 28]
        );
        assert_eq!(queue.pending.len(), 1);
    }

    #[test]
    fn stalled_consumers_keep_recent_samples_and_break_the_old_path() {
        let origin = Instant::now();
        let mut queue = Samples::default();
        for ms in [0, 500, 2000, 2010] {
            queue.push(Observation {
                at: origin + Duration::from_millis(ms),
                position: None,
            });
        }
        let samples = queue.take_through(
            &RecordingClock::new(origin),
            Duration::from_millis(2010),
            None,
        );
        assert_eq!(
            samples.iter().map(|s| s.at_ms).collect::<Vec<_>>(),
            [500, 2000, 2010]
        );
        assert!(samples[0].break_before);
        assert!(samples[1..].iter().all(|s| !s.break_before));
    }
}
