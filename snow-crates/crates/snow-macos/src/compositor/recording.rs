//! Per-session reuse of independently changing desktop, camera and effect inputs.
//! Keep the final blend transient so each input can change without invalidating the rest.
use super::*;

/// Revisions are scoped to one recording. Change `desktop` with the source
/// image, and `effects` with any tile pixels, order, geometry or visibility.
#[derive(Clone, Copy)]
pub struct RecordingRevisions {
    pub desktop: u64,
    pub effects: u64,
}

struct FittedDesktop {
    revision: u64,
    source: PixelRect,
    destination: PixelRect,
    image: Retained<CIImage>,
}

struct CachedEffects {
    revision: u64,
    images: Vec<PreparedOverlay>,
}

pub struct RecordingCompositor {
    renderer: Compositor,
    fitted: Option<FittedDesktop>,
    effects: Option<CachedEffects>,
}

impl RecordingCompositor {
    pub fn new(size: PixelSize, format: PixelFormat, maximum_leases: u32) -> MacResult<Self> {
        Ok(Self {
            renderer: Compositor::new(size, format, maximum_leases)?,
            fitted: None,
            effects: None,
        })
    }

    pub fn clear(&mut self) {
        self.renderer.clear_cached_background_overlay();
        self.fitted = None;
        self.effects = None;
    }

    pub fn compose(
        &mut self,
        layers: &[Layer<'_>],
        camera: Option<&RevisionedRgbaOverlay<'_>>,
        overlays: &[RgbaOverlay<'_>],
        highlight: &[RgbaOverlay<'_>],
        revisions: RecordingRevisions,
    ) -> MacResult<PixelBuffer> {
        if camera.is_none() {
            self.renderer.clear_cached_background_overlay();
        }
        let tiles = camera
            .iter()
            .map(|camera| &camera.overlay)
            .chain(highlight)
            .chain(overlays);
        self.renderer.render(layers, tiles, |renderer, bounds| {
            let desktop = fitted_desktop(
                renderer,
                &mut self.fitted,
                layers,
                bounds,
                revisions.desktop,
            );
            let base = renderer.apply_camera(desktop, camera);
            if overlays.is_empty() && highlight.is_empty() {
                self.effects = None;
                return base;
            }
            if let Some(cached) = &self.effects
                && cached.revision == revisions.effects
            {
                return cached
                    .images
                    .iter()
                    .fold(base, |base, tile| tile.over(&base));
            }

            // Never retain a partial stack. Oversized effects still render in order.
            let mut budget = batch::MAX_BYTES;
            let cached = self.effects.get_or_insert_with(|| CachedEffects {
                revision: revisions.effects,
                images: Vec::new(),
            });
            cached.revision = revisions.effects;
            cached.images.clear();
            renderer.apply_overlays(
                base,
                [(highlight, Blend::Multiply), (overlays, Blend::Over)],
                true,
                |tile, bytes| {
                    if let Some(cached) = &mut self.effects {
                        if bytes <= budget {
                            budget -= bytes;
                            cached.images.push(tile);
                        } else {
                            self.effects = None;
                        }
                    }
                },
            )
        })
    }
}

fn fitted_desktop(
    renderer: &Compositor,
    cache: &mut Option<FittedDesktop>,
    layers: &[Layer<'_>],
    bounds: CGRect,
    revision: u64,
) -> Retained<CIImage> {
    // Native-sized frames and multi-layer edge padding need no cached resize.
    let layer = match layers {
        [layer] if layer.source.dimensions() != layer.destination.dimensions() => layer,
        _ => {
            *cache = None;
            return renderer.desktop_image(layers, true, bounds);
        }
    };
    if let Some(held) = cache
        && held.revision == revision
        && held.source == layer.source
        && held.destination == layer.destination
    {
        return held.image.clone();
    }
    let image = renderer.desktop_image(layers, true, bounds);
    *cache = Some(FittedDesktop {
        revision,
        source: layer.source,
        destination: layer.destination,
        image: unsafe { image.imageByInsertingIntermediate() },
    });
    image
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recording_cache_matches_fresh_composition_across_independent_revisions() {
        check_recording_cache(PixelFormat::Bgra8);
    }

    #[test]
    fn recording_cache_preserves_hdr_composition() {
        check_recording_cache(PixelFormat::P010);
    }

    fn check_recording_cache(format: PixelFormat) {
        let size = PixelSize::new(66, 38).unwrap();
        let source_size = PixelSize::new(137, 85).unwrap();
        let capture_format = if format == PixelFormat::P010 {
            PixelFormat::Rgba16Float
        } else {
            PixelFormat::Bgra8
        };
        let mut producer = Compositor::new(source_size, capture_format, 4).unwrap();
        let full = PixelRect::from_size((source_size.width, source_size.height));
        let chart: Vec<_> = (0..137 * 85)
            .flat_map(|i| [i as u8, (i * 7) as u8, (i / 5) as u8, 255])
            .collect();
        let source = producer
            .compose_with_overlays(
                &[],
                &[RgbaOverlay {
                    x: 0,
                    y: 0,
                    width: 137,
                    height: 85,
                    stride: 548,
                    bytes: &chart,
                }],
                true,
            )
            .unwrap();
        let black = producer.compose(&[], true).unwrap();
        let mut cached = RecordingCompositor::new(size, format, 4).unwrap();
        let mut reference = Compositor::new(size, format, 4).unwrap();
        let bytes = [64, 32, 96, 128].repeat(16 * 16);
        let overlay = |x, y| RgbaOverlay {
            x,
            y,
            width: 16,
            height: 16,
            stride: 64,
            bytes: &bytes,
        };
        let mut previous = None;
        for (desktop, effects) in [(1, 1), (1, 2), (1, 3), (2, 3), (2, 0), (1, 0), (1, 1)] {
            let layers = [Layer {
                image: if desktop == 1 { &source } else { &black },
                source: full,
                destination: PixelRect {
                    x: 1,
                    y: 2,
                    width: 64,
                    height: 35,
                },
            }];
            let tiles = [overlay(2, 1), overlay(18, 1), overlay(60, 30)];
            let highlights = [overlay(effects as u32 * 8, 3)];
            let (tiles, highlights) = if effects == 0 {
                (&tiles[..0], &highlights[..0])
            } else {
                (&tiles[..], &highlights[..])
            };
            let expected = reference
                .compose_with_highlight(&layers, tiles, highlights, true)
                .unwrap()
                .to_cpu()
                .unwrap();
            let actual = cached
                .compose(
                    &layers,
                    None,
                    tiles,
                    highlights,
                    RecordingRevisions { desktop, effects },
                )
                .unwrap()
                .to_cpu()
                .unwrap();
            assert_eq!(cached.effects.is_some(), effects != 0);
            let drift = actual
                .bytes
                .iter()
                .zip(expected.bytes.iter())
                .map(|(a, b)| a.abs_diff(*b))
                .max()
                .unwrap();
            assert_eq!(drift, 0, "desktop={desktop} effects={effects}");
            if let Some(old) = previous {
                assert!(actual.bytes != old);
            }
            previous = Some(actual.bytes);
        }
        cached.clear();
        assert!(cached.fitted.is_none() && cached.effects.is_none());
    }

    #[test]
    fn oversized_effects_render_without_caching_a_partial_stack() {
        let size = PixelSize::new(1024, 512).unwrap();
        let mut compositor = RecordingCompositor::new(size, PixelFormat::Bgra8, 2).unwrap();
        let pixels = [255, 0, 0, 255].repeat(1024 * 512);
        assert_eq!(pixels.len(), batch::MAX_BYTES);
        let overlays = [
            RgbaOverlay {
                x: 0,
                y: 0,
                width: 1024,
                height: 512,
                stride: 4096,
                bytes: &pixels,
            },
            RgbaOverlay {
                x: 0,
                y: 0,
                width: 1,
                height: 1,
                stride: 4,
                bytes: &[0, 0, 255, 255],
            },
        ];
        for desktop in [1, 2] {
            let frame = compositor
                .compose(
                    &[],
                    None,
                    &overlays,
                    &[],
                    RecordingRevisions {
                        desktop,
                        effects: 1,
                    },
                )
                .unwrap()
                .to_cpu()
                .unwrap();
            assert_eq!(&frame.bytes[..8], &[255, 0, 0, 255, 0, 0, 255, 255]);
            assert!(compositor.effects.is_none());
        }
    }
}
