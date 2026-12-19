//! Final SDR conversion. VideoToolbox can decimate BGRA chroma to the upper-left
//! pixel of each block, losing entire odd-column strokes and tinting fine patterns.
use super::{MetalResources, OutputPool, metal_resources, metal_texture};
use crate::{MacError, MacResult};
use objc2::rc::Retained;
use objc2::runtime::ProtocolObject;
use objc2_core_video::*;
use objc2_foundation::{NSString, ns_string};
use objc2_metal::{
    MTLBlitCommandEncoder, MTLCommandBuffer, MTLCommandBufferStatus, MTLCommandEncoder,
    MTLCommandQueue, MTLComputeCommandEncoder, MTLComputePipelineState, MTLDevice, MTLLibrary,
    MTLPixelFormat, MTLSize,
};
use snow_media::{ColorDescription, PixelFormat, geometry::PixelSize, macos::PixelBuffer};

pub struct Nv12Writer {
    source: PixelSize,
    coded: PixelSize,
    pool: OutputPool,
    metal: MetalResources,
    pipeline: Retained<ProtocolObject<dyn MTLComputePipelineState>>,
}

// SAFETY: The pool, device, pipeline and command queue support worker threads.
// Each conversion exclusively borrows the writer and finishes before returning.
unsafe impl Send for Nv12Writer {}

impl Nv12Writer {
    /// One pending picture, in-flight VideoToolbox inputs and room to convert
    /// the next frame during short encoder stalls at high capture rates.
    pub const MAX_LEASES: u32 = 5;

    /// Convert a logical BGRA canvas into an even NV12 picture. The kernel
    /// extends the right and bottom edges before filtering chroma.
    pub fn new(source: PixelSize, coded: PixelSize) -> MacResult<Self> {
        source
            .byte_len(4)
            .map_err(|e| MacError::InvalidConfig(e.to_string()))?;
        coded
            .byte_len(4)
            .map_err(|e| MacError::InvalidConfig(e.to_string()))?;
        if !coded.width.is_multiple_of(2)
            || !coded.height.is_multiple_of(2)
            || coded.width < source.width
            || coded.height < source.height
        {
            return Err(MacError::InvalidConfig(
                "NV12 requires an even picture covering the source".into(),
            ));
        }
        objc2::rc::autoreleasepool(|_| {
            let device = objc2_metal::MTLCreateSystemDefaultDevice()
                .ok_or_else(|| MacError::Unsupported("Metal device unavailable".into()))?;
            let metal = metal_resources(&device)
                .ok_or_else(|| MacError::Unsupported("Metal texture cache unavailable".into()))?;
            let library = device
                .newLibraryWithSource_options_error(
                    &NSString::from_str(include_str!("nv12.metal")),
                    None,
                )
                .map_err(|e| MacError::from_native(&e))?;
            let function = library
                .newFunctionWithName(ns_string!("to_nv12"))
                .ok_or_else(|| MacError::Unsupported("Missing NV12 kernel".into()))?;
            let pipeline = device
                .newComputePipelineStateWithFunction_error(&function)
                .map_err(|e| MacError::from_native(&e))?;
            let pool = OutputPool::new(
                coded,
                kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                Self::MAX_LEASES,
            )?;
            Ok(Self {
                source,
                coded,
                pool,
                metal,
                pipeline,
            })
        })
    }

    pub fn convert(&mut self, image: &PixelBuffer) -> MacResult<PixelBuffer> {
        if image.size() != self.source
            || image.format() != PixelFormat::Bgra8
            || image.color() != ColorDescription::SRGB
        {
            return Err(MacError::InvalidConfig(
                "NV12 conversion requires matching sRGB BGRA".into(),
            ));
        }
        objc2::rc::autoreleasepool(|_| {
            let output = self.pool.allocate()?;
            let w = self.coded.width as usize;
            let h = self.coded.height as usize;
            let cache = &self.metal.cache;
            // SAFETY: All three CoreVideo leases and their texture views stay alive
            // until the command completes. Only the newly allocated output is written.
            unsafe {
                let rgb = metal_texture(
                    cache,
                    image.native_buffer(),
                    MTLPixelFormat::BGRA8Unorm,
                    0,
                    self.source.width as usize,
                    self.source.height as usize,
                )?;
                let y = metal_texture(cache, &output, MTLPixelFormat::R8Unorm, 0, w, h)?;
                let uv = metal_texture(cache, &output, MTLPixelFormat::RG8Unorm, 1, w / 2, h / 2)?;
                let texture = |view: &CVMetalTexture| {
                    CVMetalTextureGetTexture(view)
                        .ok_or_else(|| MacError::Unsupported("Missing Metal plane texture".into()))
                };
                let textures = [texture(&rgb)?, texture(&y)?, texture(&uv)?];
                let command = self.metal.queue.commandBuffer().ok_or_else(|| {
                    MacError::Unsupported("Metal command buffer unavailable".into())
                })?;
                let encoder = command.computeCommandEncoder().ok_or_else(|| {
                    MacError::Unsupported("Metal compute encoder unavailable".into())
                })?;
                encoder.setComputePipelineState(&self.pipeline);
                for (index, texture) in textures.iter().enumerate() {
                    encoder.setTexture_atIndex(Some(texture), index);
                }
                encoder.dispatchThreadgroups_threadsPerThreadgroup(
                    MTLSize {
                        width: (w / 2).div_ceil(16),
                        height: (h / 2).div_ceil(8),
                        depth: 1,
                    },
                    MTLSize {
                        width: 16,
                        height: 8,
                        depth: 1,
                    },
                );
                encoder.endEncoding();
                if !self.metal.queue.device().hasUnifiedMemory() {
                    let blit = command.blitCommandEncoder().ok_or_else(|| {
                        MacError::Unsupported("Metal blit encoder unavailable".into())
                    })?;
                    for plane in &textures[1..] {
                        blit.synchronizeTexture_slice_level(plane, 0, 0);
                    }
                    blit.endEncoding();
                }
                command.commit();
                command.waitUntilCompleted();
                if command.status() != MTLCommandBufferStatus::Completed {
                    return Err(MacError::Unsupported("Metal NV12 conversion failed".into()));
                }
            }
            // Release texture-cache references before publishing a bounded pool lease.
            self.metal.cache.flush(0);
            unsafe {
                for (key, value) in snow_media::macos::srgb_nv12_attachments() {
                    output.set_attachment(key, value.as_ref(), CVAttachmentMode::ShouldPropagate);
                }
                PixelBuffer::from_retained(output, ColorDescription::SRGB_VIDEO)
                    .map_err(|e| MacError::Unsupported(e.to_string()))
            }
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::compositor::{Compositor, RgbaOverlay};

    #[test]
    fn nv12_matches_left_sited_bt709_at_visible_edges_and_recycles_only_free_leases() {
        // Non-aligned rows and a partial thread group on each axis.
        let size = PixelSize::new(30, 6).unwrap();
        let mut producer = Compositor::new(size, PixelFormat::Bgra8, 2).unwrap();
        let colors = [
            [255, 0, 0, 255],
            [0, 0, 255, 255],
            [0, 255, 0, 255],
            [255; 4],
            [0, 0, 0, 255],
        ];
        let mut pixels = Vec::new();
        for y in 0..6 {
            for x in 0..30 {
                let i = if x == 0 {
                    1
                } else if x < 20 {
                    x / 4
                } else if x < 28 {
                    (y % 2) * 2 + x % 2
                } else {
                    2
                };
                pixels.extend(colors[i]);
            }
        }
        let image = producer
            .compose_with_overlays(
                &[],
                &[RgbaOverlay {
                    x: 0,
                    y: 0,
                    width: 30,
                    height: 6,
                    stride: 120,
                    bytes: &pixels,
                }],
                true,
            )
            .unwrap();
        let mut writer = Nv12Writer::new(size, size).unwrap();
        let frame = writer.convert(&image).unwrap();
        assert!(frame.is_srgb_nv12());
        assert_eq!(frame.format(), PixelFormat::Nv12);
        assert_eq!(frame.color(), ColorDescription::SRGB_VIDEO);
        assert_eq!(frame.size(), size);
        assert!(writer.convert(&frame).is_err());
        let black = producer.compose(&[], true).unwrap();
        let mut held: Vec<_> = (1..Nv12Writer::MAX_LEASES)
            .map(|_| writer.convert(&black).unwrap())
            .collect();
        assert!(matches!(writer.convert(&black), Err(MacError::Timeout)));
        held.pop();
        for _ in 0..8 {
            let reused = writer.convert(&black).unwrap().to_cpu().unwrap();
            assert!(reused.plane_bytes(0).unwrap().iter().all(|&y| y == 16));
            assert!(reused.plane_bytes(1).unwrap().iter().all(|&uv| uv == 128));
        }
        drop(writer);
        let cpu = frame.to_cpu().unwrap();
        let y = cpu.plane_bytes(0).unwrap();
        let uv = cpu.plane_bytes(1).unwrap();
        for (row, rows) in pixels.chunks_exact(240).enumerate() {
            let (a, b) = rows.split_at(120);
            for x in (0..30).step_by(2) {
                let pair = row * cpu.planes[1].stride + x;
                let expected = snow_media::color::left_sited_chroma([a, b], x);
                for c in 0..2 {
                    assert!((f32::from(uv[pair + c]) - expected[c]).abs() <= 1.0);
                }
            }
        }
        for row in 0..6 {
            for (x, expected) in [
                (0, [32, 206, 148]),
                (2, [63, 102, 240]),
                (4, [32, 206, 148]),
                (6, [32, 240, 118]),
                (10, [173, 42, 26]),
                (14, [235, 128, 128]),
                (18, [16, 128, 128]),
            ] {
                let pair = row / 2 * cpu.planes[1].stride + x;
                let actual = [y[row * cpu.planes[0].stride + x], uv[pair], uv[pair + 1]];
                assert!(
                    actual
                        .into_iter()
                        .zip(expected)
                        .all(|(a, e)| a.abs_diff(e) <= 1),
                    "at {x},{row}: {actual:?}, expected {expected:?}"
                );
            }
            assert_eq!(y[row * cpu.planes[0].stride + 29], 173);
            let pair = row / 2 * cpu.planes[1].stride + 24;
            assert_eq!(&uv[pair..pair + 2], &[128, 128]);
        }
    }

    #[test]
    fn nv12_extends_logical_edges_before_chroma_filtering() {
        let coded = PixelSize::new(32, 16).unwrap();
        for (width, height) in [(31, 15), (31, 16), (32, 15), (11, 5)] {
            let size = PixelSize::new(width, height).unwrap();
            let image = |source: PixelSize| {
                let mut pixels = Vec::new();
                for y in 0..source.height {
                    for x in 0..source.width {
                        pixels.extend(if x >= width - 1 {
                            [255, 0, 0, 255]
                        } else if y >= height - 1 {
                            [0, 0, 255, 255]
                        } else {
                            [0, 255, 0, 255]
                        });
                    }
                }
                Compositor::new(source, PixelFormat::Bgra8, 2)
                    .unwrap()
                    .compose_with_overlays(
                        &[],
                        &[RgbaOverlay {
                            x: 0,
                            y: 0,
                            width: source.width,
                            height: source.height,
                            stride: source.width as usize * 4,
                            bytes: &pixels,
                        }],
                        true,
                    )
                    .unwrap()
            };
            let convert = |source| {
                Nv12Writer::new(source, coded)
                    .unwrap()
                    .convert(&image(source))
                    .unwrap()
                    .to_cpu()
                    .unwrap()
            };
            let actual = convert(size);
            let expected = convert(coded);
            for plane in 0..2 {
                assert_eq!(
                    actual.plane_bytes(plane).unwrap(),
                    expected.plane_bytes(plane).unwrap()
                );
            }
        }
    }

    #[test]
    fn nv12_rejects_odd_sizes_and_mismatched_sources() {
        for (w, h) in [(15, 16), (16, 15)] {
            assert!(matches!(
                Nv12Writer::new(PixelSize::new(8, 8).unwrap(), PixelSize::new(w, h).unwrap()),
                Err(MacError::InvalidConfig(_))
            ));
        }
        let size = PixelSize::new(16, 16).unwrap();
        assert!(Nv12Writer::new(PixelSize::new(17, 16).unwrap(), size).is_err());
        let mut writer = Nv12Writer::new(size, size).unwrap();
        let untagged = unsafe {
            PixelBuffer::from_retained(
                writer.pool.allocate().unwrap(),
                ColorDescription::SRGB_VIDEO,
            )
        }
        .unwrap();
        assert!(!untagged.is_srgb_nv12());
        // Matching primaries and transfer alone cannot guarantee chroma alignment.
        let centered = unsafe {
            let buffer = writer.pool.allocate().unwrap();
            for (key, value) in snow_media::macos::srgb_nv12_attachments() {
                buffer.set_attachment(key, value.as_ref(), CVAttachmentMode::ShouldPropagate);
            }
            buffer.set_attachment(
                kCVImageBufferChromaLocationTopFieldKey,
                kCVImageBufferChromaLocation_Center.as_ref(),
                CVAttachmentMode::ShouldPropagate,
            );
            PixelBuffer::from_retained(buffer, ColorDescription::SRGB_VIDEO).unwrap()
        };
        assert_eq!(centered.color(), ColorDescription::SRGB_VIDEO);
        assert!(!centered.is_srgb_nv12());
        let mut small =
            Compositor::new(PixelSize::new(14, 16).unwrap(), PixelFormat::Bgra8, 2).unwrap();
        assert!(matches!(
            writer.convert(&small.compose(&[], true).unwrap()),
            Err(MacError::InvalidConfig(_))
        ));
    }
}
