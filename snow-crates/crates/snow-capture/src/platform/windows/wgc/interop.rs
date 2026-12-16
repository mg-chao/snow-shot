use std::ffi::c_void;
use std::ptr;

use windows::Graphics::Capture::GraphicsCaptureItem;
use windows::Win32::Foundation::HWND;
use windows::Win32::Graphics::Gdi::HMONITOR;
use windows::Win32::System::WinRT::Graphics::Capture::IGraphicsCaptureItemInterop;
use windows::core::{GUID, HRESULT, Interface, Type};

unsafe extern "C" {
    fn snow_capture_wgc_create_for_monitor(
        factory: *mut c_void,
        monitor: *mut c_void,
        iid: *const GUID,
        result: *mut *mut c_void,
    ) -> HRESULT;
    fn snow_capture_wgc_create_for_window(
        factory: *mut c_void,
        window: *mut c_void,
        iid: *const GUID,
        result: *mut *mut c_void,
    ) -> HRESULT;
}

pub(in crate::platform::windows) fn create_for_monitor(
    factory: &IGraphicsCaptureItemInterop,
    monitor: HMONITOR,
) -> windows::core::Result<GraphicsCaptureItem> {
    let mut item = ptr::null_mut();
    unsafe {
        snow_capture_wgc_create_for_monitor(
            factory.as_raw(),
            monitor.0,
            &GraphicsCaptureItem::IID,
            &mut item,
        )
        .ok()?;
        GraphicsCaptureItem::from_abi(item)
    }
}

pub(in crate::platform::windows) fn create_for_window(
    factory: &IGraphicsCaptureItemInterop,
    window: HWND,
) -> windows::core::Result<GraphicsCaptureItem> {
    let mut item = ptr::null_mut();
    unsafe {
        snow_capture_wgc_create_for_window(
            factory.as_raw(),
            window.0,
            &GraphicsCaptureItem::IID,
            &mut item,
        )
        .ok()?;
        GraphicsCaptureItem::from_abi(item)
    }
}

#[cfg(test)]
pub(in crate::platform::windows) mod tests {
    use super::super::{
        FrameTransport, PreparedWgcCapturer, ReadbackTarget, SnapshotMonitorItem, WgcWorker,
        WorkerDevice, WorkerTarget, open_snapshot_item,
    };
    use super::*;
    use crate::capture_session::DesktopSnapshotContext;
    use crate::error::{CaptureError, FirstFrameTimeoutKind};
    use crate::first_frame::{Acquisition, FirstFrameDeadline};
    use std::sync::Arc;
    use std::time::Duration;
    use windows::Win32::Foundation::{
        E_ACCESSDENIED, E_FAIL, E_OUTOFMEMORY, E_POINTER, S_FALSE, S_OK,
    };
    use windows::Win32::Graphics::Dxgi::{
        CreateDXGIFactory1, DXGI_ERROR_DEVICE_REMOVED, IDXGIAdapter, IDXGIFactory4,
    };

    unsafe extern "C" {
        fn snow_capture_wgc_test_factory(behavior: i32) -> *mut c_void;
        fn snow_capture_wgc_test_live_items(factory: *mut c_void) -> u32;
        fn snow_capture_wgc_test_close_item(item: *mut c_void) -> HRESULT;
    }

    pub(in crate::platform::windows) fn factory(behavior: i32) -> IGraphicsCaptureItemInterop {
        unsafe { IGraphicsCaptureItemInterop::from_abi(snow_capture_wgc_test_factory(behavior)) }
            .expect("native test factory")
    }

    fn create(
        factory: &IGraphicsCaptureItemInterop,
        window: bool,
    ) -> windows::core::Result<GraphicsCaptureItem> {
        let handle = 0x10003_usize as *mut c_void;
        if window {
            create_for_window(factory, HWND(handle))
        } else {
            create_for_monitor(factory, HMONITOR(handle))
        }
    }

    fn prepared_monitor() -> PreparedWgcCapturer {
        PreparedWgcCapturer::new(WorkerTarget::Monitor {
            monitor: 0x10003,
            adapter_luid: 1,
            hdr_metadata: Default::default(),
        })
    }

    fn warp_adapter() -> windows::core::Result<IDXGIAdapter> {
        let dxgi: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
        unsafe { dxgi.EnumWarpAdapter() }
    }

    #[test]
    fn parked_monitor_reuses_only_a_live_item_and_revokes_its_listener() -> anyhow::Result<()> {
        use super::super::{WindowsGraphicsCaptureCapturer, WindowsMonitorCapturer, WorkerCommand};
        use crate::backend::MonitorCapturer;

        let factory = factory(0);
        let adapter = warp_adapter()?;
        let mut capture = WindowsMonitorCapturer {
            inner: prepared_monitor(),
        };
        let mut creations = 0;
        let mut open_and_park = || -> anyhow::Result<GraphicsCaptureItem> {
            let desktop = Arc::new(DesktopSnapshotContext::default());
            let (deadline, _) = FirstFrameDeadline::test_clock(
                &crate::CaptureTarget::PrimaryMonitor,
                crate::CaptureWorkload::Snapshot,
                Duration::from_secs(1),
            );
            capture.set_acquisition(Acquisition::desktop_snapshot(deadline, &desktop));
            let snapshot = capture
                .inner
                .open_snapshot(
                    ReadbackTarget::Full,
                    |monitor| {
                        creations += 1;
                        create_for_monitor(&factory, monitor).map_err(CaptureError::platform)
                    },
                    |_| Ok(adapter.clone()),
                )?
                .unwrap();

            // Stand in for the native frame pool, keeping the worker's actual
            // Closed listener alive until close_snapshot sends Shutdown.
            let (notify, notifications) = crossbeam_channel::bounded(1);
            let listener = WgcWorker::watch_closed(
                &snapshot.item,
                FrameTransport::new(1, notify),
                snapshot.closed.as_deref(),
                &capture.inner.acquisition,
            )?;
            let (commands, shutdown) = crossbeam_channel::bounded(1);
            let join = std::thread::spawn(move || {
                if let Ok((_, WorkerCommand::Shutdown)) = shutdown.recv() {
                    drop(listener);
                }
            });
            capture.inner.active = Some(WindowsGraphicsCaptureCapturer {
                acquisition: capture.inner.acquisition.clone(),
                commands,
                join: Some(join),
                snapshot: Some(snapshot),
            });
            let cleanup = capture.close_snapshot();
            assert!(!capture.capture_access_active());
            assert_eq!(
                notifications.try_recv(),
                Err(crossbeam_channel::TryRecvError::Disconnected)
            );
            Ok(cleanup.resources.as_ref().unwrap().item.clone())
        };

        let first = open_and_park()?;
        let reused = open_and_park()?;
        assert_eq!(first.as_raw(), reused.as_raw());
        assert_eq!(
            unsafe { snow_capture_wgc_test_close_item(first.as_raw()) },
            S_OK
        );
        let replacement = open_and_park()?;
        assert_ne!(first.as_raw(), replacement.as_raw());
        assert_eq!(creations, 2);
        assert_eq!(
            unsafe { snow_capture_wgc_test_close_item(first.as_raw()) },
            S_FALSE
        );
        capture.release_capture_access();
        assert_eq!(
            unsafe { snow_capture_wgc_test_close_item(replacement.as_raw()) },
            S_FALSE
        );
        drop((first, reused, replacement));
        assert_eq!(
            unsafe { snow_capture_wgc_test_live_items(factory.as_raw()) },
            0
        );
        Ok(())
    }

    #[test]
    fn monitor_closing_during_adapter_lookup_or_worker_handoff_is_rejected() -> anyhow::Result<()> {
        let factory = factory(0);
        let adapter = warp_adapter()?;
        let mut capture = prepared_monitor();
        let desktop = Arc::new(DesktopSnapshotContext::default());
        let (deadline, _) = FirstFrameDeadline::test_clock(
            &crate::CaptureTarget::PrimaryMonitor,
            crate::CaptureWorkload::Snapshot,
            Duration::from_secs(1),
        );
        capture.set_acquisition(Acquisition::desktop_snapshot(deadline, &desktop));
        let snapshot = capture
            .open_snapshot(
                ReadbackTarget::Full,
                |monitor| create_for_monitor(&factory, monitor).map_err(CaptureError::platform),
                |_| Ok(adapter.clone()),
            )?
            .unwrap();
        let result = capture.open_snapshot(
            ReadbackTarget::Full,
            |_| panic!("a live cached item should be reused"),
            |_| {
                assert_eq!(
                    unsafe { snow_capture_wgc_test_close_item(snapshot.item.as_raw()) },
                    S_OK
                );
                Ok(adapter.clone())
            },
        );
        assert!(matches!(result, Err(CaptureError::MonitorLost)));

        // The first snapshot was handed off before Closed. Registering the
        // worker listener now won't replay the event.
        let item = snapshot.item.clone();
        let worker = WgcWorker::new_with_device(
            capture.target,
            WorkerDevice::Snapshot(snapshot),
            capture.update_mode,
            1,
            &capture.acquisition,
        );
        assert!(matches!(worker, Err(CaptureError::MonitorLost)));
        capture.release_capture_access();
        assert_eq!(
            unsafe { snow_capture_wgc_test_close_item(item.as_raw()) },
            S_FALSE
        );
        Ok(())
    }

    #[test]
    fn late_or_canceled_passive_subscriptions_are_revoked() -> anyhow::Result<()> {
        use snow_core::cancellation::CancellationToken;

        let factory = factory(0);
        let item = create(&factory, false)?;
        for cancel in [true, false] {
            let (deadline, clock) = FirstFrameDeadline::test_clock(
                &crate::CaptureTarget::PrimaryMonitor,
                crate::CaptureWorkload::Snapshot,
                Duration::from_secs(1),
            );
            let token = CancellationToken::default();
            deadline.bind_cancellation(token.clone());
            let error = open_snapshot_item(
                &Acquisition::one_shot(deadline.clone()),
                || Ok(item.clone()),
                |item| {
                    let listener = SnapshotMonitorItem::watch(item)?;
                    if cancel {
                        token.cancel();
                    } else {
                        *clock.lock().unwrap() = deadline.expires_at();
                    }
                    Ok(listener)
                },
            )
            .err()
            .expect("a late registration must not be cached");
            if cancel {
                assert!(matches!(error, CaptureError::Canceled));
            } else {
                assert_eq!(
                    error.first_frame_timeout_kind(),
                    Some(FirstFrameTimeoutKind::BlockingCall)
                );
            }
            assert_eq!(
                unsafe { snow_capture_wgc_test_close_item(item.as_raw()) },
                S_FALSE
            );
        }
        Ok(())
    }

    #[test]
    fn passive_subscription_failure_only_disables_reuse() -> anyhow::Result<()> {
        let factory = factory(0);
        let item = create(&factory, false)?;
        let (current, watched) = open_snapshot_item(
            &Acquisition::default(),
            || Ok(item.clone()),
            |_| Err(E_FAIL.into()),
        )?;
        assert_eq!(current.as_raw(), item.as_raw());
        assert!(watched.is_none());
        let (notify, notifications) = crossbeam_channel::bounded(1);
        let _listener = WgcWorker::watch_closed(
            &current,
            FrameTransport::new(1, notify),
            None,
            &Acquisition::default(),
        )?;
        assert_eq!(
            unsafe { snow_capture_wgc_test_close_item(current.as_raw()) },
            S_OK
        );
        assert_eq!(notifications.try_recv(), Ok(()));
        Ok(())
    }

    #[test]
    fn native_item_creation_preserves_success_and_releases_partial_results() {
        for window in [false, true] {
            let factory = factory(0);
            let item = create(&factory, window).unwrap();
            assert_eq!(
                unsafe { snow_capture_wgc_test_live_items(factory.as_raw()) },
                1
            );
            drop(item);
            assert_eq!(
                unsafe { snow_capture_wgc_test_live_items(factory.as_raw()) },
                0
            );
            for behavior in [8, 9] {
                let factory = self::factory(behavior);
                assert_eq!(create(&factory, window).unwrap_err().code(), E_FAIL);
                assert_eq!(
                    unsafe { snow_capture_wgc_test_live_items(factory.as_raw()) },
                    0
                );
            }
        }
    }

    #[test]
    fn native_item_creation_contains_cpp_exceptions_and_preserves_hresult() {
        for window in [false, true] {
            for (behavior, expected) in [
                (1, E_ACCESSDENIED),
                (2, E_FAIL),
                (3, DXGI_ERROR_DEVICE_REMOVED),
                (4, E_FAIL),
                (5, E_FAIL),
                (6, E_OUTOFMEMORY),
                (7, E_POINTER),
            ] {
                let factory = factory(behavior);
                let error = create(&factory, window).unwrap_err();
                assert_eq!(
                    error.code(),
                    expected,
                    "behavior={behavior} window={window}"
                );
                if behavior == 2 {
                    assert!(error.message().contains("synthetic WGC server failure"));
                }
            }
        }
    }
}
