//! Desktop geometry is independent of capture permission and shareable windows.
use crate::{MacError, MacResult};
use objc2_core_foundation::CGRect;
use objc2_core_graphics::{
    CGDisplayBounds, CGDisplayChangeSummaryFlags, CGDisplayCopyDisplayMode,
    CGDisplayMirrorsDisplay, CGDisplayMode, CGError, CGGetActiveDisplayList, CGMainDisplayID,
};
use snow_media::geometry::{DesktopRect, DesktopSpace, PixelSize};
use std::{
    ffi::{CStr, c_char},
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicU64, Ordering},
    },
};

/// Synchronous, failure-only diagnostics. The receiver must copy the details
/// before returning and remain callable for the lifetime of the process.
pub type DisplayDiagnosticCallback = extern "C" fn(*const c_char, *const u8, usize);
static DIAGNOSTICS: Mutex<Option<DisplayDiagnosticCallback>> = Mutex::new(None);

pub fn set_diagnostic_callback(callback: Option<DisplayDiagnosticCallback>) {
    *DIAGNOSTICS.lock().unwrap_or_else(|e| e.into_inner()) = callback;
}

#[derive(Debug)]
struct ReadFailure {
    error: MacError,
    reason: &'static CStr,
    details: String,
}

impl ReadFailure {
    fn report(self, generation: u64) -> MacError {
        let callback = *DIAGNOSTICS.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(callback) = callback {
            let message = format!("generation={generation} {}", self.details);
            callback(self.reason.as_ptr(), message.as_ptr(), message.len());
        }
        self.error
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct DisplayInfo {
    pub id: u32,
    pub bounds: DesktopRect,
    pub pixels: PixelSize,
    pub primary: bool,
    pub(crate) topology: u64,
}

impl DisplayInfo {
    /// Whether this observation can still seed a display plan.
    pub fn is_current(&self) -> bool {
        topology().is_ok_and(|generation| generation == self.topology)
    }
}

/// Quartz sends one begin notification per online display. The first completion
/// already exposes the final desktop, including displays added or removed.
/// Publish the phase and generation in one atomic observation.
#[derive(Default)]
struct DisplayTopology(AtomicU64);

impl DisplayTopology {
    const CHANGING: u64 = 1;

    fn changed(&self, flags: CGDisplayChangeSummaryFlags) {
        self.0
            .update(Ordering::Release, Ordering::Relaxed, |state| {
                if flags.contains(CGDisplayChangeSummaryFlags::BeginConfigurationFlag) {
                    state | Self::CHANGING
                } else {
                    // Also invalidate observations on a standalone completion.
                    (state | Self::CHANGING).wrapping_add(1)
                }
            });
    }

    fn generation(&self) -> MacResult<u64> {
        let state = self.0.load(Ordering::Acquire);
        if state & Self::CHANGING != 0 {
            return Err(MacError::DisplayChanged);
        }
        Ok(state >> 1)
    }
}

pub(crate) fn topology() -> MacResult<u64> {
    static TOPOLOGY: DisplayTopology = DisplayTopology(AtomicU64::new(0));
    static REGISTERED: OnceLock<bool> = OnceLock::new();
    unsafe extern "C-unwind" fn changed(
        _: u32,
        flags: CGDisplayChangeSummaryFlags,
        _: *mut std::ffi::c_void,
    ) {
        TOPOLOGY.changed(flags);
    }
    if !REGISTERED.get_or_init(|| unsafe {
        objc2_core_graphics::CGDisplayRegisterReconfigurationCallback(
            Some(changed),
            std::ptr::null_mut(),
        ) == objc2_core_graphics::CGError::Success
    }) {
        return Err(MacError::Unsupported(
            "display reconfiguration notifications unavailable".into(),
        ));
    }
    TOPOLOGY.generation()
}

pub(crate) fn desktop_rect(rect: CGRect) -> DesktopRect {
    DesktopRect {
        space: DesktopSpace::Points,
        x: rect.origin.x,
        y: rect.origin.y,
        width: rect.size.width,
        height: rect.size.height,
    }
}

pub fn main_display_id() -> u32 {
    CGMainDisplayID()
}

/// Reject a desktop assembled across a reconfiguration, including changes
/// where the primary display stays the same.
pub fn active_displays() -> MacResult<Vec<DisplayInfo>> {
    stable_layout(topology, read_displays)
}

fn stable_layout(
    generation: impl Fn() -> MacResult<u64>,
    read: impl FnOnce(u64) -> Result<Vec<DisplayInfo>, ReadFailure>,
) -> MacResult<Vec<DisplayInfo>> {
    let before = generation()?;
    let displays = read(before);
    if generation()? != before {
        return Err(MacError::DisplayChanged);
    }
    // A concurrent reconfiguration supersedes even a failed mode read.
    displays.map_err(|failure| failure.report(before))
}

/// Read the entire list once. The extra slot detects truncation at Snow Shot's
/// display limit without racing a separate count query during hot-plug.
fn read_displays(topology: u64) -> Result<Vec<DisplayInfo>, ReadFailure> {
    const MAX_DISPLAYS: usize = 128;
    let mut ids = [0; MAX_DISPLAYS + 1];
    let mut count = 0;
    // SAFETY: Quartz writes at most ids.len() elements and one count.
    let status = unsafe { CGGetActiveDisplayList(ids.len() as u32, ids.as_mut_ptr(), &mut count) };
    if status != CGError::Success {
        return Err(ReadFailure {
            error: MacError::Native {
                domain: "CoreGraphics".into(),
                code: status.0 as isize,
                message: "could not enumerate active displays".into(),
            },
            reason: c"active_list_failed",
            details: format!("code={}", status.0),
        });
    }
    if count as usize > MAX_DISPLAYS {
        return Err(ReadFailure {
            error: MacError::Unsupported("too many active displays".into()),
            reason: c"too_many_displays",
            details: format!("returned_count={count} limit={MAX_DISPLAYS}"),
        });
    }
    layout(topology, &ids[..count as usize], main_display_id(), |id| {
        // Software mirrors can be active too. Only their source owns a desktop.
        if CGDisplayMirrorsDisplay(id) != 0 {
            return Ok(None);
        }
        let mode = CGDisplayCopyDisplayMode(id).ok_or((c"mode_unavailable", String::new()))?;
        let bounds = desktop_rect(CGDisplayBounds(id));
        let logical = (
            CGDisplayMode::width(Some(&mode)),
            CGDisplayMode::height(Some(&mode)),
        );
        let backing = (
            CGDisplayMode::pixel_width(Some(&mode)),
            CGDisplayMode::pixel_height(Some(&mode)),
        );
        let pixels = backing_size(bounds, logical, backing).map_err(|reason| {
            let refresh = CGDisplayMode::refresh_rate(Some(&mode));
            (
                reason,
                format!(
                    "bounds=({},{},{},{}) logical={}x{} pixels={}x{} refresh_hz={refresh}",
                    bounds.x,
                    bounds.y,
                    bounds.width,
                    bounds.height,
                    logical.0,
                    logical.1,
                    backing.0,
                    backing.1
                ),
            )
        })?;
        Ok(Some((bounds, pixels)))
    })
}

type GeometryRead = Result<Option<(DesktopRect, PixelSize)>, (&'static CStr, String)>;

fn layout(
    topology: u64,
    ids: &[u32],
    primary: u32,
    mut geometry: impl FnMut(u32) -> GeometryRead,
) -> Result<Vec<DisplayInfo>, ReadFailure> {
    // Keep the exact, bounded list from this read. Querying it again can hide
    // a transient missing display immediately after wake.
    let reject = |reason, id: Option<u32>, detail: &str| {
        let mut details = format!(
            "active_count={} active_ids={ids:?} primary_id={primary}",
            ids.len()
        );
        if let Some(id) = id {
            details.push_str(&format!(" display_id={id}"));
        }
        if !detail.is_empty() {
            details.push(' ');
            details.push_str(detail);
        }
        ReadFailure {
            error: MacError::TargetUnavailable,
            reason,
            details,
        }
    };
    if ids.is_empty() {
        return Err(reject(c"empty_active_list", None, ""));
    }
    let mut displays = Vec::with_capacity(ids.len());
    for (index, &id) in ids.iter().enumerate() {
        if id == 0 {
            return Err(reject(c"zero_display_id", Some(id), ""));
        }
        if ids[..index].contains(&id) {
            return Err(reject(c"duplicate_display_id", Some(id), ""));
        }
        if let Some((bounds, pixels)) =
            geometry(id).map_err(|(reason, detail)| reject(reason, Some(id), &detail))?
        {
            displays.push(DisplayInfo {
                id,
                bounds,
                pixels,
                primary: id == primary,
                topology,
            });
        }
    }
    if !displays.iter().any(|d| d.primary) {
        let reason = if ids.contains(&primary) {
            c"primary_mirrored"
        } else {
            c"primary_missing"
        };
        return Err(reject(reason, None, ""));
    }
    Ok(displays)
}

fn backing_size(
    bounds: DesktopRect,
    mode: (usize, usize),
    pixels: (usize, usize),
) -> Result<PixelSize, &'static CStr> {
    bounds.validate().map_err(|_| c"invalid_bounds")?;
    // A mode can be unrotated. Apply its backing ratios to the oriented
    // Quartz bounds, leaving the desktop origin in points.
    let dimension = |points: f64, logical: usize, backing: usize| {
        if logical == 0 {
            return Err(c"zero_mode_size");
        }
        if backing == 0 {
            return Err(c"zero_pixel_size");
        }
        let size = (points * backing as f64 / logical as f64).round();
        if !(1.0..=f64::from(i32::MAX)).contains(&size) {
            return Err(c"pixel_size_out_of_range");
        }
        Ok(size as u32)
    };
    Ok(PixelSize {
        width: dimension(bounds.width, mode.0, pixels.0)?,
        height: dimension(bounds.height, mode.1, pixels.1)?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const PORTRAIT: DesktopRect = DesktopRect {
        space: DesktopSpace::Points,
        x: -900.0,
        y: -80.0,
        width: 900.0,
        height: 1440.0,
    };

    #[test]
    fn layout_preserves_display_ids_oriented_retina_pixels_and_point_origins() {
        let displays = layout(1, &[42, 7, 9], 7, |id| {
            if id == 9 {
                return Ok(None);
            }
            if id == 42 {
                return Ok(Some((
                    PORTRAIT,
                    backing_size(PORTRAIT, (1440, 900), (2880, 1800)).unwrap(),
                )));
            }
            let bounds = DesktopRect {
                x: 0.0,
                y: 0.0,
                width: 1920.0,
                height: 1080.0,
                ..PORTRAIT
            };
            Ok(Some((
                bounds,
                backing_size(bounds, (1920, 1080), (1920, 1080)).unwrap(),
            )))
        })
        .unwrap();
        assert_eq!(displays.len(), 2);
        assert_eq!(displays[0].id, 42);
        assert!(!displays[0].primary);
        assert_eq!(displays[0].bounds, PORTRAIT);
        assert_eq!(displays[0].pixels, PixelSize::new(1800, 2880).unwrap());
        assert_eq!(displays[1].id, 7);
        assert!(displays[1].primary);
        assert_eq!(displays[1].pixels, PixelSize::new(1920, 1080).unwrap());
    }

    #[test]
    fn layout_is_unavailable_from_first_begin_until_first_completion() {
        let state = DisplayTopology::default();
        let original = state.generation().unwrap();
        for _ in 0..2 {
            state.changed(CGDisplayChangeSummaryFlags::BeginConfigurationFlag);
            assert!(matches!(state.generation(), Err(MacError::DisplayChanged)));
            let result = stable_layout(
                || state.generation(),
                |_| panic!("must not query modes during reconfiguration"),
            );
            assert!(matches!(result, Err(MacError::DisplayChanged)));
        }
        state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
        let updated = state.generation().unwrap();
        assert_ne!(updated, original);
        state.changed(CGDisplayChangeSummaryFlags::empty());
        assert_ne!(state.generation().unwrap(), updated);
    }

    #[test]
    fn reconfiguration_during_mode_reads_invalidates_the_entire_layout() {
        let state = DisplayTopology::default();
        let result = stable_layout(
            || state.generation(),
            |initial| {
                layout(initial, &[1, 2], 1, |_| {
                    state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
                    Ok(Some((PORTRAIT, PixelSize::new(900, 1440).unwrap())))
                })
            },
        );
        assert!(matches!(result, Err(MacError::DisplayChanged)));

        let result = stable_layout(
            || state.generation(),
            |initial| {
                state.changed(CGDisplayChangeSummaryFlags::BeginConfigurationFlag);
                layout(initial, &[1], 1, |_| {
                    Err((c"mode_unavailable", String::new()))
                })
            },
        );
        assert!(matches!(result, Err(MacError::DisplayChanged)));
    }

    #[test]
    fn diagnostics_report_only_rejected_reads_from_a_stable_generation() {
        use std::cell::RefCell;
        thread_local! {
            static EVENTS: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
        }
        extern "C" fn observe(reason: *const c_char, details: *const u8, len: usize) {
            // SAFETY: Both strings are borrowed for the synchronous callback.
            let reason = unsafe { CStr::from_ptr(reason) }.to_string_lossy();
            let details =
                String::from_utf8_lossy(unsafe { std::slice::from_raw_parts(details, len) });
            EVENTS.with_borrow_mut(|events| events.push(format!("{reason} {details}")));
        }
        let state = DisplayTopology::default();
        let generation = || state.generation();
        let empty = |initial| layout(initial, &[], 12, |_| unreachable!());
        set_diagnostic_callback(Some(observe));
        let rejected = stable_layout(generation, empty);
        let stale = stable_layout(generation, |initial| {
            state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
            empty(initial)
        });
        let recovered = stable_layout(generation, |initial| {
            layout(initial, &[12], 12, |_| {
                Ok(Some((PORTRAIT, PixelSize::new(900, 1440).unwrap())))
            })
        });
        set_diagnostic_callback(None);
        let disconnected = stable_layout(generation, empty);

        assert!(matches!(rejected, Err(MacError::TargetUnavailable)));
        assert!(matches!(stale, Err(MacError::DisplayChanged)));
        assert!(recovered.is_ok());
        assert!(matches!(disconnected, Err(MacError::TargetUnavailable)));
        assert_eq!(
            EVENTS.take(),
            ["empty_active_list generation=0 active_count=0 active_ids=[] primary_id=12"]
        );
    }

    #[test]
    fn incomplete_or_invalid_displays_do_not_publish_a_partial_layout() {
        let valid = |_| Ok(Some((PORTRAIT, PixelSize::new(900, 1440).unwrap())));
        for (ids, reason) in [
            (&[][..], c"empty_active_list"),
            (&[0], c"zero_display_id"),
            (&[1, 1], c"duplicate_display_id"),
            (&[2], c"primary_missing"),
        ] {
            let failure = layout(1, ids, 1, valid).unwrap_err();
            assert!(matches!(failure.error, MacError::TargetUnavailable));
            assert_eq!(failure.reason, reason);
        }
        let mirrored = layout(
            1,
            &[1, 2],
            1,
            |id| if id == 1 { Ok(None) } else { valid(id) },
        );
        assert_eq!(mirrored.unwrap_err().reason, c"primary_mirrored");
        let failure = layout(1, &[1, 2], 1, |id| {
            if id == 2 {
                Err((c"mode_unavailable", String::new()))
            } else {
                valid(id)
            }
        })
        .unwrap_err();
        assert!(matches!(failure.error, MacError::TargetUnavailable));
        assert_eq!(failure.reason, c"mode_unavailable");
        assert_eq!(
            failure.details,
            "active_count=2 active_ids=[1, 2] primary_id=1 display_id=2"
        );
    }

    #[test]
    fn invalid_geometry_identifies_which_size_check_failed() {
        assert_eq!(
            backing_size(PORTRAIT, (0, 900), (2880, 1800)),
            Err(c"zero_mode_size")
        );
        assert_eq!(
            backing_size(PORTRAIT, (1440, 900), (2880, 0)),
            Err(c"zero_pixel_size")
        );
        assert_eq!(
            backing_size(PORTRAIT, (1, 1), (usize::MAX, 1)),
            Err(c"pixel_size_out_of_range")
        );
        for width in [0.0, -1.0, f64::NAN, f64::INFINITY] {
            assert_eq!(
                backing_size(DesktopRect { width, ..PORTRAIT }, (1, 1), (1, 1)),
                Err(c"invalid_bounds")
            );
        }
    }
}
