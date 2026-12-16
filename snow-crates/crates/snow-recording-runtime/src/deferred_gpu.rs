//! Clean GPU source pixels, with the same fit, area filtering and edge padding
//! as the CPU canvas. Cursor and effect observations remain separate assets.
use super::*;
use crate::gpu::{Nv12Writer, RgbCanvas, shader::Graphics};
use crate::gpu_startup::{Negotiation, ProbePurpose, prepare_capture, probe_encoder};
use snow_capture::gpu::{GpuCaptureStream, GpuCapturedFrame};
use snow_d3d11::{SharedDevice, Texture};
use snow_recording_export::gpu::{GpuEncoderFrame, GpuInputConfig};
pub(super) fn prepare(
    config: &DirectRecordingConfig,
    follow: Option<snow_media::follow_mouse::FollowViewport>,
    settings: &StreamingEncoderConfig,
    logical: (u32, u32),
    coded: (u32, u32),
    diagnostics: &mut Negotiation,
) -> Result<Option<(GpuCaptureStream, CleanGpuCanvas, StreamingEncoder)>> {
    #[cfg(feature = "bench-pipeline-timing")]
    if std::env::var_os("SNOW_BENCH_SOURCE_TRACE").is_some() {
        return Ok(None);
    }
    // This capture API cannot apply explicit exclusion lists. Keep those
    // requests on the capture path that already implements their semantics.
    if !config.excluded_windows.is_empty() || !config.excluded_processes.is_empty() {
        return Ok(None);
    }
    let Some((capture, observation)) =
        prepare_capture(config, config.show_cursor, follow, diagnostics)?
    else {
        return Ok(None);
    };
    let device = capture.device().clone();
    diagnostics.stage = Some("compositor_startup".into());
    let mut canvas = CleanGpuCanvas::new(device.clone(), logical, coded)?;
    probe_encoder(
        settings.clone(),
        ProbePurpose::RecordingSource,
        device.clone(),
        diagnostics,
        |_, output| canvas.compose(&observation, output),
    )?;
    diagnostics.stage = Some("encoder_startup".into());
    let encoder = StreamingEncoder::builder(settings.clone())
        .recording_source()
        .recoverable()
        .gpu_input(GpuInputConfig { device })
        .create()?;
    diagnostics.stage = None;
    Ok(Some((capture, canvas, encoder)))
}

pub(super) fn recover(
    reason: &str,
    config: &DirectRecordingConfig,
    follow: Option<snow_media::follow_mouse::FollowViewport>,
    encoder: &mut StreamingEncoder,
    capture: &mut crate::direct::capture::DirectCapture,
    canvas: &mut Option<CleanGpuCanvas>,
    paused: bool,
) -> Result<()> {
    capture.stop();
    encoder.recover_to_software(reason)?;
    canvas.take();
    *capture = crate::direct::capture::DirectCapture::cpu(config, config.show_cursor, follow)?;
    if paused {
        capture.pause();
    }
    Ok(())
}

pub(super) struct CleanGpuCanvas {
    logical: (u32, u32),
    canvas: RgbCanvas,
    writer: Nv12Writer,
    // The canvas and writer own native views and shaders.
    device: SharedDevice,
}

impl CleanGpuCanvas {
    fn new(device: SharedDevice, logical: (u32, u32), coded: (u32, u32)) -> Result<Self> {
        Ok(Self {
            canvas: RgbCanvas::new(device.clone(), logical, coded),
            writer: Nv12Writer::new(Graphics::new(&device)?)?,
            logical,
            device,
        })
    }

    pub(super) fn compose(
        &mut self,
        frame: &GpuCapturedFrame,
        output: &GpuEncoderFrame,
    ) -> Result<()> {
        let device = self.device.clone();
        let _lock = device.lock();
        let rgb = self.compose_rgb(frame)?;
        self.writer.convert(&rgb, output)
    }

    fn compose_rgb(&mut self, frame: &GpuCapturedFrame) -> Result<Texture> {
        let fitted = fitted_rect(frame.dimensions(), self.logical)?;
        self.canvas
            .resolve(&frame.layers, frame.dimensions(), fitted, None)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gpu::gpu_error as error;
    use crate::gpu::test_support::{rgba_pixels, warp_device};
    use snow_d3d11::{Rect, VideoLayer};
    use windows::Win32::Graphics::Direct3D11::*;
    use windows::Win32::Graphics::Dxgi::Common::*;

    #[test]
    fn warp_clean_source_matches_cpu_fit_filter_padding_rotation_and_reuse() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        for logical in [(64u32, 48u32), (63, 47), (64, 63)] {
            let coded = (logical.0.div_ceil(2) * 2, logical.1.div_ceil(2) * 2);
            let mut gpu = CleanGpuCanvas::new(device.clone(), logical, coded)?;
            let mut cpu = CleanCanvas::new(logical, coded);
            for native in [(64u32, 48u32), (126, 94), (77, 53), (19, 9), (9, 29)] {
                let rgba: Vec<_> = (0..native.1)
                    .flat_map(|y| {
                        (0..native.0).flat_map(move |x| {
                            [
                                (x * 17 + y * 31) as u8,
                                (x * 3 + y * 7) as u8,
                                if x.is_multiple_of(2) { 0 } else { 255 },
                                255,
                            ]
                        })
                    })
                    .collect();
                let mut bgra = rgba.clone();
                for pixel in bgra.chunks_exact_mut(4) {
                    pixel.swap(0, 2);
                }
                let texture = device
                    .texture(
                        native.0,
                        native.1,
                        DXGI_FORMAT_B8G8R8A8_UNORM,
                        (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
                    )
                    .map_err(error)?;
                unsafe {
                    device.context().UpdateSubresource(
                        texture.raw(),
                        0,
                        None,
                        bgra.as_ptr().cast(),
                        native.0 * 4,
                        0,
                    );
                }
                for rotation in 0..4 {
                    let size = if rotation % 2 == 0 {
                        native
                    } else {
                        (native.1, native.0)
                    };
                    let mut oriented = Vec::new();
                    for y in 0..size.1 {
                        for x in 0..size.0 {
                            let (sx, sy) = match rotation {
                                0 => (x, y),
                                1 => (y, native.1 - 1 - x),
                                2 => (native.0 - 1 - x, native.1 - 1 - y),
                                _ => (native.0 - 1 - y, x),
                            };
                            let offset = (sy * native.0 + sx) as usize * 4;
                            oriented.extend_from_slice(&rgba[offset..offset + 4]);
                        }
                    }
                    let frame =
                        snow_capture::frame::Frame::from_rgba8(size.0, size.1, oriented)?.into();
                    cpu.pixels = cpu.compose(&frame)?;
                    let frame = GpuCapturedFrame::from_layers(
                        vec![VideoLayer {
                            texture: texture.clone(),
                            source: Rect::full(native),
                            destination: Rect::full(size),
                            rotation,
                            alpha: false,
                        }],
                        size,
                        Default::default(),
                    )?;
                    let output = gpu.compose_rgb(&frame)?;
                    if native == logical && logical == coded && rotation == 0 {
                        assert_eq!(
                            output.raw(),
                            texture.raw(),
                            "native even sources need no RGB copy"
                        );
                    }
                    let actual = rgba_pixels(&device, &output)?;
                    for (index, (actual, expected)) in
                        actual.iter().zip(cpu.pixels.iter()).enumerate()
                    {
                        assert!(
                            actual.abs_diff(*expected) <= 1,
                            "{native:?}, {logical:?}, rotation {rotation}, byte {index}: {actual} != {expected}"
                        );
                    }
                }
            }
        }
        Ok(())
    }

    #[test]
    fn warp_clean_source_crops_layers_and_clears_desktop_gaps() -> Result<()> {
        let device = warp_device()?;
        let _lock = device.lock();
        let native = (80, 60);
        let pixels: Vec<_> = (0..native.1)
            .flat_map(|y| {
                (0..native.0)
                    .flat_map(move |x| [(x * 17) as u8, (y * 13) as u8, (x + y) as u8, 255])
            })
            .collect();
        let texture = device
            .texture(
                native.0,
                native.1,
                DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D11_BIND_SHADER_RESOURCE.0 as u32,
            )
            .map_err(error)?;
        unsafe {
            device.context().UpdateSubresource(
                texture.raw(),
                0,
                None,
                pixels.as_ptr().cast(),
                native.0 * 4,
                0,
            );
        }
        let source_size = (61u32, 43u32);
        for logical in [source_size, (37, 29), (80, 60)] {
            let coded = (logical.0.div_ceil(2) * 2, logical.1.div_ceil(2) * 2);
            let mut gpu = CleanGpuCanvas::new(device.clone(), logical, coded)?;
            let mut cpu = CleanCanvas::new(logical, coded);
            // Full crop, then two separated monitors, then a different gap.
            // Reuse the same compositor to expose stale desktop pixels.
            for rectangles in [
                vec![(7, 9, 0, 0, 61, 43)],
                vec![(3, 5, 0, 0, 23, 43), (40, 11, 31, 7, 30, 31)],
                vec![(11, 13, 19, 3, 29, 37)],
            ] {
                let mut expected = vec![0; source_size.0 as usize * source_size.1 as usize * 4];
                for pixel in expected.chunks_exact_mut(4) {
                    pixel[3] = 255;
                }
                let mut layers = Vec::new();
                for (sx, sy, dx, dy, width, height) in rectangles {
                    for y in 0..height {
                        let from = ((sy + y) * native.0 + sx) as usize * 4;
                        let to = ((dy + y) * source_size.0 + dx) as usize * 4;
                        let bytes = width as usize * 4;
                        expected[to..to + bytes].copy_from_slice(&pixels[from..from + bytes]);
                    }
                    layers.push(VideoLayer {
                        texture: texture.clone(),
                        source: Rect {
                            x: sx as i32,
                            y: sy as i32,
                            width,
                            height,
                        },
                        destination: Rect {
                            x: dx as i32,
                            y: dy as i32,
                            width,
                            height,
                        },
                        rotation: 0,
                        alpha: false,
                    });
                }
                let cpu_frame =
                    snow_capture::frame::Frame::from_rgba8(source_size.0, source_size.1, expected)?
                        .into();
                cpu.pixels = cpu.compose(&cpu_frame)?;
                let frame = GpuCapturedFrame::from_layers(layers, source_size, Default::default())?;
                let output = gpu.compose_rgb(&frame)?;
                let actual = rgba_pixels(&device, &output)?;
                assert_eq!(actual.len(), cpu.pixels.len());
                for (index, (actual, expected)) in actual.iter().zip(cpu.pixels.iter()).enumerate()
                {
                    assert!(
                        actual.abs_diff(*expected) <= 1,
                        "{logical:?}, byte {index}: {actual} != {expected}"
                    );
                }
            }
        }
        Ok(())
    }
}
