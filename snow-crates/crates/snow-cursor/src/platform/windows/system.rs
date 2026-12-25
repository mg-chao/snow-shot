//! Resolve shared Windows cursors to a physical image and hotspot. An application
//! cursor (including an explicitly sized copy) owns its geometry.

use std::time::{Duration, Instant};

use windows::Win32::UI::WindowsAndMessaging::{
    HCURSOR, IDC_APPSTARTING, IDC_ARROW, IDC_CROSS, IDC_HAND, IDC_HELP, IDC_IBEAM, IDC_NO,
    IDC_PERSON, IDC_PIN, IDC_SIZEALL, IDC_SIZENESW, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZEWE,
    IDC_UPARROW, IDC_WAIT, LoadCursorW,
};
use windows::core::{PCWSTR, w};

use super::CursorBitmaps;
use super::crosshair::CrosshairCache;
use super::resources::{RESOURCE_RETRY, Resolution, SchemeImage, copied_shape, scheme_shape};
use super::settings::CursorDisplay;
use crate::{CursorShape, CursorShapeCapture, CursorShapeId, crosshair_cursor_shape};

// Shared handles are mutable even while the registry and monitor stay unchanged.
const LIVE_CHECK_INTERVAL: Duration = Duration::from_millis(250);

const ROLES: &[(PCWSTR, PCWSTR)] = &[
    (IDC_ARROW, w!("Arrow")),
    (IDC_IBEAM, w!("IBeam")),
    (IDC_HAND, w!("Hand")),
    (IDC_WAIT, w!("Wait")),
    (IDC_APPSTARTING, w!("AppStarting")),
    (IDC_SIZEALL, w!("SizeAll")),
    (IDC_SIZEWE, w!("SizeWE")),
    (IDC_SIZENS, w!("SizeNS")),
    (IDC_SIZENWSE, w!("SizeNWSE")),
    (IDC_SIZENESW, w!("SizeNESW")),
    (IDC_UPARROW, w!("UpArrow")),
    (IDC_NO, w!("No")),
    (IDC_HELP, w!("Help")),
    (IDC_PIN, w!("Pin")),
    (IDC_PERSON, w!("Person")),
];

enum CursorRole {
    Crosshair,
    Stock(PCWSTR),
    Application,
}

fn identify(cursor: HCURSOR) -> CursorRole {
    let shared = |id: PCWSTR| unsafe { LoadCursorW(None, id) }.is_ok_and(|stock| stock == cursor);
    if shared(IDC_CROSS) {
        return CursorRole::Crosshair;
    }
    match ROLES.iter().find(|&&(id, _)| shared(id)) {
        Some(&(_, role)) => CursorRole::Stock(role),
        None => CursorRole::Application,
    }
}

struct SampledShape {
    handle: usize,
    display: CursorDisplay,
    image: Resolution,
    shared: Option<SharedCursor>,
}

struct SharedCursor {
    live_id: CursorShapeId,
    check_at: Instant,
}

#[derive(Default)]
pub(super) struct SystemCursorResolver {
    last: Option<SampledShape>,
    crosshairs: CrosshairCache,
}

impl SystemCursorResolver {
    pub(super) fn resolve(
        &mut self,
        cursor: HCURSOR,
        display: CursorDisplay,
        now: Instant,
    ) -> CursorShapeCapture {
        self.resolve_with(
            cursor,
            display,
            now,
            || CursorBitmaps::new(cursor)?.decode(),
            scheme_shape,
        )
    }

    fn resolve_with(
        &mut self,
        cursor: HCURSOR,
        display: CursorDisplay,
        now: Instant,
        read_live: impl FnOnce() -> Option<CursorShape>,
        load_scheme: impl FnOnce(PCWSTR, &CursorShape, Option<u32>) -> SchemeImage,
    ) -> CursorShapeCapture {
        // Store only a borrowed handle's identity. No Win32 handles cross threads.
        let handle = cursor.0 as usize;
        let live = if let Some(last) = &mut self.last
            && last.handle == handle
            && last.display == display
            && last.image.retry_at.is_none_or(|retry| now < retry)
        {
            let cached = || CursorShapeCapture::Captured(last.image.shape.clone());
            let Some(shared) = &mut last.shared else {
                return cached();
            };
            if now < shared.check_at {
                return cached();
            }
            let live = read_live();
            if live
                .as_ref()
                .is_some_and(|shape| shape.shape_id == shared.live_id)
            {
                shared.check_at = now + LIVE_CHECK_INTERVAL;
                return cached();
            }
            live
        } else {
            read_live()
        };

        // A complete inspection failure keeps the last authentic pixels. Don't
        // change their key, so the next poll will retry the failed observation.
        if let Some(live) = live {
            let role = identify(cursor);
            let shared = (!matches!(role, CursorRole::Application)).then_some(SharedCursor {
                live_id: live.shape_id,
                check_at: now + LIVE_CHECK_INTERVAL,
            });
            let image = match role {
                CursorRole::Crosshair => {
                    let scheme = load_scheme(w!("Crosshair"), &live, None);
                    shared_crosshair(live, display.size, scheme, now)
                }
                CursorRole::Stock(role) => match display.size {
                    Some(size) => {
                        let scheme = load_scheme(role, &live, Some(size));
                        stock_cursor(cursor, live, size, scheme, now)
                    }
                    None => Resolution::ready(live),
                },
                CursorRole::Application => self.crosshairs.normalize(&live, display.revision, now),
            };
            self.last = Some(SampledShape {
                handle,
                display,
                image,
                shared,
            });
        }
        self.last
            .as_ref()
            .map(|last| CursorShapeCapture::Captured(last.image.shape.clone()))
            .unwrap_or(CursorShapeCapture::Unavailable)
    }
}

fn shared_crosshair(
    live: CursorShape,
    size: Option<u32>,
    scheme: SchemeImage,
    now: Instant,
) -> Resolution {
    match scheme {
        SchemeImage::Overridden => Resolution::ready(live),
        SchemeImage::Retry => Resolution {
            shape: live,
            retry_at: Some(now + RESOURCE_RETRY),
        },
        SchemeImage::Loaded(_) | SchemeImage::Unavailable => {
            let (width, height) = size.map_or((live.width, live.height), |size| (size, size));
            Resolution::ready(crosshair_cursor_shape(width, height).unwrap_or(live))
        }
    }
}

fn stock_cursor(
    cursor: HCURSOR,
    live: CursorShape,
    size: u32,
    scheme: SchemeImage,
    now: Instant,
) -> Resolution {
    let mut retry_at = match scheme {
        SchemeImage::Loaded(shape) => return Resolution::ready(shape),
        SchemeImage::Overridden => return Resolution::ready(live),
        SchemeImage::Unavailable => None,
        SchemeImage::Retry => Some(now + RESOURCE_RETRY),
    };
    if (live.width, live.height) != (size, size) {
        if let Some(shape) = copied_shape(cursor, size, size) {
            return Resolution { shape, retry_at };
        }
        retry_at = Some(now + RESOURCE_RETRY);
    }
    Resolution {
        shape: live,
        retry_at,
    }
}

#[cfg(test)]
mod tests {
    use super::super::resources::verified_shape;
    use super::*;
    use crate::CursorCompositionMode;

    fn display(size: u32) -> CursorDisplay {
        CursorDisplay {
            size: Some(size),
            revision: 1,
        }
    }

    fn fixture(size: u32, color: u8) -> CursorShape {
        CursorShape::from_rgba(
            7,
            4,
            size,
            size,
            CursorCompositionMode::AlphaBlend,
            [color, 0, 0, 255].repeat((size * size) as usize),
        )
    }

    #[test]
    fn verified_scheme_tracks_revision_even_when_physical_and_nominal_sizes_match() {
        let _native = crate::platform::native_cursor_test();
        let cursor = unsafe { LoadCursorW(None, IDC_ARROW) }.unwrap();
        let live = fixture(48, 0);
        let mut resolver = SystemCursorResolver::default();
        let now = Instant::now();
        for revision in [1, 2] {
            let expected = fixture(48, revision as u8);
            let target = CursorDisplay {
                revision,
                ..display(48)
            };
            let sample = resolver.resolve_with(
                cursor,
                target,
                now,
                || Some(live.clone()),
                |role, actual, requested| {
                    assert_eq!(unsafe { role.to_string() }.unwrap(), "Arrow");
                    assert_eq!(requested, Some(48));
                    verified_shape(actual, Some(live.clone()), || Some(expected.clone()))
                },
            );
            assert_eq!(sample.shape(), Some(&expected));
            assert_eq!(
                resolver.resolve_with(
                    cursor,
                    target,
                    now,
                    || panic!("unexpected read"),
                    |_, _, _| panic!("cache miss")
                ),
                sample
            );
        }
    }

    #[test]
    fn live_overrides_win_on_first_observation_and_after_in_place_changes() {
        let _native = crate::platform::native_cursor_test();
        let nominal = fixture(48, 1);
        let changed_pixels = fixture(48, 2);
        let changed_hotspot = CursorShape::from_rgba(
            3,
            2,
            48,
            48,
            nominal.composition_mode,
            nominal.shape_rgba.clone(),
        );
        let custom_size = fixture(24, 3);
        for id in [IDC_ARROW, IDC_IBEAM, IDC_CROSS] {
            // Borrow an identity only. Never call SetSystemCursor on the user's desktop.
            let cursor = unsafe { LoadCursorW(None, id) }.unwrap();
            let mut resolver = SystemCursorResolver::default();
            let start = Instant::now();
            let physical = fixture(96, 4);
            let expected = if id == IDC_CROSS {
                crosshair_cursor_shape(96, 96).unwrap()
            } else {
                physical.clone()
            };
            let mut loads = 0;
            let mut observe = |tick, live: Option<&CursorShape>| {
                resolver
                    .resolve_with(
                        cursor,
                        display(96),
                        start + LIVE_CHECK_INTERVAL * tick,
                        || live.cloned(),
                        |_, actual, _| {
                            verified_shape(actual, Some(nominal.clone()), || {
                                loads += 1;
                                Some(physical.clone())
                            })
                        },
                    )
                    .into_shape()
                    .unwrap()
            };
            assert_eq!(observe(0, Some(&changed_pixels)), changed_pixels);
            assert_eq!(observe(1, Some(&nominal)), expected);
            let unchanged = observe(2, Some(&nominal));
            assert_eq!(unchanged, expected);
            // Failed reads retain authentic pixels and retry on the very next call.
            assert_eq!(observe(3, None), expected);
            assert_eq!(observe(3, Some(&changed_hotspot)), changed_hotspot);
            assert_eq!(observe(4, Some(&custom_size)), custom_size);
            assert_eq!(observe(5, Some(&nominal)), expected);
            assert_eq!(loads, 2);
        }
    }

    #[test]
    fn failed_scheme_load_recovers_on_the_same_handle_after_backoff() {
        let _native = crate::platform::native_cursor_test();
        let mut resolver = SystemCursorResolver::default();
        let cursor = unsafe { LoadCursorW(None, IDC_ARROW) }.unwrap();
        let now = Instant::now();
        let read_live = || Some(fixture(96, 1));
        let first = resolver.resolve_with(cursor, display(96), now, read_live, |_, _, _| {
            SchemeImage::Retry
        });
        assert!(first.shape().is_some());
        let expected = fixture(96, 33);
        assert_ne!(first.shape_id(), Some(expected.shape_id));
        let before_retry = now + RESOURCE_RETRY / 2;
        assert_eq!(
            resolver.resolve_with(
                cursor,
                display(96),
                before_retry,
                || panic!("too soon"),
                |_, _, _| panic!("too soon")
            ),
            first
        );
        let recovered = resolver.resolve_with(
            cursor,
            display(96),
            now + RESOURCE_RETRY,
            read_live,
            |_, _, _| SchemeImage::Loaded(expected.clone()),
        );
        assert_eq!(recovered.shape(), Some(&expected));
        let later = now + Duration::from_secs(5);
        assert_eq!(
            resolver.resolve_with(cursor, display(96), later, read_live, |_, _, _| panic!(
                "resolved"
            )),
            recovered
        );
    }

    #[test]
    fn unsupported_scheme_uses_a_stable_fallback() {
        let _native = crate::platform::native_cursor_test();
        let mut resolver = SystemCursorResolver::default();
        let cursor = unsafe { LoadCursorW(None, IDC_ARROW) }.unwrap();
        let now = Instant::now();
        let read_live = || Some(fixture(48, 1));
        let first = resolver.resolve_with(cursor, display(48), now, read_live, |_, _, _| {
            SchemeImage::Unavailable
        });
        assert!(first.shape().is_some());
        let later = now + Duration::from_secs(5);
        assert_eq!(
            resolver.resolve_with(cursor, display(48), later, read_live, |_, _, _| panic!(
                "unexpected retry"
            )),
            first
        );
    }

    #[test]
    fn shared_handle_tracks_size_changes_and_reuses_only_the_current_shape() {
        let _native = crate::platform::native_cursor_test();
        let _dpi = super::super::RestoreDpi::per_monitor();
        // Load shared handles without installing a cursor or changing user settings.
        for id in [IDC_ARROW, IDC_IBEAM, IDC_CROSS] {
            let stock = unsafe { LoadCursorW(None, id) }.unwrap();
            let mut resolver = SystemCursorResolver::default();
            let now = Instant::now();
            let mut previous = None;
            for size in [32, 96, 144, 96, 32] {
                let mut sample = || {
                    resolver
                        .resolve(stock, display(size), now)
                        .into_shape()
                        .unwrap()
                };
                let shape = sample();
                assert_eq!((shape.width, shape.height), (size, size));
                assert!(shape.hotspot_x < size && shape.hotspot_y < size);
                assert_ne!(previous, Some(shape.shape_id));
                previous = Some(shape.shape_id);
                assert!(std::sync::Arc::ptr_eq(
                    &shape.shape_rgba,
                    &sample().shape_rgba
                ));
                if id == IDC_CROSS {
                    assert_eq!(shape, crosshair_cursor_shape(size, size).unwrap());
                }
            }
        }
    }
}
