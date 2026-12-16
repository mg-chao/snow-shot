use crate::backend::CaptureBackendKind;
use crate::first_frame::Acquisition;
use anyhow::Context;
use snow_d3d11::{OwnedDevice, SharedDevice};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};
use windows::Win32::Graphics::Direct3D11::{
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, ID3D11Device, ID3D11DeviceContext, ID3D11Resource,
    ID3D11Texture2D,
};
use windows::Win32::Graphics::Dxgi::IDXGIAdapter;
use windows::core::Interface;

use crate::error::{CaptureError, CaptureResult};

type DeviceSlot = Arc<OnceLock<Option<CaptureDevice>>>;

/// Owned only by the monitor commands for one desktop capture. No sessions,
/// textures or capture access are cached between requests.
#[derive(Debug, Default)]
pub(crate) struct DesktopSnapshotDevices {
    slots: Mutex<HashMap<(CaptureBackendKind, u64), DeviceSlot>>,
}

impl DesktopSnapshotDevices {
    fn slot(&self, backend: CaptureBackendKind, luid: u64) -> DeviceSlot {
        self.slots
            .lock()
            .unwrap()
            .entry((backend, luid))
            .or_default()
            .clone()
    }

    fn open(
        &self,
        backend: CaptureBackendKind,
        luid: u64,
        adapter: &IDXGIAdapter,
    ) -> Option<CaptureDevice> {
        // Initialize outside the table lock. Different adapters can start
        // concurrently. Fall back to an independent device on older drivers.
        self.slot(backend, luid)
            .get_or_init(|| {
                SharedDevice::create_compute(adapter)
                    .ok()
                    .map(CaptureDevice::Shared)
            })
            .clone()
    }
}

/// Cloning a capture must retain the same device as its outstanding work.
#[derive(Clone, Debug)]
pub(super) enum CaptureDevice {
    Private(Arc<OwnedDevice>),
    Shared(SharedDevice),
}

impl CaptureDevice {
    pub(super) fn borrowed(shared: &SharedDevice) -> Self {
        Self::Shared(shared.clone())
    }

    pub(super) fn private(adapter: Option<&IDXGIAdapter>) -> CaptureResult<Self> {
        // Even a private DXGI session can move from preparation to a stream worker.
        let device = OwnedDevice::create(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT)
            .map_err(CaptureError::platform)?;
        Ok(Self::Private(Arc::new(device)))
    }

    pub(super) fn open(
        acquisition: &Acquisition,
        backend: CaptureBackendKind,
        luid: u64,
        adapter: &IDXGIAdapter,
    ) -> CaptureResult<Self> {
        let private = || Self::private(Some(adapter));
        let Some(desktop) = acquisition.desktop_context() else {
            return acquisition.blocking_call(private);
        };
        open_with_fallback(
            acquisition,
            || desktop.devices.open(backend, luid, adapter),
            private,
        )
    }

    pub(super) fn device(&self) -> &ID3D11Device {
        match self {
            Self::Private(device) => device.device(),
            Self::Shared(shared) => shared.device(),
        }
    }

    pub(super) fn context(&self) -> &ID3D11DeviceContext {
        match self {
            Self::Private(device) => device.context(),
            Self::Shared(shared) => shared.context(),
        }
    }

    pub(super) fn shared(&self) -> Option<&SharedDevice> {
        match self {
            Self::Private(_) => None,
            Self::Shared(shared) => Some(shared),
        }
    }
}

fn open_with_fallback<T>(
    acquisition: &Acquisition,
    shared: impl FnOnce() -> Option<T>,
    private: impl FnOnce() -> CaptureResult<T>,
) -> CaptureResult<T> {
    // Waiting for another output's initialization can consume the entire budget.
    match acquisition.blocking_call(|| Ok(shared()))? {
        Some(device) => Ok(device),
        None => acquisition.blocking_call(private),
    }
}

/// Cast an `ID3D11Texture2D` to its base `ID3D11Resource` interface and
/// pass it to `f`.  Tries a zero-cost `from_raw_borrowed` first, falling
/// back to a COM `QueryInterface` cast.
pub(crate) fn with_texture_resource<T>(
    texture: &ID3D11Texture2D,
    cast_context: &'static str,
    f: impl FnOnce(&ID3D11Resource) -> CaptureResult<T>,
) -> CaptureResult<T> {
    let raw = texture.as_raw();
    // SAFETY: ID3D11Texture2D inherits from ID3D11Resource, so the raw
    // COM pointer is valid when viewed through the base interface.
    if let Some(resource) = unsafe { ID3D11Resource::from_raw_borrowed(&raw) } {
        return f(resource);
    }

    let owned_resource: ID3D11Resource = texture
        .cast()
        .context(cast_context)
        .map_err(CaptureError::platform)?;
    f(&owned_resource)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::first_frame::FirstFrameDeadline;
    use windows::Win32::Graphics::Direct3D::{
        D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_UNDEFINED,
    };
    use windows::Win32::Graphics::Direct3D11::D3D11_CREATE_DEVICE_SINGLETHREADED;
    use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory4};

    fn warp_adapter() -> windows::core::Result<IDXGIAdapter> {
        let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
        unsafe { factory.EnumWarpAdapter() }
    }

    #[test]
    fn shared_device_failure_obeys_the_original_deadline_and_cancellation() {
        use crate::error::FirstFrameTimeoutKind;
        use snow_core::cancellation::CancellationToken;
        use std::time::Duration;

        for cancel in [true, false] {
            let (deadline, clock) = FirstFrameDeadline::test_clock(
                &crate::CaptureTarget::PrimaryMonitor,
                crate::CaptureWorkload::Snapshot,
                Duration::from_secs(1),
            );
            let token = CancellationToken::default();
            deadline.bind_cancellation(token.clone());
            let acquisition = Acquisition::one_shot(deadline.clone());
            let error = open_with_fallback(
                &acquisition,
                || {
                    if cancel {
                        token.cancel();
                    } else {
                        *clock.lock().unwrap() = deadline.expires_at();
                    }
                    None::<()>
                },
                || panic!("private device creation started after expiry or cancellation"),
            )
            .unwrap_err();
            if cancel {
                assert!(matches!(error, CaptureError::Canceled));
            } else {
                assert_eq!(
                    error.first_frame_timeout_kind(),
                    Some(FirstFrameTimeoutKind::BlockingCall)
                );
            }
        }
        assert_eq!(
            open_with_fallback(&Acquisition::default(), || None, || Ok(7)).unwrap(),
            7
        );
    }

    #[test]
    fn simultaneous_monitor_opens_share_a_protected_device() -> anyhow::Result<()> {
        use crate::capture_session::DesktopSnapshotContext;

        let desktop = Arc::new(DesktopSnapshotContext::default());
        let gate = std::sync::Barrier::new(2);
        let open = || -> anyhow::Result<SharedDevice> {
            gate.wait();
            let adapter = warp_adapter()?;
            let luid =
                super::super::monitor::luid_to_u64(unsafe { adapter.GetDesc()? }.AdapterLuid);
            let (deadline, _clock) = FirstFrameDeadline::test_clock(
                &crate::CaptureTarget::PrimaryMonitor,
                crate::CaptureWorkload::Snapshot,
                std::time::Duration::from_secs(1),
            );
            let acquisition = Acquisition::desktop_snapshot(deadline, &desktop);
            let gpu = CaptureDevice::open(
                &acquisition,
                CaptureBackendKind::WindowsGraphicsCapture,
                luid,
                &adapter,
            )?;
            Ok(gpu
                .shared()
                .expect("WARP supports protected contexts")
                .clone())
        };
        let (a, b) = std::thread::scope(|scope| {
            let other = scope.spawn(open);
            (open(), other.join().unwrap())
        });
        let a = a?;
        assert!(a.same_device(&b?));
        let protection: windows::Win32::Graphics::Direct3D11::ID3D11Multithread =
            a.context().cast()?;
        assert!(unsafe { protection.GetMultithreadProtected() }.as_bool());
        Ok(())
    }

    #[test]
    fn only_the_last_snapshot_owner_clears_device_bindings() -> anyhow::Result<()> {
        let adapter = warp_adapter()?;
        let devices = DesktopSnapshotDevices::default();
        let open = || {
            devices
                .open(CaptureBackendKind::DxgiDuplication, 1, &adapter)
                .unwrap()
        };
        let first = open();
        let last = open();
        let context = first.context().clone();
        let topology = || unsafe { context.IAGetPrimitiveTopology() };
        unsafe { context.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) };
        drop(first);
        drop(devices);
        assert_eq!(topology(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        drop(CaptureDevice::borrowed(last.shared().unwrap()));
        assert_eq!(topology(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        let shared = last.shared().unwrap().clone();
        drop(last);
        assert_eq!(topology(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        drop(shared);
        assert_eq!(topology(), D3D_PRIMITIVE_TOPOLOGY_UNDEFINED);
        Ok(())
    }

    #[test]
    fn private_capture_clears_bindings_only_when_the_session_ends() -> anyhow::Result<()> {
        let adapter = warp_adapter()?;
        let (deadline, _) = FirstFrameDeadline::test_clock(
            &crate::CaptureTarget::PrimaryMonitor,
            crate::CaptureWorkload::Snapshot,
            std::time::Duration::from_secs(1),
        );
        for acquisition in [Acquisition::one_shot(deadline), Acquisition::default()] {
            let gpu = CaptureDevice::open(
                &acquisition,
                CaptureBackendKind::DxgiDuplication,
                1,
                &adapter,
            )?;
            assert!(gpu.shared().is_none());
            assert_eq!(
                unsafe { gpu.device().GetCreationFlags() } & D3D11_CREATE_DEVICE_SINGLETHREADED.0,
                0
            );
            let context = gpu.context().clone();
            unsafe { context.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) };
            let last = gpu.clone();
            drop(gpu);
            assert_eq!(
                unsafe { context.IAGetPrimitiveTopology() },
                D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST
            );
            std::thread::spawn(move || drop(last)).join().unwrap();
            assert_eq!(
                unsafe { context.IAGetPrimitiveTopology() },
                D3D_PRIMITIVE_TOPOLOGY_UNDEFINED
            );
        }
        Ok(())
    }

    #[test]
    fn desktop_devices_isolate_adapters_backends_and_requests() {
        let dxgi = CaptureBackendKind::DxgiDuplication;
        let wgc = CaptureBackendKind::WindowsGraphicsCapture;
        let devices = DesktopSnapshotDevices::default();
        let first = devices.slot(dxgi, 15);
        let same = std::thread::scope(|s| s.spawn(|| devices.slot(dxgi, 15)).join().unwrap());
        assert!(Arc::ptr_eq(&first, &same));
        assert!(!Arc::ptr_eq(&first, &devices.slot(dxgi, 16)));
        assert!(!Arc::ptr_eq(&first, &devices.slot(wgc, 15)));
        assert!(!Arc::ptr_eq(
            &first,
            &DesktopSnapshotDevices::default().slot(dxgi, 15)
        ));
        drop(devices);
        assert_eq!(Arc::strong_count(&first), 2);
    }
}
