//! The pointer size preference multiplies Windows' discrete per-monitor cursor metric.
//! Poll only while sampling. A key timestamp also catches theme changes at the same size.

use std::mem::size_of;
use std::ptr;
use std::time::{Duration, Instant};

use windows::Win32::Foundation::{
    ERROR_FILE_NOT_FOUND, ERROR_MORE_DATA, ERROR_UNSUPPORTED_TYPE, FILETIME, POINT,
};
use windows::Win32::Graphics::Gdi::{HMONITOR, MONITOR_DEFAULTTONEAREST, MonitorFromPoint};
use windows::Win32::System::Registry::{
    HKEY, HKEY_CURRENT_USER, KEY_QUERY_VALUE, RRF_RT_REG_DWORD, RegGetValueW, RegOpenKeyExW,
    RegQueryInfoKeyW,
};
use windows::Win32::UI::HiDpi::{
    GetDpiForMonitor, GetDpiForSystem, GetSystemMetricsForDpi, MDT_EFFECTIVE_DPI,
};
use windows::Win32::UI::WindowsAndMessaging::SM_CXCURSOR;
use windows::core::{Owned, PCWSTR, w};

use crate::model::MAX_CURSOR_DIMENSION;

pub(super) const CURSORS: PCWSTR = w!("Control Panel\\Cursors");
const REFRESH_INTERVAL: Duration = Duration::from_secs(1);
const DEFAULT_BASE: u32 = 32;
const MAX_BASE: u32 = 256;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct CursorDisplay {
    pub size: Option<u32>,
    pub revision: u64,
}

#[derive(Clone, Copy, Default)]
struct Settings {
    base: Option<u32>,
    revision: u64,
}

impl Settings {
    fn read() -> Option<Self> {
        let mut key = HKEY::default();
        let status =
            unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, CURSORS, None, KEY_QUERY_VALUE, &mut key) };
        if status == ERROR_FILE_NOT_FOUND {
            return Some(Self::default());
        }
        if status.is_err() {
            return None;
        }
        // Only the key opened above is owned. HKEY_CURRENT_USER stays borrowed.
        let key = unsafe { Owned::new(key) };
        let mut stamp = FILETIME::default();
        let status = unsafe {
            RegQueryInfoKeyW(
                *key,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                Some(&mut stamp),
            )
        };
        if status.is_err() {
            return None;
        }
        let mut base = 0u32;
        let mut bytes = size_of::<u32>() as u32;
        let status = unsafe {
            RegGetValueW(
                *key,
                None,
                w!("CursorBaseSize"),
                RRF_RT_REG_DWORD,
                None,
                Some(ptr::from_mut(&mut base).cast()),
                Some(&mut bytes),
            )
        };
        // An unset preference is normal. Keep the previous settings on a read error.
        let base = match status {
            ERROR_FILE_NOT_FOUND | ERROR_UNSUPPORTED_TYPE | ERROR_MORE_DATA => None,
            status if status.is_ok() && bytes == size_of::<u32>() as u32 => Some(base),
            _ => return None,
        };
        Some(Self {
            base,
            revision: u64::from(stamp.dwHighDateTime) << 32 | u64::from(stamp.dwLowDateTime),
        })
    }
}

#[derive(Default)]
pub(super) struct SettingsCache {
    current: Settings,
    next_check: Option<Instant>,
}

impl SettingsCache {
    fn refresh(&mut self, now: Instant, read: impl FnOnce() -> Option<Settings>) -> bool {
        if self.next_check.is_some_and(|next| now < next) {
            return false;
        }
        self.next_check = Some(now + REFRESH_INTERVAL);
        if let Some(settings) = read() {
            self.current = settings;
        }
        true
    }

    pub(super) fn revision(&mut self, now: Instant) -> u64 {
        self.refresh(now, Settings::read);
        self.current.revision
    }
}

#[derive(Default)]
pub(super) struct CursorMetrics {
    settings: SettingsCache,
    monitor: Option<usize>,
    nominal: i32,
}

impl CursorMetrics {
    pub(super) fn at(&mut self, point: POINT, now: Instant) -> CursorDisplay {
        let monitor = unsafe { MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST) };
        self.for_monitor(monitor.0 as usize, now, Settings::read, || {
            monitor_metric(monitor)
        })
    }

    fn for_monitor(
        &mut self,
        monitor: usize,
        now: Instant,
        read_settings: impl FnOnce() -> Option<Settings>,
        read_metric: impl FnOnce() -> i32,
    ) -> CursorDisplay {
        if self.settings.refresh(now, read_settings) || self.monitor != Some(monitor) {
            self.nominal = read_metric();
            self.monitor = Some(monitor);
        }
        let settings = self.settings.current;
        CursorDisplay {
            size: display_size(self.nominal, settings.base),
            revision: settings.revision,
        }
    }
}

fn monitor_metric(monitor: HMONITOR) -> i32 {
    let (mut dpi, mut y) = (0, 0);
    if unsafe { GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &mut dpi, &mut y) }.is_err() {
        dpi = unsafe { GetDpiForSystem() };
    }
    // The cursor metric uses discrete DPI tiers (e.g. 125% still uses 32px).
    unsafe { GetSystemMetricsForDpi(SM_CXCURSOR, dpi) }
}

fn display_size(nominal: i32, base: Option<u32>) -> Option<u32> {
    let base = base
        .filter(|n| (DEFAULT_BASE..=MAX_BASE).contains(n))
        .unwrap_or(DEFAULT_BASE);
    let unit = i64::from(DEFAULT_BASE);
    let pixels = (i64::from(nominal) * i64::from(base) + unit / 2) / unit;
    (1..=i64::from(MAX_CURSOR_DIMENSION))
        .contains(&pixels)
        .then_some(pixels as u32)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn monitor_changes_are_immediate_and_settings_refresh_while_stationary() {
        let mut metrics = CursorMetrics::default();
        let start = Instant::now();
        let preferences = |base, revision| {
            Some(Settings {
                base: Some(base),
                revision,
            })
        };
        let mut setting_reads = 0;
        let mut metric_reads = 0;
        let mut sample = |monitor, seconds, settings, nominal| {
            metrics.for_monitor(
                monitor,
                start + REFRESH_INTERVAL * seconds,
                || {
                    setting_reads += 1;
                    settings
                },
                || {
                    metric_reads += 1;
                    nominal
                },
            )
        };
        let first = sample(1, 0, preferences(96, 1), 32);
        assert_eq!(first.size, Some(96));
        for _ in 0..60 {
            assert_eq!(sample(1, 0, None, 48), first);
        }
        assert_eq!(sample(2, 0, None, 64).size, Some(192));
        assert_eq!(sample(1, 0, None, 32), first);
        // A transient registry failure must not reset the pointer size.
        assert_eq!(sample(1, 1, None, 32), first);
        assert_eq!(sample(1, 2, preferences(48, 2), 32).size, Some(48));
        assert_eq!(sample(1, 3, preferences(48, 2), 48).size, Some(72));
        assert_eq!(
            sample(1, 4, preferences(48, 3), 48),
            CursorDisplay {
                size: Some(72),
                revision: 3
            }
        );
        assert_eq!((setting_reads, metric_reads), (5, 7));
    }

    #[test]
    fn initially_unavailable_settings_and_metrics_are_retried() {
        let mut metrics = CursorMetrics::default();
        let start = Instant::now();
        let first = metrics.for_monitor(1, start, || None, || 0);
        assert_eq!(first.size, None);
        let second = metrics.for_monitor(
            1,
            start + REFRESH_INTERVAL,
            || {
                Some(Settings {
                    base: Some(48),
                    revision: 4,
                })
            },
            || 48,
        );
        assert_eq!(second.size, Some(72));
    }

    #[test]
    fn accessibility_size_is_relative_to_the_monitors_nominal_cursor() {
        // Slider position 5 is a 96px base. Do not multiply a primary
        // monitor's already scaled bitmap by the target monitor's DPI.
        for (nominal, expected) in [(32, 96), (48, 144), (64, 192), (96, 288), (128, 384)] {
            assert_eq!(display_size(nominal, Some(96)), Some(expected));
            assert_eq!(display_size(nominal, Some(32)), Some(nominal as u32));
        }
        assert_eq!(display_size(48, Some(48)), Some(72));
        assert_eq!(display_size(128, Some(256)), Some(1024));
        for invalid in [None, Some(0), Some(31), Some(257), Some(u32::MAX)] {
            assert_eq!(display_size(48, invalid), Some(48));
        }
        for invalid in [0, -1, i32::MAX] {
            assert_eq!(display_size(invalid, Some(256)), None);
        }
    }
}
