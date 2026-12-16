use crate::backend::CaptureBackendKind;
use crate::first_frame::Acquisition;
use anyhow::Context;
use snow_d3d11::SharedDevice;
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};
use windows::Win32::Foundation::HMODULE;
use windows::Win32::Graphics::Direct3D::{
    D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_UNKNOWN, D3D_FEATURE_LEVEL_11_0,
};
use windows::Win32::Graphics::Direct3D11::{
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, D3D11_CREATE_DEVICE_SINGLETHREADED, D3D11_SDK_VERSION,
    D3D11CreateDevice, ID3D11Device, ID3D11DeviceContext, ID3D11Resource, ID3D11Texture2D,
};
use windows::Win32::Graphics::Dxgi::IDXGIAdapter;
use windows::core::Interface;

use crate::error::{CaptureError, CaptureResult};

type DeviceSlot = Arc<OnceLock<Option<SharedDevice>>>;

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
    ) -> Option<SharedDevice> {
        // Initialize outside the table lock. Different adapters can start
        // concurrently. Fall back to an independent device on older drivers.
        self.slot(backend, luid)
            .get_or_init(|| SharedDevice::create_compute(adapter).ok())
            .clone()
    }
}

/// Keep the immediate context and its synchronization policy with the device.
#[derive(Clone)]
pub(super) enum CaptureDevice {
    Private(ID3D11Device, ID3D11DeviceContext),
    Shared(SharedDevice),
}

impl CaptureDevice {
    pub(super) fn open(
        acquisition: &Acquisition,
        backend: CaptureBackendKind,
        luid: u64,
        adapter: &IDXGIAdapter,
    ) -> CaptureResult<Self> {
        let private = || {
            let single_threaded = backend == CaptureBackendKind::DxgiDuplication;
            let (device, context) = create_d3d11_device_for_adapter(adapter, single_threaded)?;
            Ok(Self::Private(device, context))
        };
        let Some(desktop) = acquisition.desktop_context() else {
            return acquisition.blocking_call(private);
        };
        open_with_fallback(
            acquisition,
            || {
                desktop
                    .devices
                    .open(backend, luid, adapter)
                    .map(Self::Shared)
            },
            private,
        )
    }

    pub(super) fn device(&self) -> &ID3D11Device {
        match self {
            Self::Private(device, _) => device,
            Self::Shared(shared) => shared.device(),
        }
    }

    pub(super) fn context(&self) -> &ID3D11DeviceContext {
        match self {
            Self::Private(_, context) => context,
            Self::Shared(shared) => shared.context(),
        }
    }

    pub(super) fn shared(&self) -> Option<&SharedDevice> {
        match self {
            Self::Private(..) => None,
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

/// Create a D3D11 device on the given adapter.
///
/// When `single_threaded` is true the device is created with
/// `D3D11_CREATE_DEVICE_SINGLETHREADED`, which removes internal driver
/// locking overhead.  This is safe for backends that only access the
/// device from a single thread (e.g. DXGI duplication), but must NOT
/// be used for WGC whose `CreateFreeThreaded` frame pool accesses the
/// device from multiple threads.
pub(crate) fn create_d3d11_device_for_adapter(
    adapter: &IDXGIAdapter,
    single_threaded: bool,
) -> CaptureResult<(ID3D11Device, ID3D11DeviceContext)> {
    create_d3d11_device(Some(adapter), single_threaded)
}

/// Create a D3D11 device on the default hardware adapter.
pub(crate) fn create_d3d11_device_default(
    single_threaded: bool,
) -> CaptureResult<(ID3D11Device, ID3D11DeviceContext)> {
    create_d3d11_device(None, single_threaded)
}

fn create_d3d11_device(
    adapter: Option<&IDXGIAdapter>,
    single_threaded: bool,
) -> CaptureResult<(ID3D11Device, ID3D11DeviceContext)> {
    let mut device: Option<ID3D11Device> = None;
    let mut context: Option<ID3D11DeviceContext> = None;
    let feature_levels = [D3D_FEATURE_LEVEL_11_0];

    let mut flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if single_threaded {
        flags |= D3D11_CREATE_DEVICE_SINGLETHREADED;
    }

    unsafe {
        D3D11CreateDevice(
            adapter,
            if adapter.is_some() {
                D3D_DRIVER_TYPE_UNKNOWN
            } else {
                D3D_DRIVER_TYPE_HARDWARE
            },
            HMODULE::default(),
            flags,
            Some(&feature_levels),
            D3D11_SDK_VERSION,
            Some(&mut device),
            None,
            Some(&mut context),
        )
    }
    .context("D3D11CreateDevice failed")
    .map_err(CaptureError::platform)?;

    let device = device
        .context("D3D11CreateDevice did not return a device")
        .map_err(CaptureError::platform)?;
    let context = context
        .context("D3D11CreateDevice did not return a device context")
        .map_err(CaptureError::platform)?;
    Ok((device, context))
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

    #[test]
    fn shared_device_failure_obeys_the_original_deadline_and_cancellation() {
        use crate::error::FirstFrameTimeoutKind;
        use crate::first_frame::FirstFrameDeadline;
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
        use crate::first_frame::FirstFrameDeadline;
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory4};

        let desktop = Arc::new(DesktopSnapshotContext::default());
        let gate = std::sync::Barrier::new(2);
        let open = || -> anyhow::Result<SharedDevice> {
            gate.wait();
            let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
            let adapter: IDXGIAdapter = unsafe { factory.EnumWarpAdapter()? };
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
