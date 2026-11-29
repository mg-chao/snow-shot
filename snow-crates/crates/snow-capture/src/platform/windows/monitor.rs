use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::Context;
use windows::Win32::Foundation::{E_INVALIDARG, E_NOINTERFACE, E_NOTIMPL, HWND, POINT, RECT};
use windows::Win32::Graphics::Dxgi::Common::{DXGI_COLOR_SPACE_TYPE, DXGI_MODE_ROTATION};
use windows::Win32::Graphics::Dxgi::{
    CreateDXGIFactory1, DXGI_ERROR_INVALID_CALL, DXGI_ERROR_NOT_FOUND, DXGI_ERROR_UNSUPPORTED,
    DXGI_OUTPUT_DESC1, IDXGIAdapter, IDXGIFactory1, IDXGIOutput, IDXGIOutput6,
};
use windows::Win32::Graphics::Gdi::{
    HMONITOR, MONITOR_DEFAULTTONULL, MONITOR_DEFAULTTOPRIMARY, MonitorFromPoint, MonitorFromWindow,
};
use windows::core::Interface;

use crate::convert::HdrFrameContext;
use crate::error::{CaptureError, CaptureResult};
use crate::monitor::{MonitorId, MonitorKey};
use crate::region::{MonitorGeometry, MonitorLayout};

use super::display_change::DisplayInfoCache;
use super::display_color::{
    DisplayColors, HdrStatus, SdrWhiteLevel, dxgi_active_hdr, utf16z_to_string,
};

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(crate) struct HdrMonitorMetadata {
    pub(super) hdr_enabled: HdrStatus,
    pub color_space: Option<DXGI_COLOR_SPACE_TYPE>,
    pub sdr_white_nits: Option<f32>,
    pub hdr_peak_nits: Option<f32>,
}

impl HdrMonitorMetadata {
    pub(super) fn retain_missing_from(
        &mut self,
        previous: Self,
        retry_dxgi_color: bool,
        retry_sdr_white: bool,
    ) {
        let mode_unknown = self.hdr_enabled.value().is_none();
        if mode_unknown && previous.hdr_enabled.value().is_some() {
            self.hdr_enabled = previous.hdr_enabled;
        }
        if self.hdr_enabled == previous.hdr_enabled {
            if retry_dxgi_color {
                self.color_space = self.color_space.or(previous.color_space);
                self.hdr_peak_nits = self.hdr_peak_nits.or(previous.hdr_peak_nits);
            }
            if mode_unknown || retry_sdr_white {
                self.sdr_white_nits = self.sdr_white_nits.or(previous.sdr_white_nits);
            }
        }
    }
}

#[derive(Clone)]
pub(crate) struct ResolvedMonitor {
    pub key: MonitorKey,
    pub name: String,
    pub handle: HMONITOR,
    pub desktop_coordinates: RECT,
    pub rotation: DXGI_MODE_ROTATION,
    pub adapter: IDXGIAdapter,
    pub output: IDXGIOutput,
    pub hdr_metadata: HdrMonitorMetadata,
    pub retry_dxgi_color: bool,
    pub retry_sdr_white: bool,
}

#[derive(Default)]
struct MonitorCache {
    monitors: Vec<MonitorId>,
    refreshed_at: Option<Instant>,
}

pub(crate) struct MonitorResolver {
    /// Event-driven cache backed by WM_DISPLAYCHANGE.
    display_cache: Option<Arc<DisplayInfoCache>>,
    /// Fallback TTL-based cache when no event-driven cache is provided.
    cache: Mutex<MonitorCache>,
    ttl: Duration,
}

impl MonitorResolver {
    #[cfg(test)]
    pub(crate) fn new(ttl: Duration) -> Self {
        Self {
            display_cache: None,
            cache: Mutex::new(MonitorCache::default()),
            ttl,
        }
    }

    pub(crate) fn with_display_cache(display_cache: Arc<DisplayInfoCache>) -> Self {
        Self {
            display_cache: Some(display_cache),
            cache: Mutex::new(MonitorCache::default()),
            ttl: Duration::ZERO,
        }
    }

    pub(crate) fn enumerate_monitors(&self) -> CaptureResult<Vec<MonitorId>> {
        if let Some(dc) = &self.display_cache {
            return dc.monitors();
        }
        self.current_monitors(false)
    }

    pub(crate) fn primary_monitor(&self) -> CaptureResult<MonitorId> {
        self.enumerate_monitors()?
            .into_iter()
            .find(|monitor| monitor.is_primary())
            .ok_or(CaptureError::NoPrimaryMonitor)
    }

    /// Return the display-change generation counter, if backed by an
    /// event-driven cache.  Returns `None` when no `DisplayInfoCache` is
    /// present (TTL-only mode).  The value is bumped every time
    /// `WM_DISPLAYCHANGE` fires.
    pub(crate) fn display_generation(&self) -> Option<u64> {
        self.display_cache.as_ref().map(|dc| dc.generation())
    }

    pub(crate) fn checked_display_generation(&self) -> CaptureResult<Option<u64>> {
        self.display_cache
            .as_ref()
            .map(|dc| dc.checked_generation())
            .transpose()
    }

    pub(super) fn desktop_screenshot_configuration(&self) -> CaptureResult<(Option<u64>, bool)> {
        let Some(cache) = &self.display_cache else {
            return Ok((None, false));
        };
        let (generation, hdr) = cache.desktop_screenshot_configuration()?;
        Ok((Some(generation), hdr))
    }

    pub(crate) fn refresh_display_configuration(&self) -> CaptureResult<()> {
        if let Some(dc) = &self.display_cache {
            return dc.refresh();
        }
        self.current_monitors(true).map(|_| ())
    }

    pub(crate) fn resolve_monitor(&self, id: &MonitorId) -> CaptureResult<ResolvedMonitor> {
        if let Some(dc) = &self.display_cache {
            let resolved = dc.resolved()?;
            return resolved
                .into_iter()
                .find(|candidate| candidate.key == id.key())
                .ok_or(CaptureError::MonitorLost);
        }
        let resolved = enumerate_resolved()?;
        self.update_cache_from_resolved(&resolved)?;
        resolved
            .into_iter()
            .find(|candidate| candidate.key == id.key())
            .ok_or(CaptureError::MonitorLost)
    }

    /// Resolve the display containing the largest portion of a native window.
    pub(crate) fn resolve_window_monitor(&self, hwnd: HWND) -> CaptureResult<ResolvedMonitor> {
        if hwnd.0.is_null() {
            return Err(CaptureError::InvalidTarget(
                "window handle is null".to_owned(),
            ));
        }

        let handle = unsafe { MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) };
        if handle.0.is_null() {
            return Err(CaptureError::BackendUnavailable(
                "window is not on any monitor".to_owned(),
            ));
        }

        self.resolve_monitor_handle(handle)
    }

    /// Resolve a native monitor handle through the current display cache.
    pub(crate) fn resolve_monitor_handle(
        &self,
        handle: HMONITOR,
    ) -> CaptureResult<ResolvedMonitor> {
        let raw_handle = handle.0 as isize;
        let monitor = self
            .enumerate_monitors()?
            .into_iter()
            .find(|monitor| monitor.raw_handle() == raw_handle)
            .ok_or_else(|| {
                CaptureError::BackendUnavailable(
                    "could not resolve HMONITOR to a known display".to_owned(),
                )
            })?;
        self.resolve_monitor(&monitor)
    }

    fn current_monitors(&self, force_refresh: bool) -> CaptureResult<Vec<MonitorId>> {
        {
            let cache = self.cache.lock().map_err(|_| {
                CaptureError::platform(anyhow::anyhow!("windows monitor cache mutex was poisoned"))
            })?;
            let should_refresh = force_refresh
                || cache.monitors.is_empty()
                || cache
                    .refreshed_at
                    .map(|ts| ts.elapsed() >= self.ttl)
                    .unwrap_or(true);
            if !should_refresh {
                return Ok(cache.monitors.clone());
            }
        }

        let resolved = enumerate_resolved()?;
        self.update_cache_from_resolved(&resolved)
    }

    fn update_cache_from_resolved(
        &self,
        resolved: &[ResolvedMonitor],
    ) -> CaptureResult<Vec<MonitorId>> {
        let monitors = to_monitor_ids(resolved);
        let mut cache = self.cache.lock().map_err(|_| {
            CaptureError::platform(anyhow::anyhow!("windows monitor cache mutex was poisoned"))
        })?;
        cache.monitors = monitors.clone();
        cache.refreshed_at = Some(Instant::now());
        Ok(monitors)
    }
}

pub(crate) fn to_monitor_ids(resolved: &[ResolvedMonitor]) -> Vec<MonitorId> {
    let primary_hmon = primary_hmonitor();
    resolved
        .iter()
        .map(|monitor| {
            MonitorId::from_parts(
                monitor.key.adapter_luid,
                monitor.key.output_id,
                monitor.handle.0 as isize,
                monitor.name.clone(),
                monitor.handle == primary_hmon,
            )
        })
        .collect()
}

pub(crate) fn snapshot_layout_from_monitors(
    monitors: Vec<MonitorId>,
) -> CaptureResult<MonitorLayout> {
    use std::mem::size_of;
    use windows::Win32::Graphics::Gdi::{GetMonitorInfoW, HMONITOR, MONITORINFO, MONITORINFOEXW};

    if monitors.is_empty() {
        return Err(CaptureError::NoPrimaryMonitor);
    }

    let mut geometries = Vec::with_capacity(monitors.len());
    for monitor in monitors {
        let hmon = HMONITOR(monitor.raw_handle() as *mut std::ffi::c_void);
        if hmon.0.is_null() {
            return Err(CaptureError::MonitorLost);
        }

        let mut info = MONITORINFOEXW {
            monitorInfo: MONITORINFO {
                cbSize: size_of::<MONITORINFOEXW>() as u32,
                ..Default::default()
            },
            ..Default::default()
        };

        if !unsafe { GetMonitorInfoW(hmon, (&mut info as *mut MONITORINFOEXW).cast()) }.as_bool() {
            return Err(CaptureError::MonitorLost);
        }

        let rect = info.monitorInfo.rcMonitor;
        let width = rect.right - rect.left;
        let height = rect.bottom - rect.top;
        if width <= 0 || height <= 0 {
            continue;
        }

        geometries.push(MonitorGeometry {
            monitor,
            x: rect.left,
            y: rect.top,
            width: width as u32,
            height: height as u32,
        });
    }

    if geometries.is_empty() {
        return Err(CaptureError::MonitorLost);
    }

    let mut virtual_left = i32::MAX;
    let mut virtual_top = i32::MAX;
    let mut virtual_right = i32::MIN;
    let mut virtual_bottom = i32::MIN;
    for geometry in &geometries {
        virtual_left = virtual_left.min(geometry.x);
        virtual_top = virtual_top.min(geometry.y);
        virtual_right = virtual_right.max(geometry.x + geometry.width as i32);
        virtual_bottom = virtual_bottom.max(geometry.y + geometry.height as i32);
    }

    Ok(MonitorLayout {
        monitors: geometries,
        virtual_left,
        virtual_top,
        virtual_width: (virtual_right - virtual_left) as u32,
        virtual_height: (virtual_bottom - virtual_top) as u32,
    })
}

fn primary_hmonitor() -> HMONITOR {
    unsafe { MonitorFromPoint(POINT { x: 0, y: 0 }, MONITOR_DEFAULTTOPRIMARY) }
}

pub(super) fn luid_to_u64(luid: windows::Win32::Foundation::LUID) -> u64 {
    (u64::from(luid.HighPart as u32) << 32) | u64::from(luid.LowPart)
}

pub(crate) fn resolve_adapter_by_luid(adapter_luid: u64) -> CaptureResult<IDXGIAdapter> {
    let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }
        .context("CreateDXGIFactory1 failed while resolving a capture adapter")
        .map_err(CaptureError::platform)?;
    let mut adapter_index = 0u32;
    loop {
        let adapter = match unsafe { factory.EnumAdapters1(adapter_index) } {
            Ok(adapter) => adapter,
            Err(error) if error.code() == DXGI_ERROR_NOT_FOUND => {
                return Err(CaptureError::MonitorLost);
            }
            Err(error) => {
                return Err(CaptureError::platform(anyhow::Error::from(error).context(
                    format!("EnumAdapters1({adapter_index}) failed while resolving WGC adapter"),
                )));
            }
        };
        let desc = unsafe { adapter.GetDesc1() }
            .context("IDXGIAdapter1::GetDesc1 failed while resolving WGC adapter")
            .map_err(CaptureError::platform)?;
        if luid_to_u64(desc.AdapterLuid) == adapter_luid {
            return adapter
                .cast()
                .context("failed to cast the resolved WGC adapter to IDXGIAdapter")
                .map_err(CaptureError::platform);
        }
        adapter_index = adapter_index
            .checked_add(1)
            .ok_or(CaptureError::MonitorLost)?;
    }
}

pub(super) fn create_display_factory() -> CaptureResult<IDXGIFactory1> {
    unsafe { CreateDXGIFactory1() }
        .context("CreateDXGIFactory1 failed")
        .map_err(CaptureError::platform)
}

pub(crate) fn enumerate_resolved() -> CaptureResult<Vec<ResolvedMonitor>> {
    enumerate_resolved_with_colors(&create_display_factory()?, &mut DisplayColors::query())
}

fn dxgi_color_metadata(
    description: windows::core::Result<DXGI_OUTPUT_DESC1>,
) -> (HdrMonitorMetadata, bool) {
    match description {
        Ok(description) => (
            HdrMonitorMetadata {
                color_space: Some(description.ColorSpace),
                // Cloned outputs can report SDR defaults even when a target is in HDR mode.
                hdr_peak_nits: Some(description.MaxLuminance).filter(|&nits| {
                    nits.is_finite()
                        && nits > 0.0
                        && dxgi_active_hdr(description.ColorSpace) != Some(false)
                }),
                ..HdrMonitorMetadata::default()
            },
            false,
        ),
        Err(error) => {
            let retry = !matches!(
                error.code(),
                E_NOINTERFACE
                    | E_NOTIMPL
                    | E_INVALIDARG
                    | DXGI_ERROR_INVALID_CALL
                    | DXGI_ERROR_UNSUPPORTED
            );
            (HdrMonitorMetadata::default(), retry)
        }
    }
}

pub(super) fn enumerate_resolved_with_colors(
    factory: &IDXGIFactory1,
    colors: &mut DisplayColors,
) -> CaptureResult<Vec<ResolvedMonitor>> {
    let mut monitors = Vec::new();
    let mut adapter_idx = 0u32;

    loop {
        let adapter1 = match unsafe { factory.EnumAdapters1(adapter_idx) } {
            Ok(a) => a,
            Err(e) if e.code() == DXGI_ERROR_NOT_FOUND => break,
            Err(e) => {
                return Err(CaptureError::platform(
                    anyhow::Error::from(e).context(format!("EnumAdapters1({adapter_idx}) failed")),
                ));
            }
        };
        let adapter_desc = unsafe { adapter1.GetDesc1() }
            .context("IDXGIAdapter1::GetDesc1 failed")
            .map_err(CaptureError::platform)?;
        let adapter_luid = luid_to_u64(adapter_desc.AdapterLuid);

        let adapter: IDXGIAdapter = adapter1
            .cast()
            .context("failed to cast IDXGIAdapter1 to IDXGIAdapter")
            .map_err(CaptureError::platform)?;

        let mut output_idx = 0u32;
        loop {
            let output = match unsafe { adapter.EnumOutputs(output_idx) } {
                Ok(o) => o,
                Err(e) if e.code() == DXGI_ERROR_NOT_FOUND => break,
                Err(e) => {
                    return Err(CaptureError::platform(anyhow::Error::from(e).context(
                        format!("EnumOutputs({output_idx}) on adapter {adapter_idx} failed"),
                    )));
                }
            };

            let desc = unsafe { output.GetDesc() }
                .context("GetDesc failed")
                .map_err(CaptureError::platform)?;

            if desc.AttachedToDesktop.as_bool() {
                let name = utf16z_to_string(&desc.DeviceName);
                let (hdr_metadata, retry_dxgi_color) = dxgi_color_metadata(
                    output
                        .cast::<IDXGIOutput6>()
                        .and_then(|output| unsafe { output.GetDesc1() }),
                );
                monitors.push(ResolvedMonitor {
                    key: MonitorKey::from_device_name(adapter_luid, &name),
                    name,
                    handle: desc.Monitor,
                    desktop_coordinates: desc.DesktopCoordinates,
                    rotation: desc.Rotation,
                    adapter: adapter.clone(),
                    output,
                    hdr_metadata,
                    retry_dxgi_color,
                    retry_sdr_white: false,
                });
            }

            output_idx += 1;
        }

        adapter_idx += 1;
    }

    colors.match_output_sources(monitors.iter().map(|monitor| monitor.name.as_str()));
    for monitor in &mut monitors {
        let (hdr, white) = colors.for_output(
            &monitor.name,
            monitor.key.adapter_luid,
            monitor.hdr_metadata.color_space,
            monitor.retry_dxgi_color,
        );
        monitor.hdr_metadata.hdr_enabled = hdr;
        monitor.hdr_metadata.sdr_white_nits = white.value();
        monitor.retry_sdr_white = white == SdrWhiteLevel::Retry;
    }
    Ok(monitors)
}
pub(crate) fn hdr_to_sdr_params(hdr: HdrMonitorMetadata) -> Option<HdrFrameContext> {
    if hdr.hdr_enabled != HdrStatus::Known(true) {
        return None;
    }

    let sdr_white_nits = hdr.sdr_white_nits.unwrap_or(80.0);
    let hdr_peak_nits = hdr.hdr_peak_nits.unwrap_or(1000.0);

    Some(HdrFrameContext {
        sdr_white_nits,
        hdr_peak_nits,
        ..HdrFrameContext::default()
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dxgi_metadata_retries_failed_reads_without_polling_unavailable_values() {
        use windows::Win32::Graphics::Dxgi::Common::DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        use windows::Win32::Graphics::Dxgi::DXGI_ERROR_ACCESS_LOST;
        use windows::core::Error;

        assert_eq!(
            dxgi_color_metadata(Err(Error::from_hresult(DXGI_ERROR_ACCESS_LOST))),
            (HdrMonitorMetadata::default(), true)
        );
        for unavailable in [
            E_NOINTERFACE,
            E_NOTIMPL,
            E_INVALIDARG,
            DXGI_ERROR_UNSUPPORTED,
            DXGI_ERROR_INVALID_CALL,
        ] {
            assert_eq!(
                dxgi_color_metadata(Err(Error::from_hresult(unavailable))),
                (HdrMonitorMetadata::default(), false)
            );
        }
        for peak in [0.0, -1.0, f32::NAN, f32::INFINITY] {
            let (metadata, retry) = dxgi_color_metadata(Ok(DXGI_OUTPUT_DESC1 {
                ColorSpace: DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
                MaxLuminance: peak,
                ..DXGI_OUTPUT_DESC1::default()
            }));
            assert!(metadata.color_space.is_some());
            assert_eq!(metadata.hdr_peak_nits, None);
            assert!(!retry);
        }
        let (metadata, retry) = dxgi_color_metadata(Ok(DXGI_OUTPUT_DESC1 {
            ColorSpace: DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
            MaxLuminance: 1600.0,
            ..DXGI_OUTPUT_DESC1::default()
        }));
        assert_eq!(metadata.hdr_peak_nits, Some(1600.0));
        assert!(!retry);
    }

    #[test]
    fn hdr_conversion_requires_an_active_hdr_mode() {
        for hdr_enabled in [
            HdrStatus::Known(false),
            HdrStatus::Unavailable,
            HdrStatus::Retry,
        ] {
            assert!(
                hdr_to_sdr_params(HdrMonitorMetadata {
                    hdr_enabled,
                    sdr_white_nits: Some(203.0),
                    hdr_peak_nits: Some(1600.0),
                    ..HdrMonitorMetadata::default()
                })
                .is_none()
            );
        }
    }

    #[test]
    fn hdr_conversion_preserves_display_luminance() {
        let params = hdr_to_sdr_params(HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            sdr_white_nits: Some(203.0),
            hdr_peak_nits: Some(1600.0),
            ..HdrMonitorMetadata::default()
        })
        .expect("HDR display metadata should produce conversion parameters");

        assert_eq!(params.sdr_white_nits, 203.0);
        assert_eq!(params.hdr_peak_nits, 1600.0);
    }

    #[test]
    fn hdr_conversion_discards_the_peak_from_an_sdr_descriptor() {
        use windows::Win32::Graphics::Dxgi::Common::DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

        let (mut metadata, retry) = dxgi_color_metadata(Ok(DXGI_OUTPUT_DESC1 {
            ColorSpace: DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            MaxLuminance: 270.0,
            ..DXGI_OUTPUT_DESC1::default()
        }));
        metadata.hdr_enabled = HdrStatus::Known(true);
        metadata.sdr_white_nits = Some(203.0);
        let params = hdr_to_sdr_params(metadata).unwrap();

        assert_eq!(params.sdr_white_nits, 203.0);
        assert_eq!(
            params.hdr_peak_nits,
            HdrFrameContext::default().hdr_peak_nits
        );
        assert!(!retry);
    }

    #[test]
    fn hdr_conversion_uses_luminance_defaults_when_metadata_is_missing() {
        let params = hdr_to_sdr_params(HdrMonitorMetadata {
            hdr_enabled: HdrStatus::Known(true),
            ..HdrMonitorMetadata::default()
        })
        .expect("HDR display metadata should use conservative luminance defaults");

        assert_eq!(params.sdr_white_nits, 80.0);
        assert_eq!(params.hdr_peak_nits, 1000.0);
    }
}
