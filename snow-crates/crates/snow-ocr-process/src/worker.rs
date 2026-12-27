use super::*;
use simd_paddle_ocr_rs::{
    error::ErrorKind,
    image::{ImageError, ImageResult},
};

// Send on the executor itself. Enqueuing an Event would allow a native crash
// to kill the process before the command thread had flushed the notification.
pub(super) fn report_backend(
    replies: &Replies<impl io::Write>,
    command: Kind,
    id: u64,
    gpu: bool,
) -> ImageResult<()> {
    replies
        .execution_started(command, id, gpu)
        .map_err(|error| ImageError::caused_by(ErrorKind::Io, "OCR execution notification", error))
}

fn initialize_engine(
    id: u64,
    config: &Config,
    thread_budget: usize,
    previous: Option<Engine>,
    acceleration: &acceleration::Acceleration,
    replies: &Replies<impl io::Write>,
) -> Option<Engine> {
    let started = Instant::now();
    let gpu = config
        .hardware_acceleration
        .then(|| acceleration.snapshot())
        .flatten();
    let previous = previous.filter(|engine| engine.uses_gpu() == gpu.is_some());
    let reused = previous.is_some();
    let use_gpu = gpu.is_some();
    let prepare = || {
        if config.hardware_acceleration {
            report_backend(replies, Kind::PrepareSession, id, use_gpu)?;
        }
        match previous {
            Some(engine) => engine.recreate(),
            None => make_engine(config, thread_budget, gpu),
        }
    };
    let result = prepare()
        .or_else(|error| {
            if !use_gpu || !gpu_failure(error.kind()) {
                return Err(error);
            }
            acceleration.retire();
            report_backend(replies, Kind::PrepareSession, id, false)?;
            worker_event(
                "ocr.gpu_fallback",
                id,
                "preparation",
                "cpu",
                "fallback",
                0,
                &error.to_string(),
            );
            make_engine(config, thread_budget, None)
        })
        .map_err(|e| e.to_string());
    worker_event(
        "ocr.engine_ready",
        id,
        if reused {
            "request_reset"
        } else {
            "initialization"
        },
        result.as_ref().map_or("cpu", Engine::backend),
        if result.is_ok() {
            "succeeded"
        } else {
            "failed"
        },
        started.elapsed().as_millis(),
        result.as_ref().err().map_or("", String::as_str),
    );
    result.ok()
}

fn gpu_failure(kind: ErrorKind) -> bool {
    matches!(
        kind,
        ErrorKind::Unsupported
            | ErrorKind::ResourceLimit
            | ErrorKind::Allocation
            | ErrorKind::Execution
            | ErrorKind::DeviceLost
            | ErrorKind::GpuValidation
            | ErrorKind::GpuMapping
    )
}

pub(super) fn with_cpu_fallback<T>(
    cancelled: &AtomicBool,
    gpu: bool,
    mut run: impl FnMut(bool) -> ImageResult<T>,
    retire: impl FnOnce(&ImageError),
) -> ImageResult<T> {
    if cancelled.load(Ordering::Acquire) {
        return Err(ImageError::new("cancelled"));
    }
    match run(gpu) {
        Err(error) if gpu && gpu_failure(error.kind()) => {
            retire(&error);
            if cancelled.load(Ordering::Acquire) {
                return Err(ImageError::new("cancelled"));
            }
            run(false)
        }
        result => result,
    }
}

fn run_session<E, T>(
    engine: &mut Option<E>,
    cancelled: &AtomicBool,
    uses_gpu: impl Fn(&E) -> bool,
    report: impl Fn(bool) -> ImageResult<()>,
    mut prepare_cpu: impl FnMut() -> ImageResult<E>,
    mut run: impl FnMut(&mut E) -> ImageResult<T>,
    retire: impl FnOnce(&ImageError),
) -> ImageResult<T> {
    let started_on_gpu = engine.as_ref().is_some_and(&uses_gpu);
    let mut retired = false;
    let result = with_cpu_fallback(
        cancelled,
        started_on_gpu,
        |use_gpu| {
            if started_on_gpu && !use_gpu {
                // Destruction can still call the driver. Keep GPU attribution through teardown.
                *engine = None;
            }
            report(use_gpu)?;
            if engine.is_none() {
                *engine = Some(prepare_cpu()?);
            }
            run(engine
                .as_mut()
                .ok_or_else(|| ImageError::new("OCR session is not prepared"))?)
        },
        |error| {
            retired = true;
            retire(error);
        },
    );
    // Cancellation skips the CPU retry, but must not leave a failed GPU request
    // available to the next queued job. That job prepares CPU storage on demand.
    if retired && engine.as_ref().is_some_and(uses_gpu) {
        *engine = None;
    }
    result
}

pub(super) enum Work {
    Prepare(u64, Config),
    Release(u64),
    Recognize(Job),
    GroupParagraphs(Job, crate::paragraph::Config),
}
pub(super) enum WorkResult {
    Prepared(u64, bool),
    Released(u64),
    Complete(Box<Completion>),
    ParagraphsComplete(crate::paragraph::Completion),
}

fn infer(
    job: Job,
    engine: &mut Option<Engine>,
    config: Option<&Config>,
    acceleration: &acceleration::Acceleration,
    thread_budget: usize,
    replies: &Replies<impl io::Write>,
) -> Completion {
    let started = Instant::now();
    let queue_ms = job.queued_at.elapsed().as_millis();
    diagnostics::operation_started(job.id);
    let mut backend = engine.as_ref().map_or("cpu", Engine::backend);
    let result = run_session(
        engine,
        &job.cancelled,
        Engine::uses_gpu,
        |gpu| {
            if config.is_some_and(|c| c.hardware_acceleration) {
                report_backend(replies, Kind::Recognize, job.id, gpu)?;
            }
            Ok(())
        },
        || {
            let config = config.ok_or_else(|| ImageError::new("OCR session is not prepared"))?;
            make_engine(config, thread_budget, None)
        },
        |engine| {
            backend = engine.backend();
            engine.run(&job.input)
        },
        |error| {
            acceleration.retire();
            worker_event(
                "ocr.gpu_fallback",
                job.id,
                "inference",
                "cpu",
                "fallback",
                0,
                &error.to_string(),
            );
        },
    )
    .map_err(|error| error.to_string());
    let cancelled = job.cancelled.load(Ordering::Acquire);
    eprintln!(
        "{}",
        serde_json::json!({
            "event": "ocr.worker_finished", "fields": {
                "operation": job.id.to_string(), "queue_ms": queue_ms,
                "initialization_ms": 0, "inference_ms": started.elapsed().as_millis(),
                "worker_ms": started.elapsed().as_millis(), "backend": backend,
                "outcome": if cancelled { "cancelled" } else if result.is_ok() { "succeeded" } else { "failed" }
            }
        })
    );
    Completion {
        id: job.id,
        result,
        cancelled,
    }
}

pub(super) fn worker_loop(
    rx: mpsc::Receiver<Work>,
    tx: mpsc::Sender<Event>,
    acceleration: acceleration::Acceleration,
    replies: &Replies<impl io::Write>,
) {
    let mut session = crate::session::Session::empty();
    let mut configuration = None;
    let thread_budget = num_cpus::get_physical().max(1);
    for work in rx {
        let release_caches = matches!(&work, Work::Prepare(..) | Work::Release(_));
        let result = match work {
            Work::GroupParagraphs(job, config) => WorkResult::ParagraphsComplete(
                crate::paragraph::infer(job, config, &acceleration, replies),
            ),
            Work::Prepare(id, next) => {
                let prepare = |previous| {
                    initialize_engine(id, &next, thread_budget, previous, &acceleration, replies)
                };
                let ready = if configuration.as_ref() == Some(&next) && session.engine().is_some() {
                    session.recreate(|previous| prepare(Some(previous)))
                } else {
                    session.prepare(|| prepare(None))
                };
                configuration = ready.then_some(next);
                WorkResult::Prepared(id, ready)
            }
            Work::Release(id) => {
                session.release();
                configuration = None;
                WorkResult::Released(id)
            }
            Work::Recognize(job) => {
                let completion = infer(
                    job,
                    session.engine(),
                    configuration.as_ref(),
                    &acceleration,
                    thread_budget,
                    replies,
                );
                WorkResult::Complete(Box::new(completion))
            }
        };
        if release_caches {
            // The host sends these operations only after inference has drained.
            // Request destruction alone does not release context-owned caches.
            acceleration.release_cached_resources();
        }
        if tx.send(Event::Completed(result)).is_err() {
            break;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unavailable_device_reports_cpu_only_for_acceleration_enabled_commands() {
        // Empty model paths fail deterministically after backend selection. The same
        // path is used when recognition has to rebuild a retired request on demand.
        let device = acceleration::Acceleration::new();
        let job = |id| Job {
            id,
            queued_at: Instant::now(),
            input: InputImage {
                width: 1,
                height: 1,
                pixels: snow_memory::RasterBuffer::try_zeroed(3).unwrap(),
            },
            cancelled: Arc::new(AtomicBool::new(false)),
        };
        for enabled in [false, true] {
            let mut bytes = Vec::new();
            let replies = Replies::new(&mut bytes);
            let config = Config {
                hardware_acceleration: enabled,
                text_detection_processing: TextDetectionProcessing::default(),
                detector_model: PathBuf::new(),
                recognizer_model: PathBuf::new(),
            };
            assert!(initialize_engine(1, &config, 1, None, &device, &replies).is_none());
            assert!(
                infer(job(1), &mut None, Some(&config), &device, 1, &replies)
                    .result
                    .is_err()
            );
            let grouping = crate::paragraph::Config {
                acceleration: enabled,
                model: PathBuf::new(),
                quads: Vec::new(),
            };
            assert!(
                crate::paragraph::infer(job(2), grouping, &device, &replies)
                    .result
                    .is_err()
            );

            let mut input = bytes.as_slice();
            if enabled {
                for (command, id) in [
                    (Kind::PrepareSession, 1),
                    (Kind::Recognize, 1),
                    (Kind::GroupParagraphs, 2),
                ] {
                    let frame = read_frame(&mut input).unwrap();
                    assert_eq!((frame.kind, frame.request_id), (Kind::ExecutionStarted, id));
                    assert_eq!(frame.payload, [command as u8, 0, 0]);
                }
            }
            assert!(input.is_empty());
        }
    }

    #[test]
    fn fallback_announces_cpu_after_gpu_teardown_and_before_cpu_preparation() {
        use std::cell::RefCell;

        enum TestEngine<'a> {
            Gpu(&'a RefCell<Vec<&'static str>>),
            Cpu,
        }
        impl Drop for TestEngine<'_> {
            fn drop(&mut self) {
                if let Self::Gpu(events) = self {
                    events.borrow_mut().push("drop GPU");
                }
            }
        }

        let events = RefCell::new(Vec::new());
        let mut engine = Some(TestEngine::Gpu(&events));
        run_session(
            &mut engine,
            &AtomicBool::new(false),
            |engine| matches!(engine, TestEngine::Gpu(_)),
            |gpu| {
                events
                    .borrow_mut()
                    .push(if gpu { "start GPU" } else { "start CPU" });
                Ok(())
            },
            || {
                events.borrow_mut().push("prepare CPU");
                Ok(TestEngine::Cpu)
            },
            |engine| {
                if matches!(engine, TestEngine::Gpu(_)) {
                    events.borrow_mut().push("run GPU");
                    Err(ImageError::with_kind(ErrorKind::DeviceLost, "fixture"))
                } else {
                    events.borrow_mut().push("run CPU");
                    Ok(())
                }
            },
            |_| events.borrow_mut().push("retire"),
        )
        .unwrap();
        assert_eq!(
            *events.borrow(),
            [
                "start GPU",
                "run GPU",
                "retire",
                "drop GPU",
                "start CPU",
                "prepare CPU",
                "run CPU"
            ]
        );
    }

    #[test]
    fn failed_execution_notification_prevents_unreported_work() {
        let mut engine = Some(true);
        let result = run_session::<_, ()>(
            &mut engine,
            &AtomicBool::new(false),
            |gpu| *gpu,
            |_| Err(ImageError::with_kind(ErrorKind::Io, "closed pipe")),
            || panic!("must not prepare a CPU engine"),
            |_| panic!("must not start inference"),
            |_| panic!("a pipe error is not a device failure"),
        );
        assert_eq!(result.unwrap_err().kind(), ErrorKind::Io);
    }

    #[test]
    fn cancelled_gpu_failure_discards_storage_and_next_request_uses_cpu() {
        let cancelled = AtomicBool::new(false);
        let mut engine = Some(true);
        let mut retired = false;
        let result = run_session::<_, ()>(
            &mut engine,
            &cancelled,
            |gpu| *gpu,
            |gpu| {
                assert!(gpu);
                Ok(())
            },
            || panic!("cancelled retry must not prepare CPU storage"),
            |gpu| {
                assert!(*gpu);
                cancelled.store(true, Ordering::Release);
                Err(ImageError::with_kind(ErrorKind::DeviceLost, "fixture"))
            },
            |_| retired = true,
        );
        assert!(result.is_err() && retired && engine.is_none());
        cancelled.store(false, Ordering::Release);
        assert_eq!(
            run_session(
                &mut engine,
                &cancelled,
                |gpu| *gpu,
                |gpu| {
                    assert!(!gpu);
                    Ok(())
                },
                || Ok(false),
                |gpu| {
                    assert!(!*gpu);
                    Ok(42)
                },
                |_| panic!("retired device must not execute again")
            )
            .unwrap(),
            42
        );
        assert_eq!(engine, Some(false));
    }

    #[test]
    fn gpu_errors_retry_cpu_once_but_input_and_model_errors_are_preserved() {
        for kind in [
            ErrorKind::DeviceLost,
            ErrorKind::GpuValidation,
            ErrorKind::GpuMapping,
            ErrorKind::Allocation,
            ErrorKind::Unsupported,
            ErrorKind::InvalidInput,
            ErrorKind::InvalidModel,
            ErrorKind::Io,
        ] {
            let mut attempts = Vec::new();
            let mut retired = false;
            let result = with_cpu_fallback(
                &AtomicBool::new(false),
                true,
                |gpu| {
                    attempts.push(gpu);
                    if gpu {
                        Err(ImageError::with_kind(kind, "fixture"))
                    } else {
                        Ok(42)
                    }
                },
                |_| retired = true,
            );
            assert_eq!(retired, gpu_failure(kind));
            if retired {
                assert_eq!(result.unwrap(), 42);
                assert_eq!(attempts, [true, false]);
            } else {
                assert_eq!(result.unwrap_err().kind(), kind);
                assert_eq!(attempts, [true]);
            }
        }
    }

    #[test]
    fn cancellation_prevents_cpu_retry_and_cpu_errors_are_not_retried() {
        assert!(
            with_cpu_fallback::<()>(
                &AtomicBool::new(true),
                true,
                |_| panic!("cancelled inference must not run"),
                |_| panic!("cancelled inference must not retire a device"),
            )
            .is_err()
        );
        let cancelled = AtomicBool::new(false);
        let mut attempts = 0;
        assert!(
            with_cpu_fallback::<()>(
                &cancelled,
                true,
                |_| {
                    attempts += 1;
                    cancelled.store(true, Ordering::Release);
                    Err(ImageError::with_kind(ErrorKind::DeviceLost, "lost"))
                },
                |_| {}
            )
            .is_err()
        );
        assert_eq!(attempts, 1);
        assert!(
            with_cpu_fallback::<()>(
                &AtomicBool::new(false),
                false,
                |_| {
                    attempts += 1;
                    Err(ImageError::new("cpu failure"))
                },
                |_| panic!("CPU must not be retried")
            )
            .is_err()
        );
        assert_eq!(attempts, 2);
    }
}
