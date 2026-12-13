use crate::frame::{CapturePixelFormat, Frame};
use snow_cursor::{AttachedCursorSample, CursorCompositionMode, CursorShapeState};

pub(crate) fn composite(frame: &mut Frame, cursor: &AttachedCursorSample) -> bool {
    if !cursor.visible
        || cursor.x < 0
        || cursor.y < 0
        || cursor.x as u32 >= frame.width()
        || cursor.y as u32 >= frame.height()
    {
        return false;
    }

    composite_clipped(frame, cursor)
}

/// Retained patches and in-place captures use the same clipping and pixel arithmetic.
pub(crate) struct ClippedCursor<'a> {
    pub x: u32,
    pub y: u32,
    width: u32,
    height: u32,
    shape: &'a snow_cursor::CursorShape,
    source_x: usize,
    source_y: usize,
    stride: usize,
    bgra: bool,
    premultiplied: bool,
}

impl<'a> ClippedCursor<'a> {
    pub fn new(frame: &Frame, cursor: &'a AttachedCursorSample) -> Option<Self> {
        let CursorShapeState::Embedded(shape) = &cursor.shape else {
            return None;
        };
        let len = shape.width.checked_mul(shape.height)?.checked_mul(4)?;
        if !cursor.visible || shape.shape_rgba.len() != len as usize {
            return None;
        }
        let x = i64::from(cursor.x) - i64::from(shape.hotspot_x);
        let y = i64::from(cursor.y) - i64::from(shape.hotspot_y);
        let left = x.max(0);
        let top = y.max(0);
        let right = (x + i64::from(shape.width)).min(i64::from(frame.width()));
        let bottom = (y + i64::from(shape.height)).min(i64::from(frame.height()));
        if left >= right || top >= bottom {
            return None;
        }
        Some(Self {
            x: left as u32,
            y: top as u32,
            width: (right - left) as u32,
            height: (bottom - top) as u32,
            shape,
            source_x: (left - x) as usize,
            source_y: (top - y) as usize,
            stride: frame.width() as usize * 4,
            bgra: frame.pixel_format() == CapturePixelFormat::Bgra8,
            // Windows window frames retain straight alpha.
            premultiplied: frame.metadata().backend_kind()
                == crate::backend::CaptureBackendKind::ScreenCaptureKit,
        })
    }

    fn offset(&self) -> usize {
        self.y as usize * self.stride + self.x as usize * 4
    }

    /// Copy only the intersecting rows. Pixels in cursor holes keep their original bytes.
    pub fn patch(&self, frame: &Frame) -> Option<Frame> {
        let row_bytes = self.width as usize * 4;
        let mut pixels =
            snow_memory::RasterBuffer::try_zeroed(row_bytes * self.height as usize).ok()?;
        let source = &frame.as_bytes()[self.offset()..];
        for (dst, src) in pixels
            .chunks_exact_mut(row_bytes)
            .zip(source.chunks(self.stride))
        {
            dst.copy_from_slice(&src[..row_bytes]);
        }
        self.draw(&mut pixels, row_bytes);
        Frame::from_buffer(self.width, self.height, frame.pixel_format(), pixels).ok()
    }

    /// The destination starts at the clipped top left, either in the original
    /// framebuffer or in a tightly packed replacement patch.
    fn draw(&self, destination: &mut [u8], stride: usize) -> bool {
        let mut changed = false;
        for row in 0..self.height as usize {
            let start = ((self.source_y + row) * self.shape.width as usize + self.source_x) * 4;
            let src = &self.shape.shape_rgba[start..start + self.width as usize * 4];
            let dst = &mut destination[row * stride..row * stride + src.len()];
            for (base, pixel) in dst.chunks_exact_mut(4).zip(src.chunks_exact(4)) {
                let mut rgba = [pixel[0], pixel[1], pixel[2], pixel[3]];
                if self.bgra {
                    rgba.swap(0, 2);
                }
                changed |= self.composite_pixel(base, rgba);
            }
        }
        changed
    }

    fn composite_pixel(&self, base: &mut [u8], mut pixel: [u8; 4]) -> bool {
        // Masked cursors encode the AND bit in alpha.
        if self.shape.composition_mode == CursorCompositionMode::MaskedColor {
            match pixel[3] {
                0 => pixel[3] = 255, // AND clear, copy the cursor color
                255 if pixel[..3] == [0; 3] => return false,
                255 => {
                    for i in 0..3 {
                        pixel[i] ^= base[i];
                    }
                }
                _ => {}
            }
        }
        let alpha = pixel[3];
        if alpha == 0 {
            return false;
        }
        if alpha == 255 {
            base.copy_from_slice(&pixel);
            return true;
        }

        // Blend once in premultiplied space and preserve the frame's alpha convention.
        let inverse = 255 - alpha;
        let out_alpha = alpha + multiply(base[3], inverse);
        for i in 0..3 {
            let background = if self.premultiplied {
                base[i]
            } else {
                multiply(base[i], base[3])
            };
            let value = multiply(pixel[i], alpha) + multiply(background, inverse);
            base[i] = if self.premultiplied || out_alpha == 255 {
                value
            } else {
                ((u16::from(value) * 255 + u16::from(out_alpha) / 2) / u16::from(out_alpha)) as u8
            };
        }
        base[3] = out_alpha;
        true
    }
}

fn multiply(channel: u8, alpha: u8) -> u8 {
    ((u16::from(channel) * u16::from(alpha) + 127) / 255) as u8
}

pub(crate) fn composite_clipped(frame: &mut Frame, cursor: &AttachedCursorSample) -> bool {
    let Some(clipped) = ClippedCursor::new(frame, cursor) else {
        return false;
    };
    clipped.draw(
        &mut frame.as_mut_bytes()[clipped.offset()..],
        clipped.stride,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_cursor::{CursorShape, CursorShapeId, CursorShapeState};

    fn frame_with_cursor(
        width: u32,
        height: u32,
        pixels: Vec<u8>,
        format: CapturePixelFormat,
        cursor: AttachedCursorSample,
    ) -> Frame {
        let mut frame = match format {
            CapturePixelFormat::Rgba8 => Frame::from_rgba8(width, height, pixels).unwrap(),
            CapturePixelFormat::Bgra8 => Frame::from_bgra8(width, height, pixels).unwrap(),
        };
        frame.metadata.cursor = Some(cursor);
        frame
    }

    fn cursor(
        x: i32,
        y: i32,
        visible: bool,
        hotspot: (u32, u32),
        dimensions: (u32, u32),
        mode: CursorCompositionMode,
        rgba: Vec<u8>,
    ) -> AttachedCursorSample {
        AttachedCursorSample {
            x,
            y,
            visible,
            shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                hotspot.0,
                hotspot.1,
                dimensions.0,
                dimensions.1,
                mode,
                rgba,
            )),
        }
    }

    #[test]
    fn composites_alpha_cursor_into_rgba_frame() {
        let cursor = cursor(
            0,
            0,
            true,
            (0, 0),
            (2, 1),
            CursorCompositionMode::AlphaBlend,
            vec![200, 100, 50, 255, 100, 50, 0, 128],
        );
        let mut frame = frame_with_cursor(
            3,
            1,
            vec![20, 40, 60, 255, 20, 40, 60, 255, 7, 8, 9, 255],
            CapturePixelFormat::Rgba8,
            cursor,
        );

        assert!(frame.composite_attached_cursor());
        assert_eq!(
            frame.as_bytes(),
            &[200, 100, 50, 255, 60, 45, 30, 255, 7, 8, 9, 255]
        );
    }

    #[test]
    fn alpha_blends_rgba_cursor_channels_into_bgra_frame() {
        let cursor = cursor(
            0,
            0,
            true,
            (0, 0),
            (1, 1),
            CursorCompositionMode::AlphaBlend,
            vec![100, 50, 0, 128],
        );
        let mut frame = frame_with_cursor(
            1,
            1,
            vec![60, 40, 20, 255],
            CapturePixelFormat::Bgra8,
            cursor,
        );

        assert!(frame.composite_attached_cursor());
        assert_eq!(frame.as_bytes(), &[30, 45, 60, 255]);
    }

    #[test]
    fn applies_masked_copy_noop_xor_and_blend() {
        let cursor = cursor(
            0,
            0,
            true,
            (0, 0),
            (4, 1),
            CursorCompositionMode::MaskedColor,
            vec![
                1, 2, 3, 0, 0, 0, 0, 255, 0x0f, 0xf0, 0x55, 255, 100, 50, 0, 128,
            ],
        );
        let mut frame = frame_with_cursor(
            4,
            1,
            vec![
                10, 20, 30, 7, 40, 50, 60, 8, 0xf0, 0x0f, 0xaa, 9, 20, 40, 60, 10,
            ],
            CapturePixelFormat::Rgba8,
            cursor,
        );

        assert!(frame.composite_attached_cursor());
        assert_eq!(
            frame.as_bytes(),
            &[
                1, 2, 3, 255, 40, 50, 60, 8, 0xff, 0xff, 0xff, 255, 96, 50, 2, 133,
            ]
        );
    }

    #[test]
    fn applies_hotspot_offset_and_clips_shape_at_frame_edge() {
        let cursor = cursor(
            0,
            0,
            true,
            (1, 1),
            (2, 2),
            CursorCompositionMode::AlphaBlend,
            vec![1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255],
        );
        let original = vec![20; 3 * 2 * 4];
        let mut frame =
            frame_with_cursor(3, 2, original.clone(), CapturePixelFormat::Rgba8, cursor);

        assert!(frame.composite_attached_cursor());
        assert_eq!(&frame.as_bytes()[0..4], &[10, 11, 12, 255]);
        assert_eq!(&frame.as_bytes()[4..], &original[4..]);
    }

    #[test]
    fn ignores_hidden_outside_missing_cached_and_invalid_cursor_shapes() {
        let valid = cursor(
            0,
            0,
            true,
            (0, 0),
            (1, 1),
            CursorCompositionMode::AlphaBlend,
            vec![255, 255, 255, 255],
        );
        let mut samples = vec![
            AttachedCursorSample {
                visible: false,
                ..valid.clone()
            },
            AttachedCursorSample {
                x: 2,
                ..valid.clone()
            },
            AttachedCursorSample {
                y: -1,
                ..valid.clone()
            },
            AttachedCursorSample {
                shape: CursorShapeState::Unavailable,
                ..valid.clone()
            },
            AttachedCursorSample {
                shape: CursorShapeState::Cached(CursorShapeId::from_raw(7)),
                ..valid.clone()
            },
        ];
        let mut invalid = valid;
        invalid.shape = CursorShapeState::Embedded(CursorShape {
            shape_id: CursorShapeId::from_raw(8),
            hotspot_x: 0,
            hotspot_y: 0,
            width: 1,
            height: 1,
            composition_mode: CursorCompositionMode::AlphaBlend,
            shape_rgba: vec![1, 2, 3].into(),
        });
        samples.push(invalid);

        for sample in samples {
            let original = vec![10, 20, 30, 40];
            let mut frame =
                frame_with_cursor(1, 1, original.clone(), CapturePixelFormat::Rgba8, sample);
            assert!(!frame.composite_attached_cursor());
            assert_eq!(frame.as_bytes(), original);
        }

        let mut frame = Frame::from_rgba8(1, 1, vec![10, 20, 30, 40]).unwrap();
        assert!(!frame.composite_attached_cursor());
        assert_eq!(frame.as_bytes(), &[10, 20, 30, 40]);
    }

    #[test]
    fn transparent_alpha_cursor_is_a_noop() {
        let cursor = cursor(
            0,
            0,
            true,
            (0, 0),
            (1, 1),
            CursorCompositionMode::AlphaBlend,
            vec![255, 255, 255, 0],
        );
        let original = vec![10, 20, 30, 40];
        let mut frame =
            frame_with_cursor(1, 1, original.clone(), CapturePixelFormat::Rgba8, cursor);

        assert!(!frame.composite_attached_cursor());
        assert_eq!(frame.as_bytes(), original);
    }
}
