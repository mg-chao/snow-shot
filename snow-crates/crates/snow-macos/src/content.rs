use crate::{MacError, MacResult, deadline::Deadline, display::desktop_rect, permission};
use block2::RcBlock;
use objc2::{AnyThread, rc::Retained};
use objc2_core_foundation::{
    CFArray, CFBoolean, CFDictionary, CFNumber, CFRetained, CFString, CFType, CGRect,
};
use objc2_core_graphics::{
    CGRectMakeWithDictionaryRepresentation, CGWindowListCopyWindowInfo, CGWindowListOption,
    kCGWindowBounds, kCGWindowIsOnscreen, kCGWindowNumber, kCGWindowOwnerPID,
};
use objc2_foundation::NSError;
use objc2_screen_capture_kit::*;
use snow_media::geometry::{DesktopRect, PixelSize};
use std::ptr::NonNull;
use std::time::Duration;

#[derive(Clone, Debug)]
pub struct WindowInfo {
    pub id: u32,
    pub process_id: i32,
    pub title: String,
    pub bounds: DesktopRect,
    pub on_screen: bool,
    pub pixels: Option<PixelSize>,
}

/// Immutable shareable-content snapshot that may move with a capture session.
#[derive(Clone)]
pub(crate) struct SharedSnapshot(Retained<SCShareableContent>);
// SAFETY: SCShareableContent and its immutable snapshot objects are documented
// for asynchronous enumeration and concurrent reads; no mutation is exposed.
unsafe impl Send for SharedSnapshot {}
impl std::ops::Deref for SharedSnapshot {
    type Target = SCShareableContent;
    fn deref(&self) -> &SCShareableContent {
        &self.0
    }
}

/// ScreenCaptureKit always returns windows alongside displays. Request the
/// wider inventory only when a filter must resolve an offscreen target.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WindowScope {
    OnScreen,
    All,
}

impl WindowScope {
    pub(crate) fn for_capture(
        persistent_window: bool,
        excluded_windows: &[u32],
        excluded_processes: &[i32],
    ) -> Self {
        if persistent_window || !excluded_windows.is_empty() || !excluded_processes.is_empty() {
            Self::All
        } else {
            Self::OnScreen
        }
    }
}

/// A popup may have a WindowServer ID before ScreenCaptureKit enumerates it.
/// Retry on a preparation worker; never acknowledge a silently omitted exclusion.
pub(crate) fn shareable_content_with_required_windows(
    deadline: Deadline,
    cancellation: &crate::CancellationToken,
    scope: WindowScope,
    required: &[u32],
) -> MacResult<SharedSnapshot> {
    if required.is_empty() {
        return shareable_content(deadline, cancellation, scope);
    }
    loop {
        let snapshot = shareable_content(deadline, cancellation, WindowScope::All)?;
        if has_required_windows(&snapshot, required) {
            return Ok(snapshot);
        }
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        std::thread::sleep(deadline.remaining()?.min(Duration::from_millis(25)));
    }
}
pub(crate) fn has_required_windows(content: &SCShareableContent, required: &[u32]) -> bool {
    if required.is_empty() {
        return true;
    }
    crate::exclusion_update::contains_required_windows(
        required,
        unsafe { content.windows() }
            .iter()
            .map(|window| unsafe { window.windowID() }),
    )
}
/// One fresh lookup. Recording updates and exclusion retries require live
/// window state. Only a desktop screenshot dispatch can share a result.
pub(crate) fn shareable_content(
    deadline: Deadline,
    cancellation: &crate::CancellationToken,
    scope: WindowScope,
) -> MacResult<SharedSnapshot> {
    if cancellation.is_canceled() {
        return Err(MacError::Canceled);
    }
    let (tx, rx) = crossbeam_channel::bounded(1);
    request_content(deadline, scope, move |result| {
        let _ = tx.try_send(result);
    })?;
    cancellation.wait_for(&rx, deadline.remaining()?)?
}

/// The completion runs on ScreenCaptureKit's queue and may outlive the caller.
pub(crate) fn request_content(
    deadline: Deadline,
    scope: WindowScope,
    complete: impl Fn(MacResult<SharedSnapshot>) + Send + Sync + 'static,
) -> MacResult<()> {
    deadline.remaining()?;
    permission::check_access()?;
    let completion = RcBlock::new(
        move |content: *mut SCShareableContent, error: *mut NSError| {
            let result = unsafe {
                if let Some(error) = error.as_ref() {
                    Err(MacError::from_native(error))
                } else {
                    Retained::retain(content)
                        .map(SharedSnapshot)
                        .ok_or(MacError::TargetUnavailable)
                }
            };
            complete(result);
        },
    );
    deadline.remaining()?;
    unsafe {
        SCShareableContent::getShareableContentExcludingDesktopWindows_onScreenWindowsOnly_completionHandler(
            false,
            scope == WindowScope::OnScreen,
            &completion,
        );
    }
    Ok(())
}

pub(crate) fn independent_window_filter(window: &SCWindow) -> Retained<SCContentFilter> {
    unsafe { SCContentFilter::initWithDesktopIndependentWindow(SCContentFilter::alloc(), window) }
}

fn inspect_window(window: &SCWindow) -> (WindowInfo, Retained<SCContentFilter>) {
    let filter = independent_window_filter(window);
    let info = unsafe {
        WindowInfo {
            id: window.windowID(),
            process_id: window.owningApplication().map_or(0, |app| app.processID()),
            title: window
                .title()
                .map_or_else(String::new, |title| title.to_string()),
            bounds: desktop_rect(window.frame()),
            on_screen: window.isOnScreen(),
            pixels: desktop_rect(filter.contentRect())
                .pixels_at_scale(f64::from(filter.pointPixelScale()))
                .ok(),
        }
    };
    (info, filter)
}

pub fn windows(timeout: Duration, scope: WindowScope) -> MacResult<Vec<WindowInfo>> {
    let content = shareable_content(
        Deadline::new(timeout)?,
        &crate::CancellationToken::default(),
        scope,
    )?;
    Ok(unsafe { content.windows() }
        .iter()
        .map(|window| inspect_window(&window).0)
        .collect())
}
/// Inspect only the requested window. The geometry polling hot path must not
/// allocate a content filter for every other window in the desktop session.
pub fn window(id: u32, timeout: Duration) -> MacResult<WindowInfo> {
    let content = shareable_content(
        Deadline::new(timeout)?,
        &crate::CancellationToken::default(),
        WindowScope::All,
    )?;
    window_from(&content, id).map(|(info, _)| info)
}
pub(crate) fn window_from(
    content: &SCShareableContent,
    id: u32,
) -> MacResult<(WindowInfo, Retained<SCContentFilter>)> {
    unsafe { content.windows() }
        .iter()
        .find(|window| unsafe { window.windowID() == id })
        .map(|window| inspect_window(&window))
        .ok_or(MacError::TargetUnavailable)
}

/// Geometry from WindowServer for one window, without a shareable-content snapshot.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct WindowProbe {
    pub process_id: i32,
    pub on_screen: bool,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
}
pub(crate) fn probe_window(id: u32) -> Option<WindowProbe> {
    probe_window_with(id, |options, id| CGWindowListCopyWindowInfo(options, id))
}

fn probe_window_with(
    id: u32,
    query: impl FnOnce(CGWindowListOption, u32) -> Option<CFRetained<CFArray>>,
) -> Option<WindowProbe> {
    // The single-window API takes a CGWindowID directly. DescriptionFromArray
    // instead requires pointer-sized IDs, not boxed Core Foundation numbers.
    let list = query(CGWindowListOption::OptionIncludingWindow, id)?;
    if list.count() < 1 {
        return None;
    }
    let value = unsafe { list.value_at_index(0) };
    let value = NonNull::new(value.cast_mut())?.cast::<CFType>();
    let dict = unsafe { CFRetained::retain(value) }
        .downcast::<CFDictionary>()
        .ok()?;
    let window_id = dictionary_value::<CFNumber>(&dict, unsafe { kCGWindowNumber })?.as_i64()?;
    if window_id != i64::from(id) {
        return None;
    }
    let process_id = dictionary_value::<CFNumber>(&dict, unsafe { kCGWindowOwnerPID })?.as_i32()?;
    let on_screen = dictionary_value::<CFBoolean>(&dict, unsafe { kCGWindowIsOnscreen })?.value();
    let bounds = dictionary_value::<CFDictionary>(&dict, unsafe { kCGWindowBounds })?;
    let mut rect = CGRect {
        origin: objc2_core_foundation::CGPoint { x: 0.0, y: 0.0 },
        size: objc2_core_foundation::CGSize {
            width: 0.0,
            height: 0.0,
        },
    };
    if !unsafe { CGRectMakeWithDictionaryRepresentation(Some(&bounds), &mut rect) } {
        return None;
    }
    Some(WindowProbe {
        process_id,
        on_screen,
        x: rect.origin.x,
        y: rect.origin.y,
        width: rect.size.width,
        height: rect.size.height,
    })
}
fn dictionary_value<T: objc2_core_foundation::ConcreteType>(
    dict: &CFDictionary,
    key: &CFString,
) -> Option<CFRetained<T>> {
    let raw = unsafe { dict.value(std::ptr::from_ref(key).cast()) };
    let ptr = NonNull::new(raw.cast_mut().cast::<CFType>())?;
    unsafe { CFRetained::retain(ptr) }.downcast().ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use objc2_core_foundation::{CGPoint, CGSize};
    use objc2_core_graphics::CGRectCreateDictionaryRepresentation;

    #[test]
    fn only_persistent_windows_and_exclusions_need_offscreen_capture_sources() {
        assert_eq!(
            WindowScope::for_capture(false, &[], &[]),
            WindowScope::OnScreen
        );
        assert_eq!(WindowScope::for_capture(true, &[], &[]), WindowScope::All);
        assert_eq!(
            WindowScope::for_capture(false, &[42], &[]),
            WindowScope::All
        );
        assert_eq!(WindowScope::for_capture(false, &[], &[7]), WindowScope::All);
    }

    fn description(id: u32, on_screen: bool, x: f64) -> CFRetained<CFArray> {
        let bounds = CGRectCreateDictionaryRepresentation(CGRect {
            origin: CGPoint { x, y: 12.5 },
            size: CGSize {
                width: 320.0,
                height: 180.0,
            },
        });
        let dict = CFDictionary::<CFType, CFType>::from_slices(
            &unsafe {
                [
                    kCGWindowNumber.as_ref(),
                    kCGWindowOwnerPID.as_ref(),
                    kCGWindowIsOnscreen.as_ref(),
                    kCGWindowBounds.as_ref(),
                ]
            },
            &[
                CFNumber::new_i64(i64::from(id)).as_ref(),
                CFNumber::new_i64(123).as_ref(),
                CFBoolean::new(on_screen).as_ref(),
                bounds.as_ref(),
            ],
        );
        let array = CFArray::<CFType>::from_objects(&[dict.as_ref()]);
        unsafe { CFRetained::retain(NonNull::from(array.as_opaque())) }
    }

    #[test]
    fn window_probe_queries_only_the_requested_id_and_tracks_geometry_and_visibility() {
        // No WindowServer or capture permission required: exercise the native
        // query contract and decode actual Core Foundation window dictionaries.
        for id in [1, 42, u32::MAX] {
            let probe = |on_screen, x| {
                probe_window_with(id, |options, requested| {
                    assert_eq!(options, CGWindowListOption::OptionIncludingWindow);
                    assert_eq!(requested, id);
                    Some(description(id, on_screen, x))
                })
                .unwrap()
            };
            let initial = probe(true, -10.25);
            assert_eq!(
                initial,
                WindowProbe {
                    process_id: 123,
                    on_screen: true,
                    x: -10.25,
                    y: 12.5,
                    width: 320.0,
                    height: 180.0,
                }
            );
            assert_eq!(initial, probe(true, -10.25));
            assert_ne!(initial, probe(true, 22.0));
            assert_ne!(initial, probe(false, -10.25));
        }
    }

    #[test]
    fn window_probe_rejects_unavailable_mismatched_and_malformed_descriptions() {
        assert!(probe_window_with(42, |_, _| None).is_none());
        assert!(
            probe_window_with(42, |_, _| {
                let array = CFArray::<CFType>::empty();
                Some(unsafe { CFRetained::retain(NonNull::from(array.as_opaque())) })
            })
            .is_none()
        );
        assert!(probe_window_with(42, |_, _| Some(description(43, true, 0.0))).is_none());
        for value in [
            CFNumber::new_i64(42).as_ref() as &CFType,
            CFDictionary::<CFType, CFType>::empty().as_ref(),
        ] {
            assert!(
                probe_window_with(42, |_, _| {
                    let array = CFArray::from_objects(&[value]);
                    Some(unsafe { CFRetained::retain(NonNull::from(array.as_opaque())) })
                })
                .is_none()
            );
        }
    }
}
