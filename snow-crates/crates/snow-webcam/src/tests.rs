use super::*;
use std::sync::atomic::AtomicUsize;

fn raw(at: Instant, width: u32, height: u32) -> RawFrame {
    let mut rgba = vec![0; (width * height * 4) as usize];
    for y in 0..height {
        for x in 0..width {
            let i = ((y * width + x) * 4) as usize;
            rgba[i..i + 4].copy_from_slice(&[(x * 20) as u8, (y * 40) as u8, 99, 255]);
        }
    }
    RawFrame {
        width,
        height,
        stride: width as usize * 4,
        rgba,
        at,
    }
}
fn eventually(mut condition: impl FnMut() -> bool) {
    let deadline = Instant::now() + Duration::from_secs(3);
    while !condition() {
        assert!(Instant::now() < deadline, "camera worker did not settle");
        std::thread::yield_now();
    }
}
#[test]
fn crop_is_centered_top_down_unmirrored_and_reuses_its_plan() {
    let mut resize = resize::CropResize::default();
    let image = raw(Instant::now(), 8, 4);
    let mut first = Vec::new();
    resize.convert(&image, 4, &mut first).unwrap();
    assert_eq!(&first[..4], &[40, 0, 99, 255]);
    assert_eq!(&first[12..16], &[100, 0, 99, 255]);
    assert_eq!(&first[48..52], &[40, 120, 99, 255]);
    let mut buffer = vec![0; 64];
    let ptr = buffer.as_ptr();
    resize.convert(&image, 4, &mut buffer).unwrap();
    assert_eq!(buffer, first);
    assert_eq!(buffer.as_ptr(), ptr);
    let tall = raw(Instant::now(), 4, 8);
    resize.convert(&tall, 4, &mut buffer).unwrap();
    assert_eq!(&buffer[..4], &[0, 80, 99, 255]);
    let mut invalid = image;
    invalid.stride = 1;
    assert!(resize.convert(&invalid, 4, &mut buffer).is_err());
    let packed = raw(Instant::now(), 4, 4);
    let mut padded = RawFrame {
        stride: 24,
        rgba: vec![0; 88],
        ..raw(packed.at, 4, 4)
    };
    for y in 0..4 {
        padded.rgba[y * 24..y * 24 + 16].copy_from_slice(&packed.rgba[y * 16..y * 16 + 16]);
    }
    resize.convert(&padded, 4, &mut buffer).unwrap();
    assert_eq!(
        buffer, packed.rgba,
        "the final row need not include trailing native pixel-buffer padding"
    );
}
struct Fake {
    frames: crossbeam_channel::Receiver<Result<RawFrame, String>>,
    live: Arc<AtomicUsize>,
}
impl CameraBackend for Fake {
    fn poll(&mut self, timeout: Duration) -> Result<Option<RawFrame>, String> {
        match self.frames.recv_timeout(timeout) {
            Ok(frame) => frame.map(Some),
            Err(_) => Ok(None),
        }
    }
}
impl Drop for Fake {
    fn drop(&mut self) {
        self.live.fetch_sub(1, Ordering::AcqRel);
    }
}
#[test]
fn source_is_lazy_shared_bounded_and_drops_disconnected_and_paused_frames() {
    let (tx, rx) = bounded(1);
    let live = Arc::new(AtomicUsize::new(0));
    let starts = Arc::new(AtomicUsize::new(0));
    let live_factory = live.clone();
    let starts_factory = starts.clone();
    let source = Source::with_backend(CaptureOptions { size: 50, fps: 30 }, move |capacity| {
        assert_eq!(
            capacity,
            CaptureOptions { size: 500, fps: 30 },
            "one native format must cover every editable size and admission rate"
        );
        assert_eq!(
            live_factory.fetch_add(1, Ordering::AcqRel),
            0,
            "never open competing camera sessions"
        );
        starts_factory.fetch_add(1, Ordering::AcqRel);
        Ok(Box::new(Fake {
            frames: rx.clone(),
            live: live_factory.clone(),
        }))
    })
    .unwrap();
    assert_eq!(starts.load(Ordering::Acquire), 0);
    source.set_active(true);
    eventually(|| live.load(Ordering::Acquire) == 1);
    let retained = source.clone();
    let at = Instant::now();
    for i in 0..10 {
        let time = at + Duration::from_millis(i * 40);
        tx.send(Ok(raw(time, 8, 4))).unwrap();
        eventually(|| {
            source
                .snapshot(time)
                .frame
                .as_ref()
                .is_some_and(|f| f.at == time)
        });
    }
    assert_eq!(source.0.shared.state.lock().unwrap().frames.len(), 4);
    assert_eq!(starts.load(Ordering::Acquire), 1);
    assert!(
        source.snapshot(at).frame.is_none(),
        "superseded frames are retired"
    );
    assert!(
        source.snapshot(at + Duration::from_secs(4)).frame.is_none(),
        "stalled images cannot linger"
    );
    source.set_active(false);
    assert!(
        source
            .snapshot(at + Duration::from_millis(400))
            .frame
            .is_none()
    );
    eventually(|| live.load(Ordering::Acquire) == 0);
    source.set_active(true);
    eventually(|| starts.load(Ordering::Acquire) == 2);
    assert!(
        source.snapshot(Instant::now()).frame.is_none(),
        "resume needs a fresh sample"
    );
    tx.send(Err("device disconnected".into())).unwrap();
    eventually(|| source.snapshot(Instant::now()).error.is_some());
    assert!(source.snapshot(Instant::now()).frame.is_none());
    eventually(|| live.load(Ordering::Acquire) == 0);
    drop(source);
    assert!(retained.snapshot(Instant::now()).error.is_some());
    drop(retained);
}
#[test]
fn resizing_keeps_the_camera_and_last_frame_until_a_fresh_size_arrives() {
    let (tx, rx) = bounded(1);
    let live = Arc::new(AtomicUsize::new(0));
    let starts = Arc::new(AtomicUsize::new(0));
    let capture_live = live.clone();
    let capture_starts = starts.clone();
    let source = Source::with_backend(CaptureOptions { size: 50, fps: 30 }, move |_| {
        if capture_starts.fetch_add(1, Ordering::AcqRel) != 0 {
            return Err("camera cannot be reopened during an active stream".into());
        }
        capture_live.fetch_add(1, Ordering::AcqRel);
        Ok(Box::new(Fake {
            frames: rx.clone(),
            live: capture_live.clone(),
        }))
    })
    .unwrap();
    source.set_active(true);
    let at = Instant::now();
    tx.send(Ok(raw(at, 8, 4))).unwrap();
    eventually(|| source.snapshot(at).frame.is_some());
    let initial = source.snapshot(at).frame.unwrap();
    for size in [500, 75, 300, 50, 220] {
        source.configure(CaptureOptions { size, fps: 30 }).unwrap();
        let retained = source.snapshot(at);
        assert!(
            retained
                .frame
                .as_ref()
                .is_some_and(|f| Arc::ptr_eq(f, &initial)),
            "layout resizing must not clear the displayed camera sample"
        );
        assert!(retained.error.is_none());
    }
    let clock = snow_core::recording_clock::RecordingClock::new(at - Duration::from_millis(1));
    assert!(
        source
            .recording_snapshot(&clock, Duration::from_secs(1))
            .frame
            .is_none(),
        "recording must not encode a retained preview sample with the old dimensions"
    );
    let next = at + Duration::from_millis(40);
    tx.send(Ok(raw(next, 8, 4))).unwrap();
    eventually(|| {
        source
            .snapshot(next)
            .frame
            .is_some_and(|f| f.at == next && f.size == 220)
    });
    source
        .configure(CaptureOptions { size: 220, fps: 15 })
        .unwrap();
    let skipped = at + Duration::from_millis(80);
    let admitted = at + Duration::from_millis(120);
    tx.send(Ok(raw(skipped, 8, 4))).unwrap();
    tx.send(Ok(raw(admitted, 8, 4))).unwrap();
    eventually(|| {
        source
            .snapshot(admitted)
            .frame
            .is_some_and(|f| f.at == admitted)
    });
    assert_eq!(
        source.snapshot(skipped).frame.unwrap().at,
        next,
        "a live cadence change must apply admission without reconnecting"
    );
    assert_eq!(starts.load(Ordering::Acquire), 1);
    assert_eq!(live.load(Ordering::Acquire), 1);
    assert_eq!(initial.size, 50, "retained immutable frames remain valid");
    tx.send(Err("disconnected".into())).unwrap();
    eventually(|| source.snapshot(admitted).error.is_some());
    source
        .configure(CaptureOptions { size: 150, fps: 15 })
        .unwrap();
    assert!(
        source.snapshot(admitted).error.is_some(),
        "resizing cannot clear a device failure"
    );
    assert!(source.snapshot(admitted).frame.is_none());
    source.set_active(false);
    eventually(|| live.load(Ordering::Acquire) == 0);
}

#[test]
fn invalid_options_and_startup_failures_do_not_open_or_retry_a_camera() {
    assert!(Source::new(CaptureOptions { size: 49, fps: 30 }).is_err());
    assert!(Source::new(CaptureOptions { size: 500, fps: 31 }).is_err());
    let starts = Arc::new(AtomicUsize::new(0));
    let observed = starts.clone();
    let source = Source::with_backend(CaptureOptions { size: 500, fps: 1 }, move |_| {
        observed.fetch_add(1, Ordering::AcqRel);
        Err("access denied".into())
    })
    .unwrap();
    source.set_active(true);
    eventually(|| source.snapshot(Instant::now()).error.is_some());
    source.set_active(true);
    assert_eq!(starts.load(Ordering::Acquire), 1);
    source.set_recording_active(false);
    assert!(source.snapshot(Instant::now()).error.is_some());
    source.set_recording_active(true);
    assert!(
        source.snapshot(Instant::now()).error.is_some(),
        "resume must preserve the failure latch"
    );
    assert_eq!(starts.load(Ordering::Acquire), 1);
    source.retry_failed();
    source.set_active(true);
    eventually(|| starts.load(Ordering::Acquire) == 2);
    eventually(|| source.snapshot(Instant::now()).error.is_some());
}

#[test]
fn recording_clock_rejects_preview_paused_and_future_samples() {
    use snow_core::recording_clock::RecordingClock;
    let source =
        Source::with_backend(CaptureOptions { size: 50, fps: 30 }, |_| unreachable!()).unwrap();
    let origin = Instant::now() - Duration::from_secs(1);
    let clock = RecordingClock::new(origin);
    clock
        .controller()
        .mark_pause(origin + Duration::from_millis(200));
    clock
        .controller()
        .mark_resume(origin + Duration::from_millis(500));
    for (revision, ms) in [(1, -100i64), (2, 100), (3, 300), (4, 600)] {
        let at = if ms < 0 {
            origin - Duration::from_millis(ms.unsigned_abs())
        } else {
            origin + Duration::from_millis(ms as u64)
        };
        source
            .0
            .shared
            .state
            .lock()
            .unwrap()
            .frames
            .push_back(Arc::new(Frame {
                revision,
                at,
                size: 50,
                rgba: Arc::new(vec![255; 10000]),
            }));
    }
    assert!(
        source
            .recording_snapshot(&clock, Duration::ZERO)
            .frame
            .is_none()
    );
    assert_eq!(
        source
            .recording_snapshot(&clock, Duration::from_millis(250))
            .frame
            .unwrap()
            .revision,
        2
    );
    assert_eq!(
        source
            .recording_snapshot(&clock, Duration::from_millis(300))
            .frame
            .unwrap()
            .revision,
        4
    );
}

#[test]
fn late_callbacks_and_repeated_teardown_cannot_restore_a_retired_frame() {
    for _ in 0..8 {
        let (tx, rx) = bounded(1);
        let live = Arc::new(AtomicUsize::new(0));
        let capture_live = live.clone();
        let source = Source::with_backend(CaptureOptions { size: 50, fps: 30 }, move |_| {
            capture_live.fetch_add(1, Ordering::AcqRel);
            Ok(Box::new(Fake {
                frames: rx.clone(),
                live: capture_live.clone(),
            }))
        })
        .unwrap();
        source.set_active(true);
        eventually(|| live.load(Ordering::Acquire) == 1);
        source.set_recording_active(false);
        let _ = tx.try_send(Ok(raw(Instant::now(), 8, 4)));
        eventually(|| live.load(Ordering::Acquire) == 0);
        assert!(source.snapshot(Instant::now()).frame.is_none());
        drop(source);
        eventually(|| {
            matches!(
                tx.try_send(Err("late disconnect".into())),
                Err(crossbeam_channel::TrySendError::Disconnected(_))
            )
        });
    }
}

#[test]
fn native_and_rgba_filters_preserve_area_weights_and_rounding_across_resizes() {
    let mut filter = resize::CropResize::default();
    let mut output = Vec::new();
    for side in [1usize, 3, 7, 23] {
        let mut frame = raw(Instant::now(), side as u32, side as u32);
        let mut bgra = frame.rgba.clone();
        for (i, (rgb, bgr)) in frame
            .rgba
            .chunks_exact_mut(4)
            .zip(bgra.chunks_exact_mut(4))
            .enumerate()
        {
            rgb.copy_from_slice(&[(i * 47) as u8, (i * 31 + 28) as u8, (i * 7 + 4) as u8, 255]);
            bgr.copy_from_slice(&[rgb[2], rgb[1], rgb[0], 0]);
        }
        for n in [1usize, 3, 5, 7, 11, 29] {
            let mut expected = vec![255; n * n * 4];
            let taps = |i: usize| {
                let a = (i * side) as f32 / n as f32;
                let b = ((i + 1) * side) as f32 / n as f32;
                (a.floor() as usize..b.ceil() as usize)
                    .map(move |p| (p, (b.min((p + 1) as f32) - a.max(p as f32)) / (b - a)))
            };
            for y in 0..n {
                for x in 0..n {
                    for c in 0..3 {
                        let sum: f32 = taps(y)
                            .map(|(sy, wy)| {
                                let h: f32 = taps(x)
                                    .map(|(sx, wx)| {
                                        f32::from(frame.rgba[(sy * side + sx) * 4 + c]) * wx
                                    })
                                    .sum();
                                h * wy
                            })
                            .sum();
                        expected[(y * n + x) * 4 + c] = sum.round() as u8;
                    }
                }
            }
            filter.convert(&frame, n as u32, &mut output).unwrap();
            assert_eq!(output, expected);
            filter.convert_bgra(&bgra, side as u32, n as u32, &mut output);
            assert_eq!(output, expected);
        }
    }
}

#[test]
fn admission_precedes_conversion_and_duplicate_images_keep_fresh_timestamps() {
    let (tx, rx) = bounded(4);
    let live = Arc::new(AtomicUsize::new(1));
    let source = Source::with_backend(CaptureOptions { size: 50, fps: 10 }, move |_| {
        Ok(Box::new(Fake {
            frames: rx.clone(),
            live: live.clone(),
        }))
    })
    .unwrap();
    source
        .set_recording_options(Some(CaptureOptions { size: 50, fps: 24 }))
        .unwrap();
    source.set_active(true);
    let start = Instant::now() - Duration::from_millis(400);
    let at = |ms| start + Duration::from_millis(ms);
    tx.send(Ok(raw(start, 4, 4))).unwrap();
    // This would fail validation and stop capture if converted.
    tx.send(Ok(raw(at(30), 0, 4))).unwrap();
    tx.send(Ok(raw(at(100), 4, 4))).unwrap();
    let mut changed = raw(at(200), 4, 4);
    changed.rgba[5] += 1;
    tx.send(Ok(changed)).unwrap();
    eventually(|| {
        source
            .snapshot(at(200))
            .frame
            .is_some_and(|f| f.at == at(200))
    });
    let first = source.snapshot(at(99)).frame.unwrap();
    let repeated = source.snapshot(at(100)).frame.unwrap();
    let next = source.snapshot(at(200)).frame.unwrap();
    #[cfg(feature = "bench-timing")]
    {
        let samples = source.take_timings();
        assert_eq!(samples.len(), 3);
        assert!(samples.iter().all(|t| t.native_copy.is_none()));
        assert!(source.take_timings().is_empty());
    }
    assert_eq!(first.at, start);
    assert_eq!(repeated.at, at(100));
    assert_eq!(first.revision, repeated.revision);
    assert!(Arc::ptr_eq(&first.rgba, &repeated.rgba));
    assert_ne!(next.revision, repeated.revision);
    assert_ne!(next.rgba, repeated.rgba);
    assert_eq!(source.snapshot(at(2101)).frame.unwrap().at, at(200));
    assert!(source.snapshot(at(2201)).frame.is_none());
    let clock = snow_core::recording_clock::RecordingClock::new(at(50));
    assert!(
        source
            .recording_snapshot(&clock, Duration::ZERO)
            .frame
            .is_none()
    );
    assert_eq!(
        source
            .recording_snapshot(&clock, Duration::from_millis(50))
            .frame
            .unwrap()
            .at,
        at(100)
    );
}

#[test]
fn recording_admits_the_first_fresh_sample_after_a_slow_preview() {
    let (tx, rx) = bounded(4);
    let starts = Arc::new(AtomicUsize::new(0));
    let opened = starts.clone();
    let source = Source::with_backend(CaptureOptions { size: 50, fps: 1 }, move |_| {
        opened.fetch_add(1, Ordering::AcqRel);
        Ok(Box::new(Fake {
            frames: rx.clone(),
            live: Arc::new(AtomicUsize::new(1)),
        }))
    })
    .unwrap();
    source.set_active(true);
    let preview = Instant::now() - Duration::from_millis(50);
    tx.send(Ok(raw(preview, 4, 4))).unwrap();
    eventually(|| source.snapshot(preview).frame.is_some());

    let start = Instant::now();
    let clock = snow_core::recording_clock::RecordingClock::new(start);
    let recording = CaptureOptions { size: 50, fps: 30 };
    source.set_recording_options(Some(recording)).unwrap();
    // A queued preview callback must not consume the first recording slot.
    tx.send(Ok(raw(start - Duration::from_millis(1), 4, 4)))
        .unwrap();
    let fresh = Instant::now();
    tx.send(Ok(raw(fresh, 4, 4))).unwrap();
    tx.send(Ok(raw(fresh + Duration::from_millis(33), 4, 4)))
        .unwrap();
    let next = fresh + Duration::from_secs(1);
    tx.send(Ok(raw(next, 4, 4))).unwrap();
    eventually(|| source.snapshot(next).frame.is_some_and(|f| f.at == next));

    let slot = fresh.duration_since(start);
    let first = source.recording_snapshot(&clock, slot).frame.unwrap();
    assert_eq!(first.at, fresh);
    assert_eq!(
        first.revision,
        source.snapshot(preview).frame.unwrap().revision
    );
    assert_eq!(
        source
            .snapshot(next - Duration::from_millis(1))
            .frame
            .unwrap()
            .at,
        fresh
    );
    assert_eq!(starts.load(Ordering::Acquire), 1);
}

#[test]
fn recording_caps_the_user_rate_only_until_the_lease_ends() {
    let preview = CaptureOptions { size: 150, fps: 12 };
    let source = Source::with_backend(preview, |_| unreachable!()).unwrap();
    let effective = || source.0.shared.state.lock().unwrap().effective_options();
    for fps in [30, 10, 24] {
        source
            .set_recording_options(Some(CaptureOptions { size: 100, fps }))
            .unwrap();
        assert_eq!(
            effective(),
            CaptureOptions {
                size: 100,
                fps: fps.min(12)
            }
        );
        source.set_recording_active(false);
        assert_eq!(effective().fps, fps.min(12));
        source.set_recording_options(None).unwrap();
        assert_eq!(effective(), preview);
    }
}
