//! Match the two representations of a stock crosshair at the observed size.
//! A copied resource and a Desktop Duplication image can have different hotspots.

use std::time::Instant;

use windows::Win32::UI::WindowsAndMessaging::{IDC_CROSS, LoadCursorW};
use windows::core::w;

use super::resources::{RESOURCE_RETRY, Resolution, SchemeImage, copied_shape, scheme_shape};
use super::settings::SettingsCache;
use super::{CursorBitmaps, RestoreDpi};
use crate::{CursorShape, CursorShapeId, crosshair_cursor_shape, model::MAX_CURSOR_DIMENSION};

/// Replaces only exact matches of the stock Windows crosshair. A backend with
/// physical pointer pixels (DXGI) does not need a monitor or a scale factor.
#[derive(Default)]
pub struct WindowsCrosshairNormalizer {
    settings: SettingsCache,
    cache: CrosshairCache,
    fixed: Option<CursorShape>,
}

impl WindowsCrosshairNormalizer {
    pub fn new() -> Self {
        Self::default()
    }

    /// Supplies a fixed stock reference for deterministic backend tests.
    #[doc(hidden)]
    pub fn with_system_shape(system_shape: CursorShape) -> Self {
        Self {
            fixed: Some(system_shape),
            ..Self::default()
        }
    }

    pub fn normalize_shape(&mut self, shape: &CursorShape) -> CursorShape {
        let now = Instant::now();
        if let Some(reference) = &self.fixed {
            return self
                .cache
                .normalize_with(shape, 0, now, || References {
                    copy: Some(reference.clone()),
                    scheme: None,
                    retry_at: None,
                })
                .shape;
        }
        self.cache
            .normalize(shape, self.settings.revision(now), now)
            .shape
    }
}

struct References {
    copy: Option<CursorShape>,
    scheme: Option<CursorShape>,
    retry_at: Option<Instant>,
}

impl References {
    fn load(width: u32, height: u32, now: Instant) -> Self {
        let retry = Self {
            copy: None,
            scheme: None,
            retry_at: Some(now + RESOURCE_RETRY),
        };
        let Ok(stock) = (unsafe { LoadCursorW(None, IDC_CROSS) }) else {
            return retry;
        };
        let size = (width == height).then_some(width);
        // A DPI-unaware worker can see a virtualized shared bitmap that differs
        // from a default-size file load. Verify in the sampler's DPI context,
        // then reproduce CopyImage in the original caller's context.
        let verified = {
            let _dpi = RestoreDpi::per_monitor();
            let Some(live) = CursorBitmaps::new(stock).and_then(|image| image.decode()) else {
                return retry;
            };
            scheme_shape(w!("Crosshair"), &live, size)
        };
        let scheme = match verified {
            SchemeImage::Loaded(shape) => size.map(|_| shape),
            SchemeImage::Unavailable => None,
            // A copy of a runtime override must never become a stock reference.
            SchemeImage::Overridden | SchemeImage::Retry => return retry,
        };
        let copy = copied_shape(stock, width, height);
        let retry_at = copy.is_none().then_some(now + RESOURCE_RETRY);
        Self {
            copy,
            scheme,
            retry_at,
        }
    }
}

/// Bound memory to one physical size. A different incoming shape (including
/// every frame of an animated pointer) only needs an in-memory comparison.
struct SizedReferences {
    dimensions: (u32, u32),
    revision: u64,
    images: References,
    last_match: Option<(CursorShapeId, bool)>,
    replacement: Option<CursorShape>,
}

#[derive(Default)]
pub(super) struct CrosshairCache {
    current: Option<SizedReferences>,
}

impl CrosshairCache {
    pub(super) fn normalize(
        &mut self,
        shape: &CursorShape,
        revision: u64,
        now: Instant,
    ) -> Resolution {
        self.normalize_with(shape, revision, now, || {
            References::load(shape.width, shape.height, now)
        })
    }

    fn normalize_with(
        &mut self,
        shape: &CursorShape,
        revision: u64,
        now: Instant,
        load: impl FnOnce() -> References,
    ) -> Resolution {
        let dimensions = (shape.width, shape.height);
        if !(1..=MAX_CURSOR_DIMENSION).contains(&shape.width)
            || !(1..=MAX_CURSOR_DIMENSION).contains(&shape.height)
        {
            return Resolution::ready(shape.clone());
        }
        if self.current.as_ref().is_some_and(|entry| {
            entry.dimensions != dimensions
                || entry.revision != revision
                || entry.images.retry_at.is_some_and(|retry| now >= retry)
        }) {
            self.current = None;
        }
        let entry = self.current.get_or_insert_with(|| SizedReferences {
            dimensions,
            revision,
            images: load(),
            last_match: None,
            replacement: None,
        });
        let matched = match entry.last_match {
            Some((id, matched)) if id == shape.shape_id => matched,
            _ => {
                let matched = entry.images.copy.as_ref() == Some(shape)
                    || entry.images.scheme.as_ref() == Some(shape);
                entry.last_match = Some((shape.shape_id, matched));
                matched
            }
        };
        if matched {
            let replacement = entry.replacement.get_or_insert_with(|| {
                crosshair_cursor_shape(shape.width, shape.height).expect("validated dimensions")
            });
            return Resolution::ready(replacement.clone());
        }
        Resolution {
            shape: shape.clone(),
            retry_at: entry.images.retry_at,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::CursorCompositionMode;

    fn fixture(size: u32, hotspot: u32) -> CursorShape {
        CursorShape::from_rgba(
            hotspot,
            hotspot,
            size,
            size,
            CursorCompositionMode::MaskedColor,
            vec![255; (size * size * 4) as usize],
        )
    }

    #[test]
    fn references_are_shared_by_size_and_reloaded_on_theme_change() {
        let mut cache = CrosshairCache::default();
        let now = Instant::now();
        let copy = fixture(72, 35);
        let theme = fixture(72, 36);
        let ordinary = [fixture(72, 2), fixture(72, 5)];
        let mut loads = 0;
        let mut normalize = |shape, revision| {
            cache
                .normalize_with(shape, revision, now, || {
                    loads += 1;
                    References {
                        copy: Some(copy.clone()),
                        scheme: (revision == 1).then(|| theme.clone()),
                        retry_at: None,
                    }
                })
                .shape
        };
        for i in 0..60 {
            let input = &ordinary[i % 2];
            assert_eq!(normalize(input, 1), *input);
        }
        let first = normalize(&copy, 1);
        let second = normalize(&theme, 1);
        assert_eq!(first, crosshair_cursor_shape(72, 72).unwrap());
        assert!(std::sync::Arc::ptr_eq(
            &first.shape_rgba,
            &second.shape_rgba
        ));
        assert_eq!(normalize(&theme, 2), theme);
        let other_size = fixture(48, 1);
        assert_eq!(normalize(&other_size, 2), other_size);
        assert_eq!(loads, 3);
    }

    #[test]
    fn incomplete_references_retry_even_when_the_observed_shape_is_unchanged() {
        let mut cache = CrosshairCache::default();
        let now = Instant::now();
        let stock = fixture(72, 35);
        let first = cache.normalize_with(&stock, 1, now, || References {
            copy: None,
            scheme: None,
            retry_at: Some(now + RESOURCE_RETRY),
        });
        assert_eq!(first.shape, stock);
        assert_eq!(first.retry_at, Some(now + RESOURCE_RETRY));
        let recovered = cache.normalize_with(&stock, 1, now + RESOURCE_RETRY, || References {
            copy: Some(stock.clone()),
            scheme: None,
            retry_at: None,
        });
        assert_eq!(recovered.shape, crosshair_cursor_shape(72, 72).unwrap());
        assert_eq!(recovered.retry_at, None);
    }

    #[test]
    fn matcher_replaces_exact_stock_shape_and_preserves_near_matches() {
        let stock = CursorShape::from_rgba(
            16,
            16,
            32,
            32,
            CursorCompositionMode::MaskedColor,
            vec![255; 4096],
        );
        let mut matcher = WindowsCrosshairNormalizer::with_system_shape(stock.clone());
        let expected = crosshair_cursor_shape(32, 32).unwrap();
        assert_eq!(matcher.normalize_shape(&stock), expected);
        assert_eq!(matcher.normalize_shape(&stock), expected);

        let custom = CursorShape::from_rgba(
            15,
            16,
            32,
            32,
            CursorCompositionMode::MaskedColor,
            vec![255; 4096],
        );
        assert_eq!(matcher.normalize_shape(&custom), custom);
        let custom = CursorShape::from_rgba(
            16,
            16,
            32,
            32,
            CursorCompositionMode::AlphaBlend,
            vec![255; 4096],
        );
        assert_eq!(matcher.normalize_shape(&custom), custom);
        let mut changed_pixels = vec![255; 4096];
        changed_pixels[4] = 0;
        let custom = CursorShape::from_rgba(
            16,
            16,
            32,
            32,
            CursorCompositionMode::MaskedColor,
            changed_pixels,
        );
        assert_eq!(matcher.normalize_shape(&custom), custom);
        assert_eq!(matcher.normalize_shape(&stock), expected);
    }
}
