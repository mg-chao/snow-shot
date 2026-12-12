use super::*;
use std::sync::OnceLock;
use std::time::Duration;

struct Block {
    entered: mpsc::Sender<()>,
    resume: Mutex<mpsc::Receiver<()>>,
}
static BLOCK: OnceLock<Arc<Block>> = OnceLock::new();
struct FakeService {
    refinement: bool,
}
impl WorkerService for FakeService {
    fn create(_: AccessibilityBackend, _: &[usize]) -> SelectorResult<Self> {
        Ok(Self { refinement: false })
    }
    fn backend(&self) -> AccessibilityBackend {
        AccessibilityBackend::Uia
    }
    fn refresh(&mut self, _: &[usize]) -> SelectorResult<()> {
        Ok(())
    }
    fn snapshot(&self) -> Option<WindowSnapshot> {
        Some(WindowSnapshot::default())
    }
    fn from_snapshot(_: &WindowSnapshot) -> SelectorResult<Self> {
        Ok(Self { refinement: true })
    }
    fn release(&mut self) {}
    fn query(
        &mut self,
        _: &mut Point,
        _: HitTestMode,
        _: &QueryControl<'_>,
        _: &mut dyn FnMut(&[snow_ui_selector::ElementRect]),
    ) -> SelectorResult<QueryResult> {
        if self.refinement {
            let block = BLOCK.get().unwrap();
            block.entered.send(()).unwrap();
            let _ = block.resume.lock().unwrap().recv();
        }
        Ok(empty(if self.refinement {
            StopReason::Complete
        } else {
            StopReason::AccessibilityPending
        }))
    }
}
#[derive(Debug, PartialEq, Eq)]
enum Delivery {
    Refresh(u64),
    Event(u64, SnowUiSelectorPhase, StopReason),
}
unsafe extern "C" fn event(event: *const SnowUiSelectorEvent, context: *mut c_void) {
    let event = unsafe { &*event };
    let sender = unsafe { &*context.cast::<mpsc::Sender<Delivery>>() };
    sender
        .send(Delivery::Event(
            event.query.request_id,
            event.phase,
            event.reason,
        ))
        .unwrap();
}
unsafe extern "C" fn refresh(epoch: u64, ok: u8, context: *mut c_void) {
    assert_eq!(ok, 1);
    unsafe { &*context.cast::<mpsc::Sender<Delivery>>() }
        .send(Delivery::Refresh(epoch))
        .unwrap();
}
fn receive<T>(receiver: &mpsc::Receiver<T>) -> T {
    receiver
        .recv_timeout(Duration::from_secs(5))
        .expect("worker failed to make progress")
}

#[test]
fn pending_accessibility_refinement_never_blocks_foreground_replacement_or_shutdown() {
    let (entered, starts) = mpsc::channel();
    let (resume, permits) = mpsc::channel();
    assert!(
        BLOCK
            .set(Arc::new(Block {
                entered,
                resume: Mutex::new(permits)
            }))
            .is_ok()
    );
    let (sender, events) = mpsc::channel::<Delivery>();
    let context = Box::into_raw(Box::new(sender));
    let service = start_service::<FakeService>(Some(event), Some(refresh), context.cast());
    assert!(!service.is_null());
    let mut query = SnowUiSelectorQuery {
        epoch: 1,
        request_id: 1,
        generation: 1,
        x: 5,
        y: 5,
        mode: SnowUiSelectorHitTestMode::UiElement,
        display_id: 0,
        window_id: 0,
        window_hit_tested: 0,
    };
    unsafe {
        assert_eq!(
            snow_ui_selector_service_refine(service, &query),
            0,
            "refinement requires a published UIA snapshot for this epoch"
        );
        assert_eq!(
            snow_ui_selector_service_refresh(
                service,
                1,
                SnowUiSelectorBackend::Uia,
                std::ptr::null(),
                0
            ),
            1
        );
        assert_eq!(receive(&events), Delivery::Refresh(1));
        query.epoch = 2;
        assert_eq!(snow_ui_selector_service_refine(service, &query), 0);
        query.epoch = 1;

        assert_eq!(snow_ui_selector_service_refine(service, &query), 1);
        receive(&starts);
        query.request_id = 2;
        assert_eq!(snow_ui_selector_service_query(service, &query), 1);
        assert_eq!(
            receive(&events),
            Delivery::Event(
                2,
                SnowUiSelectorPhase::Initial,
                StopReason::AccessibilityPending
            )
        );
        // The blocked provider has still not been released.
        query.request_id = 3;
        assert_eq!(snow_ui_selector_service_refine(service, &query), 1);
        query.request_id = 4;
        assert_eq!(snow_ui_selector_service_refine(service, &query), 1);
        assert_eq!(
            receive(&events),
            Delivery::Event(3, SnowUiSelectorPhase::Finished, StopReason::Cancelled)
        );
        snow_ui_selector_service_invalidate_refinement(service);
        assert_eq!(
            receive(&events),
            Delivery::Event(4, SnowUiSelectorPhase::Finished, StopReason::Cancelled)
        );
        resume.send(()).unwrap();
        assert_eq!(
            receive(&events),
            Delivery::Event(1, SnowUiSelectorPhase::Finished, StopReason::Cancelled)
        );
        query.request_id = 5;
        assert_eq!(snow_ui_selector_service_refine(service, &query), 1);
        receive(&starts);
        // Destroy must return before this provider is released, and close callbacks.
        snow_ui_selector_service_destroy(service);
        drop(Box::from_raw(context));
        resume.send(()).unwrap();
        assert!(events.recv_timeout(Duration::from_secs(5)).is_err());
    }
}

#[test]
fn rejected_submissions_do_not_claim_callback_ownership() {
    unsafe {
        assert!(
            snow_ui_selector_service_create(None, Some(refresh), std::ptr::null_mut()).is_null()
        );
        assert_eq!(
            snow_ui_selector_service_query(std::ptr::null_mut(), std::ptr::null()),
            0
        );
        assert_eq!(
            snow_ui_selector_service_refine(std::ptr::null_mut(), std::ptr::null()),
            0
        );
        assert_eq!(
            snow_ui_selector_service_release_cache(std::ptr::null_mut()),
            0
        );
        snow_ui_selector_service_destroy(std::ptr::null_mut());
    }
}

#[test]
fn invalidation_does_not_discard_pending_cache_release() {
    let (sender, receiver) = mpsc::channel::<Delivery>();
    let context = Box::into_raw(Box::new(sender));
    let shared = Arc::new(Shared {
        sink: Mutex::new(Some(Sink {
            event,
            refresh,
            userdata: context as usize,
        })),
        closed: AtomicBool::new(false),
        revision: AtomicU64::new(0),
        snapshot: Mutex::new(None),
        cache_revision: AtomicU64::new(0),
    });
    let (wake, _wake_receiver) = mpsc::sync_channel(1);
    let refinement = Arc::new(RefinementQueue {
        pending: Mutex::new(Some(RefinementCommand::Release)),
        wake,
    });
    let (wake, _receiver) = mpsc::sync_channel(1);
    let foreground = Arc::new(ForegroundQueue {
        pending: Mutex::new(VecDeque::new()),
        wake,
    });
    let mut service = SnowUiSelectorServiceImpl {
        foreground,
        refinement,
        shared,
        workers: Vec::new(),
        start_refinement: None,
    };
    unsafe { snow_ui_selector_service_invalidate_refinement(&mut service) };
    assert!(matches!(
        *service.refinement.pending.lock().unwrap(),
        Some(RefinementCommand::Release)
    ));
    assert!(receiver.try_recv().is_err());
    unsafe {
        drop(Box::from_raw(context));
    }
}

#[test]
fn foreground_queue_coalesces_refreshes_and_queries_with_terminal_delivery() {
    let (sender, events) = mpsc::channel::<Delivery>();
    let context = Box::into_raw(Box::new(sender));
    unsafe extern "C" fn refresh_any(epoch: u64, _: u8, context: *mut c_void) {
        unsafe { &*context.cast::<mpsc::Sender<Delivery>>() }
            .send(Delivery::Refresh(epoch))
            .unwrap();
    }
    let shared = Shared {
        sink: Mutex::new(Some(Sink {
            event,
            refresh: refresh_any,
            userdata: context as usize,
        })),
        closed: AtomicBool::new(false),
        revision: AtomicU64::new(0),
        snapshot: Mutex::new(None),
        cache_revision: AtomicU64::new(0),
    };
    let (wake, _rx) = mpsc::sync_channel(1);
    let queue = ForegroundQueue {
        pending: Mutex::new(VecDeque::new()),
        wake,
    };
    let query = SnowUiSelectorQuery {
        epoch: 1,
        request_id: 1,
        generation: 1,
        x: 0,
        y: 0,
        mode: SnowUiSelectorHitTestMode::Window,
        display_id: 0,
        window_id: 0,
        window_hit_tested: 0,
    };
    assert!(queue.submit(
        ForegroundCommand::Refresh {
            epoch: 1,
            source: RefreshSource::Enumerate {
                backend: SnowUiSelectorBackend::Uia,
                excluded: vec![],
                displays: None,
            },
            revision: 1
        },
        &shared
    ));
    assert!(queue.submit(ForegroundCommand::Query(query), &shared));
    assert!(queue.submit(
        ForegroundCommand::Query(SnowUiSelectorQuery {
            request_id: 2,
            ..query
        }),
        &shared
    ));
    assert_eq!(
        receive(&events),
        Delivery::Event(1, SnowUiSelectorPhase::Initial, StopReason::Cancelled)
    );
    assert_eq!(queue.pending.lock().unwrap().len(), 2);
    assert!(queue.submit(
        ForegroundCommand::Refresh {
            epoch: 2,
            source: RefreshSource::Enumerate {
                backend: SnowUiSelectorBackend::Accessibility,
                excluded: vec![],
                displays: None,
            },
            revision: 2
        },
        &shared
    ));
    assert_eq!(receive(&events), Delivery::Refresh(1));
    assert_eq!(
        receive(&events),
        Delivery::Event(2, SnowUiSelectorPhase::Initial, StopReason::Cancelled)
    );
    assert_eq!(queue.pending.lock().unwrap().len(), 1);
    unsafe {
        drop(Box::from_raw(context));
    }
}

#[test]
fn refinement_rebuilds_when_a_snapshot_is_replaced_with_the_same_epoch() {
    static BUILDS: AtomicU64 = AtomicU64::new(0);
    struct Counted;
    impl WorkerService for Counted {
        fn create(_: AccessibilityBackend, _: &[usize]) -> SelectorResult<Self> {
            Ok(Self)
        }
        fn backend(&self) -> AccessibilityBackend {
            AccessibilityBackend::Accessibility
        }
        fn refresh(&mut self, _: &[usize]) -> SelectorResult<()> {
            Ok(())
        }
        fn snapshot(&self) -> Option<WindowSnapshot> {
            Some(WindowSnapshot::default())
        }
        fn from_snapshot(_: &WindowSnapshot) -> SelectorResult<Self> {
            BUILDS.fetch_add(1, Ordering::AcqRel);
            Ok(Self)
        }
        fn release(&mut self) {}
        fn query(
            &mut self,
            _: &mut Point,
            _: HitTestMode,
            _: &QueryControl<'_>,
            _: &mut dyn FnMut(&[snow_ui_selector::ElementRect]),
        ) -> SelectorResult<QueryResult> {
            Ok(empty(StopReason::Complete))
        }
    }
    let (sender, events) = mpsc::channel::<Delivery>();
    let context = Box::into_raw(Box::new(sender));
    let shared = Arc::new(Shared {
        sink: Mutex::new(Some(Sink {
            event,
            refresh,
            userdata: context as usize,
        })),
        closed: AtomicBool::new(false),
        revision: AtomicU64::new(0),
        snapshot: Mutex::new(None),
        cache_revision: AtomicU64::new(0),
    });
    let (wake, receiver) = mpsc::sync_channel(1);
    let queue = Arc::new(RefinementQueue {
        pending: Mutex::new(None),
        wake,
    });
    let worker = {
        let shared = shared.clone();
        let queue = queue.clone();
        thread::spawn(move || refinement_worker::<Counted>(receiver, queue, shared))
    };
    for revision in 1..=2 {
        *shared.snapshot.lock().unwrap() = Some((9, revision, WindowSnapshot::default()));
        let query = SnowUiSelectorQuery {
            epoch: 9,
            request_id: revision,
            generation: 1,
            x: 0,
            y: 0,
            mode: SnowUiSelectorHitTestMode::UiElement,
            display_id: 0,
            window_id: 0,
            window_hit_tested: 0,
        };
        queue.replace(RefinementCommand::Query(query, 0), &shared);
        assert_eq!(
            receive(&events),
            Delivery::Event(
                revision,
                SnowUiSelectorPhase::Finished,
                StopReason::Complete
            )
        );
        assert_eq!(BUILDS.load(Ordering::Acquire), revision);
    }
    shared.closed.store(true, Ordering::Release);
    shared.sink.lock().unwrap().take();
    queue.wake.try_send(()).unwrap();
    worker.join().unwrap();
    unsafe {
        drop(Box::from_raw(context));
    }
}

struct LayoutService {
    backend: AccessibilityBackend,
}
impl WorkerService for LayoutService {
    fn create(_: AccessibilityBackend, _: &[usize]) -> SelectorResult<Self> {
        panic!("unexpected native enumeration")
    }
    fn refresh(&mut self, _: &[usize]) -> SelectorResult<()> {
        panic!("unexpected native enumeration")
    }
    fn create_with_displays(
        backend: AccessibilityBackend,
        _: &[usize],
        displays: Option<&[snow_ui_selector::DisplayGeometry]>,
    ) -> SelectorResult<Self> {
        assert_eq!(displays.unwrap()[0].x, -200.0);
        Ok(Self { backend })
    }
    fn refresh_with_displays(
        &mut self,
        _: &[usize],
        displays: Option<&[snow_ui_selector::DisplayGeometry]>,
    ) -> SelectorResult<()> {
        assert_eq!(displays.unwrap()[0].x, -300.0);
        Ok(())
    }
    fn backend(&self) -> AccessibilityBackend {
        self.backend
    }
    fn snapshot(&self) -> Option<WindowSnapshot> {
        None
    }
    fn from_snapshot(_: &WindowSnapshot) -> SelectorResult<Self> {
        Ok(Self {
            backend: AccessibilityBackend::default(),
        })
    }
    fn release(&mut self) {}
    fn query(
        &mut self,
        _: &mut Point,
        _: HitTestMode,
        _: &QueryControl<'_>,
        _: &mut dyn FnMut(&[snow_ui_selector::ElementRect]),
    ) -> SelectorResult<QueryResult> {
        Ok(empty(StopReason::Complete))
    }
}
#[test]
fn supplied_display_geometry_reaches_creation_and_refresh() {
    let (sender, events) = mpsc::channel::<Delivery>();
    let context = Box::into_raw(Box::new(sender));
    let service = start_service::<LayoutService>(Some(event), Some(refresh), context.cast());
    let mut display = SnowUiSelectorDisplay {
        version: 1,
        struct_size: std::mem::size_of::<SnowUiSelectorDisplay>() as u32,
        display_id: 1,
        coordinate_space: u32::from(cfg!(target_os = "macos")),
        x: -200.0,
        y: 0.0,
        width: 200.0,
        height: 100.0,
        pixel_width: 200,
        pixel_height: 100,
    };
    unsafe {
        assert_eq!(
            snow_ui_selector_service_refresh_with_displays(
                service,
                1,
                SnowUiSelectorBackend::Uia,
                std::ptr::null(),
                0,
                &display,
                1
            ),
            1
        );
        assert_eq!(receive(&events), Delivery::Refresh(1));
        display.x = -300.0;
        assert_eq!(
            snow_ui_selector_service_refresh_with_displays(
                service,
                2,
                SnowUiSelectorBackend::Uia,
                std::ptr::null(),
                0,
                &display,
                1
            ),
            1
        );
        display.x = 0.0;
        assert_eq!(display.x, 0.0);
        assert_eq!(receive(&events), Delivery::Refresh(2));
        snow_ui_selector_service_destroy(service);
        drop(Box::from_raw(context));
    }
}

#[test]
fn native_window_hit_round_trips_through_initial_callback_and_refinement() {
    // (submitted target, resolved target). Some(0) is a confirmed desktop hit.
    const CASES: [(Option<usize>, Option<usize>); 5] = [
        (None, Some(7)),
        (None, Some(0)),
        (None, None),
        (Some(7), Some(7)),
        (Some(0), Some(0)),
    ];
    struct HitService {
        refinement: bool,
    }
    impl WorkerService for HitService {
        fn create(_: AccessibilityBackend, _: &[usize]) -> SelectorResult<Self> {
            Ok(Self { refinement: false })
        }
        fn backend(&self) -> AccessibilityBackend {
            AccessibilityBackend::Accessibility
        }
        fn refresh(&mut self, _: &[usize]) -> SelectorResult<()> {
            Ok(())
        }
        fn snapshot(&self) -> Option<WindowSnapshot> {
            Some(WindowSnapshot::default())
        }
        fn from_snapshot(_: &WindowSnapshot) -> SelectorResult<Self> {
            Ok(Self { refinement: true })
        }
        fn release(&mut self) {}
        fn query(
            &mut self,
            point: &mut Point,
            _: HitTestMode,
            _: &QueryControl<'_>,
            _: &mut dyn FnMut(&[snow_ui_selector::ElementRect]),
        ) -> SelectorResult<QueryResult> {
            let (submitted, resolved) = CASES[point.x as usize];
            if self.refinement {
                assert_eq!(point.window_id, resolved);
            } else {
                assert_eq!(point.window_id, submitted);
                point.window_id = resolved;
            }
            Ok(empty(StopReason::Complete))
        }
    }
    type HitEvent = (SnowUiSelectorPhase, StopReason, SnowUiSelectorQuery);
    unsafe extern "C" fn record_hit(event: *const SnowUiSelectorEvent, context: *mut c_void) {
        let event = unsafe { &*event };
        let sender = unsafe { &*context.cast::<mpsc::Sender<HitEvent>>() };
        let _ = sender.send((event.phase, event.reason, event.query));
    }
    // The foreground queue processes the refresh before its first query.
    extern "C" fn refreshed(_: u64, _: u8, _: *mut c_void) {}
    let (sender, events) = mpsc::channel::<HitEvent>();
    let context = Box::into_raw(Box::new(sender));
    let service = start_service::<HitService>(Some(record_hit), Some(refreshed), context.cast());
    unsafe {
        assert_eq!(
            snow_ui_selector_service_refresh(
                service,
                1,
                SnowUiSelectorBackend::Accessibility,
                std::ptr::null(),
                0
            ),
            1
        );
        for (index, (submitted, resolved)) in CASES.into_iter().enumerate() {
            let query = SnowUiSelectorQuery {
                epoch: 1,
                request_id: index as u64 + 1,
                generation: 1,
                x: index as i32,
                y: 5,
                mode: SnowUiSelectorHitTestMode::UiElement,
                display_id: 1,
                window_id: submitted.unwrap_or(0),
                window_hit_tested: u8::from(submitted.is_some()),
            };
            assert_eq!(snow_ui_selector_service_query(service, &query), 1);
            let (phase, reason, initial) = receive(&events);
            assert_eq!(phase, SnowUiSelectorPhase::Initial);
            assert_eq!(reason, StopReason::Complete);
            assert_eq!(initial.request_id, query.request_id);
            assert_eq!(initial.window_hit_tested, u8::from(resolved.is_some()));
            assert_eq!(initial.window_id, resolved.unwrap_or(0));

            assert_eq!(snow_ui_selector_service_refine(service, &initial), 1);
            let (phase, reason, finished) = receive(&events);
            assert_eq!(phase, SnowUiSelectorPhase::Finished);
            assert_eq!(reason, StopReason::Complete);
            assert_eq!(finished.request_id, query.request_id);
            assert_eq!(finished.window_hit_tested, initial.window_hit_tested);
            assert_eq!(finished.window_id, initial.window_id);
        }
        snow_ui_selector_service_destroy(service);
        drop(Box::from_raw(context));
    }
}
