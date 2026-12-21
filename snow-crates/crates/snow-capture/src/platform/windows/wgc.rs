use std::ffi::c_void;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use anyhow::Context;
use crossbeam_channel::{Receiver, Sender};
use snow_core::timestamp::TickFormat;
use windows::Foundation::TypedEventHandler;
use windows::Graphics::Capture::{
    Direct3D11CaptureFramePool, GraphicsCaptureDirtyRegionMode, GraphicsCaptureItem,
    GraphicsCaptureSession,
};
use windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
use windows::Graphics::DirectX::DirectXPixelFormat;
use windows::Graphics::SizeInt32;
use windows::Win32::Foundation::HWND;
use windows::Win32::Graphics::Direct3D11::{D3D11_TEXTURE2D_DESC, ID3D11Device, ID3D11Texture2D};
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
};
use windows::Win32::Graphics::Dxgi::{
    DXGI_ERROR_ACCESS_LOST, DXGI_ERROR_DEVICE_HUNG, DXGI_ERROR_DEVICE_REMOVED,
    DXGI_ERROR_DEVICE_RESET, DXGI_ERROR_DRIVER_INTERNAL_ERROR, IDXGIAdapter, IDXGIDevice,
};
use windows::Win32::Graphics::Gdi::HMONITOR;
use windows::Win32::System::WinRT::Direct3D11::{
    CreateDirect3D11DeviceFromDXGIDevice, IDirect3DDxgiInterfaceAccess,
};
use windows::Win32::System::WinRT::Graphics::Capture::IGraphicsCaptureItemInterop;
use windows::core::{IInspectable, Interface};

use crate::backend::{
    CaptureBackendKind, CaptureBlitRegion, CaptureMode, CaptureSampleMetadata, WgcUpdateMode,
};
use crate::convert::HdrFrameContext;
use crate::error::{CaptureError, CaptureResult};
use crate::first_frame::Acquisition;
use crate::frame::{CapturePixelFormat, Frame};
use crate::monitor::MonitorId;
use crate::snapshot_diagnostics::{self as diagnostics, FailureContext, Stage};
use crate::timing::stage_mark;
#[cfg(feature = "stage-timing")]
use crate::timing::{
    StageScope, attach_stage_timings, qpc_ticks_to_duration, stage_record, stage_recording,
};
use crate::window::WindowId;

use super::com::CoInitGuard;
use super::d3d11;
use super::gpu_tonemap::{GpuF16Converter, GpuTonemapper};
use super::monitor::{HdrMonitorMetadata, MonitorResolver, hdr_to_sdr_params};

pub(super) mod interop;
mod readback;
mod transport;
mod update;

use readback::{DeliveredGeneration, ReadbackPipeline, ReadbackTarget};
use transport::{DrainPolicy, FrameBatch, FramePacket, FrameTransport};
use update::{ApplyOutcome, CanonicalFrameMetadata, CanonicalSurface};

const WGC_FRAME_TIMEOUT: Duration = Duration::from_millis(250);
const WGC_SNAPSHOT_FRESH_WAIT: Duration = Duration::from_millis(2);
const WGC_CONTINUOUS_FRESH_WAIT: Duration = Duration::from_millis(1);
const WGC_WORKER_START_TIMEOUT: Duration = Duration::from_secs(10);
const WGC_SNAPSHOT_WORKER_START_TIMEOUT: Duration = Duration::from_millis(250);
const WGC_FRAME_POOL_BUFFERS: i32 = 3;
const DIRECT_SNAPSHOT_HDR_REGION_MAX_PIXELS: u64 = 1_048_576;
const WGC_ORDERED_QUEUE_CAPACITY: usize = 32;
const WGC_COMMAND_CAPACITY: usize = 8;
const WGC_ORDERED_FAULT_LIMIT: u8 = 3;

/// Record the age of the OS-delivered frame relative to now, derived from
/// the WGC system-relative timestamp (100 ns units since boot, the same
/// clock base as QPC on current Windows releases).
#[cfg(feature = "stage-timing")]
fn record_wgc_frame_age(system_relative_time_hns: i64) {
    if !stage_recording() || system_relative_time_hns <= 0 {
        return;
    }
    let Some(now_qpc) = crate::frame::query_qpc_now() else {
        return;
    };
    let Some(now_since_boot) = qpc_ticks_to_duration(now_qpc) else {
        return;
    };
    let frame_since_boot = Duration::from_nanos(system_relative_time_hns as u64 * 100);
    stage_record(
        "wgc.frame_age",
        now_since_boot.saturating_sub(frame_since_boot),
    );
}

fn is_device_lost_hresult(code: windows::core::HRESULT) -> bool {
    matches!(
        code,
        DXGI_ERROR_ACCESS_LOST
            | DXGI_ERROR_DEVICE_HUNG
            | DXGI_ERROR_DEVICE_REMOVED
            | DXGI_ERROR_DEVICE_RESET
            | DXGI_ERROR_DRIVER_INTERNAL_ERROR
    )
}

fn normalize_device_error(device: &ID3D11Device, error: CaptureError) -> CaptureError {
    if matches!(error, CaptureError::AccessLost | CaptureError::Canceled)
        || error.first_frame_timeout_kind().is_some()
    {
        return error;
    }
    match unsafe { device.GetDeviceRemovedReason() } {
        Ok(()) => error,
        Err(removed) => {
            let code = diagnostics::native_hresult(&error)
                .map(windows::core::HRESULT)
                .unwrap_or_else(|| removed.code());
            diagnostics::note_hresult(code);
            CaptureError::AccessLost
        }
    }
}

pub(super) fn map_platform_error(error: windows::core::Error, context: &str) -> CaptureError {
    if is_device_lost_hresult(error.code()) {
        diagnostics::note_hresult(error.code());
        return CaptureError::AccessLost;
    }
    CaptureError::platform(anyhow::Error::from(error).context(context.to_owned()))
}

fn create_winrt_device(device: &ID3D11Device) -> CaptureResult<IDirect3DDevice> {
    let dxgi_device: IDXGIDevice = device
        .cast()
        .context("failed to cast ID3D11Device to IDXGIDevice")
        .map_err(CaptureError::platform)?;
    let inspectable = unsafe { CreateDirect3D11DeviceFromDXGIDevice(&dxgi_device) }
        .context("CreateDirect3D11DeviceFromDXGIDevice failed")
        .map_err(CaptureError::platform)?;
    inspectable
        .cast()
        .context("failed to cast IInspectable to IDirect3DDevice")
        .map_err(CaptureError::platform)
}

fn create_monitor_capture_item(monitor: HMONITOR) -> CaptureResult<GraphicsCaptureItem> {
    let interop = windows::core::factory::<GraphicsCaptureItem, IGraphicsCaptureItemInterop>()
        .context("failed to get IGraphicsCaptureItemInterop factory")
        .map_err(CaptureError::platform)?;
    interop::create_for_monitor(&interop, monitor).map_err(|error| {
        map_platform_error(
            error,
            "IGraphicsCaptureItemInterop::CreateForMonitor failed",
        )
    })
}

fn create_window_capture_item(window: HWND) -> CaptureResult<GraphicsCaptureItem> {
    let interop = windows::core::factory::<GraphicsCaptureItem, IGraphicsCaptureItemInterop>()
        .context("failed to get IGraphicsCaptureItemInterop factory")
        .map_err(CaptureError::platform)?;
    interop::create_for_window(&interop, window).map_err(|error| {
        map_platform_error(error, "IGraphicsCaptureItemInterop::CreateForWindow failed")
    })
}

pub(crate) fn validate_support() -> CaptureResult<()> {
    let _com = CoInitGuard::init_multithreaded().map_err(CaptureError::platform)?;
    super::com::ensure_process_mta_usage().map_err(CaptureError::platform)?;
    let supported = GraphicsCaptureSession::IsSupported()
        .context("GraphicsCaptureSession::IsSupported failed")
        .map_err(CaptureError::platform)?;
    if supported {
        Ok(())
    } else {
        Err(CaptureError::BackendUnavailable(
            "Windows Graphics Capture is not supported on this system".into(),
        ))
    }
}

#[derive(Clone, Copy)]
enum WorkerTarget {
    Monitor {
        adapter_luid: u64,
        monitor: usize,
        hdr_metadata: HdrMonitorMetadata,
    },
    Window {
        hwnd: usize,
        hdr_metadata: HdrMonitorMetadata,
    },
}

mod gpu;
pub(crate) use gpu::GpuWgcCapturer;

impl WorkerTarget {
    fn hdr_to_sdr(self) -> Option<HdrFrameContext> {
        match self {
            Self::Monitor { hdr_metadata, .. } | Self::Window { hdr_metadata, .. } => {
                hdr_to_sdr_params(hdr_metadata)
            }
        }
    }

    fn refresh_window_hdr(&mut self, resolve: impl FnOnce(usize) -> HdrMonitorMetadata) {
        if let Self::Window { hwnd, hdr_metadata } = self {
            *hdr_metadata = resolve(*hwnd);
        }
    }
}

type WorkerResult<T> = (CaptureResult<T>, Option<FailureContext>);

enum WorkerCommand {
    CaptureFull {
        frame: Frame,
        destination_has_history: bool,
        response: Sender<WorkerResult<Frame>>,
    },
    CaptureRegion {
        blit: CaptureBlitRegion,
        frame: Frame,
        destination_has_history: bool,
        response: Sender<(Frame, WorkerResult<CaptureSampleMetadata>)>,
    },
    SetCaptureMode {
        mode: CaptureMode,
        response: Sender<CaptureResult<()>>,
    },
    SetGpuHdrConversion {
        enabled: bool,
        response: Sender<CaptureResult<()>>,
    },
    SetHdrTonemapLut {
        enabled: bool,
        response: Sender<CaptureResult<()>>,
    },
    SetUpdateMode {
        mode: WgcUpdateMode,
        response: Sender<WorkerResult<()>>,
    },
    SetOutputPixelFormat {
        format: CapturePixelFormat,
        response: Sender<CaptureResult<()>>,
    },
    #[cfg(feature = "stage-timing")]
    SetRecordStageTimings {
        enabled: bool,
        response: Sender<CaptureResult<()>>,
    },
    Shutdown,
}

struct WindowsGraphicsCaptureCapturer {
    acquisition: Acquisition,
    commands: Sender<(Acquisition, WorkerCommand)>,
    join: Option<JoinHandle<()>>,
    snapshot: Option<SnapshotResources>,
}

impl WindowsGraphicsCaptureCapturer {
    fn spawn(
        target: WorkerTarget,
        snapshot: Option<SnapshotResources>,
        update_mode: WgcUpdateMode,
        pool_buffers: i32,
        startup_timeout: Duration,
        acquisition: Acquisition,
    ) -> CaptureResult<Self> {
        let (command_tx, command_rx) = crossbeam_channel::bounded(WGC_COMMAND_CAPACITY);
        let (startup_tx, startup_rx) = crossbeam_channel::bounded(1);
        let admission = snow_core::raster_admission::current();
        let report_attempt = diagnostics::is_active();
        let startup = acquisition.clone();
        let device = match &snapshot {
            Some(resources) => WorkerDevice::Snapshot(resources.clone()),
            None => WorkerDevice::New,
        };
        let join = thread::Builder::new()
            .name("snow-wgc".into())
            .spawn(move || {
                snow_core::raster_admission::with_policy(admission, || {
                    let (worker, failure) = diagnostics::with_failure_context(
                        report_attempt,
                        Stage::Initialization,
                        || {
                            startup.check()?;
                            let worker = WgcWorker::new_with_device(
                                target,
                                device,
                                update_mode,
                                pool_buffers,
                                &startup,
                            )?;
                            startup.check()?;
                            Ok(worker)
                        },
                    );
                    match worker {
                        Ok(mut worker) => {
                            let _ = startup_tx.send((Ok(()), None));
                            worker.run(command_rx);
                        }
                        Err(error) => {
                            let _ = startup_tx.send((Err(error), failure));
                        }
                    }
                })
            })
            .context("failed to spawn WGC worker thread")
            .map_err(CaptureError::platform)?;

        match acquisition.wait_for(&startup_rx, acquisition.initial_wait(startup_timeout)) {
            Ok((Ok(()), _)) => Ok(Self {
                acquisition,
                commands: command_tx,
                join: Some(join),
                snapshot,
            }),
            Ok((Err(error), failure)) => {
                let _ = join.join();
                diagnostics::restore_failure_context((Err(error), failure))
            }
            Err(error) => {
                drop(command_tx);
                // A late startup may already have created a frame pool and
                // GraphicsCaptureSession. Reap the worker synchronously so a
                // timeout can never return while that capture access is live.
                let _ = join.join();
                if let Ok((Err(error), failure)) = startup_rx.try_recv() {
                    return diagnostics::restore_failure_context((Err(error), failure));
                }
                Err(acquisition.after_error(error))
            }
        }
    }

    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        let (response_tx, response_rx) = crossbeam_channel::bounded(1);
        self.commands
            .send((
                self.acquisition.clone(),
                WorkerCommand::CaptureFull {
                    frame: reuse.unwrap_or_else(Frame::empty),
                    destination_has_history,
                    response: response_tx,
                },
            ))
            .map_err(|_| CaptureError::WorkerDead)?;
        diagnostics::restore_failure_context(
            response_rx.recv().map_err(|_| CaptureError::WorkerDead)?,
        )
    }

    fn capture_region_into(
        &mut self,
        blit: CaptureBlitRegion,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<CaptureSampleMetadata> {
        let frame = std::mem::replace(destination, Frame::empty());
        let (response_tx, response_rx) = crossbeam_channel::bounded(1);
        let command = WorkerCommand::CaptureRegion {
            blit,
            frame,
            destination_has_history,
            response: response_tx,
        };
        if let Err(error) = self.commands.send((self.acquisition.clone(), command)) {
            if let WorkerCommand::CaptureRegion { frame, .. } = error.0.1 {
                *destination = frame;
            }
            return Err(CaptureError::WorkerDead);
        }
        let (frame, result) = response_rx.recv().map_err(|_| CaptureError::WorkerDead)?;
        *destination = frame;
        diagnostics::restore_failure_context(result)
    }

    fn set_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        self.configure(|response| WorkerCommand::SetCaptureMode { mode, response })
    }

    fn set_gpu_hdr_conversion(&mut self, enabled: bool) -> CaptureResult<()> {
        self.configure(|response| WorkerCommand::SetGpuHdrConversion { enabled, response })
    }

    fn set_hdr_tonemap_lut(&mut self, enabled: bool) -> CaptureResult<()> {
        self.configure(|response| WorkerCommand::SetHdrTonemapLut { enabled, response })
    }

    fn set_wgc_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        let (response, reply) = crossbeam_channel::bounded(1);
        self.commands
            .send((
                self.acquisition.clone(),
                WorkerCommand::SetUpdateMode { mode, response },
            ))
            .map_err(|_| CaptureError::WorkerDead)?;
        diagnostics::restore_failure_context(reply.recv().map_err(|_| CaptureError::WorkerDead)?)
    }

    fn set_output_pixel_format(&mut self, format: CapturePixelFormat) -> CaptureResult<()> {
        self.configure(|response| WorkerCommand::SetOutputPixelFormat { format, response })
    }

    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, enabled: bool) -> CaptureResult<()> {
        self.configure(|response| WorkerCommand::SetRecordStageTimings { enabled, response })
    }

    fn configure(
        &self,
        command: impl FnOnce(Sender<CaptureResult<()>>) -> WorkerCommand,
    ) -> CaptureResult<()> {
        let (response_tx, response_rx) = crossbeam_channel::bounded(1);
        self.commands
            .send((self.acquisition.clone(), command(response_tx)))
            .map_err(|_| CaptureError::WorkerDead)?;
        response_rx.recv().map_err(|_| CaptureError::WorkerDead)?
    }
}

// Only a committed one-shot request can reach this point. The item and device
// are independent until the frame pool is created. Join even on failure so
// cancellation, topology changes and shutdown never leave a late device behind.
fn open_snapshot_pair<I, D: Send>(
    open_item: impl FnOnce() -> CaptureResult<I>,
    open_device: impl Fn() -> CaptureResult<D> + Sync,
) -> CaptureResult<(I, D)> {
    let report = diagnostics::is_active();
    thread::scope(|scope| {
        let Ok(worker) = thread::Builder::new()
            .name("snow-wgc-device".into())
            .spawn_scoped(scope, || {
                diagnostics::with_failure_context(report, Stage::Initialization, &open_device)
            })
        else {
            // A thread is optional. The same request can still open sequentially.
            return Ok((open_item()?, open_device()?));
        };
        let item = open_item();
        let device = worker
            .join()
            .unwrap_or((Err(CaptureError::WorkerDead), None));
        // Keep the item's diagnostics on ties. A lost adapter must stop backend
        // fallback even if opening the item also failed with a platform error.
        match (item, device) {
            (Err(item), (Err(device), failure))
                if item.allows_backend_fallback() && !device.allows_backend_fallback() =>
            {
                diagnostics::restore_failure_context((Err(device), failure))
            }
            (item, device) => Ok((item?, diagnostics::restore_failure_context(device)?)),
        }
    })
}

fn open_snapshot_device<A, D>(
    acquisition: &Acquisition,
    resolve_adapter: impl FnOnce() -> CaptureResult<A>,
    create_device: impl FnOnce(&A) -> CaptureResult<D>,
) -> CaptureResult<D> {
    let adapter = acquisition.blocking_call(resolve_adapter)?;
    create_device(&adapter)
}

fn open_snapshot_item(
    acquisition: &Acquisition,
    create: impl FnOnce() -> CaptureResult<GraphicsCaptureItem>,
    watch: impl FnOnce(&GraphicsCaptureItem) -> windows::core::Result<SnapshotMonitorItem>,
) -> CaptureResult<(GraphicsCaptureItem, Option<SnapshotMonitorItem>)> {
    let item = acquisition.blocking_call(create)?;
    // Watch while the device opens. A subscription error only disables reuse.
    // Cancellation and deadline errors must still end the request.
    let watched = acquisition.blocking_call(|| Ok(watch(&item).ok()))?;
    Ok((item, watched))
}

// A successful registration must also be revoked if startup times out or
// the monitor disappears before the worker takes ownership.
struct ClosedSubscription {
    item: GraphicsCaptureItem,
    token: i64,
}

impl ClosedSubscription {
    fn new(
        item: &GraphicsCaptureItem,
        handler: TypedEventHandler<GraphicsCaptureItem, IInspectable>,
    ) -> windows::core::Result<Self> {
        let token = item.Closed(&handler)?;
        Ok(Self {
            item: item.clone(),
            token,
        })
    }
}

impl Drop for ClosedSubscription {
    fn drop(&mut self) {
        let _com = CoInitGuard::init_multithreaded().ok();
        let _ = self.item.RemoveClosed(self.token);
    }
}

// Recreating the last GraphicsCaptureItem on every shot can leave an ALPC
// port behind each time. Keep one passive target per prepared monitor. The
// automatic backend discards the whole candidate on failure or display change.
// The idle handler must never retain a worker, transport or frame pool.
struct SnapshotMonitorItem {
    subscription: ClosedSubscription,
    closed: Arc<AtomicBool>,
}

impl SnapshotMonitorItem {
    fn watch(item: &GraphicsCaptureItem) -> windows::core::Result<Self> {
        let closed = Arc::new(AtomicBool::new(false));
        let signal = closed.clone();
        let subscription = ClosedSubscription::new(
            item,
            TypedEventHandler::new(move |_, _| {
                signal.store(true, Ordering::Release);
                Ok(())
            }),
        )?;
        Ok(Self {
            subscription,
            closed,
        })
    }

    fn reusable(&self) -> Option<GraphicsCaptureItem> {
        (!self.closed.load(Ordering::Acquire)).then(|| self.subscription.item.clone())
    }
}

fn check_snapshot_open(closed: Option<&AtomicBool>) -> CaptureResult<()> {
    if closed.is_some_and(|signal| signal.load(Ordering::Acquire)) {
        return Err(CaptureError::MonitorLost);
    }
    Ok(())
}

// Only passive handles can outlive the capture thread. No pool, session,
// borrowed surface or frame callback is shared with the delivery path.
#[derive(Clone)]
struct SnapshotResources {
    item: GraphicsCaptureItem,
    closed: Option<Arc<AtomicBool>>,
    gpu: d3d11::CaptureDevice,
}

/// Holds only inactive native handles until the monitor worker sends the frame.
/// Drop on the requesting thread immediately after delivery.
#[derive(Default)]
pub struct SnapshotCleanup {
    resources: Option<SnapshotResources>,
}

impl Drop for SnapshotCleanup {
    fn drop(&mut self) {
        if let Some(resources) = self.resources.take() {
            let _com = CoInitGuard::init_multithreaded().ok();
            drop(resources);
        }
    }
}

struct PreparedWgcCapturer {
    acquisition: Acquisition,
    target: WorkerTarget,
    active: Option<WindowsGraphicsCaptureCapturer>,
    snapshot_item: Option<SnapshotMonitorItem>,
    capture_mode: CaptureMode,
    gpu_hdr_conversion_enabled: bool,
    hdr_tonemap_lut_enabled: bool,
    update_mode: WgcUpdateMode,
    output_pixel_format: CapturePixelFormat,
    #[cfg(feature = "stage-timing")]
    record_stage_timings: bool,
}

impl PreparedWgcCapturer {
    fn set_acquisition(&mut self, acquisition: Acquisition) {
        if let Some(active) = &mut self.active {
            active.acquisition = acquisition.clone();
        }
        self.acquisition = acquisition;
    }

    fn new(target: WorkerTarget) -> Self {
        Self {
            target,
            acquisition: Acquisition::default(),
            active: None,
            snapshot_item: None,
            capture_mode: CaptureMode::Snapshot,
            gpu_hdr_conversion_enabled: true,
            hdr_tonemap_lut_enabled: true,
            update_mode: WgcUpdateMode::Auto,
            output_pixel_format: CapturePixelFormat::Rgba8,
            #[cfg(feature = "stage-timing")]
            record_stage_timings: false,
        }
    }

    fn snapshot_monitor(&self, readback: ReadbackTarget) -> Option<(usize, u64)> {
        match self.target {
            WorkerTarget::Monitor {
                monitor,
                adapter_luid,
                ..
            } if readback == ReadbackTarget::Full
                && self.capture_mode == CaptureMode::Snapshot
                && self.acquisition.is_one_shot()
                && self.update_mode != WgcUpdateMode::OrderedIncremental
                && (self.target.hdr_to_sdr().is_some()
                    || self.acquisition.is_desktop_snapshot()) =>
            {
                Some((monitor, adapter_luid))
            }
            _ => None,
        }
    }

    fn open_snapshot(
        &mut self,
        readback: ReadbackTarget,
        create_item: impl FnOnce(HMONITOR) -> CaptureResult<GraphicsCaptureItem>,
        resolve_adapter: impl Fn(u64) -> CaptureResult<IDXGIAdapter> + Sync,
    ) -> CaptureResult<Option<SnapshotResources>> {
        let Some((monitor, adapter_luid)) = self.snapshot_monitor(readback) else {
            return Ok(None);
        };
        let _com = CoInitGuard::init_multithreaded().map_err(CaptureError::platform)?;
        let acquisition = &self.acquisition;
        let open_device = || {
            open_snapshot_device(
                acquisition,
                || resolve_adapter(adapter_luid),
                |adapter| {
                    d3d11::CaptureDevice::open(
                        acquisition,
                        CaptureBackendKind::WindowsGraphicsCapture,
                        adapter_luid,
                        adapter,
                    )
                },
            )
        };
        let cached = self
            .snapshot_item
            .as_ref()
            .and_then(SnapshotMonitorItem::reusable);
        let (item, gpu) = if let Some(item) = cached {
            (item, open_device()?)
        } else {
            let ((item, watched), gpu) = open_snapshot_pair(
                || {
                    open_snapshot_item(
                        acquisition,
                        || create_item(HMONITOR(monitor as *mut c_void)),
                        SnapshotMonitorItem::watch,
                    )
                },
                open_device,
            )?;
            self.snapshot_item = watched;
            (item, gpu)
        };
        let closed = self
            .snapshot_item
            .as_ref()
            .map(|watch| watch.closed.clone());
        check_snapshot_open(closed.as_deref())?;
        Ok(Some(SnapshotResources { item, closed, gpu }))
    }

    fn ensure_active(
        &mut self,
        readback: ReadbackTarget,
    ) -> CaptureResult<&mut WindowsGraphicsCaptureCapturer> {
        self.acquisition.check()?;
        if self.active.is_none() {
            diagnostics::set_stage(Stage::Initialization);
            let startup_timeout = if self.capture_mode == CaptureMode::Snapshot {
                WGC_SNAPSHOT_WORKER_START_TIMEOUT
            } else {
                WGC_WORKER_START_TIMEOUT
            };
            let snapshot = self.open_snapshot(
                readback,
                create_monitor_capture_item,
                super::monitor::resolve_adapter_by_luid,
            )?;
            self.acquisition.check()?;
            let mut active = WindowsGraphicsCaptureCapturer::spawn(
                self.target,
                snapshot,
                self.update_mode,
                frame_pool_buffers(
                    self.target,
                    self.capture_mode,
                    self.update_mode,
                    &self.acquisition,
                ),
                startup_timeout,
                self.acquisition.clone(),
            )?;
            active.set_gpu_hdr_conversion(self.gpu_hdr_conversion_enabled)?;
            active.set_hdr_tonemap_lut(self.hdr_tonemap_lut_enabled)?;
            active.set_capture_mode(self.capture_mode)?;
            active.set_output_pixel_format(self.output_pixel_format)?;
            #[cfg(feature = "stage-timing")]
            active.set_record_stage_timings(self.record_stage_timings)?;
            self.active = Some(active);
        }
        self.active.as_mut().ok_or(CaptureError::WorkerDead)
    }

    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        let active = self.ensure_active(ReadbackTarget::Full)?;
        diagnostics::set_stage(Stage::FirstFrame);
        active.capture_with_history_hint(reuse, destination_has_history)
    }

    fn capture_region_into(
        &mut self,
        blit: CaptureBlitRegion,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<CaptureSampleMetadata> {
        let active = self.ensure_active(ReadbackTarget::Region(blit))?;
        diagnostics::set_stage(Stage::FirstFrame);
        active.capture_region_into(blit, destination, destination_has_history)
    }

    fn set_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        self.capture_mode = mode;
        if let Some(active) = self.active.as_mut() {
            active.set_capture_mode(mode)?;
        }
        Ok(())
    }

    fn set_output_pixel_format(&mut self, format: CapturePixelFormat) -> CaptureResult<()> {
        self.output_pixel_format = format;
        if let Some(active) = self.active.as_mut() {
            active.set_output_pixel_format(format)?;
        }
        Ok(())
    }

    fn set_gpu_hdr_conversion(&mut self, enabled: bool) -> CaptureResult<()> {
        self.gpu_hdr_conversion_enabled = enabled;
        if let Some(active) = self.active.as_mut() {
            active.set_gpu_hdr_conversion(enabled)?;
        }
        Ok(())
    }

    fn set_hdr_tonemap_lut(&mut self, enabled: bool) -> CaptureResult<()> {
        self.hdr_tonemap_lut_enabled = enabled;
        if let Some(active) = self.active.as_mut() {
            active.set_hdr_tonemap_lut(enabled)?;
        }
        Ok(())
    }

    fn set_wgc_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        self.update_mode = mode;
        if let Some(active) = self.active.as_mut() {
            active.set_wgc_update_mode(mode)?;
        }
        Ok(())
    }

    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, enabled: bool) -> CaptureResult<()> {
        self.record_stage_timings = enabled;
        if let Some(active) = self.active.as_mut() {
            active.set_record_stage_timings(enabled)?;
        }
        Ok(())
    }

    fn release_capture_access(&mut self) {
        self.active = None;
        self.snapshot_item = None;
    }

    fn capture_access_active(&self) -> bool {
        self.active.is_some()
    }
}

fn frame_pool_buffers(
    target: WorkerTarget,
    mode: CaptureMode,
    update_mode: WgcUpdateMode,
    source: &Acquisition,
) -> i32 {
    // One complete frame is enough for a one-shot monitor or monitor crop.
    // Windows and reusable captures keep room for incoming frames.
    if matches!(target, WorkerTarget::Monitor { .. })
        && mode == CaptureMode::Snapshot
        && update_mode != WgcUpdateMode::OrderedIncremental
        && source.is_one_shot()
    {
        1
    } else {
        WGC_FRAME_POOL_BUFFERS
    }
}

impl Drop for WindowsGraphicsCaptureCapturer {
    fn drop(&mut self) {
        let _ = self
            .commands
            .send((Acquisition::default(), WorkerCommand::Shutdown));
        if let Some(join) = self.join.take() {
            let _ = join.join();
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SourcePhase {
    Complete,
    BaselineForOrdered,
    Ordered,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum OrderedFault {
    UnsupportedContract,
    Continuity,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct OrderedHealth {
    faults: u8,
    disabled: bool,
}

impl OrderedHealth {
    fn reset(&mut self) {
        *self = Self::default();
    }

    fn enabled_for(self, mode: WgcUpdateMode) -> bool {
        mode == WgcUpdateMode::OrderedIncremental && !self.disabled
    }

    fn record_fault(&mut self, fault: OrderedFault) {
        match fault {
            OrderedFault::UnsupportedContract => self.disabled = true,
            OrderedFault::Continuity => {
                self.faults = self.faults.saturating_add(1);
                if self.faults >= WGC_ORDERED_FAULT_LIMIT {
                    self.disabled = true;
                }
            }
        }
    }
}

impl SourcePhase {
    fn from_complete(ordered: bool) -> Self {
        if ordered {
            Self::BaselineForOrdered
        } else {
            Self::Complete
        }
    }

    fn drain_policy(self) -> DrainPolicy {
        match self {
            Self::Ordered => DrainPolicy::Ordered,
            Self::Complete | Self::BaselineForOrdered => DrainPolicy::CompleteLatest,
        }
    }

    fn drain_for_pump<T>(
        self,
        transport: &FrameTransport<T>,
        capture_mode: CaptureMode,
        borrowed: Option<&T>,
        pending_snapshot: &mut Option<T>,
        copies_complete: impl FnOnce() -> CaptureResult<bool>,
    ) -> CaptureResult<FrameBatch<T>> {
        // Leave newer packets queued while a timed-out copy still uses the
        // borrowed surface. A caller can retry reading that same generation.
        if capture_mode == CaptureMode::Continuous && borrowed.is_some() && !copies_complete()? {
            return transport.drain(DrainPolicy::StatusOnly);
        }

        let mut batch = transport.drain(self.drain_policy())?;
        if self == Self::Complete {
            let snapshot = pending_snapshot.take();
            if batch.frames.is_empty() {
                batch.frames.extend(snapshot);
            }
        }
        Ok(batch)
    }
}

struct WgcWorker {
    acquisition: Acquisition,
    winrt_device: IDirect3DDevice,
    closed_subscription: Option<ClosedSubscription>,
    frame_pool: Direct3D11CaptureFramePool,
    session: GraphicsCaptureSession,
    frame_arrived_token: i64,
    transport: FrameTransport,
    frame_notifications: Receiver<()>,
    pool_size: SizeInt32,
    pool_buffers: i32,
    pixel_format: DirectXPixelFormat,
    source_phase: SourcePhase,
    update_mode: WgcUpdateMode,
    ordered_health: OrderedHealth,
    dirty_regions_supported: bool,
    canonical: CanonicalSurface,
    readback: ReadbackPipeline,
    capture_mode: CaptureMode,
    output_pixel_format: CapturePixelFormat,
    hdr_to_sdr: Option<HdrFrameContext>,
    gpu_tonemapper: Option<GpuTonemapper>,
    gpu_f16_converter: Option<GpuF16Converter>,
    gpu_hdr_conversion_enabled: bool,
    hdr_tonemap_lut_enabled: bool,
    last_delivery: Option<DeliveredGeneration>,
    pending_complete_snapshot: Option<FramePacket>,
    // The frame pool owns the borrowed texture. Return this packet after
    // readback when replacing its source or recreating or closing the pool.
    borrowed_complete_frame: Option<FramePacket>,
    #[cfg(feature = "stage-timing")]
    record_stage_timings: bool,
    closed: bool,
    terminal_error: Option<(CaptureError, Option<FailureContext>)>,
    // Drop the pool, WinRT wrapper and all textures before the last device owner.
    gpu: d3d11::CaptureDevice,
    _com: CoInitGuard,
}

enum WorkerDevice<'a> {
    New,
    Shared(&'a snow_d3d11::SharedDevice),
    Snapshot(SnapshotResources),
}

impl WgcWorker {
    fn watch_closed(
        item: &GraphicsCaptureItem,
        transport: FrameTransport,
        snapshot_closed: Option<&AtomicBool>,
        acquisition: &Acquisition,
    ) -> CaptureResult<ClosedSubscription> {
        acquisition.blocking_call(|| {
            let subscription = ClosedSubscription::new(
                item,
                TypedEventHandler::new(move |_, _| {
                    transport.mark_closed();
                    Ok(())
                }),
            );
            // Check after subscribing so a close between device setup and
            // worker startup is observed even if the event isn't replayed.
            check_snapshot_open(snapshot_closed)?;
            subscription
                .context("GraphicsCaptureItem::Closed registration failed")
                .map_err(CaptureError::platform)
        })
    }

    fn new_with_device(
        target: WorkerTarget,
        source: WorkerDevice<'_>,
        update_mode: WgcUpdateMode,
        pool_buffers: i32,
        acquisition: &Acquisition,
    ) -> CaptureResult<Self> {
        let com = CoInitGuard::init_multithreaded().map_err(CaptureError::platform)?;
        let hdr_to_sdr = target.hdr_to_sdr();
        let (gpu, item, snapshot_closed) = match (target, source) {
            (WorkerTarget::Monitor { .. }, WorkerDevice::Snapshot(resources)) => {
                (resources.gpu, resources.item, resources.closed)
            }
            (
                WorkerTarget::Monitor {
                    adapter_luid,
                    monitor,
                    ..
                },
                source,
            ) => {
                let adapter = acquisition
                    .blocking_call(|| super::monitor::resolve_adapter_by_luid(adapter_luid))?;
                let gpu = if let WorkerDevice::Shared(shared) = source {
                    d3d11::CaptureDevice::borrowed(shared)
                } else {
                    acquisition.blocking_call(|| d3d11::CaptureDevice::private(Some(&adapter)))?
                };
                let monitor = HMONITOR(monitor as *mut c_void);
                let item = acquisition.blocking_call(|| create_monitor_capture_item(monitor))?;
                (gpu, item, None)
            }
            (WorkerTarget::Window { hwnd, .. }, _) => {
                let gpu = acquisition.blocking_call(|| d3d11::CaptureDevice::private(None))?;
                let hwnd = HWND(hwnd as *mut c_void);
                let item = acquisition.blocking_call(|| create_window_capture_item(hwnd))?;
                (gpu, item, None)
            }
        };
        let (notification_tx, notification_rx) = crossbeam_channel::bounded(1);
        let transport = FrameTransport::new(WGC_ORDERED_QUEUE_CAPACITY, notification_tx);
        let closed_subscription = Self::watch_closed(
            &item,
            transport.clone(),
            snapshot_closed.as_deref(),
            acquisition,
        )?;
        let winrt_device = create_winrt_device(gpu.device())?;
        let pool_size = item
            .Size()
            .context("GraphicsCaptureItem::Size failed")
            .map_err(CaptureError::platform)?;
        if pool_size.Width <= 0 || pool_size.Height <= 0 {
            return Err(CaptureError::InvalidTarget(
                "WGC capture item has empty dimensions".into(),
            ));
        }

        crate::admit_raster(pool_size.Width as u32, pool_size.Height as u32)?;
        let pixel_format = if hdr_to_sdr.is_some() {
            DirectXPixelFormat::R16G16B16A16Float
        } else {
            DirectXPixelFormat::B8G8R8A8UIntNormalized
        };
        let frame_pool = acquisition.blocking_call(|| {
            Direct3D11CaptureFramePool::CreateFreeThreaded(
                &winrt_device,
                pixel_format,
                pool_buffers,
                pool_size,
            )
            .context("Direct3D11CaptureFramePool::CreateFreeThreaded failed")
            .map_err(CaptureError::platform)
        })?;
        let session = acquisition.blocking_call(|| {
            frame_pool
                .CreateCaptureSession(&item)
                .context("Direct3D11CaptureFramePool::CreateCaptureSession failed")
                .map_err(CaptureError::platform)
        })?;
        let _ = session.SetIsCursorCaptureEnabled(false);
        let _ = session.SetIsBorderRequired(false);
        let dirty_regions_supported =
            match session.SetDirtyRegionMode(GraphicsCaptureDirtyRegionMode::ReportOnly) {
                Ok(()) => true,
                Err(error) if is_device_lost_hresult(error.code()) => {
                    diagnostics::note_hresult(error.code());
                    return Err(CaptureError::AccessLost);
                }
                Err(_) => false,
            };

        let transport_for_frames = transport.clone();
        let frame_arrived_token = frame_pool
            .FrameArrived(
                &TypedEventHandler::<Direct3D11CaptureFramePool, IInspectable>::new(
                    move |sender, _| {
                        if let Some(pool) = sender.as_ref() {
                            transport_for_frames.drain_frame_pool(pool);
                        }
                        Ok(())
                    },
                ),
            )
            .context("Direct3D11CaptureFramePool::FrameArrived registration failed")
            .map_err(CaptureError::platform)?;

        let ordered_health = OrderedHealth::default();
        let worker = Self {
            gpu,
            winrt_device,
            closed_subscription: Some(closed_subscription),
            frame_pool,
            session,
            frame_arrived_token,
            transport,
            frame_notifications: notification_rx,
            pool_size,
            pool_buffers,
            pixel_format,
            // The session starts in ReportOnly. Configure its baseline policy
            // before StartCapture can deliver frames to the transport.
            source_phase: SourcePhase::from_complete(
                dirty_regions_supported && ordered_health.enabled_for(update_mode),
            ),
            update_mode,
            ordered_health,
            dirty_regions_supported,
            canonical: CanonicalSurface::new(),
            readback: ReadbackPipeline::new(),
            acquisition: acquisition.clone(),
            capture_mode: CaptureMode::Snapshot,
            output_pixel_format: CapturePixelFormat::Rgba8,
            hdr_to_sdr,
            gpu_tonemapper: None,
            gpu_f16_converter: None,
            gpu_hdr_conversion_enabled: true,
            hdr_tonemap_lut_enabled: true,
            last_delivery: None,
            pending_complete_snapshot: None,
            borrowed_complete_frame: None,
            #[cfg(feature = "stage-timing")]
            record_stage_timings: false,
            closed: false,
            terminal_error: None,
            _com: com,
        };
        acquisition.blocking_call(|| {
            worker
                .session
                .StartCapture()
                .context("GraphicsCaptureSession::StartCapture failed")
                .map_err(CaptureError::platform)
        })?;
        Ok(worker)
    }

    fn run(&mut self, commands: Receiver<(Acquisition, WorkerCommand)>) {
        loop {
            crossbeam_channel::select! {
                recv(self.frame_notifications) -> _ => {
                    let (result, failure) = diagnostics::with_failure_context(
                            self.capture_mode == CaptureMode::Snapshot,
                            Stage::FirstFrame,
                            || {
                                self.acquisition.check()?;
                                let result = if self.capture_mode == CaptureMode::Snapshot
                                    && self.source_phase == SourcePhase::Complete
                                {
                                    self.coalesce_complete_snapshot()
                                } else {
                                    self.pump_frames()
                                };
                                result.map_err(|error| normalize_device_error(self.gpu.device(), error))
                            },
                        );
                    if let Err(error) = result && self.terminal_error.is_none() {
                        self.terminal_error = Some((error, failure));
                    }
                }
                recv(commands) -> command => {
                    let Ok((acquisition, command)) = command else {
                        break;
                    };
                    self.acquisition = acquisition;
                    if !self.handle_command(command) {
                        break;
                    }
                }
            }
        }
    }

    fn handle_command(&mut self, command: WorkerCommand) -> bool {
        match command {
            WorkerCommand::CaptureFull {
                frame,
                destination_has_history,
                response,
            } => {
                let result = self
                    .capture_command(|worker| worker.capture_full(frame, destination_has_history));
                self.acquisition = Acquisition::default();
                let _ = response.send(result);
            }
            WorkerCommand::CaptureRegion {
                blit,
                mut frame,
                destination_has_history,
                response,
            } => {
                let result = self.capture_command(|worker| {
                    worker.capture_region(blit, &mut frame, destination_has_history)
                });
                self.acquisition = Acquisition::default();
                let _ = response.send((frame, result));
            }
            WorkerCommand::SetCaptureMode { mode, response } => {
                let result = self.configure_capture_mode(mode);
                let _ = response
                    .send(result.map_err(|error| normalize_device_error(self.gpu.device(), error)));
            }
            WorkerCommand::SetGpuHdrConversion { enabled, response } => {
                if self.gpu_hdr_conversion_enabled != enabled {
                    self.gpu_hdr_conversion_enabled = enabled;
                    self.invalidate_delivery_pipeline();
                }
                let _ = response.send(Ok(()));
            }
            WorkerCommand::SetHdrTonemapLut { enabled, response } => {
                if self.hdr_tonemap_lut_enabled != enabled {
                    self.hdr_tonemap_lut_enabled = enabled;
                    if let Some(params) = self.hdr_to_sdr.as_mut() {
                        params.tonemap_use_lut = enabled;
                    }
                    self.invalidate_delivery_pipeline();
                }
                let _ = response.send(Ok(()));
            }
            WorkerCommand::SetUpdateMode { mode, response } => {
                let result = diagnostics::with_failure_context(
                    self.capture_mode == CaptureMode::Snapshot,
                    Stage::Initialization,
                    || {
                        self.acquisition.check()?;
                        self.configure_update_mode(mode)
                            .map_err(|error| normalize_device_error(self.gpu.device(), error))
                    },
                );
                let _ = response.send(result);
            }
            WorkerCommand::SetOutputPixelFormat { format, response } => {
                self.output_pixel_format = format;
                self.readback.set_output_pixel_format(format);
                let _ = response.send(Ok(()));
            }
            #[cfg(feature = "stage-timing")]
            WorkerCommand::SetRecordStageTimings { enabled, response } => {
                self.record_stage_timings = enabled;
                let _ = response.send(Ok(()));
            }
            WorkerCommand::Shutdown => return false,
        }
        true
    }

    fn capture_command<T>(
        &mut self,
        capture: impl FnOnce(&mut Self) -> CaptureResult<T>,
    ) -> WorkerResult<T> {
        diagnostics::with_failure_context(
            self.capture_mode == CaptureMode::Snapshot,
            Stage::FirstFrame,
            || {
                let result = match self.terminal_error.clone() {
                    Some((error, failure)) => {
                        diagnostics::restore_failure_context((Err(error), failure))
                    }
                    None => self.acquisition.check().and_then(|()| capture(self)),
                };
                let result = finish_borrowed_capture(self.capture_mode, result, |failed| {
                    if self.borrowed_complete_frame.is_some() {
                        if failed {
                            self.flush_context();
                        }
                        self.invalidate_capture_source();
                    }
                });
                result.map_err(|error| normalize_device_error(self.gpu.device(), error))
            },
        )
    }

    fn configure_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        if mode != self.capture_mode && self.borrowed_complete_frame.is_some() {
            self.wait_for_borrowed_readback()?;
            self.invalidate_capture_source();
        }
        self.capture_mode = mode;
        if mode == CaptureMode::Continuous {
            self.pump_frames()?;
        }
        Ok(())
    }

    fn configure_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        self.wait_for_borrowed_readback()?;
        self.update_mode = mode;
        self.ordered_health.reset();
        self.resynchronize()
    }

    fn ordered_requested(&self) -> bool {
        self.dirty_regions_supported && self.ordered_health.enabled_for(self.update_mode)
    }

    fn resynchronize(&mut self) -> CaptureResult<()> {
        self.acquisition.invalidate_native_frame();
        self.acquisition.check()?;
        self.transport.pause_and_clear()?;
        self.pending_complete_snapshot = None;
        self.invalidate_capture_source();
        let contract_result = self.set_complete_contract();
        self.source_phase = SourcePhase::from_complete(self.ordered_requested());
        let barrier_result = self.transport.discard_and_resume(&self.frame_pool);
        barrier_result?;
        contract_result
    }

    fn set_complete_contract(&self) -> CaptureResult<()> {
        if !self.dirty_regions_supported {
            return Ok(());
        }
        self.session
            .SetDirtyRegionMode(GraphicsCaptureDirtyRegionMode::ReportOnly)
            .map_err(|error| {
                map_platform_error(
                    error,
                    "GraphicsCaptureSession::SetDirtyRegionMode(ReportOnly) failed",
                )
            })
    }

    fn handle_ordered_fault(&mut self, fault: OrderedFault) -> CaptureResult<()> {
        self.ordered_health.record_fault(fault);
        self.resynchronize()
    }

    fn invalidate_delivery_pipeline(&mut self) {
        self.readback.invalidate_submissions();
        self.last_delivery = None;
    }

    fn invalidate_capture_source(&mut self) {
        invalidate_source_and_return_frame(
            self.borrowed_complete_frame.take(),
            || self.canonical.invalidate(),
            || {
                // Both conversion passes can retain a shader view of the pool texture.
                self.gpu_tonemapper = None;
                self.gpu_f16_converter = None;
            },
        );
        self.invalidate_delivery_pipeline();
    }

    fn flush_context(&self) {
        let _lock = self.gpu.shared().map(|device| device.lock());
        unsafe { self.gpu.context().Flush() };
    }

    fn wait_for_borrowed_readback(&mut self) -> CaptureResult<()> {
        if self.borrowed_complete_frame.is_some() {
            self.readback
                .wait_for_pending_copies(&self.acquisition, self.gpu.context())?;
        }
        Ok(())
    }

    fn pump_frames(&mut self) -> CaptureResult<()> {
        let FrameBatch {
            frames,
            overflowed,
            discarded,
            closed,
        } = self.source_phase.drain_for_pump(
            &self.transport,
            self.capture_mode,
            self.borrowed_complete_frame.as_ref(),
            &mut self.pending_complete_snapshot,
            || self.readback.pending_copies_complete(self.gpu.context()),
        )?;
        if closed {
            self.closed = true;
        }
        if self.source_phase == SourcePhase::Ordered && (overflowed || discarded != 0) {
            drop(frames);
            self.handle_ordered_fault(OrderedFault::Continuity)?;
            return Ok(());
        }

        let mut packets = frames.into_iter();
        let mut action = None;
        for packet in packets.by_ref() {
            match self.process_frame(packet)? {
                FrameProcessing::Updated | FrameProcessing::Ignored => {}
                FrameProcessing::Resize(size) => {
                    action = Some(PumpAction::Resize(size));
                    break;
                }
                FrameProcessing::Resynchronize => {
                    action = Some(PumpAction::Resynchronize);
                    break;
                }
                FrameProcessing::OrderedFault(fault) => {
                    action = Some(PumpAction::OrderedFault(fault));
                    break;
                }
            }
        }
        drop(packets);

        match action {
            Some(PumpAction::Resize(size)) => self.recreate_frame_pool(size)?,
            Some(PumpAction::Resynchronize) => self.resynchronize()?,
            Some(PumpAction::OrderedFault(fault)) => self.handle_ordered_fault(fault)?,
            None => {}
        }
        Ok(())
    }

    fn coalesce_complete_snapshot(&mut self) -> CaptureResult<()> {
        let batch = self.transport.drain(DrainPolicy::CompleteLatest)?;
        if batch.closed {
            self.closed = true;
        }
        if let Some(packet) = batch.frames.into_iter().next() {
            self.pending_complete_snapshot = Some(packet);
        }
        Ok(())
    }

    fn process_frame(&mut self, packet: FramePacket) -> CaptureResult<FrameProcessing> {
        let content_size = packet.frame.ContentSize().map_err(|error| {
            map_platform_error(error, "Direct3D11CaptureFrame::ContentSize failed")
        })?;
        if content_size.Width <= 0 || content_size.Height <= 0 {
            return Ok(FrameProcessing::Ignored);
        }
        if content_size != self.pool_size {
            return Ok(FrameProcessing::Resize(content_size));
        }

        let surface = packet
            .frame
            .Surface()
            .map_err(|error| map_platform_error(error, "Direct3D11CaptureFrame::Surface failed"))?;
        let access: IDirect3DDxgiInterfaceAccess = surface
            .cast()
            .context("failed to cast WGC surface to IDirect3DDxgiInterfaceAccess")
            .map_err(CaptureError::platform)?;
        let texture: ID3D11Texture2D = unsafe { access.GetInterface() }.map_err(|error| {
            map_platform_error(error, "IDirect3DDxgiInterfaceAccess::GetInterface failed")
        })?;
        let mut source_desc = D3D11_TEXTURE2D_DESC::default();
        unsafe { texture.GetDesc(&mut source_desc) };

        let reported_mode = match packet.frame.DirtyRegionMode() {
            Ok(mode) => mode,
            Err(error) if is_device_lost_hresult(error.code()) => {
                diagnostics::note_hresult(error.code());
                return Err(CaptureError::AccessLost);
            }
            Err(_) if self.source_phase == SourcePhase::BaselineForOrdered => {
                self.ordered_health
                    .record_fault(OrderedFault::UnsupportedContract);
                self.source_phase = SourcePhase::Complete;
                GraphicsCaptureDirtyRegionMode::ReportOnly
            }
            Err(_) if self.source_phase != SourcePhase::Ordered => {
                GraphicsCaptureDirtyRegionMode::ReportOnly
            }
            Err(_) => {
                return Ok(FrameProcessing::OrderedFault(
                    OrderedFault::UnsupportedContract,
                ));
            }
        };

        if reported_mode != GraphicsCaptureDirtyRegionMode::ReportOnly
            && reported_mode != GraphicsCaptureDirtyRegionMode::ReportAndRender
        {
            return Ok(if self.source_phase == SourcePhase::Complete {
                FrameProcessing::Resynchronize
            } else {
                FrameProcessing::OrderedFault(OrderedFault::UnsupportedContract)
            });
        }

        if self.source_phase != SourcePhase::Ordered
            && reported_mode != GraphicsCaptureDirtyRegionMode::ReportOnly
        {
            return Ok(if self.source_phase == SourcePhase::BaselineForOrdered {
                FrameProcessing::OrderedFault(OrderedFault::Continuity)
            } else {
                FrameProcessing::Resynchronize
            });
        }

        let transition_to_ordered = self.source_phase == SourcePhase::BaselineForOrdered;
        let mut entered_ordered = false;
        let ordered_next = if transition_to_ordered {
            self.transport.pause()?;
            match self
                .session
                .SetDirtyRegionMode(GraphicsCaptureDirtyRegionMode::ReportAndRender)
            {
                Ok(()) => {
                    self.source_phase = SourcePhase::Ordered;
                    entered_ordered = true;
                    true
                }
                Err(error) if is_device_lost_hresult(error.code()) => {
                    let barrier_result = self.transport.discard_and_resume(&self.frame_pool);
                    barrier_result?;
                    diagnostics::note_hresult(error.code());
                    return Err(CaptureError::AccessLost);
                }
                Err(_) => {
                    self.ordered_health
                        .record_fault(OrderedFault::UnsupportedContract);
                    self.source_phase = SourcePhase::Complete;
                    false
                }
            }
        } else {
            self.source_phase == SourcePhase::Ordered
        };

        if transition_to_ordered {
            if entered_ordered {
                self.transport.resume_and_drain(&self.frame_pool)?;
            } else {
                self.transport.discard_and_resume(&self.frame_pool)?;
            }
        }

        let recording_borrow = self.capture_mode == CaptureMode::Continuous
            && self.gpu.shared().is_none()
            && self.source_phase == SourcePhase::Complete
            && self.update_mode != WgcUpdateMode::OrderedIncremental
            && self.readback.target().is_some_and(|target| {
                can_borrow_recording_region(target, &source_desc, content_size)
            });
        let snapshot_borrow = self.capture_mode == CaptureMode::Snapshot
            && self.source_phase == SourcePhase::Complete
            && self.acquisition.is_one_shot()
            && self.borrowed_complete_frame.is_none()
            && self.last_delivery.is_none()
            && self.readback.target().is_some_and(|target| {
                can_read_direct_snapshot(target, &source_desc, self.gpu_hdr_conversion_enabled)
            });
        if self.borrowed_complete_frame.is_some() {
            self.invalidate_capture_source();
        }
        let outcome = if snapshot_borrow || recording_borrow {
            let packet = self.borrowed_complete_frame.insert(packet);
            self.canonical.borrow_complete(
                &texture,
                source_desc,
                packet.system_relative_time_hns,
                packet.received_at,
            )?
        } else {
            self.canonical.apply(
                self.gpu.device(),
                self.gpu.context(),
                self.gpu.shared(),
                &packet.frame,
                &texture,
                source_desc,
                reported_mode,
                packet.system_relative_time_hns,
                packet.received_at,
                ordered_next,
            )?
        };
        match outcome {
            ApplyOutcome::Updated(metadata) => {
                if self.capture_mode == CaptureMode::Snapshot && self.readback.target().is_some() {
                    self.acquisition.acquired_native_frame()?;
                }
                // Continuous borrowed frames can arrive between reads. Submit
                // their copy only when the caller reads the selected frame.
                if !recording_borrow {
                    self.prefetch_current(&metadata)?;
                }
                Ok(FrameProcessing::Updated)
            }
            ApplyOutcome::Duplicate => Ok(FrameProcessing::Ignored),
            ApplyOutcome::Resynchronize => Ok(if self.source_phase == SourcePhase::Ordered {
                FrameProcessing::OrderedFault(OrderedFault::Continuity)
            } else {
                FrameProcessing::Resynchronize
            }),
        }
    }

    fn recreate_frame_pool(&mut self, content_size: SizeInt32) -> CaptureResult<()> {
        self.acquisition.invalidate_native_frame();
        self.acquisition.check()?;
        crate::admit_raster(content_size.Width as u32, content_size.Height as u32)?;
        self.transport.pause_and_clear()?;
        self.pending_complete_snapshot = None;
        self.invalidate_capture_source();
        let recreate_result = self.set_complete_contract().and_then(|()| {
            self.acquisition.clone().blocking_call(|| {
                self.frame_pool
                    .Recreate(
                        &self.winrt_device,
                        self.pixel_format,
                        self.pool_buffers,
                        content_size,
                    )
                    .map_err(|error| {
                        map_platform_error(error, "Direct3D11CaptureFramePool::Recreate failed")
                    })
            })
        });
        let barrier_result = self.transport.discard_and_resume(&self.frame_pool);
        recreate_result?;
        barrier_result?;
        self.pool_size = content_size;
        self.source_phase = SourcePhase::from_complete(self.ordered_requested());
        Ok(())
    }

    fn prefetch_current(&mut self, metadata: &CanonicalFrameMetadata) -> CaptureResult<()> {
        if self.readback.target().is_none() {
            return Ok(());
        }
        diagnostics::set_stage(Stage::Conversion);
        let (source, desc, hdr_to_sdr) = self.effective_canonical_source()?;
        diagnostics::set_stage(Stage::Readback);
        let _ = self.readback.prefetch(
            &self.acquisition,
            self.gpu.device(),
            self.gpu.context(),
            &source,
            desc,
            hdr_to_sdr,
            metadata,
        )?;
        Ok(())
    }

    fn effective_canonical_source(
        &mut self,
    ) -> CaptureResult<(
        ID3D11Texture2D,
        D3D11_TEXTURE2D_DESC,
        Option<HdrFrameContext>,
    )> {
        self.effective_canonical_source_into(None)
    }

    fn effective_canonical_source_into(
        &mut self,
        output: Option<&snow_d3d11::Texture>,
    ) -> CaptureResult<(
        ID3D11Texture2D,
        D3D11_TEXTURE2D_DESC,
        Option<HdrFrameContext>,
    )> {
        let source = self
            .canonical
            .texture()
            .cloned()
            .ok_or(CaptureError::Timeout)?;
        let source_desc = self.canonical.desc().ok_or(CaptureError::Timeout)?;
        self.effective_source_into(source, source_desc, output)
    }

    /// Convert either the canonical display or an owned recording crop using
    /// the same HDR policy and cached shaders.
    fn effective_source_into(
        &mut self,
        source: ID3D11Texture2D,
        source_desc: D3D11_TEXTURE2D_DESC,
        output: Option<&snow_d3d11::Texture>,
    ) -> CaptureResult<(
        ID3D11Texture2D,
        D3D11_TEXTURE2D_DESC,
        Option<HdrFrameContext>,
    )> {
        if source_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT {
            return Ok((source, source_desc, self.hdr_to_sdr));
        }

        if self.gpu_hdr_conversion_enabled {
            if let Some(params) = self.hdr_to_sdr {
                if self.gpu_tonemapper.is_none() {
                    self.gpu_tonemapper = Some(GpuTonemapper::for_capture(&self.gpu)?);
                }
                let tonemapper = self.gpu_tonemapper.as_mut().ok_or_else(|| {
                    CaptureError::platform(anyhow::anyhow!("failed to initialize WGC tonemapper"))
                })?;
                if let Some(output) = output {
                    tonemapper.tonemap_into(
                        self.gpu.device(),
                        self.gpu.context(),
                        &source,
                        &source_desc,
                        params,
                        None,
                        output,
                    )?;
                    return Ok((output.raw().clone(), output.desc(), None));
                }
                let output = tonemapper
                    .tonemap(
                        self.gpu.device(),
                        self.gpu.context(),
                        &source,
                        &source_desc,
                        params.sanitized(),
                        None,
                    )?
                    .clone();
                return Ok((output, tonemapper.output_desc(), None));
            }

            if self.gpu_f16_converter.is_none() {
                self.gpu_f16_converter = Some(GpuF16Converter::for_capture(&self.gpu)?);
            }
            let converter = self.gpu_f16_converter.as_mut().ok_or_else(|| {
                CaptureError::platform(anyhow::anyhow!("failed to initialize WGC F16 converter"))
            })?;
            if let Some(output) = output {
                converter.convert_into(
                    self.gpu.device(),
                    self.gpu.context(),
                    &source,
                    &source_desc,
                    None,
                    output,
                )?;
                return Ok((output.raw().clone(), output.desc(), None));
            }
            let output = converter
                .convert(
                    self.gpu.device(),
                    self.gpu.context(),
                    &source,
                    &source_desc,
                    None,
                )?
                .clone();
            return Ok((output, converter.output_desc(), None));
        }

        Ok((source, source_desc, self.hdr_to_sdr))
    }

    fn ensure_current_submitted(
        &mut self,
        canonical: &CanonicalFrameMetadata,
        target: ReadbackTarget,
    ) -> CaptureResult<()> {
        if self
            .readback
            .contains(canonical.epoch, canonical.generation, target)
        {
            return Ok(());
        }
        let started = crate::timing::stage_checkpoint();
        let (source, desc, hdr_to_sdr) = self.effective_canonical_source()?;
        self.readback.ensure_submitted(
            &self.acquisition,
            self.gpu.device(),
            self.gpu.context(),
            &source,
            desc,
            hdr_to_sdr,
            canonical,
            target,
        )?;
        if self.borrowed_complete_frame.is_some() && self.capture_mode == CaptureMode::Continuous {
            crate::timing::stage_record_since("wgc.borrowed_submit", started);
        }
        Ok(())
    }

    fn acquire_current(
        &mut self,
        target: ReadbackTarget,
        destination_has_history: bool,
    ) -> CaptureResult<()> {
        self.readback.set_target(target);
        self.pump_frames()?;
        if self.closed {
            return Err(CaptureError::MonitorLost);
        }

        if self.canonical.has_baseline() {
            self.acquisition.acquired_native_frame()?;
        }
        let initial_generation = self.canonical.generation();
        let already_delivered = destination_has_history
            && self.last_delivery.is_some_and(|delivered| {
                delivered.target == target
                    && delivered.epoch
                        == self.canonical.latest().map_or(0, |metadata| metadata.epoch)
                    && delivered.generation == initial_generation
            });
        let wait_for = if !self.canonical.has_baseline() {
            self.acquisition.initial_wait(WGC_FRAME_TIMEOUT)
        } else if already_delivered {
            match self.capture_mode {
                CaptureMode::Snapshot => WGC_SNAPSHOT_FRESH_WAIT,
                CaptureMode::Continuous => WGC_CONTINUOUS_FRESH_WAIT,
            }
        } else {
            Duration::ZERO
        };

        let wait_for = self.acquisition.limit_wait(wait_for);
        if !wait_for.is_zero() {
            let deadline = Instant::now() + wait_for;
            loop {
                let current_generation = self.canonical.generation();
                if self.canonical.has_baseline()
                    && (!already_delivered || current_generation != initial_generation)
                {
                    break;
                }
                let now = Instant::now();
                if now >= deadline {
                    break;
                }
                match self
                    .acquisition
                    .wait_for(&self.frame_notifications, deadline.duration_since(now))
                {
                    Ok(()) => self.pump_frames()?,
                    Err(CaptureError::Timeout) => break,
                    Err(error) => return Err(error),
                }
                if self.closed {
                    return Err(CaptureError::MonitorLost);
                }
            }
        }

        if self.canonical.has_baseline() {
            self.acquisition.acquired_native_frame()
        } else {
            self.acquisition.check()?;
            Err(CaptureError::Timeout)
        }
    }

    fn capture_full(
        &mut self,
        mut frame: Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        #[cfg(feature = "stage-timing")]
        let stages = StageScope::enter(self.record_stage_timings);
        frame.reset_metadata();
        let target = ReadbackTarget::Full;
        self.acquire_current(target, destination_has_history)?;
        stage_mark("wgc.transport_wait");
        let canonical = self
            .canonical
            .latest()
            .cloned()
            .ok_or(CaptureError::Timeout)?;
        #[cfg(feature = "stage-timing")]
        record_wgc_frame_age(canonical.system_relative_time_hns);

        if self.same_delivered_generation(target, &canonical, destination_has_history) {
            frame.metadata.set_timing_with_format(
                Some(Instant::now()),
                nonzero_timestamp(canonical.system_relative_time_hns),
                TickFormat::Hns100,
            );
            frame.metadata.is_duplicate = true;
            frame.metadata.dirty_rects.clear();
            #[cfg(feature = "stage-timing")]
            attach_stage_timings(&mut frame, stages);
            return Ok(frame);
        }

        self.ensure_current_submitted(&canonical, target)?;
        stage_mark("wgc.submit");
        diagnostics::set_stage(Stage::Readback);
        let delivery = self.readback.read_into(
            &self.acquisition,
            self.gpu.context(),
            canonical.epoch,
            canonical.generation,
            target,
            &mut frame,
            self.last_delivery,
            destination_has_history,
        )?;
        frame.metadata.set_timing_with_format(
            Some(delivery.capture_time),
            nonzero_timestamp(delivery.system_relative_time_hns),
            TickFormat::Hns100,
        );
        frame.metadata.is_duplicate = delivery.is_duplicate;
        frame.metadata.dirty_rects = delivery.dirty_rects;
        self.last_delivery = Some(DeliveredGeneration {
            epoch: delivery.epoch,
            generation: delivery.generation,
            target: delivery.target,
        });
        #[cfg(feature = "stage-timing")]
        attach_stage_timings(&mut frame, stages);
        Ok(frame)
    }

    fn capture_region(
        &mut self,
        blit: CaptureBlitRegion,
        frame: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<CaptureSampleMetadata> {
        if blit.width == 0 || blit.height == 0 {
            return Err(CaptureError::InvalidConfig(
                "capture region dimensions must be non-zero".into(),
            ));
        }
        #[cfg(feature = "stage-timing")]
        let stages = StageScope::enter(self.record_stage_timings);
        frame.reset_metadata();
        let target = ReadbackTarget::Region(blit);
        self.acquire_current(target, destination_has_history)?;
        stage_mark("wgc.transport_wait");
        let canonical = self
            .canonical
            .latest()
            .cloned()
            .ok_or(CaptureError::Timeout)?;
        #[cfg(feature = "stage-timing")]
        record_wgc_frame_age(canonical.system_relative_time_hns);

        if self.same_delivered_generation(target, &canonical, destination_has_history) {
            #[cfg(feature = "stage-timing")]
            attach_stage_timings(frame, stages);
            return Ok(CaptureSampleMetadata {
                capture_time: Some(Instant::now()),
                raw_os_ticks: nonzero_timestamp(canonical.system_relative_time_hns),
                tick_format: TickFormat::Hns100,
                is_duplicate: true,
                dirty_rects: Vec::new(),
            });
        }

        self.ensure_current_submitted(&canonical, target)?;
        stage_mark("wgc.submit");
        diagnostics::set_stage(Stage::Readback);
        let delivery = self.readback.read_into(
            &self.acquisition,
            self.gpu.context(),
            canonical.epoch,
            canonical.generation,
            target,
            frame,
            self.last_delivery,
            destination_has_history,
        )?;
        self.last_delivery = Some(DeliveredGeneration {
            epoch: delivery.epoch,
            generation: delivery.generation,
            target: delivery.target,
        });
        #[cfg(feature = "stage-timing")]
        attach_stage_timings(frame, stages);
        Ok(CaptureSampleMetadata {
            capture_time: Some(delivery.capture_time),
            raw_os_ticks: nonzero_timestamp(delivery.system_relative_time_hns),
            tick_format: TickFormat::Hns100,
            is_duplicate: delivery.is_duplicate,
            dirty_rects: delivery.dirty_rects,
        })
    }

    fn same_delivered_generation(
        &self,
        target: ReadbackTarget,
        canonical: &CanonicalFrameMetadata,
        destination_has_history: bool,
    ) -> bool {
        destination_has_history
            && self.last_delivery.is_some_and(|delivered| {
                delivered.target == target
                    && delivered.epoch == canonical.epoch
                    && delivered.generation == canonical.generation
            })
    }
}

fn finish_borrowed_capture<T>(
    mode: CaptureMode,
    result: CaptureResult<T>,
    return_frame: impl FnOnce(bool),
) -> CaptureResult<T> {
    // A continuous capture can retry the submission on a static desktop.
    if mode == CaptureMode::Snapshot {
        return_frame(result.is_err());
    }
    result
}

fn invalidate_source_and_return_frame<T>(
    frame: Option<T>,
    invalidate_source: impl FnOnce(),
    release_source_views: impl FnOnce(),
) {
    invalidate_source();
    if let Some(frame) = frame {
        release_source_views();
        drop(frame);
    }
}

fn can_read_direct_snapshot(
    target: ReadbackTarget,
    source: &D3D11_TEXTURE2D_DESC,
    gpu_hdr_conversion: bool,
) -> bool {
    use windows::Win32::Graphics::Direct3D11::D3D11_BIND_SHADER_RESOURCE;

    if source.SampleDesc.Count != 1 || source.ArraySize != 1 || source.MipLevels != 1 {
        return false;
    }
    let hdr_source = source.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if hdr_source
        && gpu_hdr_conversion
        && source.BindFlags & D3D11_BIND_SHADER_RESOURCE.0 as u32 == 0
    {
        return false;
    }
    match target {
        ReadbackTarget::Full => true,
        ReadbackTarget::Region(crop) => {
            let source_pixels = u64::from(source.Width) * u64::from(source.Height);
            let crop_pixels = u64::from(crop.width) * u64::from(crop.height);
            hdr_source
                && crop_pixels <= DIRECT_SNAPSHOT_HDR_REGION_MAX_PIXELS
                && crop_pixels <= source_pixels / 4
        }
    }
}

fn can_borrow_recording_region(
    target: ReadbackTarget,
    source: &D3D11_TEXTURE2D_DESC,
    content_size: SizeInt32,
) -> bool {
    let ReadbackTarget::Region(blit) = target else {
        return false;
    };
    source.Format == DXGI_FORMAT_B8G8R8A8_UNORM
        && source.SampleDesc.Count == 1
        && source.ArraySize == 1
        && source.MipLevels == 1
        && source.Width == content_size.Width as u32
        && source.Height == content_size.Height as u32
        && super::surface::large_recording_surface(source)
        && (blit.width, blit.height) == (source.Width, source.Height)
        && (blit.src_x, blit.src_y, blit.dst_x, blit.dst_y) == (0, 0, 0, 0)
}

impl Drop for WgcWorker {
    fn drop(&mut self) {
        // Close/StopCapture can wait for outstanding capture frames. Seal the
        // callback transport and return every checked-out buffer first; field
        // destruction after Close would be too late if native shutdown waits.
        self.transport.shutdown();
        self.pending_complete_snapshot = None;
        // Submit pending copies without holding the context lock across native Close.
        self.flush_context();
        if self.borrowed_complete_frame.is_some() {
            self.invalidate_capture_source();
        }
        let _ = self.frame_pool.RemoveFrameArrived(self.frame_arrived_token);
        self.closed_subscription = None;
        let _ = self.session.Close();
        let _ = self.frame_pool.Close();
    }
}

#[derive(Clone, Copy, Debug)]
enum FrameProcessing {
    Updated,
    Ignored,
    Resize(SizeInt32),
    Resynchronize,
    OrderedFault(OrderedFault),
}

enum PumpAction {
    Resize(SizeInt32),
    Resynchronize,
    OrderedFault(OrderedFault),
}

fn nonzero_timestamp(value: i64) -> Option<i64> {
    (value != 0).then_some(value)
}

pub(crate) struct WindowsMonitorCapturer {
    inner: PreparedWgcCapturer,
}

impl WindowsMonitorCapturer {
    pub(crate) fn new(monitor: &MonitorId, resolver: Arc<MonitorResolver>) -> CaptureResult<Self> {
        validate_support()?;
        let resolved = resolver.resolve_monitor(monitor)?;
        let adapter_luid = resolved.key.adapter_luid;
        let monitor = resolved.handle.0 as usize;
        let hdr_metadata = resolved.hdr_metadata;
        drop(resolved);
        let inner = PreparedWgcCapturer::new(WorkerTarget::Monitor {
            adapter_luid,
            monitor,
            hdr_metadata,
        });
        Ok(Self { inner })
    }
}

impl crate::backend::MonitorCapturer for WindowsMonitorCapturer {
    fn set_acquisition(&mut self, acquisition: Acquisition) {
        self.inner.set_acquisition(acquisition);
    }

    fn backend_kind(&self) -> CaptureBackendKind {
        CaptureBackendKind::WindowsGraphicsCapture
    }

    fn prewarm_environment(&mut self) -> CaptureResult<()> {
        Ok(())
    }

    fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
        self.inner.capture_with_history_hint(reuse, false)
    }

    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        self.inner
            .capture_with_history_hint(reuse, destination_has_history)
    }

    fn capture_region_into(
        &mut self,
        blit: CaptureBlitRegion,
        destination: &mut Frame,
        destination_has_history: bool,
    ) -> CaptureResult<Option<CaptureSampleMetadata>> {
        self.inner
            .capture_region_into(blit, destination, destination_has_history)
            .map(Some)
    }

    fn set_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        self.inner.set_capture_mode(mode)
    }

    fn set_gpu_hdr_conversion(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_gpu_hdr_conversion(enabled)
    }

    fn set_hdr_tonemap_lut(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_hdr_tonemap_lut(enabled)
    }

    fn set_wgc_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        self.inner.set_wgc_update_mode(mode)
    }

    fn set_output_pixel_format(&mut self, format: CapturePixelFormat) -> CaptureResult<()> {
        self.inner.set_output_pixel_format(format)
    }

    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_record_stage_timings(enabled)
    }

    fn release_capture_access(&mut self) {
        self.inner.release_capture_access();
    }

    fn close_snapshot(&mut self) -> SnapshotCleanup {
        let mut active = self.inner.active.take();
        let resources = active.as_mut().and_then(|worker| worker.snapshot.take());
        // The session, frame pool, handlers and textures must all be gone
        // before a caller can receive the frame.
        drop(active);
        SnapshotCleanup { resources }
    }

    fn capture_access_active(&self) -> bool {
        self.inner.capture_access_active()
    }
}

pub(crate) struct WindowsWindowCapturer {
    inner: PreparedWgcCapturer,
    resolver: Arc<MonitorResolver>,
}

impl WindowsWindowCapturer {
    pub(crate) fn new(window: &WindowId, resolver: Arc<MonitorResolver>) -> CaptureResult<Self> {
        validate_support()?;
        let hwnd = window.windows_handle()?;
        if hwnd == 0 {
            return Err(CaptureError::InvalidTarget(format!(
                "window handle is null: {}",
                window.session_id()
            )));
        }
        let inner = PreparedWgcCapturer::new(WorkerTarget::Window {
            hwnd: hwnd as usize,
            hdr_metadata: HdrMonitorMetadata::default(),
        });
        Ok(Self { inner, resolver })
    }
}

impl crate::backend::MonitorCapturer for WindowsWindowCapturer {
    fn set_acquisition(&mut self, acquisition: Acquisition) {
        self.inner.set_acquisition(acquisition);
    }

    fn backend_kind(&self) -> CaptureBackendKind {
        CaptureBackendKind::WindowsGraphicsCapture
    }

    fn prewarm_environment(&mut self) -> CaptureResult<()> {
        Ok(())
    }

    fn capture(&mut self, reuse: Option<Frame>) -> CaptureResult<Frame> {
        self.capture_with_history_hint(reuse, false)
    }

    fn capture_with_history_hint(
        &mut self,
        reuse: Option<Frame>,
        destination_has_history: bool,
    ) -> CaptureResult<Frame> {
        // A prepared window can move to a different display without changing
        // the display topology. Resolve its HDR metadata as capture opens.
        if !self.inner.capture_access_active() {
            self.inner.target.refresh_window_hdr(|hwnd| {
                self.resolver
                    .resolve_window_monitor(HWND(hwnd as *mut c_void))
                    .map(|monitor| monitor.hdr_metadata)
                    .unwrap_or_default()
            });
        }
        self.inner
            .capture_with_history_hint(reuse, destination_has_history)
    }

    fn set_capture_mode(&mut self, mode: CaptureMode) -> CaptureResult<()> {
        self.inner.set_capture_mode(mode)
    }

    fn set_gpu_hdr_conversion(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_gpu_hdr_conversion(enabled)
    }

    fn set_hdr_tonemap_lut(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_hdr_tonemap_lut(enabled)
    }

    fn set_wgc_update_mode(&mut self, mode: WgcUpdateMode) -> CaptureResult<()> {
        self.inner.set_wgc_update_mode(mode)
    }

    fn set_output_pixel_format(&mut self, format: CapturePixelFormat) -> CaptureResult<()> {
        self.inner.set_output_pixel_format(format)
    }

    #[cfg(feature = "stage-timing")]
    fn set_record_stage_timings(&mut self, enabled: bool) -> CaptureResult<()> {
        self.inner.set_record_stage_timings(enabled)
    }

    fn release_capture_access(&mut self) {
        self.inner.release_capture_access();
    }

    fn capture_access_active(&self) -> bool {
        self.inner.capture_access_active()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn snapshot_pair_joins_both_initializers_and_preserves_errors() -> CaptureResult<()> {
        use std::sync::atomic::{AtomicBool, Ordering};

        let caller = thread::current().id();
        let (item, device) = open_snapshot_pair(|| Ok(12), || Ok(thread::current().id()))?;
        assert_eq!(item, 12);
        assert_ne!(device, caller);
        let finished = AtomicBool::new(false);
        let result = open_snapshot_pair(
            || Err::<(), _>(CaptureError::Canceled),
            || {
                finished.store(true, Ordering::Release);
                Ok(())
            },
        );
        assert!(matches!(result, Err(CaptureError::Canceled)));
        assert!(finished.load(Ordering::Acquire));
        let result = open_snapshot_pair(|| Ok(()), || Err::<(), _>(CaptureError::AccessLost));
        assert!(matches!(result, Err(CaptureError::AccessLost)));
        Ok(())
    }

    #[test]
    fn snapshot_device_skips_creation_when_adapter_lookup_exhausts_the_request() {
        use crate::error::FirstFrameTimeoutKind;
        use crate::first_frame::FirstFrameDeadline;
        use snow_core::cancellation::CancellationToken;

        for cancel in [true, false] {
            let (deadline, clock) = FirstFrameDeadline::test_clock(
                &crate::CaptureTarget::PrimaryMonitor,
                crate::CaptureWorkload::Snapshot,
                Duration::from_secs(1),
            );
            let token = CancellationToken::default();
            deadline.bind_cancellation(token.clone());
            let acquisition = Acquisition::one_shot(deadline.clone());
            let error = open_snapshot_device(
                &acquisition,
                || {
                    if cancel {
                        token.cancel();
                    } else {
                        *clock.lock().unwrap() = deadline.expires_at();
                    }
                    Ok(())
                },
                |_| -> CaptureResult<()> { panic!("device creation started after adapter lookup") },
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
    }

    #[test]
    fn snapshot_pair_preserves_terminal_errors_and_their_diagnostics() {
        use crate::snapshot_diagnostics::{AttemptGroup, Operation, record_test_attempts};

        let fail = |item_error, device_error: CaptureError| {
            let (result, records) = record_test_attempts(|| {
                let attempt = AttemptGroup::new(Operation::Frame)
                    .begin(CaptureBackendKind::WindowsGraphicsCapture);
                let result = open_snapshot_pair(
                    || {
                        diagnostics::note_hresult(DXGI_ERROR_ACCESS_LOST);
                        Err::<(), _>(item_error)
                    },
                    || {
                        diagnostics::note_hresult(DXGI_ERROR_DEVICE_REMOVED);
                        Err::<(), _>(device_error.clone())
                    },
                );
                attempt.finish(&result, |_| true);
                result
            });
            (result.unwrap_err(), records[0].hresult)
        };

        let (error, hresult) = fail(
            CaptureError::platform(anyhow::anyhow!("failed to open item")),
            CaptureError::MonitorLost,
        );
        assert!(matches!(error, CaptureError::MonitorLost));
        assert_eq!(hresult, Some(DXGI_ERROR_DEVICE_REMOVED.0));

        let (error, hresult) = fail(CaptureError::Canceled, CaptureError::AccessLost);
        assert!(matches!(error, CaptureError::Canceled));
        assert_eq!(hresult, Some(DXGI_ERROR_ACCESS_LOST.0));

        let (error, hresult) = fail(CaptureError::AccessLost, CaptureError::Timeout);
        assert!(matches!(error, CaptureError::AccessLost));
        assert_eq!(hresult, Some(DXGI_ERROR_ACCESS_LOST.0));
    }

    #[test]
    fn parallel_setup_is_limited_to_full_one_shot_hdr_or_desktop_monitors() -> CaptureResult<()> {
        use super::super::display_color::HdrStatus;
        let hdr = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            ..Default::default()
        };
        let monitor = WorkerTarget::Monitor {
            adapter_luid: 17,
            monitor: 46,
            hdr_metadata: hdr,
        };
        let parallel = |capture: &PreparedWgcCapturer| {
            capture.snapshot_monitor(ReadbackTarget::Full) == Some((46, 17))
        };
        let mut capture = PreparedWgcCapturer::new(monitor);
        assert!(!parallel(&capture));
        capture.set_acquisition(Acquisition::one_shot(
            crate::first_frame::FirstFrameDeadline::snapshot(&crate::CaptureTarget::PrimaryMonitor),
        ));
        assert!(parallel(&capture));
        let crop = ReadbackTarget::Region(CaptureBlitRegion {
            src_x: 0,
            src_y: 0,
            width: 200,
            height: 100,
            dst_x: 0,
            dst_y: 0,
        });
        assert!(capture.snapshot_monitor(crop).is_none());
        capture.set_capture_mode(CaptureMode::Continuous)?;
        assert!(!parallel(&capture));
        capture.set_capture_mode(CaptureMode::Snapshot)?;
        capture.set_wgc_update_mode(WgcUpdateMode::OrderedIncremental)?;
        assert!(!parallel(&capture));
        capture.set_wgc_update_mode(WgcUpdateMode::CompleteOnly)?;
        assert!(parallel(&capture));
        capture.target = WorkerTarget::Window {
            hwnd: 123,
            hdr_metadata: hdr,
        };
        assert!(!parallel(&capture));
        capture.target = WorkerTarget::Monitor {
            adapter_luid: 17,
            monitor: 46,
            hdr_metadata: HdrMonitorMetadata::default(),
        };
        assert!(!parallel(&capture));
        let desktop = Arc::new(crate::capture_session::DesktopSnapshotContext::default());
        capture.set_acquisition(Acquisition::desktop_snapshot(
            crate::first_frame::FirstFrameDeadline::snapshot(&crate::CaptureTarget::PrimaryMonitor),
            &desktop,
        ));
        assert!(parallel(&capture));
        assert!(capture.snapshot_monitor(crop).is_none());

        assert!(!capture.capture_access_active());
        Ok(())
    }

    #[test]
    fn snapshot_attempt_preserves_hresult_after_wgc_normalization_on_worker() {
        use crate::snapshot_diagnostics::{AttemptGroup, Operation, record_test_attempts};

        let reply = thread::spawn(|| {
            diagnostics::with_failure_context(true, Stage::Readback, || {
                Err::<(), _>(map_platform_error(
                    windows::core::Error::from_hresult(DXGI_ERROR_DEVICE_REMOVED),
                    "WGC device removed during readback",
                ))
            })
        })
        .join()
        .unwrap();
        let (result, records) = record_test_attempts(|| {
            let attempt = AttemptGroup::new(Operation::Frame)
                .begin(CaptureBackendKind::WindowsGraphicsCapture);
            attempt.initialized();
            let result = diagnostics::restore_failure_context(reply);
            attempt.finish(&result, |_| true);
            result
        });
        assert!(matches!(result, Err(CaptureError::AccessLost)));
        assert_eq!(records[0].stage, Some(Stage::Readback));
        assert_eq!(records[0].hresult, Some(DXGI_ERROR_DEVICE_REMOVED.0));
    }

    #[test]
    #[ignore = "requires an interactive Windows desktop and WGC"]
    fn wgc_shutdown_returns_with_unconsumed_frames() {
        for shared in [false, true] {
            let (finished, completion) = crossbeam_channel::bounded(1);
            let worker = thread::spawn(move || {
                let result = (|| -> CaptureResult<()> {
                    validate_support()?;
                    let monitor = super::super::monitor::enumerate_resolved()?
                        .into_iter()
                        .next()
                        .ok_or(CaptureError::MonitorLost)?;
                    let device = shared
                        .then(|| snow_d3d11::SharedDevice::create(&monitor.adapter))
                        .transpose()
                        .map_err(CaptureError::platform)?;
                    let mut capture = WgcWorker::new_with_device(
                        WorkerTarget::Monitor {
                            adapter_luid: monitor.key.adapter_luid,
                            monitor: monitor.handle.0 as usize,
                            hdr_metadata: monitor.hdr_metadata,
                        },
                        device
                            .as_ref()
                            .map_or(WorkerDevice::New, WorkerDevice::Shared),
                        WgcUpdateMode::default(),
                        WGC_FRAME_POOL_BUFFERS,
                        &Acquisition::default(),
                    )?;
                    capture
                        .frame_notifications
                        .recv_timeout(Duration::from_secs(5))
                        .map_err(|_| CaptureError::Timeout)?;
                    if !shared {
                        capture.coalesce_complete_snapshot()?;
                        assert!(capture.pending_complete_snapshot.is_some());
                    }
                    // CPU snapshots retain a cached frame; the shared-device
                    // path retains the callback's queued frame instead.
                    drop(capture);
                    Ok(())
                })();
                let _ = finished.send(result);
            });
            completion
                .recv_timeout(Duration::from_secs(15))
                .expect("WGC shutdown must return with retained frames")
                .expect("WGC capture and shutdown should succeed");
            worker.join().unwrap();
        }
    }

    #[test]
    #[ignore = "requires an interactive Windows desktop and WGC"]
    fn wgc_repeated_drain_pause_resume_and_shutdown_returns() {
        let (finished, completion) = crossbeam_channel::bounded(1);
        let worker = thread::spawn(move || {
            let result = (|| -> CaptureResult<()> {
                validate_support()?;
                let monitor = super::super::monitor::enumerate_resolved()?
                    .into_iter()
                    .next()
                    .ok_or(CaptureError::MonitorLost)?;
                for shared in [false, true] {
                    let device = shared
                        .then(|| snow_d3d11::SharedDevice::create(&monitor.adapter))
                        .transpose()
                        .map_err(CaptureError::platform)?;
                    for _ in 0..4 {
                        let mut capture = WgcWorker::new_with_device(
                            WorkerTarget::Monitor {
                                adapter_luid: monitor.key.adapter_luid,
                                monitor: monitor.handle.0 as usize,
                                hdr_metadata: monitor.hdr_metadata,
                            },
                            device
                                .as_ref()
                                .map_or(WorkerDevice::New, WorkerDevice::Shared),
                            WgcUpdateMode::default(),
                            WGC_FRAME_POOL_BUFFERS,
                            &Acquisition::default(),
                        )?;
                        capture
                            .frame_notifications
                            .recv_timeout(Duration::from_secs(5))
                            .map_err(|_| CaptureError::Timeout)?;
                        for _ in 0..4 {
                            capture.pump_frames()?;
                            capture.transport.pause()?;
                            capture.transport.resume_and_drain(&capture.frame_pool)?;
                            capture.configure_update_mode(WgcUpdateMode::OrderedIncremental)?;
                            capture.pump_frames()?;
                            capture.configure_update_mode(WgcUpdateMode::default())?;
                        }
                        // Reap native capture with callbacks and retained frames
                        // after both preserve-and-drain and discard-and-resume.
                        drop(capture);
                    }
                }
                Ok(())
            })();
            let _ = finished.send(result);
        });
        completion
            .recv_timeout(Duration::from_secs(30))
            .expect("repeated WGC frame transport transitions and shutdown must return")
            .expect("WGC frame transport transitions should succeed");
        worker.join().unwrap();
    }

    #[test]
    fn default_update_policy_is_complete_surface() {
        let health = OrderedHealth::default();
        assert_eq!(
            SourcePhase::from_complete(health.enabled_for(WgcUpdateMode::default())),
            SourcePhase::Complete,
        );
        assert_eq!(
            SourcePhase::from_complete(health.enabled_for(WgcUpdateMode::OrderedIncremental)),
            SourcePhase::BaselineForOrdered,
        );
    }

    #[test]
    fn only_one_shot_complete_monitor_snapshots_use_one_pool_buffer() -> CaptureResult<()> {
        use crate::{CaptureTarget, first_frame::FirstFrameDeadline};

        let deadline = FirstFrameDeadline::snapshot(&CaptureTarget::PrimaryMonitor);
        let one_shot = Acquisition::one_shot(deadline.clone())
            .source(CaptureBackendKind::WindowsGraphicsCapture)?;
        let reusable = Acquisition::new(Some(deadline));
        let monitor = WorkerTarget::Monitor {
            adapter_luid: 0,
            monitor: 1,
            hdr_metadata: HdrMonitorMetadata::default(),
        };
        let window = WorkerTarget::Window {
            hwnd: 1,
            hdr_metadata: HdrMonitorMetadata::default(),
        };
        assert_eq!(
            frame_pool_buffers(
                monitor,
                CaptureMode::Snapshot,
                WgcUpdateMode::Auto,
                &one_shot
            ),
            1
        );
        for (target, mode, updates, source) in [
            (
                monitor,
                CaptureMode::Snapshot,
                WgcUpdateMode::Auto,
                &reusable,
            ),
            (
                monitor,
                CaptureMode::Continuous,
                WgcUpdateMode::Auto,
                &one_shot,
            ),
            (
                monitor,
                CaptureMode::Snapshot,
                WgcUpdateMode::OrderedIncremental,
                &one_shot,
            ),
            (
                window,
                CaptureMode::Snapshot,
                WgcUpdateMode::Auto,
                &one_shot,
            ),
        ] {
            assert_eq!(
                frame_pool_buffers(target, mode, updates, source),
                WGC_FRAME_POOL_BUFFERS
            );
        }
        Ok(())
    }

    #[test]
    fn borrowed_frame_is_returned_after_releasing_texture_and_views() {
        use std::cell::RefCell;

        struct Release<'a> {
            name: &'static str,
            order: &'a RefCell<Vec<&'static str>>,
        }

        impl Drop for Release<'_> {
            fn drop(&mut self) {
                self.order.borrow_mut().push(self.name);
            }
        }

        let order = RefCell::new(Vec::new());
        let track = |name| Release {
            name,
            order: &order,
        };
        let texture = track("texture");
        let view = track("source view");
        invalidate_source_and_return_frame(Some(track("frame")), || drop(texture), || drop(view));
        assert_eq!(*order.borrow(), ["texture", "source view", "frame"]);
    }

    #[test]
    fn direct_recording_borrow_requires_an_exact_single_sample_sdr_region() {
        use windows::Win32::Graphics::Dxgi::Common::DXGI_SAMPLE_DESC;

        let mut source = D3D11_TEXTURE2D_DESC {
            Width: 3840,
            Height: 2160,
            MipLevels: 1,
            ArraySize: 1,
            Format: DXGI_FORMAT_B8G8R8A8_UNORM,
            SampleDesc: DXGI_SAMPLE_DESC {
                Count: 1,
                Quality: 0,
            },
            ..Default::default()
        };
        let blit = CaptureBlitRegion {
            src_x: 0,
            src_y: 0,
            width: 3840,
            height: 2160,
            dst_x: 0,
            dst_y: 0,
        };
        let target = ReadbackTarget::Region(blit);
        let content = SizeInt32 {
            Width: 3840,
            Height: 2160,
        };
        assert!(can_borrow_recording_region(target, &source, content));
        for (width, height) in [(3839, 2160), (3840, 2159)] {
            let smaller = SizeInt32 {
                Width: width,
                Height: height,
            };
            assert!(
                !can_borrow_recording_region(target, &source, smaller),
                "texture matches the region but content is {width}x{height}"
            );
        }
        for (width, height, eligible) in [
            (2160, 3840, true),
            (4096, 2160, true),
            (5120, 1620, true),
            (3840, 2159, false),
            (2560, 1440, false),
        ] {
            let desc = D3D11_TEXTURE2D_DESC {
                Width: width,
                Height: height,
                ..source
            };
            let region = CaptureBlitRegion {
                width,
                height,
                ..blit
            };
            let content = SizeInt32 {
                Width: width as i32,
                Height: height as i32,
            };
            assert_eq!(
                can_borrow_recording_region(ReadbackTarget::Region(region), &desc, content),
                eligible
            );
            assert!(!can_borrow_recording_region(
                ReadbackTarget::Region(CaptureBlitRegion { src_y: 1, ..region }),
                &desc,
                content,
            ));
            assert!(!can_borrow_recording_region(
                ReadbackTarget::Region(CaptureBlitRegion {
                    height: height - 1,
                    ..region
                }),
                &desc,
                content,
            ));
        }
        assert!(!can_borrow_recording_region(
            ReadbackTarget::Full,
            &source,
            content
        ));
        assert!(!can_borrow_recording_region(
            ReadbackTarget::Region(CaptureBlitRegion {
                width: 1920,
                ..blit
            }),
            &source,
            content,
        ));
        assert!(!can_borrow_recording_region(
            ReadbackTarget::Region(CaptureBlitRegion { dst_x: 1, ..blit }),
            &source,
            content,
        ));
        source.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        assert!(!can_borrow_recording_region(target, &source, content));
        source.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        source.MipLevels = 2;
        assert!(!can_borrow_recording_region(target, &source, content));
        source.MipLevels = 1;
        source.ArraySize = 2;
        assert!(!can_borrow_recording_region(target, &source, content));
        source.ArraySize = 1;
        source.SampleDesc.Count = 2;
        assert!(!can_borrow_recording_region(target, &source, content));
    }

    #[test]
    fn direct_snapshot_requires_a_texture_that_can_be_read_without_a_copy() {
        use windows::Win32::Graphics::Direct3D11::D3D11_BIND_SHADER_RESOURCE;
        use windows::Win32::Graphics::Dxgi::Common::{
            DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SAMPLE_DESC,
        };

        let mut source = D3D11_TEXTURE2D_DESC {
            Width: 3840,
            Height: 2160,
            ArraySize: 1,
            MipLevels: 1,
            Format: DXGI_FORMAT_R16G16B16A16_FLOAT,
            SampleDesc: DXGI_SAMPLE_DESC {
                Count: 1,
                Quality: 0,
            },
            ..Default::default()
        };
        let crop = CaptureBlitRegion {
            src_x: 80,
            src_y: 100,
            width: 960,
            height: 540,
            dst_x: 0,
            dst_y: 0,
        };
        let region = ReadbackTarget::Region(crop);
        assert!(!can_read_direct_snapshot(region, &source, true));
        assert!(can_read_direct_snapshot(region, &source, false));
        assert!(!can_read_direct_snapshot(
            ReadbackTarget::Full,
            &source,
            true
        ));
        assert!(can_read_direct_snapshot(
            ReadbackTarget::Full,
            &source,
            false
        ));
        source.BindFlags = D3D11_BIND_SHADER_RESOURCE.0 as u32;
        assert!(can_read_direct_snapshot(region, &source, true));
        assert!(can_read_direct_snapshot(
            ReadbackTarget::Full,
            &source,
            true
        ));
        assert!(!can_read_direct_snapshot(
            ReadbackTarget::Region(CaptureBlitRegion {
                width: 2200,
                ..crop
            }),
            &source,
            true,
        ));
        source.SampleDesc.Count = 2;
        assert!(!can_read_direct_snapshot(
            ReadbackTarget::Full,
            &source,
            true
        ));
        assert!(!can_read_direct_snapshot(region, &source, true));
        source.SampleDesc.Count = 1;
        source.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        assert!(!can_read_direct_snapshot(region, &source, true));
    }

    #[test]
    fn only_ordered_phase_requires_lossless_queue_drain() {
        assert_eq!(
            SourcePhase::Complete.drain_policy(),
            DrainPolicy::CompleteLatest
        );
        assert_eq!(
            SourcePhase::BaselineForOrdered.drain_policy(),
            DrainPolicy::CompleteLatest
        );
        assert_eq!(SourcePhase::Ordered.drain_policy(), DrainPolicy::Ordered);
    }

    #[test]
    fn zero_wgc_timestamp_is_not_exported() {
        assert_eq!(nonzero_timestamp(0), None);
        assert_eq!(nonzero_timestamp(42), Some(42));
    }

    #[test]
    fn window_target_refreshes_hdr_metadata_when_it_moves_to_another_display() {
        let mut target = WorkerTarget::Window {
            hwnd: 1,
            hdr_metadata: HdrMonitorMetadata::default(),
        };
        assert!(target.hdr_to_sdr().is_none());
        target.refresh_window_hdr(|hwnd| {
            assert_eq!(hwnd, 1);
            HdrMonitorMetadata {
                hdr_enabled: crate::platform::windows::display_color::HdrStatus::Known(true),
                sdr_white_nits: Some(160.0),
                hdr_peak_nits: Some(1200.0),
                ..HdrMonitorMetadata::default()
            }
        });
        let params = target
            .hdr_to_sdr()
            .expect("HDR window target should produce conversion parameters");

        assert_eq!(params.sdr_white_nits, 160.0);
        assert_eq!(params.hdr_peak_nits, 1200.0);
        target.refresh_window_hdr(|_| HdrMonitorMetadata::default());
        assert!(target.hdr_to_sdr().is_none());
    }

    #[test]
    fn window_target_without_display_hdr_metadata_stays_sdr() {
        let target = WorkerTarget::Window {
            hwnd: 1,
            hdr_metadata: HdrMonitorMetadata::default(),
        };
        assert!(target.hdr_to_sdr().is_none());
    }

    #[test]
    fn unsupported_contract_opens_ordered_circuit_immediately() {
        let mut health = OrderedHealth::default();
        health.record_fault(OrderedFault::UnsupportedContract);
        assert!(health.disabled);
        assert!(!health.enabled_for(WgcUpdateMode::OrderedIncremental));
    }

    #[test]
    fn continuity_fault_limit_opens_ordered_circuit() {
        let mut health = OrderedHealth::default();
        for _ in 0..WGC_ORDERED_FAULT_LIMIT - 1 {
            health.record_fault(OrderedFault::Continuity);
            assert!(!health.disabled);
        }
        health.record_fault(OrderedFault::Continuity);
        assert!(health.disabled);
    }

    #[test]
    fn ordered_health_reset_closes_circuit() {
        let mut health = OrderedHealth::default();
        health.record_fault(OrderedFault::UnsupportedContract);
        health.reset();
        assert_eq!(health, OrderedHealth::default());
        assert!(health.enabled_for(WgcUpdateMode::OrderedIncremental));
    }

    #[test]
    fn known_device_loss_codes_are_retryable_access_loss() {
        for code in [
            DXGI_ERROR_ACCESS_LOST,
            DXGI_ERROR_DEVICE_HUNG,
            DXGI_ERROR_DEVICE_REMOVED,
            DXGI_ERROR_DEVICE_RESET,
            DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        ] {
            assert!(is_device_lost_hresult(code));
            assert!(matches!(
                map_platform_error(windows::core::Error::from_hresult(code), "test"),
                CaptureError::AccessLost
            ));
        }
    }
}
