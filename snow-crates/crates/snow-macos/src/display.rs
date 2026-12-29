//! Desktop geometry is independent of capture permission and shareable windows.
use crate::{MacError, MacResult};
use objc2_core_foundation::CGRect;
use objc2_core_graphics::{
    CGDisplayBounds, CGDisplayChangeSummaryFlags, CGDisplayCopyDisplayMode,
    CGDisplayMirrorsDisplay, CGDisplayMode, CGError, CGGetActiveDisplayList, CGMainDisplayID,
};
use snow_media::geometry::{DesktopRect, DesktopSpace, PixelSize};
use std::sync::{
    OnceLock,
    atomic::{AtomicU64, Ordering},
};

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
    read: impl FnOnce(u64) -> MacResult<Vec<DisplayInfo>>,
) -> MacResult<Vec<DisplayInfo>> {
    let before = generation()?;
    let displays = read(before);
    if generation()? != before {
        return Err(MacError::DisplayChanged);
    }
    displays
}

/// Read the entire list once. The extra slot detects truncation at Snow Shot's
/// display limit without racing a separate count query during hot-plug.
fn read_displays(topology: u64) -> MacResult<Vec<DisplayInfo>> {
    const MAX_DISPLAYS: usize = 128;
    let mut ids = [0; MAX_DISPLAYS + 1];
    let mut count = 0;
    // SAFETY: Quartz writes at most ids.len() elements and one count.
    let status = unsafe { CGGetActiveDisplayList(ids.len() as u32, ids.as_mut_ptr(), &mut count) };
    if status != CGError::Success {
        return Err(MacError::Native {
            domain: "CoreGraphics".into(),
            code: status.0 as isize,
            message: "could not enumerate active displays".into(),
        });
    }
    if count as usize > MAX_DISPLAYS {
        return Err(MacError::Unsupported("too many active displays".into()));
    }
    layout(topology, &ids[..count as usize], main_display_id(), |id| {
        // Software mirrors can be active too. Only their source owns a desktop.
        if CGDisplayMirrorsDisplay(id) != 0 {
            return Ok(None);
        }
        let mode = CGDisplayCopyDisplayMode(id).ok_or(MacError::TargetUnavailable)?;
        let bounds = desktop_rect(CGDisplayBounds(id));
        let pixels = backing_size(
            bounds,
            (
                CGDisplayMode::width(Some(&mode)),
                CGDisplayMode::height(Some(&mode)),
            ),
            (
                CGDisplayMode::pixel_width(Some(&mode)),
                CGDisplayMode::pixel_height(Some(&mode)),
            ),
        )?;
        Ok(Some((bounds, pixels)))
    })
}

fn layout(
    topology: u64,
    ids: &[u32],
    primary: u32,
    mut geometry: impl FnMut(u32) -> MacResult<Option<(DesktopRect, PixelSize)>>,
) -> MacResult<Vec<DisplayInfo>> {
    let mut displays = Vec::with_capacity(ids.len());
    for (index, &id) in ids.iter().enumerate() {
        if id == 0 || ids[..index].contains(&id) {
            return Err(MacError::TargetUnavailable);
        }
        if let Some((bounds, pixels)) = geometry(id)? {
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
        return Err(MacError::TargetUnavailable);
    }
    Ok(displays)
}

fn backing_size(
    bounds: DesktopRect,
    mode: (usize, usize),
    pixels: (usize, usize),
) -> MacResult<PixelSize> {
    bounds.validate().map_err(|_| MacError::TargetUnavailable)?;
    // A mode can be unrotated. Apply its backing ratios to the oriented
    // Quartz bounds, leaving the desktop origin in points.
    let dimension = |points: f64, logical: usize, backing: usize| {
        if logical == 0 || backing == 0 {
            return Err(MacError::TargetUnavailable);
        }
        let size = (points * backing as f64 / logical as f64).round();
        if !(1.0..=f64::from(i32::MAX)).contains(&size) {
            return Err(MacError::TargetUnavailable);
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
                    backing_size(PORTRAIT, (1440, 900), (2880, 1800))?,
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
                backing_size(bounds, (1920, 1080), (1920, 1080))?,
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
            |_| {
                state.changed(CGDisplayChangeSummaryFlags::BeginConfigurationFlag);
                Err(MacError::TargetUnavailable)
            },
        );
        assert!(matches!(result, Err(MacError::DisplayChanged)));
    }

    #[test]
    fn incomplete_or_invalid_displays_do_not_publish_a_partial_layout() {
        let valid = |_| Ok(Some((PORTRAIT, PixelSize::new(900, 1440).unwrap())));
        for ids in [&[][..], &[0], &[1, 1], &[2]] {
            assert!(layout(1, ids, 1, valid).is_err());
        }
        assert!(
            layout(1, &[1, 2], 1, |id| {
                if id == 2 {
                    Err(MacError::TargetUnavailable)
                } else {
                    valid(id)
                }
            })
            .is_err()
        );
        assert!(backing_size(PORTRAIT, (0, 900), (2880, 1800)).is_err());
        assert!(backing_size(PORTRAIT, (1440, 900), (2880, 0)).is_err());
        assert!(backing_size(PORTRAIT, (1, 1), (usize::MAX, 1)).is_err());
        for width in [0.0, -1.0, f64::NAN, f64::INFINITY] {
            assert!(backing_size(DesktopRect { width, ..PORTRAIT }, (1, 1), (1, 1)).is_err());
        }
    }
}
