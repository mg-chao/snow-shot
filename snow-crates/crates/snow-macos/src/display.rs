//! Desktop geometry is independent of capture permission and shareable windows.
use crate::{CancellationToken, MacError, MacResult, deadline::Deadline};
use objc2_core_foundation::{CGRect, CGSize};
use objc2_core_graphics::{
    CGDisplayBounds, CGDisplayChangeSummaryFlags, CGDisplayCopyDisplayMode,
    CGDisplayMirrorsDisplay, CGDisplayMode, CGError, CGGetActiveDisplayList, CGMainDisplayID,
};
use snow_media::geometry::{DesktopRect, DesktopSpace, PixelSize};
use std::{
    cell::LazyCell,
    ffi::{CStr, c_char},
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicU64, Ordering},
    },
};

mod appkit;
use appkit::ScreenSize;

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
        // A request abandoned by its caller says nothing about the displays.
        if matches!(self.error, MacError::Canceled) {
            return self.error;
        }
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

/// Standalone enumeration has no capture budget. Only create a token and
/// start the main-thread timeout if Quartz is missing a mode.
pub fn active_displays() -> MacResult<Vec<DisplayInfo>> {
    enumerate(|| {
        appkit::screen_sizes(
            Deadline::new(appkit::MAIN_THREAD_TIMEOUT)?,
            &CancellationToken::default(),
        )
    })
}

pub(crate) fn active_displays_for_capture(
    deadline: Deadline,
    cancellation: &CancellationToken,
) -> MacResult<Vec<DisplayInfo>> {
    enumerate(|| appkit::screen_sizes(deadline, cancellation))
}

fn enumerate(
    read_screens: impl FnOnce() -> MacResult<Vec<ScreenSize>>,
) -> MacResult<Vec<DisplayInfo>> {
    stable_layout(topology, |initial| read_displays(initial, read_screens))
}

/// Reject a desktop assembled across a reconfiguration, including changes
/// where the primary display stays the same.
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
fn read_displays(
    topology: u64,
    read_screens: impl FnOnce() -> MacResult<Vec<ScreenSize>>,
) -> Result<Vec<DisplayInfo>, ReadFailure> {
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
    layout(
        topology,
        &ids[..count as usize],
        main_display_id(),
        quartz_geometry,
        read_screens,
    )
}

enum QuartzGeometry {
    Mirror,
    WithMode(DesktopRect, PixelSize),
    MissingMode(DesktopRect),
}

type GeometryRead = Result<QuartzGeometry, (&'static CStr, String)>;

fn quartz_geometry(id: u32) -> GeometryRead {
    // Software mirrors can be active too. Only their source owns a desktop.
    if CGDisplayMirrorsDisplay(id) != 0 {
        return Ok(QuartzGeometry::Mirror);
    }
    let bounds = desktop_rect(CGDisplayBounds(id));
    let Some(mode) = CGDisplayCopyDisplayMode(id) else {
        return Ok(QuartzGeometry::MissingMode(bounds));
    };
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
    Ok(QuartzGeometry::WithMode(bounds, pixels))
}

fn layout(
    topology: u64,
    ids: &[u32],
    primary: u32,
    mut read_geometry: impl FnMut(u32) -> GeometryRead,
    read_screens: impl FnOnce() -> MacResult<Vec<ScreenSize>>,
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
    // A mode can stay unavailable after wake. Share one fresh AppKit read
    // between affected displays, never across layout reads or generations.
    let screens = LazyCell::new(read_screens);
    let mut displays = Vec::with_capacity(ids.len());
    for (index, &id) in ids.iter().enumerate() {
        if id == 0 {
            return Err(reject(c"zero_display_id", Some(id), ""));
        }
        if ids[..index].contains(&id) {
            return Err(reject(c"duplicate_display_id", Some(id), ""));
        }
        let geometry =
            read_geometry(id).map_err(|(reason, detail)| reject(reason, Some(id), &detail))?;
        let (bounds, pixels) = match geometry {
            QuartzGeometry::Mirror => continue,
            QuartzGeometry::WithMode(bounds, pixels) => (bounds, pixels),
            QuartzGeometry::MissingMode(bounds) => {
                let unavailable = |cause: &str| {
                    reject(c"mode_unavailable", Some(id), &format!("fallback={cause}"))
                };
                let screens = screens.as_deref().map_err(|error| {
                    let cause = match error {
                        MacError::Timeout => "appkit_timeout",
                        _ => "appkit_unavailable",
                    };
                    ReadFailure {
                        error: error.clone(),
                        ..unavailable(cause)
                    }
                })?;
                let pixels = screen_backing_size(id, bounds, screens).map_err(unavailable)?;
                (bounds, pixels)
            }
        };
        displays.push(DisplayInfo {
            id,
            bounds,
            pixels,
            primary: id == primary,
            topology,
        });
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

fn screen_backing_size(
    id: u32,
    bounds: DesktopRect,
    screens: &[ScreenSize],
) -> Result<PixelSize, &'static str> {
    bounds.validate().map_err(|_| "invalid_bounds")?;
    let screen = screens
        .iter()
        .find(|screen| screen.id == id)
        .ok_or("screen_missing")?;
    // AppKit and Quartz use different desktop origins. Compare oriented
    // point extents and borrow only the pixel dimensions from AppKit.
    if screen.points != CGSize::new(bounds.width, bounds.height) {
        return Err("size_mismatch");
    }
    Ok(PixelSize {
        width: pixel_dimension(screen.pixels.width).ok_or("invalid_pixels")?,
        height: pixel_dimension(screen.pixels.height).ok_or("invalid_pixels")?,
    })
}

fn pixel_dimension(value: f64) -> Option<u32> {
    let size = value.round();
    (1.0..=f64::from(i32::MAX))
        .contains(&size)
        .then_some(size as u32)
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
        pixel_dimension(points * backing as f64 / logical as f64).ok_or(c"pixel_size_out_of_range")
    };
    Ok(PixelSize {
        width: dimension(bounds.width, mode.0, pixels.0)?,
        height: dimension(bounds.height, mode.1, pixels.1)?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use QuartzGeometry::{Mirror, MissingMode, WithMode};

    const PORTRAIT: DesktopRect = DesktopRect {
        space: DesktopSpace::Points,
        x: -900.0,
        y: -80.0,
        width: 900.0,
        height: 1440.0,
    };
    const PRIMARY: DesktopRect = DesktopRect {
        x: 0.0,
        y: 0.0,
        width: 1920.0,
        height: 1080.0,
        ..PORTRAIT
    };
    const LEFT: ScreenSize = ScreenSize {
        id: 2,
        points: CGSize::new(PORTRAIT.width, PORTRAIT.height),
        pixels: CGSize::new(1800.0, 2880.0),
    };

    fn no_appkit() -> MacResult<Vec<ScreenSize>> {
        panic!("must not query AppKit without a missing mode")
    }

    fn primary_mode(_: u32) -> GeometryRead {
        let pixels = backing_size(PRIMARY, (1920, 1080), (1920, 1080)).unwrap();
        Ok(WithMode(PRIMARY, pixels))
    }

    #[test]
    fn layout_preserves_display_ids_oriented_retina_pixels_and_point_origins() {
        let read = |id| match id {
            9 => Ok(Mirror),
            42 => Ok(WithMode(
                PORTRAIT,
                backing_size(PORTRAIT, (1440, 900), (2880, 1800)).unwrap(),
            )),
            _ => primary_mode(id),
        };
        let displays = layout(1, &[42, 7, 9], 7, read, no_appkit).unwrap();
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
    fn missing_secondary_mode_after_wake_keeps_both_displays() {
        let read = |id| match id {
            2 => Ok(MissingMode(PORTRAIT)),
            _ => primary_mode(id),
        };
        // The first screen has the same point size but the wrong ID and scale.
        let other = ScreenSize {
            id: 7,
            pixels: LEFT.points,
            ..LEFT
        };
        let displays = layout(2, &[3, 2], 3, read, || Ok(vec![other, LEFT])).unwrap();
        assert_eq!(displays.len(), 2);
        assert!(displays[0].primary);
        assert_eq!(displays[0].pixels, PixelSize::new(1920, 1080).unwrap());
        assert_eq!(displays[1].id, 2);
        assert!(!displays[1].primary);
        assert_eq!(displays[1].bounds, PORTRAIT);
        assert_eq!(displays[1].pixels, PixelSize::new(1800, 2880).unwrap());
        assert_eq!(displays[1].topology, 2);
    }

    #[test]
    fn missing_modes_share_one_snapshot_only_within_the_current_read() {
        let read = |id| Ok(MissingMode(if id == 2 { PORTRAIT } else { PRIMARY }));
        let primary = ScreenSize {
            id: 3,
            points: CGSize::new(PRIMARY.width, PRIMARY.height),
            pixels: CGSize::new(3840.0, 2160.0),
        };
        let displays = layout(2, &[3, 2], 3, read, || Ok(vec![LEFT, primary])).unwrap();
        assert_eq!(displays[0].pixels, PixelSize::new(3840, 2160).unwrap());
        assert_eq!(displays[1].pixels, PixelSize::new(1800, 2880).unwrap());
        let failed = layout(2, &[3, 2], 3, read, || {
            Err(snow_core::cancellation::WaitError::Disconnected.into())
        })
        .unwrap_err();
        assert!(matches!(failed.error, MacError::Native { .. }));
        assert_eq!(failed.reason, c"mode_unavailable");
        assert!(
            failed
                .details
                .ends_with("display_id=3 fallback=appkit_unavailable")
        );
    }

    #[test]
    fn expired_or_canceled_capture_cannot_use_the_appkit_fallback() {
        let read = |deadline, cancellation: &CancellationToken| {
            layout(
                1,
                &[2],
                2,
                |_| Ok(MissingMode(PORTRAIT)),
                || appkit::screen_sizes(deadline, cancellation),
            )
            .unwrap_err()
            .error
        };
        let token = CancellationToken::default();
        assert!(matches!(
            read(Deadline::expired(), &token),
            MacError::Timeout
        ));
        token.cancel();
        assert!(matches!(
            read(Deadline::expired(), &token),
            MacError::Canceled
        ));
    }

    #[test]
    fn changing_displays_during_appkit_lookup_invalidates_the_snapshot() {
        let state = DisplayTopology::default();
        let result = stable_layout(
            || state.generation(),
            |initial| {
                layout(
                    initial,
                    &[2],
                    2,
                    |_| Ok(MissingMode(PORTRAIT)),
                    || {
                        state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
                        Ok(vec![LEFT])
                    },
                )
            },
        );
        assert!(matches!(result, Err(MacError::DisplayChanged)));
    }

    #[test]
    fn appkit_cannot_override_inconsistent_or_invalid_geometry() {
        let stale = ScreenSize {
            points: CGSize::new(1440.0, 900.0),
            ..LEFT
        };
        assert_eq!(
            screen_backing_size(2, PORTRAIT, &[stale]),
            Err("size_mismatch")
        );
        let invalid = DesktopRect {
            x: f64::NAN,
            ..PORTRAIT
        };
        assert_eq!(
            screen_backing_size(2, invalid, &[LEFT]),
            Err("invalid_bounds")
        );
        for width in [
            0.0,
            -1.0,
            f64::NAN,
            f64::INFINITY,
            f64::from(i32::MAX) + 1.0,
        ] {
            let screen = ScreenSize {
                pixels: CGSize::new(width, 2880.0),
                ..LEFT
            };
            assert_eq!(
                screen_backing_size(2, PORTRAIT, &[screen]),
                Err("invalid_pixels")
            );
        }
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
                let read = |id| {
                    state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
                    primary_mode(id)
                };
                layout(initial, &[1, 2], 1, read, no_appkit)
            },
        );
        assert!(matches!(result, Err(MacError::DisplayChanged)));

        let result = stable_layout(
            || state.generation(),
            |initial| {
                state.changed(CGDisplayChangeSummaryFlags::BeginConfigurationFlag);
                layout(
                    initial,
                    &[1],
                    1,
                    |_| Ok(MissingMode(PRIMARY)),
                    || Err(MacError::Timeout),
                )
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
        let empty = |initial| layout(initial, &[], 12, |_| unreachable!(), no_appkit);
        set_diagnostic_callback(Some(observe));
        let rejected = stable_layout(generation, empty);
        let stale = stable_layout(generation, |initial| {
            state.changed(CGDisplayChangeSummaryFlags::SetModeFlag);
            empty(initial)
        });
        let missing_mode =
            |initial, screens| layout(initial, &[2], 2, |_| Ok(MissingMode(PORTRAIT)), || screens);
        let canceled = stable_layout(generation, |initial| {
            missing_mode(initial, Err(MacError::Canceled))
        });
        let timed_out = stable_layout(generation, |initial| {
            missing_mode(initial, Err(MacError::Timeout))
        });
        let recovered = stable_layout(generation, |initial| missing_mode(initial, Ok(vec![LEFT])));
        set_diagnostic_callback(None);
        let disconnected = stable_layout(generation, empty);

        assert!(matches!(rejected, Err(MacError::TargetUnavailable)));
        assert!(matches!(stale, Err(MacError::DisplayChanged)));
        assert!(matches!(canceled, Err(MacError::Canceled)));
        assert!(matches!(timed_out, Err(MacError::Timeout)));
        assert!(recovered.is_ok());
        assert!(matches!(disconnected, Err(MacError::TargetUnavailable)));
        assert_eq!(
            EVENTS.take(),
            [
                "empty_active_list generation=0 active_count=0 active_ids=[] primary_id=12",
                "mode_unavailable generation=1 active_count=1 active_ids=[2] primary_id=2 display_id=2 fallback=appkit_timeout",
            ]
        );
    }

    #[test]
    fn incomplete_or_invalid_displays_do_not_publish_a_partial_layout() {
        for (ids, reason) in [
            (&[][..], c"empty_active_list"),
            (&[0], c"zero_display_id"),
            (&[1, 1], c"duplicate_display_id"),
            (&[2], c"primary_missing"),
        ] {
            let failure = layout(1, ids, 1, primary_mode, no_appkit).unwrap_err();
            assert!(matches!(failure.error, MacError::TargetUnavailable));
            assert_eq!(failure.reason, reason);
        }
        let mirrored = layout(
            1,
            &[1, 2],
            1,
            |id| {
                if id == 1 {
                    Ok(Mirror)
                } else {
                    primary_mode(id)
                }
            },
            no_appkit,
        );
        assert_eq!(mirrored.unwrap_err().reason, c"primary_mirrored");
        let read = |id| {
            if id == 2 {
                Ok(MissingMode(PORTRAIT))
            } else {
                primary_mode(id)
            }
        };
        let failure = layout(1, &[1, 2], 1, read, || {
            Ok(vec![ScreenSize { id: 1, ..LEFT }])
        })
        .unwrap_err();
        assert!(matches!(failure.error, MacError::TargetUnavailable));
        assert_eq!(failure.reason, c"mode_unavailable");
        assert_eq!(
            failure.details,
            "active_count=2 active_ids=[1, 2] primary_id=1 display_id=2 fallback=screen_missing"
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
