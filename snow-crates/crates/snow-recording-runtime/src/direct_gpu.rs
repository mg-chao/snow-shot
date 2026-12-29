use std::collections::HashMap;
use std::sync::Arc;

use snow_capture::gpu::GpuCapturedFrame;
use snow_d3d11::{SharedDevice, Texture};
use snow_recording_effects::surface::{TILE_SIZE, Tile, TileSurface};
use snow_recording_export::gpu::GpuEncoderFrame;
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;

use super::*;

use crate::gpu::shader::{Graphics, input_view, render_target};
use crate::gpu::{DesktopRevision, Nv12Writer, RgbCanvas, gpu_error};

#[path = "direct_gpu_overlay.rs"]
mod overlay;
use overlay::{Highlight, OverlayRenderer, Overlays};

pub(super) fn eligible(config: &DirectRecordingConfig, encoder: &StreamingEncoderBuilder) -> bool {
    encoder.supports_native_input()
        && !crate::capture_policy::recording_gpu_backends(config.capture_backend).is_empty()
}

pub(crate) use crate::gpu_startup::Negotiation;
use crate::gpu_startup::{prepare_capture, probe_encoder};

pub(super) fn prepare(
    config: &DirectRecordingConfig,
    encoder: &StreamingEncoderBuilder,
    include_cursor: bool,
    state: &mut VisualCompositor,
    diagnostics: &mut Negotiation,
) -> Result<
    Option<(
        snow_capture::gpu::GpuCaptureStream,
        GpuVisualCompositor,
        SharedDevice,
    )>,
> {
    let Some((stream, observation)) =
        prepare_capture(config, include_cursor, state.follow, diagnostics)?
    else {
        return Ok(None);
    };
    let device = stream.device().clone();
    diagnostics.adapter = Some(device.identity().description.clone());
    diagnostics.stage = Some("compositor_startup".into());
    let mut compositor = GpuVisualCompositor::new(device.clone(), config.output_dimensions())?;
    let mut probe_config = config.clone();
    probe_config.show_cursor = true;
    probe_encoder(
        encoder,
        config.temporary_directory.as_deref(),
        device.clone(),
        diagnostics,
        |pts, surface| {
            // Exercise the cursor shader even if the physical cursor is hidden or
            // outside the recording region when startup is negotiated.
            let cursor = AttachedCursorSample {
                x: 0,
                y: 0,
                visible: true,
                shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                    0,
                    0,
                    2,
                    2,
                    if pts % 2 == 0 {
                        CursorCompositionMode::AlphaBlend
                    } else {
                        CursorCompositionMode::MaskedColor
                    },
                    vec![
                        255, 0, 127, 128, 255, 255, 255, 255, 0, 0, 0, 0, 30, 60, 90, 255,
                    ],
                )),
            };
            compositor.compose(
                state,
                &probe_config,
                &observation,
                0,
                Some(&cursor),
                surface,
            )
        },
    )?;
    state.input_effects.trail.clear();
    compositor.overlay_upload_bytes = 0;
    Ok(Some((stream, compositor, device)))
}

#[derive(Default)]
pub(super) struct Metrics {
    pub memory_bytes: u64,
    pub overlay_bytes: u64,
    last_sample: Option<Instant>,
}

impl Metrics {
    pub fn sample(&mut self, compositor: Option<&GpuVisualCompositor>) {
        let Some(compositor) = compositor else { return };
        self.overlay_bytes = compositor.overlay_upload_bytes;
        if self
            .last_sample
            .is_none_or(|last| last.elapsed() >= Duration::from_secs(1))
        {
            self.memory_bytes = self
                .memory_bytes
                .max(compositor.memory_usage().unwrap_or(0));
            self.last_sample = Some(Instant::now());
        }
    }
}

struct OverlayTexture {
    texture: Texture,
    view: ID3D11ShaderResourceView,
    previous: HashMap<(u32, u32), Arc<Vec<u8>>>,
}

/// Camera uploads are bounded by the overlay size, independent of desktop resolution.
/// Keep them separate from effects so an unchanged camera image is never uploaded twice.
struct WebcamTexture {
    texture: Texture,
    view: ID3D11ShaderResourceView,
    generation: u64,
}

const TILE_STRIDE: usize = TILE_SIZE as usize * 4;
const TILE_BYTES: usize = TILE_STRIDE * TILE_SIZE as usize;

/// Compare the visible part of two full-pitch premultiplied RGBA tiles.
fn changed_tile_bounds(old: &[u8], new: &[u8], width: u32, height: u32) -> Option<PixelRect> {
    // Compare 64 bytes of RGBA at a time, except at the right texture edge.
    const BLOCK: usize = 16;
    let visible = width as usize * 4;
    let rows = old
        .chunks_exact(TILE_STRIDE)
        .zip(new.chunks_exact(TILE_STRIDE))
        .take(height as usize)
        .map(|(a, b)| (&a[..visible], &b[..visible]));
    let top = rows.clone().position(|(a, b)| a != b)?;
    let bottom = rows.clone().rposition(|(a, b)| a != b)? + 1;
    // Only compare blocks that could extend the current bounds. Keep one upload per tile.
    let count = (width as usize).div_ceil(BLOCK);
    let (mut left, mut right) = (count, 0);
    for (a, b) in rows.take(bottom).skip(top) {
        let blocks = a.chunks(BLOCK * 4).zip(b.chunks(BLOCK * 4));
        if let Some(i) = blocks.clone().take(left).position(|(a, b)| a != b) {
            left = i;
        }
        if let Some(i) = blocks.skip(right).rposition(|(a, b)| a != b) {
            right += i + 1;
        }
        if left == 0 && right == count {
            break;
        }
    }
    let x = (left * BLOCK) as u32;
    Some(PixelRect {
        x,
        y: top as u32,
        width: width.min((right * BLOCK) as u32) - x,
        height: (bottom - top) as u32,
    })
}

impl OverlayTexture {
    fn new(device: &SharedDevice, size: (u32, u32)) -> Result<Self> {
        let texture = device
            .texture(
                size.0,
                size.1,
                DXGI_FORMAT_R8G8B8A8_UNORM,
                (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
            )
            .map_err(gpu_error)?;
        let target = render_target(&texture)?;
        unsafe { device.context().ClearRenderTargetView(&target, &[0.0; 4]) };
        Ok(Self {
            view: input_view(&texture)?,
            texture,
            previous: HashMap::new(),
        })
    }

    fn upload(&mut self, tiles: Vec<Tile>) -> Result<u64> {
        let next: HashMap<_, _> = tiles
            .into_iter()
            .map(|tile| ((tile.x, tile.y), tile.pixels))
            .collect();
        let mut bytes = 0;
        static EMPTY: [u8; TILE_BYTES] = [0; TILE_BYTES];
        let size = self.texture.dimensions();
        // Expired tiles need their old visible pixels cleared as well.
        let expired = self.previous.keys().filter(|key| !next.contains_key(key));
        for &(x, y) in next.keys().chain(expired) {
            let previous = self
                .previous
                .get(&(x, y))
                .map_or(EMPTY.as_slice(), |p| p.as_slice());
            let pixels = next.get(&(x, y)).map_or(EMPTY.as_slice(), |p| p.as_slice());
            let Some(bounds) = changed_tile_bounds(
                previous,
                pixels,
                TILE_SIZE.min(size.0.saturating_sub(x)),
                TILE_SIZE.min(size.1.saturating_sub(y)),
            ) else {
                continue;
            };
            let rect = D3D11_BOX {
                left: x + bounds.x,
                top: y + bounds.y,
                front: 0,
                right: x + bounds.x + bounds.width,
                bottom: y + bounds.y + bounds.height,
                back: 1,
            };
            let start = bounds.y as usize * TILE_STRIDE + bounds.x as usize * 4;
            // SAFETY: bounds fit the texture and tile. Offset to the first
            // changed pixel while retaining the original full-tile row pitch.
            unsafe {
                self.texture.device().context().UpdateSubresource(
                    self.texture.raw(),
                    0,
                    Some(&rect),
                    pixels[start..].as_ptr().cast(),
                    TILE_STRIDE as u32,
                    0,
                )
            };
            bytes += u64::from(bounds.width * bounds.height * 4);
        }
        self.previous = next;
        Ok(bytes)
    }
}

pub(super) struct GpuVisualCompositor {
    #[cfg(test)]
    final_rgb: Option<Texture>,
    #[cfg(test)]
    force_empty_overlays: bool,
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    pub inject_failure: bool,
    canvas: RgbCanvas,
    mouse: Option<OverlayTexture>,
    keyboard: Option<OverlayTexture>,
    webcam: Option<WebcamTexture>,
    tiles: TileSurface,
    renderer: OverlayRenderer,
    writer: Nv12Writer,
    size: (u32, u32),
    pub overlay_upload_bytes: u64,
    // Drop all compositor views and shaders before the final device trim.
    device: SharedDevice,
}

impl GpuVisualCompositor {
    pub fn memory_usage(&self) -> Result<u64> {
        self.device.video_memory_usage().map_err(gpu_error)
    }
    pub fn new(device: SharedDevice, size: (u32, u32)) -> Result<Self> {
        let graphics = Graphics::new(&device)?;
        Ok(Self {
            canvas: RgbCanvas::new(device.clone(), size, size),
            renderer: OverlayRenderer::new(graphics.clone())?,
            writer: Nv12Writer::new(graphics)?,
            device,
            #[cfg(test)]
            final_rgb: None,
            #[cfg(test)]
            force_empty_overlays: false,
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            inject_failure: false,
            mouse: None,
            keyboard: None,
            webcam: None,
            tiles: TileSurface::new(size),
            size,
            overlay_upload_bytes: 0,
        })
    }

    pub fn compose(
        &mut self,
        state: &mut VisualCompositor,
        config: &DirectRecordingConfig,
        frame: &GpuCapturedFrame,
        timestamp: u64,
        cursor: Option<&AttachedCursorSample>,
        output: &GpuEncoderFrame,
    ) -> Result<()> {
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        if std::mem::take(&mut self.inject_failure) {
            return Err(gpu_error("injected GPU composition failure"));
        }
        let device = self.device.clone();
        // Rasterize tiles before taking the context lock shared with capture and encoding.
        let source_size = frame.dimensions();
        state.update_pointer_viewport(config, frame.metadata().capture_transform(), source_size)?;
        let content = state.content;
        let fitted = content.dimensions();
        self.tiles.clear();
        let mut desktop_tiles = ContentSurface {
            surface: &mut self.tiles,
            rect: content,
        };
        state
            .input_effects
            .trail
            .set_lifetime_ms(config.mouse_trail_duration_ms);
        if config.mouse_trail_rgba[3] != 0 {
            if state.sampled_highlight.is_none() {
                state.input_effects.trail.observe(
                    cursor
                        .filter(|cursor| cursor.visible)
                        .map(|cursor| (cursor.x, cursor.y)),
                    source_size,
                    fitted,
                    timestamp,
                );
            }
            state.input_effects.trail.draw_to(
                &mut desktop_tiles,
                timestamp,
                config.mouse_trail_rgba,
            );
        } else {
            state.input_effects.trail.clear();
        }
        while state
            .input_effects
            .clicks
            .front()
            .is_some_and(|click| timestamp.saturating_sub(click.timestamp_ms) > CLICK_ANIMATION_MS)
        {
            state.input_effects.clicks.pop_front();
        }
        snow_recording_effects::mouse_effects::draw_clicks_to(
            &mut desktop_tiles,
            &state.input_effects.clicks,
            timestamp,
            config.mouse_click_rgba,
            source_size,
        );
        let mouse_tiles = self.tiles.snapshot();
        self.tiles.clear();
        state.input_effects.advance_keys(timestamp);
        if let Some(keyboard) = state.input_effects.keyboard.as_mut() {
            keyboard
                .draw_to(&mut self.tiles, timestamp)
                .map_err(gpu_error)?;
        }
        let keyboard_tiles = self.tiles.snapshot();
        let mut overlays = Overlays::default();
        if config.show_cursor {
            if config.mouse_highlight_rgba[3] != 0
                && let Some((x, y)) = state.highlight_position(cursor, source_size)
            {
                overlays.highlight = Some(Highlight {
                    center: scale_point(x, y, source_size, fitted),
                    color: config.mouse_highlight_rgba,
                    radius: config.mouse_highlight_radius,
                });
            }
            if let Some(mut cursor) = cursor.cloned() {
                if config.mouse_highlight_rgba[3] != 0 {
                    state.align_cursor_with_highlight(&mut cursor);
                }
                let shape = resolve_cursor_shape(&mut state.cursor_shape, &cursor).cloned();
                if cursor.visible
                    && let Some(shape) = shape
                {
                    overlays.cursor = Some((cursor, shape));
                }
            }
        }

        let _lock = device.lock();
        let revision = frame
            .metadata()
            .content_generation()
            .map(|content| DesktopRevision {
                content,
                configuration: frame.metadata().configuration_generation(),
                size: source_size,
            });
        overlays.desktop = revision;
        let background = self
            .canvas
            .resolve(&frame.layers, source_size, content, revision)?;
        if let Some(image) = state.webcam.image() {
            let (_, _, side) = image.rect;
            let (pixels, generation) = (image.pixels, image.generation);
            if self
                .webcam
                .as_ref()
                .is_none_or(|v| v.texture.dimensions() != (side, side))
            {
                let texture = device
                    .texture(
                        side,
                        side,
                        DXGI_FORMAT_R8G8B8A8_UNORM,
                        D3D11_BIND_SHADER_RESOURCE.0 as u32,
                    )
                    .map_err(gpu_error)?;
                self.webcam = Some(WebcamTexture {
                    view: input_view(&texture)?,
                    texture,
                    generation: generation.wrapping_sub(1),
                });
            }
            let webcam = self.webcam.as_mut().unwrap();
            if webcam.generation != generation {
                unsafe {
                    device.context().UpdateSubresource(
                        webcam.texture.raw(),
                        0,
                        None,
                        pixels.as_ptr().cast(),
                        side * 4,
                        0,
                    );
                }
                self.overlay_upload_bytes += pixels.len() as u64;
                webcam.generation = generation;
            }
            overlays.webcam = Some((webcam.view.clone(), image.rect));
        }
        // Independent tile histories allow both effect planes to be sampled in
        // one draw, without clearing and uploading one over the other each frame.
        let mut upload = |slot: &mut Option<OverlayTexture>, tiles: Vec<Tile>| -> Result<_> {
            let empty = tiles.is_empty();
            #[cfg(test)]
            let empty = empty && !self.force_empty_overlays;
            if empty {
                return Ok(None);
            }
            if slot.is_none() {
                *slot = Some(OverlayTexture::new(&device, self.size)?);
            }
            let layer = slot.as_mut().unwrap();
            self.overlay_upload_bytes += layer.upload(tiles)?;
            Ok(Some(layer.view.clone()))
        };
        overlays.mouse = upload(&mut self.mouse, mouse_tiles)?;
        overlays.keyboard = upload(&mut self.keyboard, keyboard_tiles)?;

        let (rgb, uploaded) = self
            .renderer
            .compose(background, content, source_size, overlays)?;
        self.overlay_upload_bytes += uploaded;
        #[cfg(test)]
        {
            self.final_rgb = Some(rgb.clone());
        }
        self.writer.convert(&rgb, output)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gpu::resize::AreaScaler;
    use crate::gpu::test_support::{read_texture, rgba_pixels, warp_device};
    use crate::mouse_hook::ObservedMouseButton;
    use snow_d3d11::{Rect, VideoLayer};

    #[test]
    fn changed_tile_bounds_ignore_padding_and_clip_the_last_block() {
        let old = vec![0; TILE_BYTES];
        let mut new = old.clone();
        let bounds = |pixels: &[u8]| changed_tile_bounds(&old, pixels, 51, 19);
        new[51 * 4] = 1;
        new[TILE_STRIDE * 19] = 1;
        assert!(bounds(&new).is_none());
        new[TILE_STRIDE * 18 + 50 * 4 + 3] = 10;
        assert_eq!(
            bounds(&new),
            Some(PixelRect {
                x: 48,
                y: 18,
                width: 3,
                height: 1
            })
        );
        new[TILE_STRIDE * 2 + 27 * 4] = 11;
        assert_eq!(
            bounds(&new),
            Some(PixelRect {
                x: 16,
                y: 2,
                width: 35,
                height: 17
            })
        );
        new[TILE_STRIDE * 4] = 12;
        assert_eq!(
            bounds(&new),
            Some(PixelRect {
                x: 0,
                y: 2,
                width: 51,
                height: 17
            })
        );
    }

    #[test]
    fn warp_changed_overlay_bounds_preserve_neighbors_and_clear_retired_tiles() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let size = (TILE_SIZE + 9, TILE_SIZE + 5);
        let mut overlay = OverlayTexture::new(&device, size)?;
        let pixel = [20, 30, 60, 90];
        let tile = |x: u32, y: u32, points: &[(u32, u32)]| {
            let mut pixels = vec![0; (TILE_SIZE * TILE_SIZE * 4) as usize];
            for &(dx, dy) in points {
                let offset = ((dy * TILE_SIZE + dx) * 4) as usize;
                pixels[offset..offset + 4].copy_from_slice(&pixel);
            }
            Tile {
                x,
                y,
                pixels: Arc::new(pixels),
            }
        };
        let check = |overlay: &OverlayTexture, points: &[(u32, u32)]| -> Result<()> {
            let mut expected = vec![0; (size.0 * size.1 * 4) as usize];
            for &(x, y) in points {
                let offset = ((y * size.0 + x) * 4) as usize;
                expected[offset..offset + 4].copy_from_slice(&pixel);
            }
            assert_eq!(read_texture(&device, &overlay.texture)?, expected);
            Ok(())
        };
        let first = tile(0, 0, &[(0, 0), (29, 71)]);
        let edge = tile(TILE_SIZE, TILE_SIZE, &[(8, 4)]);
        overlay.upload(vec![first.clone(), edge.clone()])?;
        check(&overlay, &[(0, 0), (29, 71), (size.0 - 1, size.1 - 1)])?;
        assert_eq!(overlay.upload(vec![first, edge])?, 0);
        let moved = tile(0, 0, &[(0, 0), (31, 72)]);
        let bytes = overlay.upload(vec![moved])?;
        // Two rows in one 16-pixel block, plus one clipped row on the retired tile.
        assert_eq!(bytes, (16 * 2 + 9) * 4);
        check(&overlay, &[(0, 0), (31, 72)])?;
        overlay.upload(Vec::new())?;
        check(&overlay, &[])?;
        Ok(())
    }

    fn hardware_vendor(vendor: u32) -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let identity = snow_d3d11::AdapterIdentity::inspect(&adapter).map_err(gpu_error)?;
        if identity.vendor != vendor {
            eprintln!(
                "CAPABILITY SKIP: {} requires vendor {vendor:#06x}; primary adapter is {} ({:#06x})",
                snow_d3d11::h264_encoder(vendor).unwrap(),
                identity.description,
                identity.vendor
            );
            return Ok(());
        }
        hardware_dxgi_and_wgc_record_native_surfaces()
    }

    #[test]
    #[ignore = "requires NVIDIA hardware and an interactive desktop; prints capability skip otherwise"]
    fn hardware_nvenc_native_recording() -> Result<()> {
        hardware_vendor(0x10de)
    }

    #[test]
    #[ignore = "requires Intel hardware and an interactive desktop; prints capability skip otherwise"]
    fn hardware_qsv_native_recording() -> Result<()> {
        hardware_vendor(0x8086)
    }

    fn config(path: PathBuf, backend: CaptureBackendKind) -> DirectRecordingConfig {
        DirectRecordingConfig {
            follow_mouse: false,
            follow_mouse_optimize_full_screen: false,
            follow_mouse_options: Default::default(),
            keyboard_filter: Default::default(),
            playback_source: false,
            reserve_playback_time: false,
            animation_source: false,
            webcam: None,
            audio_mode: Default::default(),
            audio_bitrate_kbps: 160,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            excluded_windows: Default::default(),
            excluded_processes: Default::default(),
            loop_animated_images: true,
            region: RecordingRegion {
                x: 0,
                y: 0,
                width: 640,
                height: 480,
            },
            capture_backend: backend,
            output_path: path,
            temporary_directory: None,
            format: ExportFormat::Mp4,
            capture_fps: 30,
            output_fps: 30,
            mouse_effects_fps: 60,
            maximum_width: None,
            maximum_height: None,
            codec: VideoCodec::H264,
            preset: VideoEncodingSpeed::VeryFast,
            quality: 80,
            prefer_hardware_encoder: true,
            enable_microphone: false,
            microphone_device_id: None,
            enable_system_audio: false,
            show_cursor: true,
            keyboard: None,
            mouse_trail_rgba: [255, 0, 0, 180],
            mouse_trail_duration_ms: 400,
            mouse_click_rgba: [255, 0, 0, 180],
            mouse_highlight_radius: snow_recording_model::render::DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
            mouse_highlight_rgba: [0; 4],
            record_mouse_clicks: false,
            record_mouse_scrolling: false,
            show_keyboard: true,
        }
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 device"]
    fn hardware_desktop_cache_survives_overlay_targets_and_invalidates_source_changes() -> Result<()>
    {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let output = (64, 48);
        for source in [output, (128, 96)] {
            // Capture layers use source coordinates; the compositor owns the resize.
            let layer = downscale_pattern_layer(
                &device,
                source,
                source,
                DownscalePattern::Checkerboard,
                0,
                0,
                false,
            )?;
            let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
            let revision = DesktopRevision {
                content: 1,
                configuration: 1,
                size: source,
            };
            let content = PixelRect::from_size(output);
            let layers = std::slice::from_ref(&layer);
            let first = compositor
                .canvas
                .resolve(layers, source, content, Some(revision))?;
            let expected = read_texture(&device, &first)?;
            let draws = u64::from(source != output);
            assert_eq!(compositor.canvas.render_count, draws);
            let (overlay, _) = compositor.renderer.compose(
                first.clone(),
                content,
                source,
                Overlays {
                    highlight: Some(Highlight {
                        center: (32, 24),
                        color: [0, 128, 255, 255],
                        radius: 10,
                    }),
                    ..Default::default()
                },
            )?;
            assert_ne!(overlay.raw(), first.raw());
            assert_ne!(read_texture(&device, &overlay)?, expected);
            let held = compositor
                .canvas
                .resolve(layers, source, content, Some(revision))?;
            assert_eq!(compositor.canvas.render_count, draws);
            assert_eq!(read_texture(&device, &held)?, expected);
            for revision in [
                Some(DesktopRevision {
                    content: 2,
                    ..revision
                }),
                Some(DesktopRevision {
                    content: 2,
                    configuration: 2,
                    ..revision
                }),
                None,
                None,
            ] {
                let before = compositor.canvas.render_count;
                let frame = compositor
                    .canvas
                    .resolve(layers, source, content, revision)?;
                assert_eq!(compositor.canvas.render_count, before + draws);
                assert_eq!(read_texture(&device, &frame)?, expected);
            }
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 device"]
    fn hardware_full_display_follow_fits_each_monitor_and_clips_cursor() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let output = (64, 48);
        let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
        let shape = CursorShape::from_rgba(
            2,
            2,
            4,
            4,
            CursorCompositionMode::AlphaBlend,
            [255, 0, 0, 255].repeat(16),
        );
        let cursor = AttachedCursorSample {
            x: 0,
            y: 0,
            visible: true,
            shape: CursorShapeState::Embedded(shape.clone()),
        };
        for source in [output, (12, 24), (192, 48), output] {
            let fit = fitted_rect(source, output)?;
            let texture = device
                .texture(
                    source.0,
                    source.1,
                    DXGI_FORMAT_B8G8R8X8_UNORM,
                    (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32,
                )
                .map_err(gpu_error)?;
            let layer = VideoLayer {
                texture,
                source: Rect::full(source),
                destination: Rect::full(source),
                rotation: 0,
                alpha: false,
            };
            // Solid grey reaches every source edge, so a stale frame, missing edge, or
            // misplaced bar is detectable independently of the driver's resize filter.
            let pixels = [96u8, 96, 96, 255].repeat((source.0 * source.1) as usize);
            unsafe {
                device.context().UpdateSubresource(
                    layer.texture.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    source.0 * 4,
                    0,
                );
            }
            let background = compositor.canvas.resolve(&[layer], source, fit, None)?;
            let (rgb, _) = compositor.renderer.compose(
                background,
                fit,
                source,
                Overlays {
                    cursor: Some((cursor.clone(), shape.clone())),
                    ..Default::default()
                },
            )?;
            let pixels = read_texture(&device, &rgb)?;
            for y in 0..output.1 {
                for x in 0..output.0 {
                    let i = ((y * output.0 + x) * 4) as usize;
                    let rgb = &pixels[i..i + 3];
                    if x < fit.x || x >= fit.x + fit.width || y < fit.y || y >= fit.y + fit.height {
                        assert!(
                            rgb.iter().all(|&v| v <= 2),
                            "bar at {x},{y} for {source:?}: {rgb:?}"
                        );
                    } else if (x, y) == (fit.x, fit.y) {
                        assert_eq!(rgb, &[255, 0, 0], "cursor at image origin for {source:?}");
                    } else if x >= fit.x + 4 || y >= fit.y + 4 {
                        assert!(
                            rgb.iter().all(|&v| v.abs_diff(96) <= 2),
                            "image at {x},{y} for {source:?}: {rgb:?}"
                        );
                    }
                }
            }
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires offscreen D3D11 device and a native H.264 encoder"]
    fn hardware_sparse_effects_and_webcam_match_cpu_draw_order_and_expiration() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        struct Rasterizer;
        impl crate::keyboard_overlay::KeycapRasterizer for Rasterizer {
            fn rasterize(
                &mut self,
                _: &str,
                _: f32,
                _: Option<snow_core::keycap_layout::InlineCount<'_>>,
            ) -> std::result::Result<crate::keyboard_overlay::Keycap, String> {
                Ok(crate::keyboard_overlay::Keycap {
                    width: 40,
                    height: 20,
                    pixels: [30, 140, 60, 180].repeat(800),
                })
            }
        }
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let size = (320, 180);
        let directory = tempfile::tempdir()?;
        let mut config = config(
            directory.path().join("surface.mp4"),
            CaptureBackendKind::Auto,
        );
        config.region.width = size.0;
        config.region.height = size.1;
        config.mouse_click_rgba = [20, 220, 80, 180];
        let encoder = StreamingEncoder::builder(config.streaming_config())
            .gpu_input(snow_recording_export::gpu::GpuInputConfig {
                device: device.clone(),
            })
            .create()?;
        let surface = encoder.allocate_gpu_frame()?.unwrap();
        let texture = device
            .texture(
                size.0,
                size.1,
                DXGI_FORMAT_B8G8R8X8_UNORM,
                (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32,
            )
            .map_err(gpu_error)?;
        let original = [20, 40, 60, 255].repeat((size.0 * size.1) as usize);
        let bgra = [60u8, 40, 20, 255].repeat((size.0 * size.1) as usize);
        unsafe {
            device.context().UpdateSubresource(
                texture.raw(),
                0,
                None,
                bgra.as_ptr().cast(),
                size.0 * 4,
                0,
            );
        }
        let observation = GpuCapturedFrame::from_layers(
            vec![VideoLayer {
                texture,
                source: Rect::full(size),
                destination: Rect::full(size),
                rotation: 0,
                alpha: false,
            }],
            size,
            snow_capture::FrameMetadata::default(),
        )?;
        let cpu_frame: CapturedFrame =
            snow_capture::frame::Frame::from_rgba8(size.0, size.1, original)?.into();
        let mut gpu = GpuVisualCompositor::new(device.clone(), size)?;
        let mut cpu_state = VisualCompositor::new(size);
        let mut gpu_state = VisualCompositor::new(size);
        gpu.compose(&mut gpu_state, &config, &observation, 0, None, &surface)?;
        assert!(
            gpu.mouse.is_none() && gpu.keyboard.is_none() && !gpu.renderer.has_target(),
            "empty effects must not allocate a texture"
        );
        assert_eq!(gpu.overlay_upload_bytes, 0);
        for pixel in read_texture(&device, gpu.final_rgb.as_ref().unwrap())?.chunks_exact(4) {
            assert_eq!(&pixel[..3], &bgra[..3]);
        }
        for state in [&mut cpu_state, &mut gpu_state] {
            state.input_effects.keyboard = Some(KeyboardOverlay::new(size, Box::new(Rasterizer)));
            for (at_ms, down) in [(0, true), (150, false)] {
                state.input_effects.pending_keys.push_back(KeyEvent {
                    action: snow_recording_model::input::KeyAction::Plain,
                    at_ms,
                    key: 65,
                    down,
                    label: "A".into(),
                    modifiers: vec![],
                });
            }
            state.input_effects.clicks.push_back(RenderClick {
                timestamp_ms: 50,
                x: 160,
                y: 150,
                button: ObservedMouseButton::Left,
            });
        }
        let shape = CursorShape::from_rgba(
            0,
            0,
            8,
            8,
            CursorCompositionMode::AlphaBlend,
            [230, 80, 10, 160].repeat(64),
        );
        for (index, timestamp) in [0, 33, 66, 100, 150, 250, 400, 600, 1800, 2200, 2400]
            .into_iter()
            .enumerate()
        {
            if timestamp >= 2200 {
                config.mouse_trail_rgba = [0; 4];
            }
            if timestamp == 2400 {
                for state in [&mut cpu_state, &mut gpu_state] {
                    state.input_effects.clicks.push_back(RenderClick {
                        timestamp_ms: timestamp,
                        x: 30,
                        y: 30,
                        button: ObservedMouseButton::Left,
                    });
                }
            }
            let webcam = snow_webcam::Frame {
                revision: index as u64 + 1,
                at: Instant::now(),
                size: 100,
                rgba: Arc::new(
                    (0..100 * 100)
                        .flat_map(|pixel| {
                            [
                                ((pixel % 100) * 2) as u8,
                                ((pixel / 100) * 2) as u8,
                                index as u8 * 20,
                                255,
                            ]
                        })
                        .collect(),
                ),
            };
            for state in [&mut cpu_state, &mut gpu_state] {
                state.webcam.prepare(
                    (timestamp < 1800).then_some(&webcam),
                    snow_webcam::WebcamStyle {
                        size: 150,
                        shape: if index < 4 {
                            snow_webcam::WebcamShape::Square
                        } else {
                            snow_webcam::WebcamShape::Circle
                        },
                        offset_left: 32 + index as u32 * 12,
                        offset_bottom: 32 + index as u32 * 6,
                        orientation: snow_webcam::WebcamOrientation::from_raw(index as u32 % 8)
                            .unwrap(),
                    },
                    size,
                );
            }
            let cursor = AttachedCursorSample {
                x: 145 + index as i32 * 2,
                y: 150,
                visible: !(400..2200).contains(&timestamp),
                shape: CursorShapeState::Embedded(shape.clone()),
            };
            let expected =
                cpu_state.compose_with_cursor(&config, &cpu_frame, timestamp, Some(&cursor))?;
            let uploaded_before = gpu.overlay_upload_bytes;
            gpu.compose(
                &mut gpu_state,
                &config,
                &observation,
                timestamp,
                Some(&cursor),
                &surface,
            )?;
            if timestamp == 2200 {
                assert_eq!(gpu.overlay_upload_bytes, uploaded_before);
                // The cursor is visible again and can reuse its previous upload.
                assert_ne!(
                    gpu.final_rgb.as_ref().unwrap().raw(),
                    observation.layers[0].texture.raw()
                );
            }
            let final_rgb = gpu.final_rgb.as_ref().unwrap();
            let pixels = rgba_pixels(&device, final_rgb)?;
            let mut max_error = 0;
            for (pixel, reference) in pixels.chunks_exact(4).zip(expected.chunks_exact(4)) {
                for channel in 0..3 {
                    max_error = max_error.max(pixel[channel].abs_diff(reference[channel]));
                }
            }
            assert!(
                max_error <= 4,
                "overlay RGB error {max_error} at {timestamp} ms"
            );
        }
        assert!(gpu.overlay_upload_bytes > 0);
        assert!(
            gpu_state.background.is_empty() && gpu_state.rgba.is_empty(),
            "GPU composition must not materialize captured pixels"
        );
        Ok(())
    }

    #[test]
    fn only_hardware_video_direct_mp4_uses_native_surfaces() {
        let eligible = |config: &DirectRecordingConfig| {
            let mut builder = StreamingEncoder::builder(config.streaming_config());
            if config.animation_source {
                builder = builder.pad_animation_canvas();
            }
            super::eligible(config, &builder)
        };
        let mut config = config(PathBuf::from("test.mp4"), CaptureBackendKind::Auto);
        assert!(eligible(&config));
        config.codec = VideoCodec::H265;
        assert!(eligible(&config));
        config.animation_source = true;
        config.region.width = 641;
        assert!(eligible(&config));
        config.region.width = 12;
        assert!(eligible(&config));
        config.region.width = 640;
        assert!(eligible(&config));
        config.animation_source = false;
        config.prefer_hardware_encoder = false;
        assert!(!eligible(&config));
        config.prefer_hardware_encoder = true;
        config.format = ExportFormat::Gif;
        assert!(!eligible(&config));
    }

    #[test]
    #[ignore = "requires offscreen D3D11 and native H.264/HEVC encoders"]
    fn hardware_encoded_cursor_transitions_preserve_red_and_blue() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let size = (320, 240);
        // Saturated asymmetric colors expose a frame-wide swap that grayscale
        // cursor fixtures and successful codec submission cannot detect.
        let colors = [
            [0u8, 0, 255, 255],
            [255, 0, 0, 255],
            [0, 255, 0, 255],
            [255, 255, 255, 255],
        ];
        let observation = |format, scale: u32, inset: u32| -> Result<GpuCapturedFrame> {
            let _lock = device.lock();
            let source = (size.0 * scale, size.1 * scale);
            let width = source.0 + inset;
            let texture = device
                .texture(
                    width,
                    source.1,
                    format,
                    (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32,
                )
                .map_err(gpu_error)?;
            let mut pixels = Vec::new();
            for y in 0..source.1 {
                for x in 0..width {
                    let (x, y) = (x.saturating_sub(inset) / scale, y / scale);
                    // Inside the white quadrant, each 2x2 block of primaries
                    // and white should be neutral. Sampling only the top left
                    // pixel for chroma turns this whole patch red.
                    let index = if (208..240).contains(&x) && (160..192).contains(&y) {
                        (y % 2) * 2 + x % 2
                    } else {
                        (y / 120) * 2 + x / 160
                    };
                    let mut pixel = colors[index as usize];
                    if format == DXGI_FORMAT_R8G8B8A8_UNORM {
                        pixel.swap(0, 2);
                    }
                    pixels.extend_from_slice(&pixel);
                }
            }
            unsafe {
                device.context().UpdateSubresource(
                    texture.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    width * 4,
                    0,
                );
            }
            Ok(GpuCapturedFrame::from_layers(
                vec![VideoLayer {
                    texture,
                    source: Rect {
                        x: inset as i32,
                        ..Rect::full(source)
                    },
                    destination: Rect::full(source),
                    rotation: 0,
                    alpha: false,
                }],
                source,
                snow_capture::FrameMetadata::default(),
            )?)
        };
        let frames = [
            observation(DXGI_FORMAT_B8G8R8X8_UNORM, 1, 0)?,
            observation(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0)?,
            observation(DXGI_FORMAT_B8G8R8A8_UNORM, 1, 7)?,
            observation(DXGI_FORMAT_B8G8R8A8_UNORM, 2, 0)?,
        ];
        let directory = tempfile::tempdir()?;
        for codec in [VideoCodec::H264, VideoCodec::H265] {
            let path = directory
                .path()
                .join(format!("cursor-colors-{codec:?}.mp4"));
            let mut config = config(path.clone(), CaptureBackendKind::Auto);
            config.region.width = size.0;
            config.region.height = size.1;
            config.codec = codec;
            config.quality = 90;
            config.show_keyboard = false;
            config.mouse_trail_rgba = [0; 4];
            config.mouse_click_rgba = [0; 4];
            config.mouse_highlight_radius = 20;
            let mut encoder = StreamingEncoder::builder(config.streaming_config())
                .gpu_input(snow_recording_export::gpu::GpuInputConfig {
                    device: device.clone(),
                })
                .create()?;
            let mut gpu = GpuVisualCompositor::new(device.clone(), size)?;
            let mut state = VisualCompositor::new(size);
            // Keep the source fixed through each sequence of cursor changes.
            // Hidden, monochrome, blue alpha, blue masked, highlight, hidden, blue, hidden.
            let transitions = [0, 1, 2, 3, 4, 0, 2, 0];
            let stages = transitions.repeat(frames.len());
            for (pts, &stage) in stages.iter().enumerate() {
                let mode = if stage == 3 {
                    CursorCompositionMode::MaskedColor
                } else {
                    CursorCompositionMode::AlphaBlend
                };
                let color = if stage == 1 {
                    [255, 255, 255, 255]
                } else {
                    [0, 0, 255, if stage == 3 { 0 } else { 255 }]
                };
                let observation = &frames[pts / transitions.len()];
                let scale = observation.dimensions().0 / size.0;
                let cursor = AttachedCursorSample {
                    x: 64 * scale as i32,
                    y: 64 * scale as i32,
                    visible: stage != 0,
                    shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                        0,
                        0,
                        32 * scale,
                        32 * scale,
                        mode,
                        color.repeat((32 * 32 * scale * scale) as usize),
                    )),
                };
                config.mouse_highlight_rgba = if stage == 4 {
                    [30, 255, 80, 150]
                } else {
                    [0; 4]
                };
                let surface = encoder
                    .allocate_gpu_frame()?
                    .ok_or_else(|| gpu_error("color fixture exhausted encoder surfaces"))?;
                gpu.compose(
                    &mut state,
                    &config,
                    observation,
                    pts as u64 * 1000 / 30,
                    Some(&cursor),
                    &surface,
                )?;
                let rgb = gpu.final_rgb.as_ref().unwrap();
                assert_eq!(rgb.dimensions(), size);
                if stage == 0 && pts / transitions.len() < 2 {
                    assert_eq!(rgb.raw(), observation.layers[0].texture.raw());
                }
                encoder.push_gpu_frame_at_pts(pts as u64, surface)?;
            }
            let report = encoder.finish_at_pts(stages.len() as u64)?;
            assert!(
                report.used_hardware_video_encoder && !report.hardware_fallback,
                "{report:?}"
            );
            let mut media = ffmpeg_next::format::input(&path).map_err(gpu_error)?;
            let stream = media
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .ok_or_else(|| gpu_error("missing cursor color video"))?;
            let video_index = stream.index();
            let mut decoder =
                ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                    .map_err(gpu_error)?
                    .decoder()
                    .video()
                    .map_err(gpu_error)?;
            let mut frame = ffmpeg_next::frame::Video::empty();
            let mut decoded = 0;
            let mut observe = |frame: &ffmpeg_next::frame::Video| {
                assert_eq!(frame.format(), ffmpeg_next::format::Pixel::YUV420P);
                assert_eq!(frame.color_space(), ffmpeg_next::color::Space::BT709);
                assert_eq!(frame.color_range(), ffmpeg_next::color::Range::MPEG);
                assert_eq!(frame.chroma_location(), ffmpeg_next::chroma::Location::Left);
                assert_eq!(
                    frame.color_primaries(),
                    ffmpeg_next::color::Primaries::BT709
                );
                assert_eq!(
                    frame.color_transfer_characteristic(),
                    ffmpeg_next::color::TransferCharacteristic::BT709
                );
                let sample = |x: usize, y: usize, expected: [u8; 3]| {
                    let actual = [
                        frame.data(0)[y * frame.stride(0) + x],
                        frame.data(1)[(y / 2) * frame.stride(1) + x / 2],
                        frame.data(2)[(y / 2) * frame.stride(2) + x / 2],
                    ];
                    assert!(
                        actual
                            .into_iter()
                            .zip(expected)
                            .all(|(a, e)| a.abs_diff(e) <= 8),
                        "{codec:?} frame {decoded} at {x},{y}: {actual:?}, expected {expected:?}"
                    );
                };
                // BT.709 limited-range primary colors, sampled away from edges
                // and overlays; these must remain unchanged on every frame.
                sample(24, 24, [63, 102, 240]);
                sample(280, 24, [32, 240, 118]);
                // At the red-to-blue edge, left-sited chroma is 1/4 red and 3/4 blue.
                sample(160, 24, [32, 206, 148]);
                sample(24, 200, [173, 42, 26]);
                sample(280, 200, [235, 128, 128]);
                for plane in [1, 2] {
                    let chroma = frame.data(plane)[(176 / 2) * frame.stride(plane) + 224 / 2];
                    assert!(
                        chroma.abs_diff(128) <= 8,
                        "{codec:?} frame {decoded} mixed patch plane {plane}: {chroma}"
                    );
                }
                sample(
                    80,
                    80,
                    match stages[decoded] {
                        0 => [63, 102, 240],
                        1 => [235, 128, 128],
                        _ => [32, 240, 118],
                    },
                );
                decoded += 1;
            };
            for (stream, packet) in media.packets() {
                if stream.index() == video_index {
                    decoder.send_packet(&packet).map_err(gpu_error)?;
                    while decoder.receive_frame(&mut frame).is_ok() {
                        observe(&frame);
                    }
                }
            }
            decoder.send_eof().map_err(gpu_error)?;
            while decoder.receive_frame(&mut frame).is_ok() {
                observe(&frame);
            }
            assert_eq!(decoded, stages.len());
        }
        Ok(())
    }

    #[derive(Clone, Copy, Debug)]
    enum DownscalePattern {
        VerticalStripes,
        HorizontalStripes,
        Checkerboard,
        VerticalLine,
        HorizontalLine,
        VerticalStems,
    }

    impl DownscalePattern {
        fn value(self, x: u32, y: u32, size: (u32, u32), phase: u32) -> u8 {
            let white = match self {
                Self::VerticalStripes => (x + phase).is_multiple_of(2),
                Self::HorizontalStripes => (y + phase).is_multiple_of(2),
                Self::Checkerboard => (x + y + phase).is_multiple_of(2),
                Self::VerticalLine => x == size.0 / 2 + phase,
                Self::HorizontalLine => y == size.1 / 2 + phase,
                Self::VerticalStems => x % 8 == phase,
            };
            if white { 255 } else { 0 }
        }
    }

    fn downscale_area_reference(
        pattern: DownscalePattern,
        source: (u32, u32),
        output: (u32, u32),
        phase: u32,
    ) -> Vec<f64> {
        let scale = (
            f64::from(source.0) / f64::from(output.0),
            f64::from(source.1) / f64::from(output.1),
        );
        let mut reference = Vec::with_capacity((output.0 * output.1) as usize);
        for y in 0..output.1 {
            let (top, bottom) = if source.1 >= output.1 {
                (f64::from(y) * scale.1, f64::from(y + 1) * scale.1)
            } else {
                let point = (f64::from(y) * scale.1).floor();
                (point, point + 1.0)
            };
            for x in 0..output.0 {
                let (left, right) = if source.0 >= output.0 {
                    (f64::from(x) * scale.0, f64::from(x + 1) * scale.0)
                } else {
                    let point = (f64::from(x) * scale.0).floor();
                    (point, point + 1.0)
                };
                let mut total = 0.0;
                for sy in top.floor() as u32..bottom.ceil() as u32 {
                    let height = bottom.min(f64::from(sy + 1)) - top.max(f64::from(sy));
                    for sx in left.floor() as u32..right.ceil() as u32 {
                        let width = right.min(f64::from(sx + 1)) - left.max(f64::from(sx));
                        total += f64::from(pattern.value(sx, sy, source, phase)) * width * height;
                    }
                }
                reference.push(total / ((right - left) * (bottom - top)));
            }
        }
        reference
    }

    #[test]
    fn warp_nv12_extends_odd_and_small_canvases_before_subsampling() -> Result<()> {
        let device = warp_device()?;
        let writer = Nv12Writer::new(Graphics::new(&device)?)?;
        let coded = (32, 16);
        let output = device
            .texture(
                coded.0,
                coded.1,
                DXGI_FORMAT_NV12,
                D3D11_BIND_RENDER_TARGET.0 as u32,
            )
            .map_err(gpu_error)?;
        for (width, height) in [(31, 15), (32, 15), (31, 16), (11, 5)] {
            let convert = |(w, h)| -> Result<Vec<u8>> {
                let texture = device
                    .texture(
                        w,
                        h,
                        DXGI_FORMAT_R8G8B8A8_UNORM,
                        D3D11_BIND_SHADER_RESOURCE.0 as u32,
                    )
                    .map_err(gpu_error)?;
                let mut pixels = Vec::<u8>::new();
                for y in 0..h {
                    for x in 0..w {
                        pixels.extend(if x >= width - 1 {
                            [255, 0, 0, 255]
                        } else if y >= height - 1 {
                            [0, 0, 255, 255]
                        } else {
                            [0, 255, 0, 255]
                        });
                    }
                }
                let _lock = device.lock();
                unsafe {
                    device.context().UpdateSubresource(
                        texture.raw(),
                        0,
                        None,
                        pixels.as_ptr().cast(),
                        w * 4,
                        0,
                    )
                };
                writer.write(&texture, output.raw(), 0, coded)?;
                read_texture(&device, &output)
            };
            assert_eq!(convert((width, height))?, convert(coded)?);
        }
        Ok(())
    }

    #[test]
    fn warp_recording_colors_match_limited_bt709_across_rgb_layouts() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let size = (30, 6);
        let content = PixelRect::from_size(size);
        let nv12 = device
            .texture(32, 16, DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET.0 as u32)
            .map_err(gpu_error)?;
        // Four columns per swatch cover both an edge and an interior chroma sample.
        // The last six columns repeat a 2x2 patch with neutral average chroma.
        let swatches = [
            ([255u8, 0, 0], [63u8, 102, 240]),
            ([0, 0, 255], [32, 240, 118]),
            ([0, 255, 0], [173, 42, 26]),
            ([255, 255, 255], [235, 128, 128]),
            ([0, 0, 0], [16, 128, 128]),
            ([176, 191, 74], [170, 78, 126]),
        ];
        for format in [
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8X8_UNORM,
        ] {
            let mut gpu = GpuVisualCompositor::new(device.clone(), size)?;
            let texture = device
                .texture(size.0, size.1, format, D3D11_BIND_SHADER_RESOURCE.0 as u32)
                .map_err(gpu_error)?;
            let mut pixels = Vec::new();
            let swatch = |x: usize, y: usize| {
                if x / 4 < swatches.len() {
                    x / 4
                } else {
                    (y % 2) * 2 + x % 2
                }
            };
            for y in 0..size.1 as usize {
                for x in 0..size.0 as usize {
                    let [r, g, b] = swatches[swatch(x, y)].0;
                    let alpha = (x * 19 + y) as u8;
                    pixels.extend(if format == DXGI_FORMAT_R8G8B8A8_UNORM {
                        [r, g, b, alpha]
                    } else {
                        [b, g, r, alpha]
                    });
                }
            }
            unsafe {
                device.context().UpdateSubresource(
                    texture.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    size.0 * 4,
                    0,
                );
            }
            let layer = VideoLayer {
                texture: texture.clone(),
                source: Rect::full(size),
                destination: Rect::full(size),
                rotation: 0,
                alpha: false,
            };
            let rgb = gpu.canvas.resolve(&[layer], size, content, None)?;
            assert_eq!(rgb.raw(), texture.raw());
            let (native, _) = gpu
                .renderer
                .compose(rgb, content, size, Overlays::default())?;
            assert_eq!(native.raw(), texture.raw());
            assert!(!gpu.renderer.has_target());
            let (drawn, _) = gpu.renderer.compose(
                native.clone(),
                content,
                size,
                Overlays {
                    highlight: Some(Highlight {
                        center: (10, 4),
                        color: [255; 4],
                        radius: 7,
                    }),
                    ..Default::default()
                },
            )?;
            assert_ne!(drawn.raw(), texture.raw());
            let mut baseline: Option<Vec<u8>> = None;
            for rgb in [native, drawn] {
                gpu.writer.write(&rgb, nv12.raw(), 0, size)?;
                let bytes = read_texture(&device, &nv12)?;
                for y in 0..size.1 as usize {
                    for x in 0..size.0 as usize {
                        let uv = 32 * 16 + (y / 2) * 32 + (x / 2) * 2;
                        let actual = [bytes[y * 32 + x], bytes[uv], bytes[uv + 1]];
                        let chroma = |plane: usize| {
                            let column = |x| {
                                (0..2)
                                    .map(|row| u32::from(swatches[swatch(x, row)].1[plane]))
                                    .sum::<u32>()
                            };
                            let p = x & !1;
                            ((column(p.saturating_sub(1)) + 2 * column(p) + column(p + 1) + 4) / 8)
                                as u8
                        };
                        let reference = [swatches[swatch(x, y)].1[0], chroma(1), chroma(2)];
                        assert!(
                            actual
                                .into_iter()
                                .zip(reference)
                                .all(|(a, b)| a.abs_diff(b) <= 1),
                            "{format:?} pixel ({x}, {y}): {actual:?}, expected {reference:?}"
                        );
                        if x >= 26 {
                            assert_eq!(actual[1..], [128, 128]);
                        }
                        if let Some(previous) = &baseline {
                            assert_eq!(
                                actual,
                                [previous[y * 32 + x], previous[uv], previous[uv + 1]]
                            );
                        }
                    }
                }
                baseline = Some(bytes);
            }
        }
        Ok(())
    }

    fn downscale_pattern_layer(
        device: &SharedDevice,
        source: (u32, u32),
        output: (u32, u32),
        pattern: DownscalePattern,
        phase: u32,
        rotation: u32,
        cropped: bool,
    ) -> Result<VideoLayer> {
        let native = if rotation.is_multiple_of(2) {
            source
        } else {
            (source.1, source.0)
        };
        let origin = if cropped { (7u32, 5u32) } else { (0, 0) };
        let padding = if cropped { (19, 13) } else { (0, 0) };
        let size = (native.0 + padding.0, native.1 + padding.1);
        let texture = device
            .texture(
                size.0,
                size.1,
                DXGI_FORMAT_B8G8R8X8_UNORM,
                (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32,
            )
            .map_err(gpu_error)?;
        // Magenta pixels outside the crop reveal source-rectangle leakage.
        let mut pixels = [255u8, 0, 255, 255].repeat((size.0 * size.1) as usize);
        for y in 0..native.1 {
            for x in 0..native.0 {
                let (dx, dy) = match rotation {
                    0 => (x, y),
                    1 => (native.1 - 1 - y, x),
                    2 => (native.0 - 1 - x, native.1 - 1 - y),
                    _ => (y, native.0 - 1 - x),
                };
                let value = pattern.value(dx, dy, source, phase);
                let offset = (((y + origin.1) * size.0 + x + origin.0) * 4) as usize;
                pixels[offset..offset + 4].copy_from_slice(&[value, value, value, 255]);
            }
        }
        unsafe {
            device.context().UpdateSubresource(
                texture.raw(),
                0,
                None,
                pixels.as_ptr().cast(),
                size.0 * 4,
                0,
            );
        }
        Ok(VideoLayer {
            texture,
            source: Rect {
                x: origin.0 as i32,
                y: origin.1 as i32,
                width: native.0,
                height: native.1,
            },
            destination: Rect::full(output),
            rotation,
            alpha: false,
        })
    }

    #[test]
    fn downscale_quality_reference_integrates_both_line_phases() {
        let output = (128, 96);
        for source in [(256, 192), (192, 144)] {
            for pattern in [
                DownscalePattern::VerticalStripes,
                DownscalePattern::HorizontalStripes,
                DownscalePattern::Checkerboard,
                DownscalePattern::VerticalLine,
                DownscalePattern::HorizontalLine,
            ] {
                let expected_energy = match pattern {
                    DownscalePattern::VerticalLine => {
                        255.0 * f64::from(output.0 * output.1) / f64::from(source.0)
                    }
                    DownscalePattern::HorizontalLine => {
                        255.0 * f64::from(output.0 * output.1) / f64::from(source.1)
                    }
                    _ => 127.5 * f64::from(output.0 * output.1),
                };
                for phase in 0..2 {
                    let reference = downscale_area_reference(pattern, source, output, phase);
                    assert!(
                        (reference.iter().sum::<f64>() - expected_energy).abs() < 1e-6,
                        "area reference {pattern:?}, {source:?}, phase {phase}"
                    );
                }
            }
        }
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 hardware device"]
    fn hardware_desktop_downscale_preserves_phase_energy_crop_and_rotation() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let output = (128, 96);
        let mut failures = Vec::new();
        let mut validator = AreaScaler::new(device.clone())?;
        let valid = downscale_pattern_layer(
            &device,
            (256, 192),
            output,
            DownscalePattern::Checkerboard,
            0,
            0,
            true,
        )?;
        for (x, y, width, height, rotation) in [
            (-1, 5, 256, 192, 0),
            (7, -1, 256, 192, 0),
            (7, 5, 0, 192, 0),
            (7, 5, 256, 0, 0),
            (7, 5, 300, 192, 0),
            (7, 5, 256, 300, 0),
            (7, 5, 256, 192, 4),
        ] {
            let mut invalid = valid.clone();
            invalid.source = Rect {
                x,
                y,
                width,
                height,
            };
            invalid.rotation = rotation;
            assert!(validator.resize(&invalid, output).is_err());
        }
        assert!(validator.resize(&valid, (0, output.1)).is_err());
        assert!(validator.resize(&valid, (output.0, 0)).is_err());
        let foreign_device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let foreign = downscale_pattern_layer(
            &foreign_device,
            (256, 192),
            output,
            DownscalePattern::Checkerboard,
            0,
            0,
            true,
        )?;
        assert!(validator.resize(&foreign, output).is_err());
        drop(validator);
        for source in [(256, 192), (192, 144)] {
            let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
            for pattern in [
                DownscalePattern::VerticalStripes,
                DownscalePattern::HorizontalStripes,
                DownscalePattern::Checkerboard,
                DownscalePattern::VerticalLine,
                DownscalePattern::HorizontalLine,
            ] {
                let mut phases = [0.0; 2];
                for phase in 0..2 {
                    let reference = downscale_area_reference(pattern, source, output, phase);
                    let reference_energy = reference.iter().sum::<f64>();
                    let mut baseline = None::<Vec<u8>>;
                    for cropped in [false, true] {
                        for rotation in 0..4 {
                            let mut layer = downscale_pattern_layer(
                                &device, source, output, pattern, phase, rotation, cropped,
                            )?;
                            layer.destination = Rect::full(source);
                            let desktop = compositor.canvas.resolve(
                                &[layer],
                                source,
                                PixelRect::from_size(output),
                                None,
                            )?;
                            assert_eq!(compositor.canvas.scaler_views().unwrap(), 1);
                            let pixels = read_texture(&device, &desktop)?;
                            let energy = pixels
                                .chunks_exact(4)
                                .map(|pixel| f64::from(pixel[1]))
                                .sum::<f64>();
                            let ratio = energy / reference_energy;
                            let area_mae = pixels
                                .chunks_exact(4)
                                .zip(&reference)
                                .map(|(pixel, expected)| (f64::from(pixel[1]) - expected).abs())
                                .sum::<f64>()
                                / f64::from(output.0 * output.1);
                            let area_max = pixels
                                .chunks_exact(4)
                                .zip(&reference)
                                .map(|(pixel, expected)| (f64::from(pixel[1]) - expected).abs())
                                .fold(0.0f64, f64::max);
                            let color_leak = pixels
                                .chunks_exact(4)
                                .map(|pixel| {
                                    pixel[0].abs_diff(pixel[1]).max(pixel[2].abs_diff(pixel[1]))
                                })
                                .max()
                                .unwrap();
                            let geometry_error = baseline.as_ref().map_or(0, |baseline| {
                                pixels
                                    .chunks_exact(4)
                                    .zip(baseline.chunks_exact(4))
                                    .flat_map(|(actual, expected)| {
                                        (0..3).map(move |channel| {
                                            actual[channel].abs_diff(expected[channel])
                                        })
                                    })
                                    .max()
                                    .unwrap()
                            });
                            eprintln!(
                                "GPU downscale {source:?}->{output:?} {pattern:?} phase={phase} \
                                 cropped={cropped} rotation={rotation}: energy_ratio={ratio:.4} \
                                 area_mae={area_mae:.3} area_max={area_max:.3} color_leak={color_leak} \
                                 geometry_error={geometry_error}"
                            );
                            // Integrated brightness must remain stable when a one-pixel
                            // detail crosses the sampling lattice. Nearest selection
                            // loses one 2:1 phase completely and doubles the other.
                            if !(0.98..=1.02).contains(&ratio)
                                || area_mae > 2.0
                                || area_max > 2.0
                                || color_leak > 2
                                || geometry_error > 4
                            {
                                failures.push(format!(
                                    "{source:?} {pattern:?} phase {phase}, crop {cropped}, \
                                     rotation {rotation}: ratio {ratio:.4}, color leakage \
                                     {color_leak}, geometry error {geometry_error}, area error {area_mae:.3}, \
                                     maximum {area_max:.3}"
                                ));
                            }
                            if baseline.is_none() {
                                phases[phase as usize] = ratio;
                                baseline = Some(pixels);
                            }
                        }
                    }
                }
                if (phases[0] - phases[1]).abs() > 0.02 {
                    failures.push(format!(
                        "{source:?} {pattern:?}: phase energy changed from {:.4} to {:.4}",
                        phases[0], phases[1]
                    ));
                }
            }
        }
        assert!(
            failures.is_empty(),
            "GPU downscale quality:\n{}",
            failures.join("\n")
        );
        Ok(())
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 hardware device"]
    fn hardware_desktop_downscale_filters_monitor_seams_and_releases_unused_scratch() -> Result<()>
    {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let output = (128, 96);
        let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
        for source in [(256, 192), (192, 144)] {
            for phase in 0..2 {
                let pattern = DownscalePattern::VerticalLine;
                let original =
                    downscale_pattern_layer(&device, source, source, pattern, phase, 0, true)?;
                // The odd seam bisects a destination pixel's source footprint.
                // Resizing displays independently cannot preserve this coverage.
                let seam = source.0 / 2 + 1;
                let two_displays = [(0, seam), (seam, source.0 - seam)].map(|(x, width)| {
                    let mut layer = original.clone();
                    layer.source.x += x as i32;
                    layer.source.width = width;
                    layer.destination = Rect {
                        x: x as i32,
                        y: 0,
                        width,
                        height: source.1,
                    };
                    layer
                });
                // Include more layers than a sixteen-stream processor could draw in one pass.
                let batch_count = 17;
                let many_displays = (0..batch_count)
                    .map(|index| {
                        let left = index as u32 * source.0 / batch_count as u32;
                        let right = (index + 1) as u32 * source.0 / batch_count as u32;
                        let mut layer = original.clone();
                        layer.source.x += left as i32;
                        layer.source.width = right - left;
                        layer.destination = Rect {
                            x: left as i32,
                            y: 0,
                            width: right - left,
                            height: source.1,
                        };
                        layer
                    })
                    .collect::<Vec<_>>();
                let reference = downscale_area_reference(pattern, source, output, phase);
                for layers in [two_displays.as_slice(), many_displays.as_slice()] {
                    let desktop = compositor.canvas.resolve(
                        layers,
                        source,
                        PixelRect::from_size(output),
                        None,
                    )?;
                    let actual = read_texture(&device, &desktop)?;
                    for (position, (pixel, expected)) in
                        actual.chunks_exact(4).zip(&reference).enumerate()
                    {
                        for component in &pixel[..3] {
                            assert!(
                                (f64::from(*component) - expected).abs() <= 2.0,
                                "monitor seam {source:?}, phase {phase}, {} layers, pixel {position}: \
                                 {pixel:?}, expected {expected}",
                                layers.len()
                            );
                        }
                    }
                }
                assert!(compositor.canvas.native_size().is_some());
                assert_eq!(compositor.canvas.crop_views(), (1, true));
                compositor.canvas.resolve(
                    &[original],
                    source,
                    PixelRect::from_size(output),
                    None,
                )?;
                assert!(compositor.canvas.native_size().is_none());
                assert_eq!(compositor.canvas.crop_views(), (0, false));
            }
        }
        for rotation in 0..4 {
            let native = downscale_pattern_layer(
                &device,
                output,
                output,
                DownscalePattern::Checkerboard,
                0,
                rotation,
                true,
            )?;
            let desktop =
                compositor
                    .canvas
                    .resolve(&[native], output, PixelRect::from_size(output), None)?;
            assert!(compositor.canvas.scaler_views().is_none());
            // Full frames release the temporary crop buffer below.
            assert_eq!(compositor.canvas.native_size().unwrap(), output);
            assert_eq!(compositor.canvas.crop_views(), (1, true));
            let actual = read_texture(&device, &desktop)?;
            for (index, pixel) in actual.chunks_exact(4).enumerate() {
                let expected = DownscalePattern::Checkerboard.value(
                    index as u32 % output.0,
                    index as u32 / output.0,
                    output,
                    0,
                );
                assert_eq!(
                    &pixel[..3],
                    &[expected; 3],
                    "native crop rotation {rotation}"
                );
            }
        }
        let full_native = downscale_pattern_layer(
            &device,
            output,
            output,
            DownscalePattern::Checkerboard,
            0,
            0,
            false,
        )?;
        compositor
            .canvas
            .resolve(&[full_native], output, PixelRect::from_size(output), None)?;
        assert!(compositor.canvas.native_size().is_none());
        assert_eq!(compositor.canvas.crop_views(), (0, false));
        let enlarged = downscale_pattern_layer(
            &device,
            (64, 48),
            (64, 48),
            DownscalePattern::Checkerboard,
            0,
            0,
            true,
        )?;
        compositor
            .canvas
            .resolve(&[enlarged], (64, 48), PixelRect::from_size(output), None)?;
        assert!(compositor.canvas.native_size().is_none());
        assert_eq!(compositor.canvas.crop_views(), (0, false));
        for source in [(96, 192), (256, 72)] {
            for pattern in [
                DownscalePattern::VerticalStripes,
                DownscalePattern::HorizontalStripes,
            ] {
                let layer = downscale_pattern_layer(&device, source, source, pattern, 0, 0, true)?;
                let desktop = compositor.canvas.resolve(
                    &[layer],
                    source,
                    PixelRect::from_size(output),
                    None,
                )?;
                let actual = read_texture(&device, &desktop)?;
                let reference = downscale_area_reference(pattern, source, output, 0);
                for (pixel, expected) in actual.chunks_exact(4).zip(&reference) {
                    assert!(
                        (f64::from(pixel[1]) - expected).abs() <= 2.0,
                        "mixed-axis {source:?}: {pixel:?} != {expected}"
                    );
                }
            }
        }
        Ok(())
    }

    fn decoded_stem_luma(frame: &ffmpeg_next::frame::Video, size: (u32, u32)) -> (f64, f64) {
        assert_eq!((frame.width(), frame.height()), size);
        assert!(matches!(
            frame.format(),
            ffmpeg_next::format::Pixel::YUV420P | ffmpeg_next::format::Pixel::NV12
        ));
        let mut stems = 0u64;
        let mut stem_count = 0u64;
        let mut gaps = 0u64;
        let mut gap_count = 0u64;
        for y in 8..size.1 - 8 {
            for x in 4..size.0 - 4 {
                let value = u64::from(frame.data(0)[y as usize * frame.stride(0) + x as usize]);
                if x.is_multiple_of(4) {
                    stems += value;
                    stem_count += 1;
                } else if x % 4 == 2 {
                    gaps += value;
                    gap_count += 1;
                }
            }
        }
        (
            stems as f64 / stem_count as f64,
            gaps as f64 / gap_count as f64,
        )
    }

    #[test]
    #[ignore = "requires offscreen D3D11 and a native hardware H.264 encoder"]
    fn hardware_downscale_encoded_h264_preserves_both_thin_stem_phases() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        // AMF rejects very small encoder surfaces (128x96 on the test adapter).
        // Keep the same 2:1 pixel coverage in a portable native-encoder fixture.
        let source = (512, 384);
        let output = (256, 192);
        let directory = tempfile::tempdir()?;
        let mut phase_contrast = [0.0; 2];
        for phase in 0..2 {
            let path = directory.path().join(format!("gpu-stems-{phase}.mp4"));
            let mut config = config(path.clone(), CaptureBackendKind::Auto);
            config.region.width = source.0;
            config.region.height = source.1;
            config.maximum_width = Some(output.0);
            config.maximum_height = Some(output.1);
            config.quality = 90;
            config.show_cursor = false;
            config.show_keyboard = false;
            config.mouse_trail_rgba = [0; 4];
            config.mouse_click_rgba = [0; 4];
            assert_eq!(config.output_dimensions(), output);
            let mut encoder = StreamingEncoder::builder(config.streaming_config())
                .gpu_input(snow_recording_export::gpu::GpuInputConfig {
                    device: device.clone(),
                })
                .create()?;
            let layer = downscale_pattern_layer(
                &device,
                source,
                source,
                DownscalePattern::VerticalStems,
                phase,
                0,
                true,
            )?;
            let observation = GpuCapturedFrame::from_layers(
                vec![layer],
                source,
                snow_capture::FrameMetadata::default(),
            )?;
            let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
            let mut state = VisualCompositor::new(output);
            for pts in 0..4 {
                let surface = encoder.allocate_gpu_frame()?.ok_or_else(|| {
                    gpu_error("encoded clarity fixture exhausted its surface pool")
                })?;
                compositor.compose(
                    &mut state,
                    &config,
                    &observation,
                    pts * 1000 / 30,
                    None,
                    &surface,
                )?;
                encoder.push_gpu_frame_at_pts(pts, surface)?;
            }
            let report = encoder.finish_at_pts(4)?;
            assert!(
                report.used_hardware_video_encoder && !report.hardware_fallback,
                "{report:?}"
            );
            assert_eq!(report.encoded_frames, 4);
            let mut media = ffmpeg_next::format::input(&path).map_err(gpu_error)?;
            let stream = media
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .ok_or_else(|| gpu_error("missing hardware clarity video"))?;
            let video_index = stream.index();
            let mut decoder =
                ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                    .map_err(gpu_error)?
                    .decoder()
                    .video()
                    .map_err(gpu_error)?;
            let mut frame = ffmpeg_next::frame::Video::empty();
            let mut decoded = 0;
            let mut contrast = 0.0;
            let mut observe = |frame: &ffmpeg_next::frame::Video| {
                let (stem, gap) = decoded_stem_luma(frame, output);
                eprintln!(
                    "encoded GPU stem phase={phase} frame={decoded}: stem_luma={stem:.3} gap_luma={gap:.3}"
                );
                // A one-pixel stem occupies exactly half a 2:1 output pixel:
                // BT.709 limited-range luma is 16 + 219 / 2 = 125.5. Allow
                // H.264 quantization while rejecting missing/doubled stems.
                assert!(
                    (stem - 125.5).abs() <= 12.0,
                    "phase {phase} lost stem coverage: {stem}"
                );
                assert!(
                    (gap - 16.0).abs() <= 8.0,
                    "phase {phase} blurred black gaps: {gap}"
                );
                contrast += stem - gap;
                decoded += 1;
            };
            for (stream, packet) in media.packets() {
                if stream.index() != video_index {
                    continue;
                }
                decoder.send_packet(&packet).map_err(gpu_error)?;
                while decoder.receive_frame(&mut frame).is_ok() {
                    observe(&frame);
                }
            }
            decoder.send_eof().map_err(gpu_error)?;
            while decoder.receive_frame(&mut frame).is_ok() {
                observe(&frame);
            }
            assert_eq!(decoded, 4);
            phase_contrast[phase as usize] = contrast / f64::from(decoded);
        }
        assert!(
            (phase_contrast[0] - phase_contrast[1]).abs() <= 12.0,
            "hardware encoding changed stem contrast between phases: {phase_contrast:?}"
        );
        Ok(())
    }

    fn time_completed_gpu_batch(
        device: &SharedDevice,
        iterations: u32,
        mut operation: impl FnMut() -> Result<()>,
    ) -> Result<(f64, f64)> {
        let query = |kind| -> Result<ID3D11Query> {
            let mut result = None;
            unsafe {
                device.device().CreateQuery(
                    &D3D11_QUERY_DESC {
                        Query: kind,
                        MiscFlags: 0,
                    },
                    Some(&mut result),
                )
            }
            .map_err(gpu_error)?;
            result.ok_or_else(|| gpu_error("missing GPU timing query"))
        };
        let disjoint = query(D3D11_QUERY_TIMESTAMP_DISJOINT)?;
        let first = query(D3D11_QUERY_TIMESTAMP)?;
        let last = query(D3D11_QUERY_TIMESTAMP)?;
        let completed = query(D3D11_QUERY_EVENT)?;
        let context = device.context();
        let started = Instant::now();
        unsafe {
            context.Begin(&disjoint);
            context.End(&first);
        }
        for _ in 0..iterations {
            operation()?;
        }
        unsafe {
            context.End(&last);
            context.End(&disjoint);
            context.End(&completed);
            context.Flush();
        }
        let mut done = 0u32;
        let deadline = Instant::now() + Duration::from_secs(10);
        while done == 0 {
            unsafe {
                context.GetData(
                    &completed,
                    Some((&mut done as *mut u32).cast()),
                    std::mem::size_of_val(&done) as u32,
                    0,
                )
            }
            .map_err(gpu_error)?;
            if Instant::now() >= deadline {
                return Err(gpu_error("GPU resize timing completion timeout"));
            }
            if done == 0 {
                std::thread::sleep(Duration::from_millis(1));
            }
        }
        let cpu_ms = started.elapsed().as_secs_f64() * 1000.0 / f64::from(iterations);
        let mut frequency = D3D11_QUERY_DATA_TIMESTAMP_DISJOINT::default();
        let mut start = 0u64;
        let mut end = 0u64;
        unsafe {
            context
                .GetData(
                    &disjoint,
                    Some((&mut frequency as *mut D3D11_QUERY_DATA_TIMESTAMP_DISJOINT).cast()),
                    std::mem::size_of_val(&frequency) as u32,
                    0,
                )
                .map_err(gpu_error)?;
            context
                .GetData(&first, Some((&mut start as *mut u64).cast()), 8, 0)
                .map_err(gpu_error)?;
            context
                .GetData(&last, Some((&mut end as *mut u64).cast()), 8, 0)
                .map_err(gpu_error)?;
        }
        if frequency.Disjoint.as_bool() || frequency.Frequency == 0 || end <= start {
            return Err(gpu_error(
                "GPU resize timestamps are disjoint or unavailable",
            ));
        }
        Ok((
            (end - start) as f64 * 1000.0 / frequency.Frequency as f64 / f64::from(iterations),
            cpu_ms,
        ))
    }

    #[test]
    #[ignore = "requires offscreen D3D11, a native encoder, and the Release performance preset"]
    fn hardware_cursor_and_highlight_stage_benchmark() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        if cfg!(debug_assertions) {
            panic!("use windows-msvc-performance Release");
        }
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let directory = tempfile::tempdir()?;
        for size in [(1920, 1080), (3840, 2160)] {
            let mut config = config(
                directory.path().join("cursor.mp4"),
                CaptureBackendKind::Auto,
            );
            config.region.width = size.0;
            config.region.height = size.1;
            config.show_cursor = true;
            config.show_keyboard = false;
            config.mouse_trail_rgba = [0; 4];
            config.mouse_click_rgba = [0; 4];
            let encoder = StreamingEncoder::builder(config.streaming_config())
                .gpu_input(snow_recording_export::gpu::GpuInputConfig {
                    device: device.clone(),
                })
                .create()?;
            let surface = encoder.allocate_gpu_frame()?.unwrap();
            let observation = GpuCapturedFrame::from_layers(
                vec![downscale_pattern_layer(
                    &device,
                    size,
                    size,
                    DownscalePattern::Checkerboard,
                    0,
                    0,
                    false,
                )?],
                size,
                snow_capture::FrameMetadata::default(),
            )?;
            let cursor = AttachedCursorSample {
                x: size.0 as i32 / 2,
                y: size.1 as i32 / 2,
                visible: true,
                shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                    0,
                    0,
                    32,
                    32,
                    CursorCompositionMode::AlphaBlend,
                    [20, 80, 240, 160].repeat(32 * 32),
                )),
            };
            let mut compositor = GpuVisualCompositor::new(device.clone(), size)?;
            let mut state = VisualCompositor::new(size);
            for highlighted in [false, true] {
                config.mouse_highlight_rgba = if highlighted {
                    [40, 100, 240, 128]
                } else {
                    [0; 4]
                };
                time_completed_gpu_batch(&device, 120, || {
                    compositor.compose(
                        &mut state,
                        &config,
                        &observation,
                        0,
                        Some(&cursor),
                        &surface,
                    )
                })?;
                for sample in 0..10 {
                    let (gpu_ms, completed_ms) = time_completed_gpu_batch(&device, 240, || {
                        compositor.compose(
                            &mut state,
                            &config,
                            &observation,
                            0,
                            Some(&cursor),
                            &surface,
                        )
                    })?;
                    eprintln!(
                        "GPU cursor {size:?} highlight={highlighted} sample={sample} gpu_ms={gpu_ms:.6} completed_ms={completed_ms:.6}"
                    );
                }
            }
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires offscreen D3D11, a native encoder, and the Release performance preset"]
    fn hardware_empty_overlay_stage_benchmark() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        if cfg!(debug_assertions) {
            panic!("use windows-msvc-performance Release");
        }
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        let directory = tempfile::tempdir()?;
        for size in [(1920, 1080), (3840, 2160)] {
            let mut config = config(directory.path().join("empty.mp4"), CaptureBackendKind::Auto);
            config.region.width = size.0;
            config.region.height = size.1;
            config.show_cursor = false;
            config.show_keyboard = false;
            config.mouse_trail_rgba = [0; 4];
            config.mouse_click_rgba = [0; 4];
            let encoder = StreamingEncoder::builder(config.streaming_config())
                .gpu_input(snow_recording_export::gpu::GpuInputConfig {
                    device: device.clone(),
                })
                .create()?;
            let surface = encoder.allocate_gpu_frame()?.unwrap();
            let observation = GpuCapturedFrame::from_layers(
                vec![downscale_pattern_layer(
                    &device,
                    size,
                    size,
                    DownscalePattern::Checkerboard,
                    0,
                    0,
                    false,
                )?],
                size,
                snow_capture::FrameMetadata::default(),
            )?;
            let mut compositors = [
                GpuVisualCompositor::new(device.clone(), size)?,
                GpuVisualCompositor::new(device.clone(), size)?,
            ];
            // Test-only control draws both transparent layers in the combined pass.
            compositors[0].force_empty_overlays = true;
            let mut state = VisualCompositor::new(size);
            for compositor in &mut compositors {
                time_completed_gpu_batch(&device, 20, || {
                    compositor.compose(&mut state, &config, &observation, 0, None, &surface)
                })?;
            }
            assert!(compositors[0].renderer.has_target());
            assert!(!compositors[1].renderer.has_target());
            assert_eq!(
                rgba_pixels(&device, compositors[0].final_rgb.as_ref().unwrap())?,
                rgba_pixels(&device, compositors[1].final_rgb.as_ref().unwrap())?
            );
            for pair in 0u32..10 {
                for index in if pair.is_multiple_of(2) {
                    [0, 1]
                } else {
                    [1, 0]
                } {
                    let (gpu_ms, completed_ms) = time_completed_gpu_batch(&device, 120, || {
                        compositors[index].compose(
                            &mut state,
                            &config,
                            &observation,
                            0,
                            None,
                            &surface,
                        )
                    })?;
                    eprintln!(
                        "GPU empty overlays {size:?} pair={pair} bypass={}: gpu_ms/frame={gpu_ms:.4} completed_wall_ms/frame={completed_ms:.4}",
                        index == 1
                    );
                }
            }
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 hardware device and the Release performance preset"]
    fn hardware_area_resize_stage_benchmark() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        if cfg!(debug_assertions) {
            panic!("run with windows-msvc-performance Release");
        }
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        for (source, output) in [
            ((2560, 1440), (1920, 1080)),
            ((3840, 2160), (1920, 1080)),
            ((3840, 2160), (1280, 720)),
        ] {
            let mut compositor = GpuVisualCompositor::new(device.clone(), output)?;
            let processor = snow_d3d11::VideoProcessor::new(device.clone(), source, output, 60)
                .map_err(gpu_error)?;
            let legacy_output = device
                .texture(
                    output.0,
                    output.1,
                    DXGI_FORMAT_B8G8R8X8_UNORM,
                    (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                )
                .map_err(gpu_error)?;
            let legacy = downscale_pattern_layer(
                &device,
                source,
                output,
                DownscalePattern::Checkerboard,
                0,
                0,
                true,
            )?;
            let mut filtered = legacy.clone();
            filtered.destination = Rect::full(source);
            for _ in 0..10 {
                processor
                    .blit(std::slice::from_ref(&legacy), legacy_output.raw(), 0)
                    .map_err(gpu_error)?;
                compositor.canvas.resolve(
                    std::slice::from_ref(&filtered),
                    source,
                    PixelRect::from_size(output),
                    None,
                )?;
            }
            for pair in 0u32..5 {
                for candidate in if pair.is_multiple_of(2) {
                    [false, true]
                } else {
                    [true, false]
                } {
                    let (gpu_ms, completed_ms) = time_completed_gpu_batch(&device, 120, || {
                        if candidate {
                            compositor.canvas.resolve(
                                std::slice::from_ref(&filtered),
                                source,
                                PixelRect::from_size(output),
                                None,
                            )?;
                            Ok(())
                        } else {
                            processor
                                .blit(std::slice::from_ref(&legacy), legacy_output.raw(), 0)
                                .map_err(gpu_error)
                        }
                    })?;
                    eprintln!(
                        "GPU resize stage {source:?}->{output:?} pair={pair} area={candidate}: \
                         gpu_ms/frame={gpu_ms:.4} completed_wall_ms/frame={completed_ms:.4}"
                    );
                }
            }
        }
        Ok(())
    }

    fn solid_texture(device: &SharedDevice, (w, h): (u32, u32), color: [u8; 4]) -> Result<Texture> {
        let input = device
            .texture(
                w,
                h,
                DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D11_BIND_SHADER_RESOURCE.0 as u32,
            )
            .map_err(gpu_error)?;
        let pixels = color.repeat((w * h) as usize);
        unsafe {
            device.context().UpdateSubresource(
                input.raw(),
                0,
                None,
                pixels.as_ptr().cast(),
                w * 4,
                0,
            );
        }
        Ok(input)
    }

    #[test]
    #[ignore = "requires an offscreen D3D11 hardware device and the Release performance preset"]
    fn hardware_webcam_overlay_stage_benchmark() -> Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;
        if cfg!(debug_assertions) {
            panic!("use windows-msvc-performance Release");
        }
        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1() }.map_err(gpu_error)?;
        let adapter = unsafe { factory.EnumAdapters1(0) }
            .map_err(gpu_error)?
            .cast()
            .map_err(gpu_error)?;
        let device = SharedDevice::create(&adapter).map_err(gpu_error)?;
        let _lock = device.lock();
        for size in [(1920, 1080), (3840, 2160)] {
            let desktop = solid_texture(&device, size, [40, 80, 120, 255])?;
            let mut renderer = OverlayRenderer::new(Graphics::new(&device)?)?;
            for side in [150, 500] {
                let views = [
                    input_view(&solid_texture(&device, (side, side), [20, 80, 40, 128])?)?,
                    input_view(&solid_texture(&device, (side, side), [90, 40, 60, 128])?)?,
                ];
                for pair in 0u32..5 {
                    for partial in [pair.is_multiple_of(2), !pair.is_multiple_of(2)] {
                        let mut index = 0;
                        let mut draw = || {
                            let overlays = Overlays {
                                desktop: partial.then_some(DesktopRevision {
                                    content: 1,
                                    configuration: 1,
                                    size,
                                }),
                                webcam: Some((views[index].clone(), (48, 48, side))),
                                ..Default::default()
                            };
                            index ^= 1;
                            renderer.compose(
                                desktop.clone(),
                                PixelRect::from_size(size),
                                size,
                                overlays,
                            )?;
                            Ok(())
                        };
                        time_completed_gpu_batch(&device, 16, &mut draw)?;
                        let (gpu_ms, wall_ms) = time_completed_gpu_batch(&device, 120, draw)?;
                        eprintln!(
                            "GPU webcam {size:?} side={side} partial={partial} pair={pair} gpu_ms={gpu_ms:.6} wall_ms={wall_ms:.6}"
                        );
                    }
                }
            }
        }
        Ok(())
    }

    #[test]
    fn warp_webcam_updates_only_the_fixed_camera_area_on_unchanged_desktops() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let size = (64, 48);
        let full = PixelRect::from_size(size);
        let desktop = solid_texture(&device, size, [40, 80, 120, 255])?;
        let mut renderer = OverlayRenderer::new(Graphics::new(&device)?)?;
        let mut reference = OverlayRenderer::new(Graphics::new(&device)?)?;
        let mut revision = Some(DesktopRevision {
            content: 1,
            configuration: 1,
            size,
        });
        for i in 0..10 {
            if i == 3 {
                revision.as_mut().unwrap().content += 1;
            }
            if i == 8 {
                revision = None;
            }
            let x = if i < 2 { 11 } else { 19 };
            let origin = if i < 4 { (15, 15) } else { (32, 18) };
            let camera = solid_texture(&device, (13, 13), [i * 10, 40, 20, 128])?;
            let view = input_view(&camera)?;
            let layers = |desktop| Overlays {
                desktop,
                webcam: (i != 6).then(|| (view.clone(), (x, 9, 13))),
                highlight: Some(Highlight {
                    center: origin,
                    radius: 8,
                    color: [100, 80, 250, 144],
                }),
                ..Default::default()
            };
            let (actual, _) = renderer.compose(desktop.clone(), full, size, layers(revision))?;
            let (expected, _) = reference.compose(desktop.clone(), full, size, layers(None))?;
            assert_eq!(
                read_texture(&device, &actual)?,
                read_texture(&device, &expected)?,
                "desktop frame {i}"
            );
            assert_eq!(
                renderer.last_viewport,
                if matches!(i, 1 | 5) {
                    PixelRect {
                        x,
                        y: 9,
                        width: 13,
                        height: 13,
                    }
                } else {
                    full
                }
            );
        }
        Ok(())
    }

    #[test]
    fn warp_overlay_order_and_native_capture_lease_reuse() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let size = (4, 4);
        let content = PixelRect::from_size(size);
        let mut gpu = GpuVisualCompositor::new(device.clone(), size)?;
        let mut pool = snow_d3d11::TexturePool::new(device.clone(), 1);
        let format = DXGI_FORMAT_R8G8B8A8_UNORM;
        let binds = D3D11_BIND_SHADER_RESOURCE.0 as u32;
        let texture = pool
            .acquire(4, 4, format, binds)
            .map_err(gpu_error)?
            .unwrap();
        let fill = |texture: &Texture, color: [u8; 4]| {
            let pixels = color.repeat(16);
            unsafe {
                device.context().UpdateSubresource(
                    texture.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    16,
                    0,
                );
            }
        };
        fill(&texture, [40, 80, 120, 255]);
        let layer = VideoLayer {
            texture,
            source: Rect::full(size),
            destination: Rect::full(size),
            rotation: 0,
            alpha: false,
        };
        let revision = DesktopRevision {
            content: 1,
            configuration: 1,
            size,
        };
        let background = gpu
            .canvas
            .resolve(&[layer], size, content, Some(revision))?;
        assert!(!pool.has_capacity());
        let view = |color| {
            let texture = device.texture(4, 4, format, binds).map_err(gpu_error)?;
            fill(&texture, color);
            input_view(&texture)
        };
        let shape = CursorShape::from_rgba(
            0,
            0,
            1,
            1,
            CursorCompositionMode::MaskedColor,
            [255, 255, 255, 255],
        );
        let cursor = AttachedCursorSample {
            x: 1,
            y: 1,
            visible: true,
            shape: CursorShapeState::Embedded(shape.clone()),
        };
        let layers = Overlays {
            desktop: None,
            webcam: Some((view([80, 40, 20, 128])?, (0, 0, 4))),
            highlight: Some(Highlight {
                center: (1, 1),
                color: [255, 0, 255, 255],
                radius: 4,
            }),
            mouse: Some(view([10, 30, 50, 128])?),
            cursor: Some((cursor, shape)),
            keyboard: Some(view([45, 10, 0, 128])?),
        };
        let (composite, uploaded) = gpu.renderer.compose(background, content, size, layers)?;
        assert_eq!(uploaded, 4);
        // Camera -> [100,80,80], highlight -> [100,0,80], mouse -> [60,30,90].
        // Only (1,1) is inverted before the keyboard is composited on top.
        let pixels = read_texture(&device, &composite)?;
        assert_eq!(&pixels[..4], &[75, 25, 45, 255]);
        assert_eq!(&pixels[20..24], &[142, 122, 82, 255]);
        assert!(
            pool.has_capacity(),
            "cached desktop retained a capture lease"
        );
        Ok(())
    }

    #[test]
    fn warp_highlight_shader_matches_cpu_multiply_and_clipping() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        // Include the complete disk and untouched surrounding pixels, plus
        // partially/fully clipped disks. A small frame can miss these invariants.
        let size = (129, 113);
        let stride = size.0 as usize * 4;
        let mut reference = vec![0; stride * size.1 as usize];
        for (index, pixel) in reference.chunks_exact_mut(4).enumerate() {
            pixel.copy_from_slice(&[index as u8, (index / 7) as u8, (index / 11) as u8, 255]);
        }
        let mut renderer = OverlayRenderer::new(Graphics::new(&device)?)?;
        for format in [
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8X8_UNORM,
        ] {
            let background = device
                .texture(
                    size.0,
                    size.1,
                    format,
                    (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                )
                .map_err(gpu_error)?;
            let mut pixels = reference.clone();
            if format != DXGI_FORMAT_R8G8B8A8_UNORM {
                for pixel in pixels.chunks_exact_mut(4) {
                    pixel.swap(0, 2);
                }
            }
            unsafe {
                device.context().UpdateSubresource(
                    background.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    size.0 * 4,
                    0,
                );
            }
            for radius in [8, 41, 96, 128] {
                for center in [
                    (0, 0),
                    (64, 56),
                    (127, 111),
                    (-radius, 56),
                    (64, -radius - 1),
                ] {
                    for color in [
                        [255, 255, 0, 128],
                        [80, 140, 220, 255],
                        [255, 255, 255, 255],
                        [0, 0, 0, 0],
                    ] {
                        let mut expected = reference.clone();
                        snow_recording_effects::mouse_effects::draw_highlight_to(
                            &mut snow_recording_effects::surface::RgbaSurface {
                                pixels: &mut expected,
                                dimensions: size,
                            },
                            center,
                            color,
                            true,
                            radius as u32,
                        );
                        let (output, _) = renderer.compose(
                            background.clone(),
                            PixelRect::from_size(size),
                            size,
                            Overlays {
                                highlight: Some(Highlight {
                                    center,
                                    color,
                                    radius: radius as u32,
                                }),
                                ..Default::default()
                            },
                        )?;
                        let actual = read_texture(&device, &output)?;
                        assert_eq!(actual.len(), expected.len());
                        for (index, (actual, expected)) in actual.iter().zip(&expected).enumerate()
                        {
                            let pixel = index / 4;
                            let channel = index % 4;
                            let x = (pixel % size.0 as usize) as i32 - center.0;
                            let y = (pixel / size.0 as usize) as i32 - center.1;
                            let distance = (f64::from(x) + 0.5).hypot(f64::from(y) + 0.5);
                            let feather = (-radius..radius).contains(&x)
                                && (-radius..radius).contains(&y)
                                && distance > f64::from(radius) - 0.5
                                && distance < f64::from(radius) + 0.5;
                            // Only feathered RGB values depend on sqrt precision. Alpha,
                            // the interior, clipped pixels, and identity colors remain exact.
                            let tolerance = u8::from(
                                feather && color[3] != 0 && channel < 3 && color[channel] != 255,
                            );
                            assert!(
                                actual.abs_diff(*expected) <= tolerance,
                                "highlight {center:?} {color:?} pixel ({x}, {y}) channel {channel}: \
                         {actual} != {expected} (tolerance {tolerance})"
                            );
                        }
                    }
                }
            }
        }
        Ok(())
    }

    #[test]
    fn warp_cursor_shader_matches_cpu_for_alpha_mask_xor_scaling_and_clipping() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let size = (64, 48);
        let mut reference = vec![0; 64 * 48 * 4];
        for (index, pixel) in reference.chunks_exact_mut(4).enumerate() {
            // Include the mid-gray inversion boundary as well as colored pixels.
            let color = if index / 64 < 24 {
                [0x7f, 0x7f, 0x7f, 255]
            } else {
                [index as u8, (index / 7) as u8, (index / 11) as u8, 255]
            };
            pixel.copy_from_slice(&color);
        }
        let mut renderer = OverlayRenderer::new(Graphics::new(&device)?)?;
        for format in [
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8X8_UNORM,
        ] {
            let background = device
                .texture(
                    size.0,
                    size.1,
                    format,
                    (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                )
                .map_err(gpu_error)?;
            let mut pixels = reference.clone();
            if format != DXGI_FORMAT_R8G8B8A8_UNORM {
                for pixel in pixels.chunks_exact_mut(4) {
                    pixel.swap(0, 2);
                }
            }
            unsafe {
                device.context().UpdateSubresource(
                    background.raw(),
                    0,
                    None,
                    pixels.as_ptr().cast(),
                    size.0 * 4,
                    0,
                );
            }
            let mut shapes = [
                CursorCompositionMode::AlphaBlend,
                CursorCompositionMode::MaskedColor,
            ]
            .map(|mode| {
                CursorShape::from_rgba(
                    2,
                    1,
                    4,
                    3,
                    mode,
                    [
                        255, 0, 0, 0, 0, 255, 0, 255, 19, 81, 243, 128, 255, 255, 255, 255,
                    ]
                    .repeat(3),
                )
            })
            .to_vec();
            shapes.push(snow_cursor::crosshair_cursor_shape(32, 32).unwrap());
            shapes.push(snow_cursor::crosshair_cursor_shape(144, 144).unwrap());
            for shape in shapes {
                for source in [(64, 48), (128, 96), (45, 37)] {
                    for (x, y) in [(-1, -1), (23, 17), (63, 47)] {
                        let sample = AttachedCursorSample {
                            x,
                            y,
                            visible: true,
                            shape: CursorShapeState::Embedded(shape.clone()),
                        };
                        let mut expected = reference.clone();
                        draw_cursor(&mut expected, size, source, &sample, &mut None);
                        let (output, _) = renderer.compose(
                            background.clone(),
                            PixelRect::from_size(size),
                            source,
                            Overlays {
                                cursor: Some((sample, shape.clone())),
                                ..Default::default()
                            },
                        )?;
                        let actual = read_texture(&device, &output)?;
                        assert_eq!(
                            actual, expected,
                            "cursor {:?} at {x},{y}, source {source:?}",
                            shape.composition_mode
                        );
                    }
                }
            }
        }
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    #[test]
    #[ignore = "requires desktop capture; records five synthetic buttons without injecting OS input"]
    fn mouse_recording_native_smoke() -> Result<()> {
        for hardware in [false, true] {
            let directory = tempfile::tempdir()?;
            let path = directory.path().join("mouse.mp4");
            let mut config = config(path.clone(), CaptureBackendKind::Auto);
            config.prefer_hardware_encoder = hardware;
            config.mouse_highlight_rgba = [255, 255, 0, 128];
            config.record_mouse_clicks = true;
            config.show_keyboard = false;
            config.mouse_click_rgba = [0; 4];
            config.mouse_trail_rgba = [0; 4];
            config.keyboard = Some(KeyboardOverlayConfig {
                font: None,
                keycap_size: 64,
                merge_consecutive_text: false,
                background_rgba: [0, 0, 0, 204],
                text_rgba: [255; 4],
                border_rgba: [80, 80, 80, 204],
                labels: Default::default(),
            });
            let mut session = DirectRecordingSession::create(config)?;
            session.set_bench_synthetic_input(true)?;
            session.start()?;
            session.bench_observe_cursor(320, 240)?;
            for button in [
                ObservedMouseButton::Left,
                ObservedMouseButton::Right,
                ObservedMouseButton::Middle,
                ObservedMouseButton::Button4,
                ObservedMouseButton::Button5,
            ] {
                for down in [true, false] {
                    session.with_bench_synthetic(|input| {
                        input
                            .clicks
                            .try_send(MouseClickObservation {
                                at: Instant::now(),
                                x: 320,
                                y: 240,
                                button,
                                down,
                                modifiers: [false; 8],
                            })
                            .map_err(gpu_error)
                    })?;
                    std::thread::sleep(Duration::from_millis(70));
                }
            }
            session.pause()?;
            std::thread::sleep(Duration::from_millis(50));
            session.resume()?;
            session.bench_observe_cursor(100, 100)?;
            std::thread::sleep(Duration::from_millis(200));
            let report = session.stop()?;
            assert!(report.encoded_frames > 0, "{report:?}");
            if hardware {
                assert_eq!(report.selected_pipeline, "d3d11", "{report:?}");
            }
            let mut media = ffmpeg_next::format::input(&path).map_err(gpu_error)?;
            let stream = media
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .ok_or_else(|| gpu_error("missing video"))?;
            let mut decoder =
                ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                    .map_err(gpu_error)?
                    .decoder()
                    .video()
                    .map_err(gpu_error)?;
            let mut decoded = 0;
            for (_, packet) in media.packets() {
                decoder.send_packet(&packet).map_err(gpu_error)?;
                while decoder
                    .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                    .is_ok()
                {
                    decoded += 1;
                }
            }
            decoder.send_eof().map_err(gpu_error)?;
            while decoder
                .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                .is_ok()
            {
                decoded += 1;
            }
            assert!(decoded > 0);
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires an interactive desktop and hardware H.264 encoder"]
    fn hardware_dxgi_and_wgc_record_native_surfaces() -> Result<()> {
        for backend in [
            CaptureBackendKind::DxgiDuplication,
            CaptureBackendKind::WindowsGraphicsCapture,
        ] {
            let directory = tempfile::tempdir()?;
            let path = directory.path().join("hardware.mp4");
            let config = config(path.clone(), backend);
            // Probe GPU startup before accepting a CPU fallback. The report
            // below must still prove that both native backends were exercised.
            let mut state = VisualCompositor::new(config.output_dimensions());
            drop(prepare(
                &config,
                &StreamingEncoder::builder(config.streaming_config()),
                true,
                &mut state,
                &mut Negotiation::default(),
            )?);
            let mut session = DirectRecordingSession::create(config)?;
            session.start()?;
            std::thread::sleep(Duration::from_millis(600));
            session.pause()?;
            std::thread::sleep(Duration::from_millis(100));
            session.resume()?;
            std::thread::sleep(Duration::from_millis(600));
            let report = session.stop()?;
            assert_eq!(report.selected_pipeline, "d3d11", "{report:?}");
            assert_eq!(report.capture_backend, backend.as_str(), "{report:?}");
            assert!(report.used_hardware_video_encoder, "{report:?}");
            let mut media = ffmpeg_next::format::input(&path).map_err(gpu_error)?;
            let stream = media
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .ok_or_else(|| gpu_error("missing video"))?;
            let mut decoder =
                ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                    .map_err(gpu_error)?
                    .decoder()
                    .video()
                    .map_err(gpu_error)?;
            let mut decoded = 0;
            for (_, packet) in media.packets() {
                decoder.send_packet(&packet).map_err(gpu_error)?;
                while decoder
                    .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                    .is_ok()
                {
                    decoded += 1;
                }
            }
            decoder.send_eof().map_err(gpu_error)?;
            while decoder
                .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                .is_ok()
            {
                decoded += 1;
            }
            assert!(decoded > 0);
        }
        Ok(())
    }

    #[test]
    #[ignore = "requires an interactive desktop, audio endpoint and hardware H.264 encoder"]
    fn hardware_failure_finishes_one_playable_mp4_with_audio() -> Result<()> {
        use ffmpeg_next::Rescale;
        use snow_recording_export::streaming::GpuFailureStage;
        for stage in [
            GpuFailureStage::Capture,
            GpuFailureStage::CaptureDisconnected,
            GpuFailureStage::Composition,
            GpuFailureStage::Submission,
            GpuFailureStage::Drain,
            GpuFailureStage::Stop,
        ] {
            for backend in [
                CaptureBackendKind::DxgiDuplication,
                CaptureBackendKind::WindowsGraphicsCapture,
            ] {
                eprintln!("RECOVERY CASE: {stage:?}, {backend:?}");
                let directory = tempfile::tempdir()?;
                let path = directory.path().join("recovered.mp4");
                let mut config = config(path.clone(), backend);
                config.enable_system_audio = true;
                let mut session = DirectRecordingSession::create(config)?;
                session.start()?;
                std::thread::sleep(Duration::from_millis(500));
                if matches!(stage, GpuFailureStage::CaptureDisconnected) {
                    session.disconnect_gpu_capture_for_diagnostics()?;
                } else {
                    session.inject_gpu_failure_at(stage)?;
                }
                std::thread::sleep(Duration::from_millis(700));
                let report = session.stop()?;
                assert_eq!(report.recovery_count, 1, "{report:?}");
                assert_eq!(report.video_encoder, "libx264");
                assert_eq!(report.selected_pipeline, "d3d11_to_software");
                let mut media = ffmpeg_next::format::input(&path).map_err(gpu_error)?;
                assert_eq!(media.nb_streams(), 2);
                let stream = media
                    .streams()
                    .best(ffmpeg_next::media::Type::Video)
                    .ok_or_else(|| gpu_error("missing video"))?;
                let index = stream.index();
                let base = stream.time_base();
                let mut decoder =
                    ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                        .map_err(gpu_error)?
                        .decoder()
                        .video()
                        .map_err(gpu_error)?;
                let mut pts = Vec::new();
                let mut audio_pts = Vec::new();
                let mut endpoint = 0;
                let mut audio_endpoint = 0;
                let mut decoded = 0;
                for (stream, packet) in media.packets() {
                    if stream.index() == index {
                        pts.push(packet.pts().unwrap());
                        endpoint =
                            (packet.pts().unwrap() + packet.duration()).rescale(base, (1, 1000));
                        decoder.send_packet(&packet).map_err(gpu_error)?;
                        while decoder
                            .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                            .is_ok()
                        {
                            decoded += 1;
                        }
                    } else {
                        audio_pts.push(packet.pts().unwrap());
                        audio_endpoint = (packet.pts().unwrap() + packet.duration())
                            .rescale(stream.time_base(), (1, 1000));
                    }
                }
                decoder.send_eof().map_err(gpu_error)?;
                while decoder
                    .receive_frame(&mut ffmpeg_next::frame::Video::empty())
                    .is_ok()
                {
                    decoded += 1;
                }
                assert!(decoded > 0);
                assert!(pts.windows(2).all(|pair| pair[1] > pair[0]));
                assert!(audio_pts.len() > 40);
                assert!(audio_pts.windows(2).all(|pair| pair[1] - pair[0] == 1024));
                assert!((1100..1600).contains(&endpoint), "endpoint {endpoint}");
                assert!(
                    (audio_endpoint - endpoint).abs() <= 22,
                    "video endpoint {endpoint}, audio endpoint {audio_endpoint}"
                );
            }
        }
        Ok(())
    }
}
