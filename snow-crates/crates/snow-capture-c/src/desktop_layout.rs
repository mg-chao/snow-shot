//! Owned geometry cloned from a prepared desktop session, without GPU ownership.
use super::*;

pub struct SnowCaptureDesktopLayoutImpl {
    entries: Vec<MonitorEntry>,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowCaptureDisplayDescriptor {
    pub version: u32,
    pub struct_size: u32,
    pub stable_id: *const c_char,
    pub name: *const c_char,
    pub display_id: u32,
    pub coordinate_space: u32,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
    pub backing_scale: f64,
    pub pixel_width: u32,
    pub pixel_height: u32,
    pub is_primary: u32,
}

fn descriptor(entry: &MonitorEntry) -> SnowCaptureDisplayDescriptor {
    let native = entry.id.desktop_geometry();
    let (x, y, width, height, pixel_width, pixel_height) = native
        .map(|d| (d.x, d.y, d.width, d.height, d.pixel_width, d.pixel_height))
        .unwrap_or((
            f64::from(entry.x),
            f64::from(entry.y),
            f64::from(entry.expected_width),
            f64::from(entry.expected_height),
            entry.expected_width,
            entry.expected_height,
        ));
    SnowCaptureDisplayDescriptor {
        version: 1,
        struct_size: std::mem::size_of::<SnowCaptureDisplayDescriptor>() as u32,
        stable_id: entry.stable_id.as_ptr(),
        name: entry.name.as_ptr(),
        display_id: entry.id.macos_display_id().unwrap_or(0),
        coordinate_space: u32::from(native.is_some()),
        x,
        y,
        width,
        height,
        backing_scale: (f64::from(pixel_width) / width).max(f64::from(pixel_height) / height),
        pixel_width,
        pixel_height,
        is_primary: u32::from(entry.is_primary),
    }
}

// Quartz enumerates all entries in the same generation. A native callback
// may arrive before Qt observes a display change.
fn layout_is_current(first: Option<&MonitorEntry>) -> bool {
    #[cfg(target_os = "macos")]
    if let Some(display) = first.and_then(|entry| entry.id.macos_display()) {
        return display.is_current();
    }
    #[cfg(not(target_os = "macos"))]
    let _ = first;
    true
}

impl SnowCaptureDesktopLayoutImpl {
    fn validate_workers(&self, workers: &[MonitorWorker]) -> Result<(), CaptureFailure> {
        if !layout_is_current(self.entries.first())
            || !same_monitor_layout(&self.entries, workers.iter().map(|worker| &worker.entry))
        {
            return Err(CaptureFailure::display_change(
                "desktop layout changed before capture",
            ));
        }
        Ok(())
    }
}

// A layout snapshot and an unbound capture both start from the current
// desktop. Reconcile once before dispatch, even if Qt hasn't requested a
// refresh. A change during preparation belongs to the next request.
fn ensure_current_workers(
    session: &mut SnowCaptureDesktopSessionImpl,
    published: Option<&SnowCaptureDesktopLayoutImpl>,
    refresh: bool,
    mut current: impl FnMut(Option<&MonitorEntry>) -> bool,
    rebuild: impl FnOnce(
        &mut SnowCaptureDesktopSessionImpl,
        LayoutRefresh,
    ) -> Result<(), CaptureFailure>,
) -> Result<(), CaptureFailure> {
    // Bound requests already validated the published layout at entry.
    if !refresh
        && let Some(first) = session.workers.first()
        && (published.is_some() || current(Some(&first.entry)))
    {
        return Ok(());
    }
    rebuild(session, LayoutRefresh::Capture)?;
    let first = session
        .workers
        .first()
        .ok_or("no active displays are available")?;
    if !current(Some(&first.entry)) {
        return Err(CaptureFailure::display_change(
            "desktop layout changed during preparation",
        ));
    }
    // An explicit refresh cannot rebind the overlay to a different desktop.
    if let Some(layout) = published {
        layout.validate_workers(&session.workers)?;
    }
    Ok(())
}

pub(super) fn prepare_capture_layout(
    session: &mut SnowCaptureDesktopSessionImpl,
    layout: Option<&SnowCaptureDesktopLayoutImpl>,
    refresh: bool,
) -> Result<(), CaptureFailure> {
    ensure_current_workers(session, layout, refresh, layout_is_current, rebuild_workers)
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_capture_desktop_session_layout_snapshot(
    session: *mut SnowCaptureDesktopSessionImpl,
    refresh: u8,
) -> *mut SnowCaptureDesktopLayoutImpl {
    let Some(session) = session_mut(session) else {
        return ptr::null_mut();
    };
    match snapshot_layout(session, refresh != 0, layout_is_current) {
        Ok(layout) => {
            clear_last_error();
            Box::into_raw(Box::new(layout))
        }
        Err(error) => {
            set_capture_failure(error);
            ptr::null_mut()
        }
    }
}

fn snapshot_layout(
    session: &mut SnowCaptureDesktopSessionImpl,
    refresh: bool,
    mut current: impl FnMut(Option<&MonitorEntry>) -> bool,
) -> Result<SnowCaptureDesktopLayoutImpl, CaptureFailure> {
    ensure_current_workers(session, None, refresh, &mut current, rebuild_workers)?;
    let entries: Vec<_> = session.workers.iter().map(|w| w.entry.clone()).collect();
    if !current(entries.first()) {
        return Err(CaptureFailure::display_change(
            "desktop layout changed during preparation",
        ));
    }
    Ok(SnowCaptureDesktopLayoutImpl { entries })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_desktop_layout_destroy(
    layout: *mut SnowCaptureDesktopLayoutImpl,
) {
    if !layout.is_null() {
        drop(unsafe { Box::from_raw(layout) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_desktop_layout_count(
    layout: *const SnowCaptureDesktopLayoutImpl,
) -> usize {
    unsafe { layout.as_ref() }.map_or(0, |l| l.entries.len())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_desktop_layout_display(
    layout: *const SnowCaptureDesktopLayoutImpl,
    index: usize,
    out: *mut SnowCaptureDisplayDescriptor,
) -> u8 {
    let Some(entry) = (unsafe { layout.as_ref() }).and_then(|l| l.entries.get(index)) else {
        return 0;
    };
    if out.is_null() {
        return 0;
    }
    let value = descriptor(entry);
    if unsafe { (*out).version != 1 || (*out).struct_size != value.struct_size } {
        return 0;
    }
    unsafe {
        out.write(value);
    }
    1
}

impl SnapshotFrame {
    pub(super) fn matches_display(&self, expected: &MonitorEntry) -> bool {
        self.entry.same_geometry(expected) && self.pixels_match_entry()
    }

    fn pixels_match_entry(&self) -> bool {
        let display = descriptor(&self.entry);
        self.frame.dimensions() == (display.pixel_width, display.pixel_height)
            && self
                .frame
                .metadata()
                .capture_transform()
                .is_none_or(|transform| {
                    let source = transform.source;
                    (source.x, source.y, source.width, source.height)
                        == (display.x, display.y, display.width, display.height)
                })
    }
}

fn matches_frames(
    layout: &SnowCaptureDesktopLayoutImpl,
    result: &SnowCaptureScreenshotResultImpl,
) -> bool {
    if layout.entries.len() != result.frames.len() {
        return false;
    }
    let frames: HashMap<_, _> = result
        .frames
        .iter()
        .map(|frame| (&frame.entry.id, frame))
        .collect();
    layout.entries.iter().all(|entry| {
        frames
            .get(&entry.id)
            .is_some_and(|frame| frame.matches_display(entry))
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_desktop_session_capture(
    session: *mut SnowCaptureDesktopSessionImpl,
    request: *const SnowCaptureScreenshotRequest,
) -> *mut SnowCaptureScreenshotResultImpl {
    publish_screenshot(unsafe { capture_desktop(session, request, None) })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_capture_desktop_session_capture_with_layout(
    session: *mut SnowCaptureDesktopSessionImpl,
    request: *const SnowCaptureScreenshotRequest,
    layout: *const SnowCaptureDesktopLayoutImpl,
) -> *mut SnowCaptureScreenshotResultImpl {
    let Some(layout) = (unsafe { layout.as_ref() }) else {
        set_last_error("desktop layout is null");
        return ptr::null_mut();
    };
    publish_screenshot(unsafe { capture_desktop(session, request, Some(layout)) })
}

// Keep ownership in Rust until every frame is validated. Initial capture is
// bound to Qt's published layout. Recapture uses the workers' refreshed layout.
unsafe fn capture_desktop(
    session: *mut SnowCaptureDesktopSessionImpl,
    request: *const SnowCaptureScreenshotRequest,
    layout: Option<&SnowCaptureDesktopLayoutImpl>,
) -> Result<SnowCaptureScreenshotResultImpl, CaptureFailure> {
    let session = unsafe { session.as_mut() }.ok_or("desktop session is null")?;
    if let Some(layout) = layout {
        layout.validate_workers(&session.workers)?;
    }
    let request = unsafe { read_screenshot_request(request) }?;
    let cancellation = unsafe { request.cancellation_token.as_ref() }
        .map(|token| token.canceled.clone())
        .unwrap_or_default();
    if cancellation.is_canceled() {
        return Err("screenshot capture canceled".into());
    }
    let result = capture_desktop_frames(session, &request, &cancellation, layout);
    if cancellation.is_canceled() {
        return Err("screenshot capture canceled".into());
    }
    // A reconfiguration can make native acquisition itself fail.
    let first = match layout {
        Some(layout) => layout.entries.first(),
        None => session.workers.first().map(|worker| &worker.entry),
    };
    let changed = || CaptureFailure::display_change("desktop layout changed during capture");
    if !layout_is_current(first) {
        return Err(changed());
    }
    let result = result?;
    if let Some(layout) = layout {
        if !matches_frames(layout, &result) {
            return Err(changed());
        }
        // Windows monitor pixels carry no desktop origin. A same-size move can
        // succeed without a worker retry, so verify the published layout again.
        #[cfg(windows)]
        if !same_monitor_layout(&layout.entries, &build_monitor_entries(&session.system)?) {
            return Err(changed());
        }
    }
    #[cfg(target_os = "macos")]
    if layout.is_none() && !result.frames.iter().all(SnapshotFrame::pixels_match_entry) {
        return Err(changed());
    }
    session.prepare_requested = true;
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn entry() -> MonitorEntry {
        MonitorEntry {
            id: MonitorId::from_name(1, "test", true),
            stable_id: CString::new("test-id").unwrap(),
            name: CString::new("test").unwrap(),
            x: -20,
            y: 10,
            expected_width: 4,
            expected_height: 2,
            is_primary: true,
        }
    }

    fn session_with_workers(workers: Vec<MonitorWorker>) -> SnowCaptureDesktopSessionImpl {
        SnowCaptureDesktopSessionImpl {
            system: CaptureSystem::builder().build().unwrap(),
            options: CaptureOptions::default(),
            workers,
            prepare_requested: false,
            #[cfg(target_os = "macos")]
            warmup: None,
        }
    }

    fn idle_worker() -> MonitorWorker {
        MonitorWorker {
            prepared: false,
            entry: entry(),
            tx: mpsc::channel().0,
            join: None,
        }
    }

    #[test]
    fn snapshot_owns_strings_and_validates_descriptor_version() {
        let source = entry();
        let snapshot = SnowCaptureDesktopLayoutImpl {
            entries: vec![source.clone()],
        };
        drop(source);
        let mut output = descriptor(&snapshot.entries[0]);
        output.version = 2;
        assert_eq!(
            unsafe { snow_capture_desktop_layout_display(&snapshot, 0, &mut output) },
            0
        );
        output.version = 1;
        assert_eq!(
            unsafe { snow_capture_desktop_layout_display(&snapshot, 0, &mut output) },
            1
        );
        assert_eq!(
            unsafe { CStr::from_ptr(output.name) }.to_str().unwrap(),
            "test"
        );
        assert_eq!((output.x, output.pixel_width), (-20.0, 4));
        assert_eq!(
            unsafe { snow_capture_desktop_layout_display(&snapshot, 1, &mut output) },
            0
        );
    }
    #[test]
    fn stale_layout_reports_a_typed_change_before_dispatch() {
        let mut session = session_with_workers(Vec::new());
        let stale = SnowCaptureDesktopLayoutImpl {
            entries: vec![entry()],
        };
        let result = unsafe {
            snow_capture_desktop_session_capture_with_layout(&mut session, ptr::null(), &stale)
        };
        assert!(result.is_null());
        assert_eq!(
            snow_capture_last_error_status(),
            SnowCaptureErrorStatus::DisplayChange
        );
        clear_last_error();
        assert_eq!(
            snow_capture_last_error_status(),
            SnowCaptureErrorStatus::Other
        );
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn a_generation_change_before_layout_publication_requires_a_fresh_request() {
        let mut session = session_with_workers(vec![idle_worker()]);
        let mut observations = [true, false].into_iter();
        let result = snapshot_layout(&mut session, false, |_| observations.next().unwrap());
        let Err(error) = result else {
            panic!("a stale layout must not reach Qt");
        };
        assert_eq!(error.status, SnowCaptureErrorStatus::DisplayChange);
        assert!(!error.retry_layout);
    }

    #[test]
    fn stale_workers_are_reconciled_once_and_the_next_capture_reuses_them() {
        let mut session = session_with_workers(vec![idle_worker()]);
        let current = |first: Option<&MonitorEntry>| first.is_some_and(|entry| entry.x == 40);
        ensure_current_workers(&mut session, None, false, current, |session, refresh| {
            assert!(refresh == LayoutRefresh::Capture);
            let moved = MonitorEntry { x: 40, ..entry() };
            reconcile_workers(session, vec![moved], refresh)
        })
        .unwrap();
        assert_eq!(session.workers[0].entry.x, 40);
        ensure_current_workers(&mut session, None, false, current, |_, _| {
            panic!("a current worker should not be rebuilt")
        })
        .unwrap();
    }

    #[test]
    fn an_explicit_refresh_cannot_rebind_a_published_layout() {
        let mut session = session_with_workers(vec![idle_worker()]);
        let published = snapshot_layout(&mut session, false, |_| true).unwrap();
        published.validate_workers(&session.workers).unwrap();
        let error = ensure_current_workers(
            &mut session,
            Some(&published),
            true,
            |_| true,
            |session, refresh| {
                let moved = MonitorEntry { x: 40, ..entry() };
                reconcile_workers(session, vec![moved], refresh)
            },
        )
        .unwrap_err();
        assert_eq!(error.status, SnowCaptureErrorStatus::DisplayChange);
        let updated = snapshot_layout(&mut session, false, |_| true).unwrap();
        updated.validate_workers(&session.workers).unwrap();
    }

    #[test]
    fn a_second_display_change_during_reconciliation_fails_before_dispatch() {
        let mut session = session_with_workers(vec![idle_worker()]);
        let error = ensure_current_workers(&mut session, None, false, |_| false, |_, _| Ok(()))
            .unwrap_err();
        assert_eq!(error.status, SnowCaptureErrorStatus::DisplayChange);
        assert!(!error.retry_layout);
    }

    #[test]
    fn an_empty_session_and_an_explicit_refresh_both_require_reconciliation() {
        for (workers, refresh) in [(vec![], false), (vec![idle_worker()], true)] {
            let mut session = session_with_workers(workers);
            let error = ensure_current_workers(
                &mut session,
                None,
                refresh,
                |_| true,
                |session, _| {
                    session.workers.clear();
                    Ok(())
                },
            )
            .unwrap_err();
            assert_eq!(error.message, "no active displays are available");
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn worker_display_changes_survive_preparation_and_reset() {
        let (tx, rx) = mpsc::channel();
        let join = thread::spawn(move || {
            while let Ok(WorkerCommand::Prepare(reply) | WorkerCommand::ResetToPrepared(reply)) =
                rx.recv()
            {
                let failure = CaptureFailure::from(CaptureError::DisplayChanged)
                    .at_stage("monitor preparation", Instant::now());
                assert!(!failure.retry_layout);
                reply.send(Err(failure)).unwrap();
            }
        });
        let mut session = session_with_workers(vec![MonitorWorker {
            prepared: false,
            entry: entry(),
            tx,
            join: Some(join),
        }]);
        for operation in [
            snow_capture_desktop_session_prepare,
            snow_capture_desktop_session_reset_to_prepared,
        ] {
            clear_last_error();
            assert_eq!(operation(&mut session), 0);
            assert_eq!(
                snow_capture_last_error_status(),
                SnowCaptureErrorStatus::DisplayChange
            );
            assert!(!session.is_prepared());
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn macos_dispatch_shares_only_one_attempt_and_rejects_mismatched_pixels() {
        // Fake only the native capture. Exercise the C entry point, worker
        // fan-out, result validation and the next request on the same session.
        let (observed, contexts) = mpsc::channel();
        let workers = [
            entry(),
            MonitorEntry {
                id: MonitorId::from_name(2, "secondary", false),
                x: 0,
                is_primary: false,
                ..entry()
            },
        ]
        .into_iter()
        .map(|entry| {
            let (tx, commands) = mpsc::channel();
            let observed = observed.clone();
            let primary = entry.is_primary;
            let join = thread::spawn(move || {
                let mut attempt = 0;
                while let Ok(WorkerCommand::Capture { reply, desktop, .. }) = commands.recv() {
                    observed.send(Arc::downgrade(&desktop)).unwrap();
                    drop(desktop);
                    attempt += 1;
                    // The native source can now reject a mismatch before it
                    // reaches the compositor or the final C frame checks.
                    if primary && matches!(attempt, 3 | 4) {
                        reply
                            .send(Err(CaptureError::DisplayChanged.into()))
                            .unwrap();
                        continue;
                    }
                    let (w, h) = if primary && attempt <= 2 {
                        (2, 4)
                    } else {
                        (4, 2)
                    };
                    let frame = Frame::from_rgba8(w, h, vec![0; 32]).unwrap();
                    reply.send(Ok(frame)).unwrap();
                }
            });
            MonitorWorker {
                prepared: false,
                entry,
                tx,
                join: Some(join),
            }
        })
        .collect();
        let mut session = session_with_workers(workers);
        let request = SnowCaptureScreenshotRequest {
            version: SCREENSHOT_REQUEST_VERSION,
            struct_size: SCREENSHOT_REQUEST_SIZE,
            flags: 0,
            reserved0: 0,
            focused_window: 0,
            cancellation_token: ptr::null(),
            reserved: [0; 32],
        };
        let layout = snow_capture_desktop_session_layout_snapshot(&mut session, 0);
        assert!(!layout.is_null());
        let mut capture = |with_layout| unsafe {
            if with_layout {
                snow_capture_desktop_session_capture_with_layout(&mut session, &request, layout)
            } else {
                snow_capture_desktop_session_capture(&mut session, &request)
            }
        };
        let dispatch = || {
            let first = contexts.try_recv().unwrap();
            let second = contexts.try_recv().unwrap();
            assert!(first.ptr_eq(&second));
            assert!(first.upgrade().is_none());
            first
        };
        let mut reject_mismatch = |with_layout| {
            assert!(capture(with_layout).is_null());
            assert_eq!(
                snow_capture_last_error_status(),
                SnowCaptureErrorStatus::DisplayChange
            );
            dispatch()
        };
        let initial = reject_mismatch(true);
        let recapture = reject_mismatch(false);
        assert!(!initial.ptr_eq(&recapture));
        let native_initial = reject_mismatch(true);
        let native_recapture = reject_mismatch(false);
        assert!(!native_initial.ptr_eq(&native_recapture));
        let result = capture(true);
        assert!(!result.is_null());
        assert_eq!(
            snow_capture_last_error_status(),
            SnowCaptureErrorStatus::Other
        );
        assert!(!native_recapture.ptr_eq(&dispatch()));
        unsafe {
            snow_capture_screenshot_result_destroy(result);
            snow_capture_desktop_layout_destroy(layout);
        }
    }

    #[test]
    fn frame_geometry_must_match_snapshot() {
        let expected = entry();
        let mut result = SnowCaptureScreenshotResultImpl {
            frames: vec![SnapshotFrame {
                entry: expected.clone(),
                frame: Arc::new(Frame::from_rgba8(4, 2, vec![0; 32]).unwrap()),
            }],
            focused_window: None,
        };
        let snapshot = SnowCaptureDesktopLayoutImpl {
            entries: vec![expected],
        };
        assert!(matches_frames(&snapshot, &result));
        result.frames[0].entry.x += 1;
        assert!(!matches_frames(&snapshot, &result));
        result.frames[0].entry.x -= 1;
        result.frames[0].frame = Arc::new(Frame::from_rgba8(2, 4, vec![0; 32]).unwrap());
        assert!(!matches_frames(&snapshot, &result));
    }
}
