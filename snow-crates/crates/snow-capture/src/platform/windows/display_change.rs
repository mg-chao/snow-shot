use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, LazyLock, Mutex, Weak, mpsc};
use std::time::{Duration, Instant};

use anyhow::Context;
use windows::Win32::Foundation::{
    CloseHandle, ERROR_CLASS_ALREADY_EXISTS, GetLastError, HANDLE, HWND, LPARAM, LRESULT, RECT,
    WAIT_FAILED, WAIT_OBJECT_0, WPARAM,
};
use windows::Win32::Graphics::Dxgi::Common::DXGI_MODE_ROTATION;
use windows::Win32::Graphics::Dxgi::IDXGIFactory1;
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Threading::{CreateEventW, INFINITE, SetEvent};
use windows::Win32::UI::WindowsAndMessaging::{
    CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW, MSG, MWMO_INPUTAVAILABLE,
    MsgWaitForMultipleObjectsEx, PM_REMOVE, PeekMessageW, QS_ALLINPUT, RegisterClassW,
    TranslateMessage, WM_CLOSE, WM_DISPLAYCHANGE, WM_QUIT, WNDCLASSW, WS_OVERLAPPED,
};

use crate::error::{CaptureError, CaptureResult, DisplayRefreshRetry};
use crate::monitor::{MonitorId, MonitorKey};

use super::display_color::{DisplayColors, HdrStatus};
use super::monitor::{HdrMonitorMetadata, ResolvedMonitor, hdr_to_sdr_params};

// Bound topology and incomplete HDR refreshes during capture without polling while idle.
const FALLBACK_FRESHNESS: Duration = Duration::from_secs(1);
const HDR_RETRY_INTERVAL: Duration = Duration::from_secs(1);
const REFRESH_RETRY_INTERVAL: Duration = Duration::from_secs(1);
const UNVALIDATED_GENERATION: u64 = u64::MAX;

/// Classify failures in display enumeration, without making unrelated platform
/// errors retryable or discarding the HRESULT and operation context.
fn is_transient_display_failure(error: &CaptureError) -> bool {
    use windows::Win32::Graphics::Dxgi::{
        DXGI_ERROR_ACCESS_LOST, DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET,
        DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, DXGI_ERROR_RESTRICT_TO_OUTPUT_STALE,
        DXGI_ERROR_SESSION_DISCONNECTED, DXGI_ERROR_WAIT_TIMEOUT,
    };

    match error {
        CaptureError::Platform(cause) => {
            cause
                .downcast_ref::<windows::core::Error>()
                .is_some_and(|error| {
                    matches!(
                        error.code(),
                        DXGI_ERROR_ACCESS_LOST
                            | DXGI_ERROR_DEVICE_REMOVED
                            | DXGI_ERROR_DEVICE_RESET
                            | DXGI_ERROR_NOT_CURRENTLY_AVAILABLE
                            | DXGI_ERROR_RESTRICT_TO_OUTPUT_STALE
                            | DXGI_ERROR_SESSION_DISCONNECTED
                            | DXGI_ERROR_WAIT_TIMEOUT
                    )
                })
        }
        _ => error.is_retryable(),
    }
}

struct DisplayRefreshFailure {
    generation: u64,
    retry_at: Instant,
    error: CaptureError,
}

impl DisplayRefreshFailure {
    fn new(generation: u64, cause: CaptureError, now: Instant) -> Self {
        let retry_at = now + REFRESH_RETRY_INTERVAL;
        let error = if is_transient_display_failure(&cause) {
            CaptureError::DisplayRefreshPending(Arc::new(DisplayRefreshRetry::new(cause, retry_at)))
        } else {
            cause
        };
        Self {
            generation,
            retry_at,
            error,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
struct DisplayMonitorTopology {
    key: MonitorKey,
    name: String,
    handle: isize,
    desktop_coordinates: RECT,
    rotation: DXGI_MODE_ROTATION,
    is_primary: bool,
}

#[derive(Clone, Debug)]
struct DisplayMonitorConfiguration {
    topology: DisplayMonitorTopology,
    hdr_metadata: HdrMonitorMetadata,
    retry_dxgi_color: bool,
    retry_sdr_white: bool,
}

#[derive(Default)]
struct DisplaySnapshot {
    factory: Option<IDXGIFactory1>,
    desktop_hdr: HdrStatus,
    monitors: Vec<MonitorId>,
    resolved: Vec<ResolvedMonitor>,
    configuration: Vec<DisplayMonitorConfiguration>,
    #[cfg(test)]
    factory_is_current: Option<Arc<AtomicBool>>,
}

impl DisplaySnapshot {
    fn enumerate() -> CaptureResult<Self> {
        let factory = super::monitor::create_display_factory()?;
        let mut colors = DisplayColors::query();
        let resolved = super::monitor::enumerate_resolved_with_colors(&factory, &mut colors)?;
        let desktop_hdr = colors.desktop_hdr(
            resolved
                .iter()
                .map(|monitor| (monitor.name.as_str(), monitor.hdr_metadata.hdr_enabled)),
        );
        let monitors = super::monitor::to_monitor_ids(&resolved);
        let configuration = resolved
            .iter()
            .zip(&monitors)
            .map(|(resolved, monitor)| DisplayMonitorConfiguration {
                topology: DisplayMonitorTopology {
                    key: resolved.key,
                    name: resolved.name.clone(),
                    handle: resolved.handle.0 as isize,
                    desktop_coordinates: resolved.desktop_coordinates,
                    rotation: resolved.rotation,
                    is_primary: monitor.is_primary(),
                },
                hdr_metadata: resolved.hdr_metadata,
                retry_dxgi_color: resolved.retry_dxgi_color,
                retry_sdr_white: resolved.retry_sdr_white,
            })
            .collect();
        Ok(Self {
            factory: Some(factory),
            desktop_hdr,
            monitors,
            resolved,
            configuration,
            #[cfg(test)]
            factory_is_current: None,
        })
    }

    fn factory_is_current(&self) -> bool {
        #[cfg(test)]
        if let Some(current) = &self.factory_is_current {
            return current.load(Ordering::Acquire);
        }
        self.factory
            .as_ref()
            .is_none_or(|factory| unsafe { factory.IsCurrent() }.as_bool())
    }

    fn same_configuration(&self, other: &Self) -> bool {
        // DXGI enumeration order and newly allocated COM interfaces do not change
        // capture geometry. Compare native identity, geometry and color metadata instead.
        self.configuration.len() == other.configuration.len()
            && self.configuration.iter().all(|monitor| {
                other.configuration.iter().any(|other| {
                    monitor.topology == other.topology
                        && hdr_to_sdr_params(monitor.hdr_metadata)
                            == hdr_to_sdr_params(other.hdr_metadata)
                })
            })
    }

    fn needs_hdr_retry(&self) -> bool {
        self.desktop_hdr == HdrStatus::Retry
            || self
                .configuration
                .iter()
                .any(|monitor| match monitor.hdr_metadata.hdr_enabled {
                    HdrStatus::Known(true) => monitor.retry_sdr_white || monitor.retry_dxgi_color,
                    HdrStatus::Retry => true,
                    HdrStatus::Known(false) | HdrStatus::Unavailable => false,
                })
    }

    fn retain_known_hdr(&mut self, previous: &Self) {
        if self.configuration.len() != previous.configuration.len()
            || !self.configuration.iter().all(|monitor| {
                previous
                    .configuration
                    .iter()
                    .any(|old| monitor.topology == old.topology)
            })
        {
            return;
        }
        for monitor in &mut self.configuration {
            if let Some(old) = previous
                .configuration
                .iter()
                .find(|old| monitor.topology == old.topology)
            {
                monitor.hdr_metadata.retain_missing_from(
                    old.hdr_metadata,
                    monitor.retry_dxgi_color,
                    monitor.retry_sdr_white,
                );
            }
        }
        for (resolved, monitor) in self.resolved.iter_mut().zip(&self.configuration) {
            resolved.hdr_metadata = monitor.hdr_metadata;
        }
    }
}

#[derive(Default)]
struct DisplayCacheState {
    snapshot: DisplaySnapshot,
    last_known_desktop_hdr: Arc<AtomicBool>,
    refreshed_at: Option<Instant>,
    refreshed_generation: Option<u64>,
    hdr_retry_at: Option<Instant>,
    failure: Option<DisplayRefreshFailure>,
    successful_refreshes: u64,
}

struct DisplayCacheShared {
    state: Mutex<DisplayCacheState>,
    generation: AtomicU64,
    validated_generation: AtomicU64,
    listening: AtomicBool,
    enumerate: Box<dyn Fn() -> CaptureResult<DisplaySnapshot> + Send + Sync>,
    clock: Box<dyn Fn() -> Instant + Send + Sync>,
}

// SAFETY: Native monitor handles are only queried, never destroyed here. DXGI interfaces
// support concurrent access, and cache snapshots/publication are protected by the mutex.
unsafe impl Send for DisplayCacheShared {}
unsafe impl Sync for DisplayCacheShared {}

impl DisplayCacheShared {
    fn new(
        enumerate: impl Fn() -> CaptureResult<DisplaySnapshot> + Send + Sync + 'static,
        clock: impl Fn() -> Instant + Send + Sync + 'static,
        last_known_desktop_hdr: Arc<AtomicBool>,
    ) -> Self {
        Self {
            state: Mutex::new(DisplayCacheState {
                last_known_desktop_hdr,
                ..Default::default()
            }),
            generation: AtomicU64::new(0),
            validated_generation: AtomicU64::new(UNVALIDATED_GENERATION),
            listening: AtomicBool::new(false),
            enumerate: Box::new(enumerate),
            clock: Box::new(clock),
        }
    }

    fn invalidate(&self) -> u64 {
        self.generation.fetch_add(1, Ordering::AcqRel) + 1
    }

    fn listener_stopped(&self) {
        // Only the worker retires its subscription, and recovery joins it before
        // replacement. Publish invalidation before making recovery eligible.
        if self.listening.load(Ordering::Acquire) {
            self.invalidate();
            self.listening.store(false, Ordering::Release);
        }
    }

    fn read<R>(
        &self,
        force: bool,
        consume: impl FnOnce(&DisplayCacheState) -> R,
    ) -> CaptureResult<R> {
        // Serialize enumeration as well as publication. Window callbacks only invalidate
        // atomics, so an older enumeration cannot overwrite a newer refresh or block the pump.
        let mut state = self.state.lock().map_err(|_| {
            CaptureError::platform(anyhow::anyhow!("display cache mutex was poisoned"))
        })?;
        let mut generation = self.generation.load(Ordering::Acquire);
        let listening = self.listening.load(Ordering::Acquire);
        // Display-change messages cover topology. DXGI also tracks color-only changes.
        let factory_stale = !force
            && state.refreshed_generation == Some(generation)
            && !state.snapshot.factory_is_current();
        if !force
            && listening
            && state.refreshed_generation == Some(generation)
            && state.hdr_retry_at.is_none()
            && state.failure.is_none()
            && !factory_stale
        {
            return Ok(consume(&state));
        }
        let now = (self.clock)();
        let topology_expired = !listening
            && state
                .refreshed_at
                .is_none_or(|at| now.duration_since(at) >= FALLBACK_FRESHNESS);
        let hdr_retry_due = state.hdr_retry_at.is_some_and(|retry_at| now >= retry_at);
        if force {
            generation = self.invalidate();
        }
        let topology_refresh = force
            || topology_expired
            || factory_stale
            || state.refreshed_generation != Some(generation)
            || state.failure.is_some();
        if topology_refresh || hdr_retry_due {
            if !force
                && let Some(failure) = &state.failure
                && failure.generation == generation
                && now < failure.retry_at
            {
                return Err(failure.error.clone());
            }
            let can_reuse_snapshot = || {
                !topology_refresh
                    && listening
                    && self.listening.load(Ordering::Acquire)
                    && self.generation.load(Ordering::Acquire) == generation
            };
            let mut snapshot = match (self.enumerate)() {
                Ok(snapshot) => snapshot,
                Err(error) => {
                    let failed_at = (self.clock)();
                    if can_reuse_snapshot() {
                        // A metadata retry is optional while the subscribed topology is current.
                        state.hdr_retry_at = Some(failed_at + HDR_RETRY_INTERVAL);
                        return Ok(consume(&state));
                    }
                    let failure = DisplayRefreshFailure::new(generation, error, failed_at);
                    let error = failure.error.clone();
                    state.failure = Some(failure);
                    // A stale factory can fail validation without a listener generation change.
                    self.validated_generation
                        .store(UNVALIDATED_GENERATION, Ordering::Release);
                    return Err(error);
                }
            };
            // Retry decisions follow this query even when capture can still use older values.
            let needs_hdr_retry = snapshot.needs_hdr_retry();
            if can_reuse_snapshot() {
                snapshot.retain_known_hdr(&state.snapshot);
            }
            let last_known = state.last_known_desktop_hdr.load(Ordering::Relaxed);
            let desktop_hdr = snapshot.desktop_hdr.value().unwrap_or(last_known);
            if state.refreshed_generation == Some(generation)
                && (last_known != desktop_hdr || !state.snapshot.same_configuration(&snapshot))
            {
                // A scheduled refresh only invalidates capture resources when its configuration
                // changes. Do not consume a concurrent notification:
                // that newer generation must remain dirty for the next lookup.
                if self
                    .generation
                    .compare_exchange(
                        generation,
                        generation + 1,
                        Ordering::AcqRel,
                        Ordering::Acquire,
                    )
                    .is_ok()
                {
                    generation += 1;
                }
            }
            let refreshed_at = (self.clock)();
            state.hdr_retry_at = needs_hdr_retry.then(|| refreshed_at + HDR_RETRY_INTERVAL);
            state.snapshot = snapshot;
            state
                .last_known_desktop_hdr
                .store(desktop_hdr, Ordering::Relaxed);
            state.refreshed_at = Some(refreshed_at);
            // A notification arriving during enumeration remains dirty for the next read.
            state.refreshed_generation = Some(generation);
            state.failure = None;
            state.successful_refreshes += 1;
            // Incomplete HDR metadata keeps generation-only readers on the rate-limited path.
            let validated_generation = if state.hdr_retry_at.is_some() {
                UNVALIDATED_GENERATION
            } else {
                generation
            };
            self.validated_generation
                .store(validated_generation, Ordering::Release);
        }
        Ok(consume(&state))
    }
}

/// Event-driven with a healthy listener and complete HDR metadata.
/// Falls back to bounded, on-demand refresh when either is unavailable.
/// The worker owns only shared cache state, never the owner of its join handle.
pub(crate) struct DisplayInfoCache {
    shared: Arc<DisplayCacheShared>,
    listener: Mutex<ListenerRecovery>,
}

struct ListenerRecovery {
    listener: Option<DisplayListener>,
    start: Box<dyn Fn(Arc<DisplayCacheShared>) -> CaptureResult<DisplayListener> + Send + Sync>,
    last_attempt: Option<(u64, Instant)>,
}

// Concurrent desktop and targeted screenshots use the same observation. Between owners only
// the last confirmed mode survives; releasing the last cache joins the listener and drops DXGI.
#[derive(Default)]
struct ScreenshotDisplays {
    cache: Mutex<Weak<DisplayInfoCache>>,
    last_known_hdr: Arc<AtomicBool>,
}

impl ScreenshotDisplays {
    fn acquire(
        &self,
        create: impl FnOnce(Arc<AtomicBool>) -> CaptureResult<Arc<DisplayInfoCache>>,
    ) -> CaptureResult<Arc<DisplayInfoCache>> {
        let mut slot = self
            .cache
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        if let Some(cache) = slot.upgrade() {
            return Ok(cache);
        }
        let cache = create(Arc::clone(&self.last_known_hdr))?;
        *slot = Arc::downgrade(&cache);
        Ok(cache)
    }
}

pub(super) fn screenshot_display_cache() -> CaptureResult<Arc<DisplayInfoCache>> {
    static DISPLAYS: LazyLock<ScreenshotDisplays> = LazyLock::new(ScreenshotDisplays::default);
    DISPLAYS.acquire(DisplayInfoCache::with_hdr_history)
}

impl DisplayInfoCache {
    pub(crate) fn new() -> CaptureResult<Arc<Self>> {
        Self::with_hdr_history(Arc::default())
    }

    fn with_hdr_history(history: Arc<AtomicBool>) -> CaptureResult<Arc<Self>> {
        let shared = DisplayCacheShared::new(DisplaySnapshot::enumerate, Instant::now, history);
        Self::with_listener(Arc::new(shared), |shared| {
            DisplayListener::start(shared, run_message_loop)
        })
    }

    fn with_listener(
        shared: Arc<DisplayCacheShared>,
        start: impl Fn(Arc<DisplayCacheShared>) -> CaptureResult<DisplayListener>
        + Send
        + Sync
        + 'static,
    ) -> CaptureResult<Arc<Self>> {
        // Arm the listener before the first enumeration. Otherwise discovery takes
        // a second snapshot to cover the gap between enumeration and subscription.
        let initial = (!shared.listening.load(Ordering::Acquire)).then(|| {
            let started_at = (shared.clock)();
            let listener = match start(Arc::clone(&shared)) {
                Ok(listener) => Some(listener),
                Err(error) => {
                    eprintln!("Display listener startup failed; refreshing on demand: {error}");
                    None
                }
            };
            (started_at, listener)
        });
        let refreshed = shared.read(true, |state| state.successful_refreshes)?;
        let (listener, last_attempt) = initial.map_or((None, None), |(started_at, listener)| {
            (listener, Some((refreshed, started_at)))
        });
        Ok(Arc::new(Self {
            shared,
            listener: Mutex::new(ListenerRecovery {
                listener,
                start: Box::new(start),
                last_attempt,
            }),
        }))
    }

    fn restore_listener(&self, refreshed: u64) {
        if self.shared.listening.load(Ordering::Acquire) {
            return;
        }
        let mut recovery = self
            .listener
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        let now = (self.shared.clock)();
        if self.shared.listening.load(Ordering::Acquire)
            || recovery.last_attempt.is_some_and(|(attempted, at)| {
                refreshed <= attempted || now.duration_since(at) < REFRESH_RETRY_INTERVAL
            })
        {
            return;
        }
        recovery.last_attempt = Some((refreshed, now));
        // Join the retired worker before starting its replacement. Otherwise its exit
        // guard could mark the new listener as unavailable. No cache lock is held here.
        recovery.listener.take();
        match (recovery.start)(Arc::clone(&self.shared)) {
            Ok(listener) => {
                recovery.listener = Some(listener);
                // Enumeration preceded subscription. Revalidate after arming so a display
                // change in that gap cannot leave a permanently stale event-driven cache.
                self.shared.invalidate();
            }
            Err(error) => {
                // A failed restart must not dirty every successful fallback snapshot:
                // capture remains usable, and the cooldown bounds repeated startup failures.
                eprintln!("Display listener startup failed; refreshing on demand: {error}");
            }
        }
    }

    fn read<R>(
        &self,
        force: bool,
        consume: impl FnOnce(&DisplayCacheState) -> R,
    ) -> CaptureResult<R> {
        if self.shared.listening.load(Ordering::Acquire) {
            return self.shared.read(force, consume);
        }
        let refreshed = self
            .shared
            .read(force, |state| state.successful_refreshes)?;
        self.restore_listener(refreshed);
        self.shared.read(false, consume)
    }

    pub(crate) fn generation(&self) -> u64 {
        self.shared.generation.load(Ordering::Acquire)
    }

    pub(crate) fn checked_generation(&self) -> CaptureResult<u64> {
        let generation = self.generation();
        if self.shared.listening.load(Ordering::Acquire)
            && self.shared.validated_generation.load(Ordering::Acquire) == generation
        {
            // A healthy, validated subscription keeps per-frame checks on atomics:
            // no mutex, clock read, enumeration or snapshot cloning.
            return Ok(generation);
        }
        self.read(false, |state| state.refreshed_generation.unwrap())
    }

    pub(super) fn desktop_screenshot_configuration(&self) -> CaptureResult<(u64, bool)> {
        self.read(false, |state| {
            (
                state.refreshed_generation.unwrap(),
                state.last_known_desktop_hdr.load(Ordering::Relaxed),
            )
        })
    }

    pub(crate) fn monitors(&self) -> CaptureResult<Vec<MonitorId>> {
        self.read(false, |state| state.snapshot.monitors.clone())
    }

    pub(crate) fn resolved(&self) -> CaptureResult<Vec<ResolvedMonitor>> {
        self.read(false, |state| state.snapshot.resolved.clone())
    }

    pub(crate) fn refresh(&self) -> CaptureResult<()> {
        self.read(true, |_| ())
    }
}

impl Drop for DisplayInfoCache {
    fn drop(&mut self) {
        // Stop/join before releasing the owner's shared state. The worker also holds an
        // Arc, including on startup failure and unwinding paths.
        self.listener
            .get_mut()
            .unwrap_or_else(|error| error.into_inner())
            .listener
            .take();
    }
}

struct StopEvent(HANDLE);
// SAFETY: The event is only signaled/waited on across threads and remains open until
// both the listener owner and the worker have released their Arc.
unsafe impl Send for StopEvent {}
unsafe impl Sync for StopEvent {}

impl StopEvent {
    fn new() -> CaptureResult<Self> {
        unsafe { CreateEventW(None, true, false, None) }
            .map(Self)
            .context("CreateEventW for display listener failed")
            .map_err(CaptureError::platform)
    }
}

impl Drop for StopEvent {
    fn drop(&mut self) {
        unsafe {
            let _ = CloseHandle(self.0);
        }
    }
}

struct DisplayListener {
    stop: Arc<StopEvent>,
    join: Option<std::thread::JoinHandle<()>>,
    #[cfg(test)]
    hwnd: isize,
}

impl DisplayListener {
    fn start(
        shared: Arc<DisplayCacheShared>,
        pump: fn(&StopEvent) -> CaptureResult<()>,
    ) -> CaptureResult<Self> {
        let stop = Arc::new(StopEvent::new()?);
        let worker_stop = Arc::clone(&stop);
        let (ready_tx, ready_rx) = mpsc::channel();
        let join = std::thread::Builder::new()
            .name("snow-display-change-listener".to_owned())
            .spawn(move || {
                struct ListenerState(Arc<DisplayCacheShared>);
                impl Drop for ListenerState {
                    fn drop(&mut self) {
                        self.0.listener_stopped();
                    }
                }
                let _state = ListenerState(Arc::clone(&shared));
                let window = match create_listener_window(Arc::as_ptr(&shared) as usize) {
                    Ok(hwnd) => ListenerWindow(hwnd),
                    Err(error) => {
                        let _ = ready_tx.send(Err(error));
                        return;
                    }
                };
                // Publish from the worker, before readiness, so an early failure can never
                // be overwritten by the caller marking a dead listener as running.
                shared.listening.store(true, Ordering::Release);
                if ready_tx.send(Ok(window.0.0 as isize)).is_err() {
                    return;
                }
                if let Err(error) = pump(&worker_stop) {
                    eprintln!("Display listener stopped; refreshing on demand: {error}");
                }
            })
            .context("spawning display listener failed")
            .map_err(CaptureError::platform)?;
        let ready = ready_rx.recv();
        let hwnd = match ready {
            Ok(Ok(hwnd)) => hwnd,
            result => {
                let _ = join.join();
                return Err(match result {
                    Ok(Err(error)) => error,
                    _ => CaptureError::platform(anyhow::anyhow!(
                        "display listener exited before readiness"
                    )),
                });
            }
        };
        #[cfg(not(test))]
        let _ = hwnd;
        Ok(Self {
            stop,
            join: Some(join),
            #[cfg(test)]
            hwnd,
        })
    }
}

impl Drop for DisplayListener {
    fn drop(&mut self) {
        // This wakeup is independent of HWND lifetime and cannot be lost in a full queue.
        if let Err(error) = unsafe { SetEvent(self.stop.0) } {
            eprintln!("Signaling display listener shutdown failed: {error}");
        }
        if let Some(join) = self.join.take()
            && join.join().is_err()
        {
            eprintln!("Display listener panicked; refreshing on demand");
        }
    }
}

struct ListenerWindow(HWND);
impl Drop for ListenerWindow {
    fn drop(&mut self) {
        unsafe {
            let _ = DestroyWindow(self.0);
        }
    }
}

const CLASS_NAME: &str = "SnowCaptureDisplayChangeListener";

fn create_listener_window(cache_ptr: usize) -> CaptureResult<HWND> {
    let class_name_wide: Vec<u16> = CLASS_NAME
        .encode_utf16()
        .chain(std::iter::once(0))
        .collect();
    let hinstance = unsafe { GetModuleHandleW(None) }
        .context("GetModuleHandleW failed")
        .map_err(CaptureError::platform)?;
    let wc = WNDCLASSW {
        lpfnWndProc: Some(display_change_wnd_proc),
        hInstance: hinstance.into(),
        lpszClassName: windows::core::PCWSTR(class_name_wide.as_ptr()),
        ..Default::default()
    };
    if unsafe { RegisterClassW(&wc) } == 0 {
        let error = unsafe { GetLastError() };
        if error != ERROR_CLASS_ALREADY_EXISTS {
            return Err(CaptureError::platform(anyhow::anyhow!(
                "RegisterClassW failed: {}",
                error.0
            )));
        }
    }
    unsafe {
        CreateWindowExW(
            Default::default(),
            windows::core::PCWSTR(class_name_wide.as_ptr()),
            windows::core::PCWSTR::null(),
            WS_OVERLAPPED,
            0,
            0,
            0,
            0,
            // Message-only windows do not receive WM_DISPLAYCHANGE broadcasts.
            None,
            None,
            Some(hinstance.into()),
            Some(cache_ptr as *const std::ffi::c_void),
        )
    }
    .context("CreateWindowExW for display change listener failed")
    .map_err(CaptureError::platform)
}

#[derive(Clone, Copy)]
enum Wake {
    Stop,
    Messages,
}

fn run_message_loop(stop: &StopEvent) -> CaptureResult<()> {
    pump_messages(
        || {
            let result = unsafe {
                MsgWaitForMultipleObjectsEx(
                    Some(&[stop.0]),
                    INFINITE,
                    QS_ALLINPUT,
                    MWMO_INPUTAVAILABLE,
                )
            };
            if result == WAIT_OBJECT_0 {
                return Ok(Wake::Stop);
            }
            if result.0 == WAIT_OBJECT_0.0 + 1 {
                return Ok(Wake::Messages);
            }
            let error = if result == WAIT_FAILED {
                anyhow::Error::new(windows::core::Error::from_thread())
                    .context("waiting for display listener messages failed")
            } else {
                anyhow::anyhow!("unexpected display listener wait result: {}", result.0)
            };
            Err(CaptureError::platform(error))
        },
        |msg| unsafe { PeekMessageW(msg, None, 0, 0, PM_REMOVE).as_bool() },
        |msg| unsafe {
            let _ = TranslateMessage(msg);
            DispatchMessageW(msg);
        },
    )
}

fn pump_messages(
    mut wait: impl FnMut() -> CaptureResult<Wake>,
    mut next: impl FnMut(&mut MSG) -> bool,
    mut dispatch: impl FnMut(&MSG),
) -> CaptureResult<()> {
    loop {
        match wait()? {
            Wake::Stop => return Ok(()),
            Wake::Messages => {
                let mut msg = MSG::default();
                // Return to the stop-aware wait even during a message flood. System
                // wakeups can also have no queued message; never use a blocking GetMessage.
                for _ in 0..64 {
                    if !next(&mut msg) {
                        break;
                    }
                    if msg.message == WM_QUIT {
                        return Err(CaptureError::WorkerDead);
                    }
                    dispatch(&msg);
                }
            }
        }
    }
}

unsafe extern "system" fn display_change_wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    use windows::Win32::UI::WindowsAndMessaging::{
        CREATESTRUCTW, GWLP_USERDATA, GetWindowLongPtrW, PostQuitMessage, SetWindowLongPtrW,
        WM_CREATE,
    };
    match msg {
        WM_DISPLAYCHANGE => {
            let ptr = unsafe { GetWindowLongPtrW(hwnd, GWLP_USERDATA) };
            if ptr != 0 {
                let cache = unsafe { &*(ptr as *const DisplayCacheShared) };
                // Keep notifications cheap. The next capture/read performs the fallible
                // enumeration and cannot silently reuse a known-stale nonempty snapshot.
                cache.invalidate();
            }
            LRESULT(0)
        }
        WM_CLOSE => {
            unsafe {
                PostQuitMessage(0);
            }
            LRESULT(0)
        }
        WM_CREATE => {
            let create_struct = unsafe { &*(lparam.0 as *const CREATESTRUCTW) };
            unsafe {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, create_struct.lpCreateParams as isize);
            }
            unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) }
        }
        _ => unsafe { DefWindowProcW(hwnd, msg, wparam, lparam) },
    }
}

#[cfg(test)]
mod stream_tests;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::region::MonitorLayout;
    use windows::Win32::UI::WindowsAndMessaging::{
        EnumWindows, IsWindowVisible, SMTO_ABORTIFHUNG, SendMessageTimeoutW,
    };
    use windows::core::BOOL;

    use std::cell::Cell;
    use std::sync::atomic::AtomicUsize;

    fn access_lost_retry(error: CaptureError) -> Arc<DisplayRefreshRetry> {
        let CaptureError::DisplayRefreshPending(retry) = error else {
            panic!("expected a scheduled display refresh, got {error}");
        };
        assert!(matches!(retry.cause(), CaptureError::AccessLost));
        retry
    }

    #[test]
    fn cached_failure_keeps_its_attempt_identity_and_deadline() {
        let fixture = Fixture::new();
        let cache = fixture.fallback_cache();
        cache.checked_generation().unwrap();
        fixture.fail.store(true, Ordering::SeqCst);
        fixture.shared.invalidate();
        let now = *fixture.now.lock().unwrap();
        let first = access_lost_retry(cache.checked_generation().unwrap_err());
        assert_eq!(first.retry_at(), now + REFRESH_RETRY_INTERVAL);
        fixture.advance(REFRESH_RETRY_INTERVAL / 2);
        let cached = access_lost_retry(cache.monitors().unwrap_err());
        assert!(Arc::ptr_eq(&first, &cached));
        fixture.advance(REFRESH_RETRY_INTERVAL / 2);
        let next = access_lost_retry(cache.checked_generation().unwrap_err());
        assert!(!Arc::ptr_eq(&first, &next));
        assert_eq!(next.retry_at(), first.retry_at() + REFRESH_RETRY_INTERVAL);

        // An explicit refresh is a distinct attempt even at the same clock instant.
        let forced = access_lost_retry(cache.refresh().unwrap_err());
        assert!(!Arc::ptr_eq(&next, &forced));
        assert_eq!(next.retry_at(), forced.retry_at());
    }

    #[test]
    fn display_transition_errors_preserve_diagnostics_and_retry_only_known_failures() {
        use windows::Win32::Foundation::{E_ACCESSDENIED, E_INVALIDARG, E_OUTOFMEMORY};
        use windows::Win32::Graphics::Dxgi::{
            DXGI_ERROR_ACCESS_LOST, DXGI_ERROR_DEVICE_HUNG, DXGI_ERROR_DEVICE_REMOVED,
            DXGI_ERROR_DEVICE_RESET, DXGI_ERROR_INVALID_CALL, DXGI_ERROR_NOT_CURRENTLY_AVAILABLE,
            DXGI_ERROR_RESTRICT_TO_OUTPUT_STALE, DXGI_ERROR_SESSION_DISCONNECTED,
            DXGI_ERROR_UNSUPPORTED, DXGI_ERROR_WAIT_TIMEOUT,
        };

        let now = Instant::now();
        for (code, transient) in [
            (DXGI_ERROR_ACCESS_LOST, true),
            (DXGI_ERROR_DEVICE_REMOVED, true),
            (DXGI_ERROR_DEVICE_RESET, true),
            (DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, true),
            (DXGI_ERROR_RESTRICT_TO_OUTPUT_STALE, true),
            (DXGI_ERROR_SESSION_DISCONNECTED, true),
            (DXGI_ERROR_WAIT_TIMEOUT, true),
            (E_ACCESSDENIED, false),
            (E_INVALIDARG, false),
            (E_OUTOFMEMORY, false),
            (DXGI_ERROR_INVALID_CALL, false),
            (DXGI_ERROR_DEVICE_HUNG, false),
            (DXGI_ERROR_UNSUPPORTED, false),
        ] {
            let cause = CaptureError::platform(
                anyhow::Error::new(windows::core::Error::from_hresult(code))
                    .context("EnumOutputs on adapter 0 failed"),
            );
            let message = cause.to_string();
            let error = DisplayRefreshFailure::new(1, cause, now).error;
            assert_eq!(error.is_retryable(), transient, "{code:?}");
            assert!(error.to_string().contains(&message));
            if let CaptureError::DisplayRefreshPending(retry) = error {
                assert_eq!(retry.retry_at(), now + REFRESH_RETRY_INTERVAL);
                let CaptureError::Platform(source) = retry.cause() else {
                    panic!("must preserve native cause");
                };
                assert_eq!(
                    source
                        .downcast_ref::<windows::core::Error>()
                        .unwrap()
                        .code(),
                    code
                );
            }
        }
        for cause in [
            CaptureError::PermissionDenied,
            CaptureError::Canceled,
            CaptureError::InvalidConfig("bad config".into()),
            CaptureError::platform(anyhow::anyhow!("unknown driver failure")),
        ] {
            let message = cause.to_string();
            let error = DisplayRefreshFailure::new(1, cause, now).error;
            assert!(!error.is_retryable());
            assert_eq!(error.to_string(), message);
        }
    }

    struct Fixture {
        shared: Arc<DisplayCacheShared>,
        now: Arc<Mutex<Instant>>,
        calls: Arc<AtomicUsize>,
        clock_reads: Arc<AtomicUsize>,
        fail: Arc<AtomicBool>,
        configuration: Arc<Mutex<Vec<DisplayMonitorConfiguration>>>,
        desktop_hdr: Arc<Mutex<HdrStatus>>,
        factory_is_current: Arc<AtomicBool>,
    }

    impl Fixture {
        fn new() -> Self {
            Self::with_history(Arc::default())
        }

        fn with_history(history: Arc<AtomicBool>) -> Self {
            let now = Arc::new(Mutex::new(Instant::now()));
            let calls = Arc::new(AtomicUsize::new(0));
            let clock_reads = Arc::new(AtomicUsize::new(0));
            let fail = Arc::new(AtomicBool::new(false));
            let configuration = Arc::new(Mutex::new(Vec::<DisplayMonitorConfiguration>::new()));
            let desktop_hdr = Arc::new(Mutex::new(HdrStatus::Unavailable));
            let factory_is_current = Arc::new(AtomicBool::new(true));
            let shared = Arc::new(DisplayCacheShared::new(
                {
                    let calls = Arc::clone(&calls);
                    let fail = Arc::clone(&fail);
                    let configuration = Arc::clone(&configuration);
                    let desktop_hdr = Arc::clone(&desktop_hdr);
                    let factory_is_current = Arc::clone(&factory_is_current);
                    move || {
                        calls.fetch_add(1, Ordering::SeqCst);
                        if fail.load(Ordering::SeqCst) {
                            Err(CaptureError::AccessLost)
                        } else {
                            let configuration = configuration.lock().unwrap().clone();
                            let monitors = configuration
                                .iter()
                                .map(|monitor| {
                                    let topology = &monitor.topology;
                                    MonitorId::from_parts(
                                        topology.key.adapter_luid,
                                        topology.key.output_id,
                                        topology.handle,
                                        &topology.name,
                                        topology.is_primary,
                                    )
                                })
                                .collect();
                            factory_is_current.store(true, Ordering::Release);
                            Ok(DisplaySnapshot {
                                monitors,
                                configuration,
                                desktop_hdr: *desktop_hdr.lock().unwrap(),
                                factory_is_current: Some(Arc::clone(&factory_is_current)),
                                ..Default::default()
                            })
                        }
                    }
                },
                {
                    let now = Arc::clone(&now);
                    let clock_reads = Arc::clone(&clock_reads);
                    move || {
                        clock_reads.fetch_add(1, Ordering::SeqCst);
                        *now.lock().unwrap()
                    }
                },
                history,
            ));
            Self {
                shared,
                now,
                calls,
                clock_reads,
                fail,
                configuration,
                desktop_hdr,
                factory_is_current,
            }
        }
        fn advance(&self, duration: Duration) {
            *self.now.lock().unwrap() += duration;
        }
        fn calls(&self) -> usize {
            self.calls.load(Ordering::SeqCst)
        }
        fn fallback_cache(&self) -> Arc<DisplayInfoCache> {
            DisplayInfoCache::with_listener(Arc::clone(&self.shared), |_| {
                Err(CaptureError::WorkerDead)
            })
            .unwrap()
        }

        fn healthy_cache(&self) -> Arc<DisplayInfoCache> {
            self.shared.listening.store(true, Ordering::Release);
            DisplayInfoCache::with_listener(Arc::clone(&self.shared), |_| {
                unreachable!("the listener is already healthy")
            })
            .unwrap()
        }
    }

    fn monitor_configuration(output_id: u64) -> DisplayMonitorConfiguration {
        DisplayMonitorConfiguration {
            topology: DisplayMonitorTopology {
                key: MonitorKey {
                    adapter_luid: 1,
                    output_id,
                },
                name: format!("display-{output_id}"),
                handle: output_id as isize,
                desktop_coordinates: RECT {
                    left: 0,
                    top: 0,
                    right: 1920,
                    bottom: 1080,
                },
                rotation: DXGI_MODE_ROTATION(1),
                is_primary: true,
            },
            hdr_metadata: HdrMonitorMetadata {
                hdr_enabled: HdrStatus::Known(false),
                ..HdrMonitorMetadata::default()
            },
            retry_dxgi_color: false,
            retry_sdr_white: false,
        }
    }

    fn cached_hdr(cache: &DisplayInfoCache, output_id: u64) -> HdrMonitorMetadata {
        cache
            .shared
            .read(false, |state| {
                state
                    .snapshot
                    .configuration
                    .iter()
                    .find(|monitor| monitor.topology.key.output_id == output_id)
                    .unwrap()
                    .hdr_metadata
            })
            .unwrap()
    }

    #[test]
    fn desktop_screenshot_auto_refreshes_a_prepared_capturer_without_notifications() {
        use crate::backend::{CaptureBackendKind, MonitorCapturer};
        use crate::frame::Frame;
        use crate::platform::windows::AutomaticWindowsCapturer;
        use crate::platform::windows::monitor::MonitorResolver;

        struct PreparedBackend;
        impl MonitorCapturer for PreparedBackend {
            fn capture(&mut self, _: Option<Frame>) -> CaptureResult<Frame> {
                unreachable!("no native frame is needed to verify preparation")
            }
        }

        let fixture = Fixture::new();
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(false);
        let cache = fixture.healthy_cache();
        let resolver = Arc::new(MonitorResolver::with_display_cache(Arc::clone(&cache)));
        let monitor = cache.monitors().unwrap().remove(0);
        let mut capturer =
            AutomaticWindowsCapturer::for_desktop_screenshot(resolver, monitor).unwrap();
        assert_eq!(capturer.candidates[0].kind, CaptureBackendKind::Gdi);
        let calls = fixture.calls();

        for (hdr, expected) in [
            (true, CaptureBackendKind::WindowsGraphicsCapture),
            (false, CaptureBackendKind::Gdi),
        ] {
            capturer.candidates[0].capturer = Some(Box::new(PreparedBackend));
            capturer.prewarm_environment().unwrap();
            let generation = cache.generation();

            // Keep geometry identical. This also covers HDR targets without a DXGI output.
            *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(hdr);
            fixture.factory_is_current.store(false, Ordering::Release);
            capturer.refresh_topology_state().unwrap();

            assert!(cache.generation() > generation);
            assert_eq!(capturer.candidates[0].kind, expected);
            assert!(
                capturer
                    .candidates
                    .iter()
                    .all(|candidate| candidate.capturer.is_none())
            );
        }
        assert_eq!(fixture.calls(), calls + 2);
    }

    #[test]
    fn desktop_and_targeted_screenshots_share_last_known_hdr_across_owners() {
        use super::super::WindowsBackend;
        use crate::ScreenshotBackendPreference::DisplayAuto;
        use crate::backend::{CaptureBackendKind::WindowsGraphicsCapture, CaptureMode};

        let displays = ScreenshotDisplays::default();
        let fixture = Fixture::with_history(Arc::clone(&displays.last_known_hdr));
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(true);
        let cache = displays.acquire(|_| Ok(fixture.healthy_cache())).unwrap();
        let monitor = cache.monitors().unwrap().remove(0);
        let desktop = WindowsBackend::with_screenshot_cache(DisplayAuto, Arc::clone(&cache));
        let preferred = |backend: &WindowsBackend| {
            backend
                .create_auto_capturer(&monitor, CaptureMode::Snapshot)
                .unwrap()
                .candidates[0]
                .kind
        };
        assert_eq!(preferred(&desktop), WindowsGraphicsCapture);

        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Retry;
        fixture.factory_is_current.store(false, Ordering::Release);
        let targeted = displays
            .acquire(|_| panic!("the desktop owns the cache"))
            .unwrap();
        assert!(Arc::ptr_eq(&cache, &targeted));
        assert_eq!(
            preferred(&WindowsBackend::with_screenshot_cache(
                DisplayAuto,
                targeted
            )),
            WindowsGraphicsCapture
        );
        assert_eq!(preferred(&desktop), WindowsGraphicsCapture);
        drop(desktop);
        drop(cache);
        assert!(displays.cache.lock().unwrap().upgrade().is_none());

        let reopened = displays
            .acquire(|history| {
                let fresh = Fixture::with_history(history);
                fresh
                    .configuration
                    .lock()
                    .unwrap()
                    .push(monitor_configuration(1));
                *fresh.desktop_hdr.lock().unwrap() = HdrStatus::Unavailable;
                Ok(fresh.healthy_cache())
            })
            .unwrap();
        assert_eq!(
            preferred(&WindowsBackend::with_screenshot_cache(
                DisplayAuto,
                reopened
            )),
            WindowsGraphicsCapture
        );
    }

    #[test]
    fn explicit_screenshot_backends_refresh_color_without_changing_priority() {
        use super::super::WindowsBackend;
        use crate::ScreenshotBackendPreference::Backend;
        use crate::backend::{
            CaptureBackendKind::{DxgiDuplication, WindowsGraphicsCapture},
            CaptureMode,
        };

        for kind in [WindowsGraphicsCapture, DxgiDuplication] {
            let fixture = Fixture::new();
            fixture
                .configuration
                .lock()
                .unwrap()
                .push(monitor_configuration(1));
            let cache = fixture.healthy_cache();
            let monitor = cache.monitors().unwrap().remove(0);
            let backend = WindowsBackend::with_screenshot_cache(Backend(kind), Arc::clone(&cache));
            let mut capturer = backend
                .create_auto_capturer(&monitor, CaptureMode::Snapshot)
                .unwrap();
            let generation = capturer.topology_generation;
            assert!(hdr_to_sdr_params(cached_hdr(&cache, 1)).is_none());

            fixture.configuration.lock().unwrap()[0]
                .hdr_metadata
                .hdr_enabled = HdrStatus::Known(true);
            fixture.factory_is_current.store(false, Ordering::Release);
            capturer.refresh_topology_state().unwrap();

            assert_ne!(generation, capturer.topology_generation);
            assert_eq!(capturer.candidates[0].kind, kind);
            assert!(hdr_to_sdr_params(cached_hdr(&cache, 1)).is_some());
        }
    }

    #[test]
    fn continuous_capture_keeps_default_order_on_an_sdr_screenshot_system() {
        use super::super::WindowsBackend;
        use crate::backend::{CaptureBackendKind::Gdi, CaptureMode, DEFAULT_AUTO_BACKEND_PRIORITY};
        let fixture = Fixture::new();
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(false);
        let cache = fixture.healthy_cache();
        let monitor = cache.monitors().unwrap().remove(0);
        let backend = WindowsBackend::with_screenshot_cache(
            crate::ScreenshotBackendPreference::DisplayAuto,
            cache,
        );
        let capture = |mode| backend.create_auto_capturer(&monitor, mode).unwrap();
        assert_eq!(capture(CaptureMode::Snapshot).candidates[0].kind, Gdi);
        assert!(
            capture(CaptureMode::Continuous)
                .candidates
                .iter()
                .map(|c| c.kind)
                .eq(DEFAULT_AUTO_BACKEND_PRIORITY)
        );
    }

    #[test]
    fn failed_color_refresh_invalidates_generation_only_readers() {
        let fixture = Fixture::new();
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        let cache = fixture.healthy_cache();
        cache.checked_generation().unwrap();
        fixture.factory_is_current.store(false, Ordering::Release);
        fixture.fail.store(true, Ordering::Release);
        assert!(cache.desktop_screenshot_configuration().is_err());
        let attempts = fixture.calls();
        assert!(cache.checked_generation().is_err());
        assert_eq!(fixture.calls(), attempts);
        fixture.advance(REFRESH_RETRY_INTERVAL);
        fixture.fail.store(false, Ordering::Release);
        cache.checked_generation().unwrap();
        assert_eq!(fixture.calls(), attempts + 1);
    }

    #[test]
    fn unavailable_hdr_waits_for_invalidation_instead_of_retrying() {
        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata.hdr_enabled = HdrStatus::Unavailable;
        fixture.configuration.lock().unwrap().push(display);
        let cache = fixture.healthy_cache();
        let snapshot = cache.desktop_screenshot_configuration().unwrap();
        let calls = fixture.calls();
        for _ in 0..3 {
            fixture.advance(HDR_RETRY_INTERVAL);
            assert_eq!(cache.desktop_screenshot_configuration().unwrap(), snapshot);
        }
        assert_eq!(fixture.calls(), calls);
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(true);
        fixture.factory_is_current.store(false, Ordering::Release);
        assert!(cache.desktop_screenshot_configuration().unwrap().1);
        assert_eq!(fixture.calls(), calls + 1);
    }

    #[test]
    fn desktop_screenshot_auto_keeps_last_known_mode_and_retries_unknown_status() {
        let fixture = Fixture::new();
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Retry;
        let cache = fixture.healthy_cache();
        assert!(!cache.desktop_screenshot_configuration().unwrap().1);

        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(true);
        fixture.advance(HDR_RETRY_INTERVAL);
        assert!(cache.desktop_screenshot_configuration().unwrap().1);

        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Retry;
        fixture.shared.invalidate();
        assert!(cache.desktop_screenshot_configuration().unwrap().1);
        let calls = fixture.calls();
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(false);
        assert!(cache.desktop_screenshot_configuration().unwrap().1);
        assert_eq!(fixture.calls(), calls);
        fixture.advance(HDR_RETRY_INTERVAL);
        assert!(!cache.desktop_screenshot_configuration().unwrap().1);
        assert_eq!(fixture.calls(), calls + 1);
    }

    #[test]
    fn unavailable_hdr_white_uses_default_without_retry_or_spurious_invalidation() {
        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata.hdr_enabled = HdrStatus::Known(true);
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(true);
        fixture.configuration.lock().unwrap().push(display);
        let cache = fixture.healthy_cache();
        let (generation, _) = cache.desktop_screenshot_configuration().unwrap();
        let calls = fixture.calls();
        fixture.advance(HDR_RETRY_INTERVAL * 10);
        assert_eq!(
            cache.desktop_screenshot_configuration().unwrap(),
            (generation, true)
        );
        assert_eq!(fixture.calls(), calls);
        assert_eq!(
            hdr_to_sdr_params(cached_hdr(&cache, 1))
                .unwrap()
                .sdr_white_nits,
            80.0
        );

        fixture.configuration.lock().unwrap()[0]
            .hdr_metadata
            .sdr_white_nits = Some(80.0);
        fixture.factory_is_current.store(false, Ordering::Release);
        assert_eq!(
            cache.desktop_screenshot_configuration().unwrap(),
            (generation, true)
        );
        assert_eq!(fixture.calls(), calls + 1);

        fixture.configuration.lock().unwrap()[0]
            .hdr_metadata
            .sdr_white_nits = Some(203.0);
        fixture.factory_is_current.store(false, Ordering::Release);
        assert!(cache.desktop_screenshot_configuration().unwrap().0 > generation);
    }

    #[test]
    fn unchanged_fallback_refresh_preserves_capture_generation() {
        let fixture = Fixture::new();
        *fixture.configuration.lock().unwrap() =
            vec![monitor_configuration(1), monitor_configuration(2)];
        let cache = fixture.fallback_cache();
        let generation = cache.checked_generation().unwrap();
        let calls = fixture.calls();
        for _ in 0..5 {
            fixture.configuration.lock().unwrap().reverse();
            fixture.advance(FALLBACK_FRESHNESS);
            assert_eq!(cache.checked_generation().unwrap(), generation);
        }
        assert_eq!(fixture.calls(), calls + 5);
    }

    #[test]
    fn fallback_configuration_changes_invalidate_capture_generation() {
        let changes: &[fn(&mut DisplayMonitorConfiguration)] = &[
            |monitor| monitor.topology.key.adapter_luid += 1,
            |monitor| monitor.topology.key.output_id += 1,
            |monitor| monitor.topology.name.push_str("-renamed"),
            |monitor| monitor.topology.handle += 1,
            |monitor| monitor.topology.desktop_coordinates.left -= 100,
            |monitor| monitor.topology.desktop_coordinates.top -= 100,
            |monitor| monitor.topology.desktop_coordinates.right += 100,
            |monitor| monitor.topology.desktop_coordinates.bottom += 100,
            |monitor| monitor.topology.rotation = DXGI_MODE_ROTATION(2),
            |monitor| monitor.hdr_metadata.hdr_enabled = HdrStatus::Known(true),
            |monitor| monitor.topology.is_primary = false,
        ];
        for (index, change) in changes.iter().enumerate() {
            let fixture = Fixture::new();
            *fixture.configuration.lock().unwrap() = vec![monitor_configuration(1)];
            let cache = fixture.fallback_cache();
            let before = cache.checked_generation().unwrap();
            change(&mut fixture.configuration.lock().unwrap()[0]);
            fixture.advance(FALLBACK_FRESHNESS);
            let after = cache.checked_generation().unwrap();
            assert!(
                after > before,
                "configuration change {index} must invalidate capture"
            );
            fixture.advance(FALLBACK_FRESHNESS);
            assert_eq!(cache.checked_generation().unwrap(), after);
        }
    }

    #[test]
    fn fallback_monitor_addition_and_removal_invalidate_capture_generation() {
        let fixture = Fixture::new();
        let cache = fixture.fallback_cache();
        let empty = cache.checked_generation().unwrap();
        fixture
            .configuration
            .lock()
            .unwrap()
            .push(monitor_configuration(1));
        fixture.advance(FALLBACK_FRESHNESS);
        let connected = cache.checked_generation().unwrap();
        assert!(connected > empty);
        assert_eq!(cache.monitors().unwrap().len(), 1);
        fixture.configuration.lock().unwrap().clear();
        fixture.advance(FALLBACK_FRESHNESS);
        assert!(cache.checked_generation().unwrap() > connected);
        assert!(cache.monitors().unwrap().is_empty());
    }

    #[test]
    fn failed_expired_fallback_refresh_is_throttled_until_recovery() {
        let fixture = Fixture::new();
        *fixture.configuration.lock().unwrap() = vec![monitor_configuration(1)];
        let cache = fixture.fallback_cache();
        let generation = cache.checked_generation().unwrap();
        let calls = fixture.calls();
        fixture.fail.store(true, Ordering::SeqCst);
        fixture.advance(FALLBACK_FRESHNESS);
        for _ in 0..100 {
            access_lost_retry(cache.checked_generation().unwrap_err());
            assert!(cache.monitors().is_err());
        }
        assert_eq!(fixture.calls(), calls + 1);
        fixture.fail.store(false, Ordering::SeqCst);
        fixture.advance(REFRESH_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls + 2);
    }

    #[test]
    fn healthy_capture_generation_checks_do_not_read_the_clock() {
        let fixture = Fixture::new();
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), |shared| {
            DisplayListener::start(shared, run_message_loop)
        })
        .unwrap();
        let generation = cache.checked_generation().unwrap();
        let reads = fixture.clock_reads.load(Ordering::SeqCst);
        for _ in 0..100 {
            assert_eq!(cache.checked_generation().unwrap(), generation);
        }
        assert_eq!(fixture.clock_reads.load(Ordering::SeqCst), reads);
    }

    #[test]
    fn unknown_hdr_retries_without_a_notification_and_discards_prepared_capture() {
        use crate::backend::{CaptureBackendKind, MonitorCapturer};
        use crate::frame::Frame;
        use crate::platform::windows::monitor::{MonitorResolver, hdr_to_sdr_params};
        use crate::platform::windows::{AutoTarget, AutomaticWindowsCapturer};

        struct PreparedWgc;
        impl MonitorCapturer for PreparedWgc {
            fn capture(&mut self, _: Option<Frame>) -> CaptureResult<Frame> {
                unreachable!("only topology refresh is exercised");
            }
        }

        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata.hdr_enabled = HdrStatus::Retry;
        fixture.configuration.lock().unwrap().push(display);
        let cache = fixture.healthy_cache();
        let monitor = cache.monitors().unwrap().remove(0);
        let mut capturer = AutomaticWindowsCapturer::new(
            Arc::new(MonitorResolver::with_display_cache(Arc::clone(&cache))),
            AutoTarget::Monitor(monitor),
            vec![CaptureBackendKind::WindowsGraphicsCapture],
        );
        capturer.candidates[0].capturer = Some(Box::new(PreparedWgc));
        let generation = cache.generation();
        let calls = fixture.calls();
        for _ in 0..2 {
            fixture.advance(HDR_RETRY_INTERVAL / 2);
            for _ in 0..100 {
                capturer.refresh_topology_state().unwrap();
            }
        }
        assert_eq!(fixture.calls(), calls + 1);
        assert_eq!(cache.generation(), generation);
        assert!(capturer.candidates[0].capturer.is_some());

        fixture.configuration.lock().unwrap()[0].hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            sdr_white_nits: Some(203.0),
            ..Default::default()
        };
        fixture.advance(HDR_RETRY_INTERVAL / 2);
        capturer.refresh_topology_state().unwrap();
        assert_eq!(fixture.calls(), calls + 1);
        assert!(capturer.candidates[0].capturer.is_some());

        fixture.advance(HDR_RETRY_INTERVAL / 2);
        capturer.refresh_topology_state().unwrap();
        assert_eq!(fixture.calls(), calls + 2);
        assert!(cache.generation() > generation);
        assert!(capturer.candidates[0].capturer.is_none());
        cache
            .shared
            .read(false, |state| {
                assert!(hdr_to_sdr_params(state.snapshot.configuration[0].hdr_metadata).is_some());
            })
            .unwrap();

        let reads = fixture.clock_reads.load(Ordering::SeqCst);
        fixture.advance(HDR_RETRY_INTERVAL);
        capturer.refresh_topology_state().unwrap();
        assert_eq!(fixture.calls(), calls + 2);
        assert_eq!(fixture.clock_reads.load(Ordering::SeqCst), reads);
    }

    #[test]
    fn temporary_hdr_white_level_failure_retries_without_interrupting_capture() {
        use crate::platform::windows::monitor::hdr_to_sdr_params;

        let fixture = Fixture::new();
        *fixture.desktop_hdr.lock().unwrap() = HdrStatus::Known(true);
        let mut display = monitor_configuration(1);
        display.hdr_metadata.hdr_enabled = HdrStatus::Known(true);
        display.retry_sdr_white = true;
        fixture.configuration.lock().unwrap().push(display);
        let cache = fixture.healthy_cache();
        let generation = cache.checked_generation().unwrap();
        let calls = fixture.calls();
        let white = || {
            cache
                .shared
                .read(false, |state| {
                    hdr_to_sdr_params(state.snapshot.configuration[0].hdr_metadata)
                        .unwrap()
                        .sdr_white_nits
                })
                .unwrap()
        };
        assert_eq!(white(), 80.0);

        fixture.fail.store(true, Ordering::SeqCst);
        fixture.advance(HDR_RETRY_INTERVAL);
        for _ in 0..100 {
            assert_eq!(cache.checked_generation().unwrap(), generation);
            assert_eq!(white(), 80.0);
        }
        assert_eq!(fixture.calls(), calls + 1);

        fixture.fail.store(false, Ordering::SeqCst);
        {
            let display = &mut fixture.configuration.lock().unwrap()[0];
            display.hdr_metadata.sdr_white_nits = Some(203.0);
            display.retry_sdr_white = false;
        }
        fixture.advance(HDR_RETRY_INTERVAL / 2);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls + 1);

        fixture.advance(HDR_RETRY_INTERVAL / 2);
        assert!(cache.checked_generation().unwrap() > generation);
        assert_eq!(white(), 203.0);
        assert_eq!(fixture.calls(), calls + 2);

        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(white(), 203.0);
        assert_eq!(fixture.calls(), calls + 2);
    }

    #[test]
    fn hdr_retry_preserves_other_displays_and_retries_missing_observations() {
        let fixture = Fixture::new();
        let mut first = monitor_configuration(1);
        first.hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            color_space: Some(Default::default()),
            sdr_white_nits: Some(203.0),
            hdr_peak_nits: Some(1600.0),
        };
        let mut second = monitor_configuration(2);
        second.hdr_metadata.hdr_enabled = HdrStatus::Known(true);
        second.retry_sdr_white = true;
        *fixture.configuration.lock().unwrap() = vec![first.clone(), second.clone()];
        let cache = fixture.healthy_cache();
        let generation = cache.checked_generation().unwrap();

        let mut unreadable = first.clone();
        unreadable.hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Retry,
            ..Default::default()
        };
        unreadable.retry_dxgi_color = true;
        *fixture.configuration.lock().unwrap() = vec![second.clone(), unreadable.clone()];
        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(cached_hdr(&cache, 1), first.hdr_metadata);

        second.hdr_metadata.sdr_white_nits = Some(160.0);
        second.retry_sdr_white = false;
        *fixture.configuration.lock().unwrap() = vec![second.clone(), unreadable];
        fixture.advance(HDR_RETRY_INTERVAL);
        let recovered_second = cache.checked_generation().unwrap();
        assert!(recovered_second > generation);
        assert_eq!(cached_hdr(&cache, 1), first.hdr_metadata);
        assert_eq!(cached_hdr(&cache, 2), second.hdr_metadata);

        *fixture.configuration.lock().unwrap() = vec![first.clone(), second];
        let calls = fixture.calls();
        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), recovered_second);
        assert_eq!(cached_hdr(&cache, 1), first.hdr_metadata);
        assert_eq!(fixture.calls(), calls + 1);
        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), recovered_second);
        assert_eq!(fixture.calls(), calls + 1);
    }

    #[test]
    fn hdr_retry_accepts_confirmed_mode_changes_without_reusing_previous_mode_metadata() {
        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            sdr_white_nits: Some(203.0),
            hdr_peak_nits: Some(1600.0),
            ..Default::default()
        };
        display.retry_dxgi_color = true;
        let mut other = monitor_configuration(2);
        other.hdr_metadata.hdr_enabled = HdrStatus::Retry;
        *fixture.configuration.lock().unwrap() = vec![display, other];
        let cache = fixture.healthy_cache();
        let hdr_generation = cache.checked_generation().unwrap();

        fixture.configuration.lock().unwrap()[0].hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(false),
            hdr_peak_nits: Some(400.0),
            ..Default::default()
        };
        fixture.advance(HDR_RETRY_INTERVAL);
        let sdr_generation = cache.checked_generation().unwrap();
        assert!(sdr_generation > hdr_generation);
        let sdr = cached_hdr(&cache, 1);
        assert_eq!(sdr.hdr_enabled, HdrStatus::Known(false));
        assert_eq!(sdr.sdr_white_nits, None);
        assert_eq!(sdr.hdr_peak_nits, Some(400.0));

        fixture.configuration.lock().unwrap()[0].hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            ..Default::default()
        };
        fixture.advance(HDR_RETRY_INTERVAL);
        assert!(cache.checked_generation().unwrap() > sdr_generation);
        let hdr = cached_hdr(&cache, 1);
        assert_eq!(hdr.hdr_enabled, HdrStatus::Known(true));
        assert_eq!(hdr.sdr_white_nits, None);
        assert_eq!(hdr.hdr_peak_nits, None);
    }

    #[test]
    fn hdr_retry_reuses_metadata_only_for_an_unchanged_topology() {
        for notification in [false, true] {
            let fixture = Fixture::new();
            let mut display = monitor_configuration(1);
            display.hdr_metadata.hdr_enabled = HdrStatus::Known(true);
            display.hdr_metadata.hdr_peak_nits = Some(1600.0);
            display.retry_sdr_white = true;
            *fixture.configuration.lock().unwrap() = vec![display];
            let cache = fixture.healthy_cache();
            let generation = cache.checked_generation().unwrap();

            {
                let mut configuration = fixture.configuration.lock().unwrap();
                configuration[0].hdr_metadata = HdrMonitorMetadata::default();
                if !notification {
                    configuration[0].topology.handle += 1;
                }
            }
            if notification {
                fixture.shared.invalidate();
            } else {
                fixture.advance(HDR_RETRY_INTERVAL);
            }
            assert!(cache.checked_generation().unwrap() > generation);
            assert_eq!(cached_hdr(&cache, 1), HdrMonitorMetadata::default());
        }
    }

    #[test]
    fn hdr_peak_query_failure_retries_without_a_display_notification() {
        use crate::platform::windows::monitor::hdr_to_sdr_params;

        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata = HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            sdr_white_nits: Some(203.0),
            ..Default::default()
        };
        display.retry_dxgi_color = true;
        *fixture.configuration.lock().unwrap() = vec![display];
        let cache = fixture.healthy_cache();
        let generation = cache.checked_generation().unwrap();
        let calls = fixture.calls();
        assert_eq!(
            hdr_to_sdr_params(cached_hdr(&cache, 1))
                .unwrap()
                .hdr_peak_nits,
            1000.0
        );
        fixture.advance(HDR_RETRY_INTERVAL / 2);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls);
        fixture.advance(HDR_RETRY_INTERVAL / 2);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls + 1);

        {
            let mut configuration = fixture.configuration.lock().unwrap();
            configuration[0].retry_dxgi_color = false;
            configuration[0].hdr_metadata.hdr_peak_nits = Some(1600.0);
        }
        fixture.advance(HDR_RETRY_INTERVAL);
        let recovered = cache.checked_generation().unwrap();
        assert!(recovered > generation);
        assert_eq!(
            hdr_to_sdr_params(cached_hdr(&cache, 1))
                .unwrap()
                .hdr_peak_nits,
            1600.0
        );
        assert_eq!(fixture.calls(), calls + 2);

        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), recovered);
        assert_eq!(fixture.calls(), calls + 2);
    }

    #[test]
    fn hdr_peak_unavailable_stops_retries_without_rebuilding_capture() {
        let fixture = Fixture::new();
        let mut display = monitor_configuration(1);
        display.hdr_metadata.hdr_enabled = HdrStatus::Known(true);
        display.hdr_metadata.sdr_white_nits = Some(203.0);
        display.retry_dxgi_color = true;
        *fixture.configuration.lock().unwrap() = vec![display];
        let cache = fixture.healthy_cache();
        let generation = cache.checked_generation().unwrap();
        let calls = fixture.calls();

        fixture.configuration.lock().unwrap()[0].retry_dxgi_color = false;
        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls + 1);
        fixture.advance(HDR_RETRY_INTERVAL);
        assert_eq!(cache.checked_generation().unwrap(), generation);
        assert_eq!(fixture.calls(), calls + 1);
    }

    #[test]
    fn notification_during_failed_hdr_retry_requires_topology_validation() {
        let slot = Arc::new(Mutex::new(None::<std::sync::Weak<DisplayCacheShared>>));
        let calls = Arc::new(AtomicUsize::new(0));
        let now = Arc::new(Mutex::new(Instant::now()));
        let shared = Arc::new(DisplayCacheShared::new(
            {
                let slot = Arc::clone(&slot);
                let calls = Arc::clone(&calls);
                move || {
                    if calls.fetch_add(1, Ordering::SeqCst) == 1 {
                        slot.lock()
                            .unwrap()
                            .as_ref()
                            .unwrap()
                            .upgrade()
                            .unwrap()
                            .invalidate();
                        return Err(CaptureError::AccessLost);
                    }
                    let mut display = monitor_configuration(1);
                    display.hdr_metadata.hdr_enabled = HdrStatus::Retry;
                    Ok(DisplaySnapshot {
                        configuration: vec![display],
                        ..Default::default()
                    })
                }
            },
            {
                let now = Arc::clone(&now);
                move || *now.lock().unwrap()
            },
            Arc::default(),
        ));
        *slot.lock().unwrap() = Some(Arc::downgrade(&shared));
        shared.listening.store(true, Ordering::Release);
        let generation = shared
            .read(true, |state| state.refreshed_generation.unwrap())
            .unwrap();
        *now.lock().unwrap() += HDR_RETRY_INTERVAL;
        access_lost_retry(shared.read(false, |_| ()).unwrap_err());
        let next = shared
            .read(false, |state| state.refreshed_generation.unwrap())
            .unwrap();
        assert!(next > generation);
        assert_eq!(calls.load(Ordering::SeqCst), 3);
    }

    #[test]
    fn healthy_generation_checks_revalidate_notifications_and_failed_explicit_refreshes() {
        let fixture = Fixture::new();
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), |shared| {
            DisplayListener::start(shared, run_message_loop)
        })
        .unwrap();
        let generation = cache.checked_generation().unwrap();
        fixture.fail.store(true, Ordering::SeqCst);
        fixture.shared.invalidate();
        let calls = fixture.calls();
        for _ in 0..100 {
            access_lost_retry(cache.checked_generation().unwrap_err());
        }
        assert_eq!(fixture.calls(), calls + 1);
        fixture.fail.store(false, Ordering::SeqCst);
        fixture.shared.invalidate();
        assert!(cache.checked_generation().unwrap() > generation);
        fixture.fail.store(true, Ordering::SeqCst);
        assert!(cache.refresh().is_err());
        assert!(cache.checked_generation().is_err());
        fixture.fail.store(false, Ordering::SeqCst);
        cache.refresh().unwrap();
        cache.checked_generation().unwrap();
    }

    #[test]
    fn fallback_configuration_change_does_not_consume_a_concurrent_notification() {
        let slot = Arc::new(Mutex::new(None::<std::sync::Weak<DisplayCacheShared>>));
        let calls = Arc::new(AtomicUsize::new(0));
        let now = Arc::new(Mutex::new(Instant::now()));
        let shared = Arc::new(DisplayCacheShared::new(
            {
                let slot = Arc::clone(&slot);
                let calls = Arc::clone(&calls);
                move || {
                    let call = calls.fetch_add(1, Ordering::SeqCst);
                    if call == 1 {
                        slot.lock()
                            .unwrap()
                            .as_ref()
                            .unwrap()
                            .upgrade()
                            .unwrap()
                            .invalidate();
                    }
                    Ok(DisplaySnapshot {
                        configuration: if call == 0 {
                            Vec::new()
                        } else {
                            vec![monitor_configuration(1)]
                        },
                        ..Default::default()
                    })
                }
            },
            {
                let now = Arc::clone(&now);
                move || *now.lock().unwrap()
            },
            Arc::default(),
        ));
        *slot.lock().unwrap() = Some(Arc::downgrade(&shared));
        shared.read(true, |_| ()).unwrap();
        *now.lock().unwrap() += FALLBACK_FRESHNESS;
        shared.read(false, |_| ()).unwrap();
        assert_ne!(
            shared.validated_generation.load(Ordering::Acquire),
            shared.generation.load(Ordering::Acquire)
        );
        shared.read(false, |_| ()).unwrap();
        assert_eq!(calls.load(Ordering::SeqCst), 3);
    }

    #[test]
    fn listener_startup_failure_keeps_capture_discovery_available() {
        let fixture = Fixture::new();
        let cache = fixture.fallback_cache();
        assert!(cache.listener.lock().unwrap().listener.is_none());
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
        assert!(cache.monitors().unwrap().is_empty());
        assert_eq!(
            fixture.calls(),
            1,
            "the snapshot was taken after the subscription attempt"
        );
        cache.resolved().unwrap();
        cache.checked_generation().unwrap();
        assert_eq!(
            fixture.calls(),
            1,
            "related lookups share the initial snapshot"
        );
        fixture.advance(FALLBACK_FRESHNESS);
        assert_eq!(fixture.calls(), 1, "elapsed time alone performs no work");
        let before = cache.generation();
        assert_eq!(cache.checked_generation().unwrap(), before);
        assert_eq!(
            fixture.calls(),
            2,
            "generation-only consumers also trigger fallback refresh"
        );
    }

    #[test]
    fn initial_enumeration_failure_stops_the_subscription() {
        let fixture = Fixture::new();
        fixture.fail.store(true, Ordering::SeqCst);
        let result = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), |shared| {
            DisplayListener::start(shared, run_message_loop)
        });
        access_lost_retry(result.err().expect("initial enumeration must fail"));
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
    }

    #[test]
    fn initial_snapshot_reuses_the_subscribed_observation() {
        let fixture = Fixture::new();
        let calls = Arc::clone(&fixture.calls);
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), move |shared| {
            assert_eq!(calls.load(Ordering::SeqCst), 0);
            DisplayListener::start(shared, run_message_loop)
        })
        .unwrap();

        cache.monitors().unwrap();
        cache.checked_generation().unwrap();
        assert_eq!(fixture.calls(), 1);

        let hwnd = cache
            .listener
            .lock()
            .unwrap()
            .listener
            .as_ref()
            .unwrap()
            .hwnd;
        send_display_change(HWND(hwnd as *mut std::ffi::c_void));
        cache.checked_generation().unwrap();
        assert_eq!(fixture.calls(), 2);
    }

    #[test]
    fn healthy_listener_reuses_cache_until_invalidated() {
        let fixture = Fixture::new();
        fixture.shared.listening.store(true, Ordering::Release);
        fixture.shared.read(true, |_| ()).unwrap();
        fixture.advance(Duration::from_secs(3600));
        fixture.shared.read(false, |_| ()).unwrap();
        assert_eq!(fixture.calls(), 1);
        fixture.shared.invalidate();
        fixture.shared.read(false, |_| ()).unwrap();
        assert_eq!(fixture.calls(), 2);
    }

    #[test]
    fn failed_refresh_never_serves_stale_nonempty_snapshot_and_recovers_on_demand() {
        let fixture = Fixture::new();
        let cache = fixture.fallback_cache();
        cache.monitors().unwrap();
        fixture
            .shared
            .state
            .lock()
            .unwrap()
            .snapshot
            .monitors
            .push(MonitorId::from_parts(99, 0, 0, "stale", true));
        fixture.fail.store(true, Ordering::SeqCst);
        fixture.shared.invalidate();
        access_lost_retry(cache.monitors().unwrap_err());
        let calls = fixture.calls();
        for _ in 0..100 {
            assert!(cache.checked_generation().is_err());
            assert!(cache.resolved().is_err());
        }
        assert_eq!(
            fixture.calls(),
            calls,
            "capture frequency must not become retry frequency"
        );
        fixture.fail.store(false, Ordering::SeqCst);
        fixture.advance(REFRESH_RETRY_INTERVAL);
        assert!(
            cache.monitors().unwrap().is_empty(),
            "a successful refresh replaces stale data"
        );
        assert_eq!(fixture.calls(), calls + 1);
    }

    #[test]
    fn new_notification_and_explicit_refresh_can_recover_before_retry_deadline() {
        let fixture = Fixture::new();
        let cache = fixture.fallback_cache();
        fixture.fail.store(true, Ordering::SeqCst);
        assert!(cache.refresh().is_err());
        fixture.fail.store(false, Ordering::SeqCst);
        fixture.shared.invalidate();
        cache.monitors().unwrap();
        fixture.fail.store(true, Ordering::SeqCst);
        assert!(cache.refresh().is_err());
        fixture.fail.store(false, Ordering::SeqCst);
        cache.refresh().unwrap();
        cache.checked_generation().unwrap();
    }

    #[test]
    fn notification_during_enumeration_is_not_cleared_by_publication() {
        let shared_slot = Arc::new(Mutex::new(None::<std::sync::Weak<DisplayCacheShared>>));
        let calls = Arc::new(AtomicUsize::new(0));
        let shared = Arc::new(DisplayCacheShared::new(
            {
                let slot = Arc::clone(&shared_slot);
                let calls = Arc::clone(&calls);
                move || {
                    if calls.fetch_add(1, Ordering::SeqCst) == 0 {
                        slot.lock()
                            .unwrap()
                            .as_ref()
                            .unwrap()
                            .upgrade()
                            .unwrap()
                            .invalidate();
                    }
                    Ok(DisplaySnapshot::default())
                }
            },
            Instant::now,
            Arc::default(),
        ));
        *shared_slot.lock().unwrap() = Some(Arc::downgrade(&shared));
        shared.listening.store(true, Ordering::Release);
        shared.read(true, |_| ()).unwrap();
        shared.read(false, |_| ()).unwrap();
        assert_eq!(calls.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn listener_runtime_failure_invalidates_before_the_next_capture_lookup() {
        let fixture = Fixture::new();
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), |shared| {
            let mut listener = DisplayListener::start(shared, |_| Err(CaptureError::AccessLost))?;
            listener.join.take().unwrap().join().unwrap();
            Ok(listener)
        })
        .unwrap();
        assert!(
            !fixture.shared.listening.load(Ordering::Acquire),
            "readiness must not revive a dead listener"
        );
        cache.checked_generation().unwrap();
        assert_eq!(fixture.calls(), 1);
        drop(cache);
    }

    #[test]
    fn successful_fallback_enumeration_restores_listening_after_startup_failure() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                if attempts.fetch_add(1, Ordering::SeqCst) == 0 {
                    Err(CaptureError::WorkerDead)
                } else {
                    DisplayListener::start(shared, run_message_loop)
                }
            }
        })
        .unwrap();
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.monitors().unwrap();
        assert!(fixture.shared.listening.load(Ordering::Acquire));
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
        let calls = fixture.calls();
        fixture.advance(Duration::from_secs(3600));
        cache.resolved().unwrap();
        cache.checked_generation().unwrap();
        assert_eq!(
            fixture.calls(),
            calls,
            "restored listening stops fallback expiration"
        );
        let hwnd = HWND(
            cache
                .listener
                .lock()
                .unwrap()
                .listener
                .as_ref()
                .unwrap()
                .hwnd as *mut std::ffi::c_void,
        );
        send_display_change(hwnd);
        cache.checked_generation().unwrap();
        assert_eq!(
            fixture.calls(),
            calls + 1,
            "the replacement receives display notifications"
        );
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn enumeration_failure_does_not_trigger_listener_restart() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                if attempts.fetch_add(1, Ordering::SeqCst) == 0 {
                    Err(CaptureError::WorkerDead)
                } else {
                    DisplayListener::start(shared, run_message_loop)
                }
            }
        })
        .unwrap();
        fixture.fail.store(true, Ordering::SeqCst);
        fixture.advance(REFRESH_RETRY_INTERVAL);
        access_lost_retry(cache.monitors().unwrap_err());
        assert_eq!(attempts.load(Ordering::SeqCst), 1);
        fixture.fail.store(false, Ordering::SeqCst);
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.refresh().unwrap();
        assert!(fixture.shared.listening.load(Ordering::Acquire));
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn successful_fallback_enumeration_replaces_a_failed_runtime_listener() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                if attempts.fetch_add(1, Ordering::SeqCst) == 0 {
                    let mut listener =
                        DisplayListener::start(shared, |_| Err(CaptureError::AccessLost))?;
                    listener.join.take().unwrap().join().unwrap();
                    Ok(listener)
                } else {
                    DisplayListener::start(shared, run_message_loop)
                }
            }
        })
        .unwrap();
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.checked_generation().unwrap();
        assert!(fixture.shared.listening.load(Ordering::Acquire));
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
        drop(cache);
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
    }

    #[test]
    fn concurrent_capture_lookups_restore_only_one_listener() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                if attempts.fetch_add(1, Ordering::SeqCst) == 0 {
                    Err(CaptureError::WorkerDead)
                } else {
                    DisplayListener::start(shared, run_message_loop)
                }
            }
        })
        .unwrap();
        fixture.advance(REFRESH_RETRY_INTERVAL);
        let barrier = std::sync::Barrier::new(8);
        std::thread::scope(|scope| {
            for _ in 0..8 {
                scope.spawn(|| {
                    barrier.wait();
                    cache.checked_generation().unwrap();
                });
            }
        });
        assert!(fixture.shared.listening.load(Ordering::Acquire));
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn restart_revalidates_snapshot_after_subscribing() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                if attempts.fetch_add(1, Ordering::SeqCst) == 0 {
                    return Err(CaptureError::WorkerDead);
                }
                let listener = DisplayListener::start(Arc::clone(&shared), run_message_loop)?;
                // Simulate a cached display disappearing between enumeration and subscription.
                shared
                    .state
                    .lock()
                    .unwrap()
                    .snapshot
                    .monitors
                    .push(MonitorId::from_parts(99, 0, 0, "disconnected", true));
                Ok(listener)
            }
        })
        .unwrap();
        fixture.advance(REFRESH_RETRY_INTERVAL);
        assert!(cache.monitors().unwrap().is_empty());
        assert_eq!(
            fixture.calls(),
            3,
            "validate again after restoring the subscription"
        );
        assert!(fixture.shared.listening.load(Ordering::Acquire));
    }

    #[test]
    fn repeated_restart_failures_preserve_fallback_and_limit_attempts() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |_| {
                attempts.fetch_add(1, Ordering::SeqCst);
                Err(CaptureError::WorkerDead)
            }
        })
        .unwrap();
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.checked_generation().unwrap();
        let calls = fixture.calls();
        for _ in 0..100 {
            cache.resolved().unwrap();
            cache.checked_generation().unwrap();
        }
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
        assert_eq!(
            fixture.calls(),
            calls,
            "failed subscription must not invalidate a fresh fallback snapshot"
        );
        for _ in 0..5 {
            cache.refresh().unwrap();
        }
        assert_eq!(
            attempts.load(Ordering::SeqCst),
            2,
            "explicit refreshes also respect restart cooldown"
        );
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.monitors().unwrap();
        assert_eq!(attempts.load(Ordering::SeqCst), 3);
    }

    #[test]
    fn replacement_dying_immediately_does_not_cause_a_restart_loop() {
        let fixture = Fixture::new();
        let attempts = Arc::new(AtomicUsize::new(0));
        let cache = DisplayInfoCache::with_listener(Arc::clone(&fixture.shared), {
            let attempts = Arc::clone(&attempts);
            move |shared| {
                attempts.fetch_add(1, Ordering::SeqCst);
                let mut listener =
                    DisplayListener::start(shared, |_| Err(CaptureError::AccessLost))?;
                listener.join.take().unwrap().join().unwrap();
                Ok(listener)
            }
        })
        .unwrap();
        fixture.advance(REFRESH_RETRY_INTERVAL);
        cache.checked_generation().unwrap();
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
        let calls = fixture.calls();
        for _ in 0..100 {
            cache.monitors().unwrap();
        }
        assert_eq!(attempts.load(Ordering::SeqCst), 2);
        assert_eq!(fixture.calls(), calls);
    }

    #[test]
    fn listener_shutdown_uses_stop_event_without_posting_to_a_window() {
        let fixture = Fixture::new();
        let listener =
            DisplayListener::start(Arc::clone(&fixture.shared), run_message_loop).unwrap();
        assert!(fixture.shared.listening.load(Ordering::Acquire));
        drop(listener);
        assert!(!fixture.shared.listening.load(Ordering::Acquire));
    }

    #[test]
    fn message_wait_failure_exits_without_dispatching_stale_messages() {
        let calls = Cell::new(0);
        let dispatches = Cell::new(0);
        let mut waits = [Ok(Wake::Messages), Err(CaptureError::AccessLost)].into_iter();
        let result = pump_messages(
            || waits.next().expect("must stop after wait failure"),
            |msg| {
                calls.set(calls.get() + 1);
                msg.message = WM_DISPLAYCHANGE;
                calls.get() == 1
            },
            |_| dispatches.set(dispatches.get() + 1),
        );
        assert!(matches!(result, Err(CaptureError::AccessLost)));
        assert_eq!(dispatches.get(), 1);
        assert_eq!(calls.get(), 2);
    }

    #[test]
    fn system_wakeup_without_message_returns_to_stop_aware_wait() {
        let mut waits = [Ok(Wake::Messages), Ok(Wake::Stop)].into_iter();
        pump_messages(
            || waits.next().unwrap(),
            |_| false,
            |_| panic!("no message to dispatch"),
        )
        .unwrap();
    }

    #[test]
    fn message_flood_cannot_starve_shutdown() {
        let dispatches = Cell::new(0);
        let mut waits = [Ok(Wake::Messages), Ok(Wake::Stop)].into_iter();
        pump_messages(
            || waits.next().unwrap(),
            |_| true,
            |_| dispatches.set(dispatches.get() + 1),
        )
        .unwrap();
        assert_eq!(dispatches.get(), 64);
    }

    #[test]
    fn unexpected_quit_is_reported_without_dispatch() {
        let result = pump_messages(
            || Ok(Wake::Messages),
            |msg| {
                msg.message = WM_QUIT;
                true
            },
            |_| panic!("must not dispatch quit"),
        );
        assert!(matches!(result, Err(CaptureError::WorkerDead)));
    }

    unsafe extern "system" fn collect_window(hwnd: HWND, lparam: LPARAM) -> BOOL {
        let windows = unsafe { &mut *(lparam.0 as *mut Vec<HWND>) };
        windows.push(hwnd);
        BOOL(1)
    }

    fn top_level_windows() -> Vec<HWND> {
        let mut windows = Vec::new();
        unsafe {
            EnumWindows(
                Some(collect_window),
                LPARAM(&mut windows as *mut Vec<HWND> as isize),
            )
            .expect("enumerate broadcast recipients");
        }
        windows
    }

    fn send_display_change(hwnd: HWND) {
        let delivered = unsafe {
            SendMessageTimeoutW(
                hwnd,
                WM_DISPLAYCHANGE,
                WPARAM(32),
                LPARAM(0),
                SMTO_ABORTIFHUNG,
                5000,
                None,
            )
        };
        assert_ne!(delivered.0, 0, "display-change handler must finish");
    }

    #[test]
    fn direct_display_change_refreshes_stale_monitor_count() {
        let cache = DisplayInfoCache::new().expect("create display cache");
        let expected = cache.monitors().unwrap();
        let hwnd = HWND(
            cache
                .listener
                .lock()
                .unwrap()
                .listener
                .as_ref()
                .unwrap()
                .hwnd as *mut std::ffi::c_void,
        );
        cache
            .shared
            .state
            .lock()
            .unwrap()
            .snapshot
            .monitors
            .push(MonitorId::from_parts(
                u64::MAX,
                0,
                0,
                "disconnected-monitor",
                false,
            ));
        let generation = cache.generation();
        assert!(MonitorLayout::snapshot_from_monitors(cache.monitors().unwrap()).is_err());

        send_display_change(hwnd);

        assert!(cache.generation() > generation);
        assert_eq!(cache.monitors().unwrap(), expected);
        assert!(MonitorLayout::snapshot_from_monitors(cache.monitors().unwrap()).is_ok());
    }

    #[test]
    fn display_change_broadcast_refreshes_all_monitor_caches() {
        // Snapshot workers have independent caches; every listener must receive broadcasts.
        let caches = [
            DisplayInfoCache::new().expect("create desktop cache"),
            DisplayInfoCache::new().expect("create snapshot worker cache"),
        ];
        let expected = caches[0].monitors().unwrap();
        let recipients = top_level_windows();
        for (index, cache) in caches.iter().enumerate() {
            let hwnd = HWND(
                cache
                    .listener
                    .lock()
                    .unwrap()
                    .listener
                    .as_ref()
                    .unwrap()
                    .hwnd as *mut std::ffi::c_void,
            );
            assert!(!unsafe { IsWindowVisible(hwnd) }.as_bool());
            {
                let mut state = cache.shared.state.lock().unwrap();
                if index == 0 {
                    state.snapshot.monitors.clear();
                } else {
                    state.snapshot.monitors.push(MonitorId::from_parts(
                        u64::MAX,
                        0,
                        0,
                        "disconnected-monitor",
                        false,
                    ));
                }
            }
            let generation = cache.generation();

            // Use Windows' broadcast recipient set, but notify only our test windows.
            if recipients.contains(&hwnd) {
                send_display_change(hwnd);
            }

            assert!(
                cache.generation() > generation,
                "display-change broadcasts must invalidate every native monitor cache"
            );
            assert_eq!(cache.monitors().unwrap(), expected);
            assert_eq!(cache.resolved().unwrap().len(), expected.len());
            assert!(MonitorLayout::snapshot_from_monitors(cache.monitors().unwrap()).is_ok());
        }
    }
}
