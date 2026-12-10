//! Placement of a captured image and its desktop-relative effects within a fixed video frame.
use crate::error::{Result, ScreenRecorderError};
use snow_media::geometry::{PixelRect, PixelSize, aspect_fit};
use snow_recording_effects::surface::Surface;

pub(crate) fn fitted_rect(source: (u32, u32), canvas: (u32, u32)) -> Result<PixelRect> {
    let size = |(width, height)| PixelSize { width, height };
    aspect_fit(size(source), size(canvas))
        .map_err(|e| ScreenRecorderError::InvalidConfig(e.to_string()))
}

/// A local surface for pointer effects. Webcam and keyboard use the containing canvas.
pub(super) struct ContentSurface<'a, S> {
    pub surface: &'a mut S,
    pub rect: PixelRect,
}
impl<S: Surface> Surface for ContentSurface<'_, S> {
    const OPAQUE: bool = S::OPAQUE;
    fn size(&self) -> (u32, u32) {
        self.rect.dimensions()
    }
    fn span(&mut self, x: u32, y: u32, width: u32, visit: impl FnMut(&mut [u8], usize)) {
        self.surface
            .span(self.rect.x + x, self.rect.y + y, width, visit);
    }
    fn blend_index(&mut self, index: usize, color: [u8; 4]) {
        let stride = self.surface.size().0 as usize;
        let offset = self.rect.y as usize * stride + self.rect.x as usize;
        let width = self.rect.width as usize;
        let index = if width == stride {
            index
        } else {
            index / width * stride + index % width
        };
        self.surface.blend_index(offset + index, color);
    }
}

pub(super) fn copy_rgba(source: &[u8], output: &mut [u8], bgra: bool) {
    if bgra {
        for (src, dst) in source.chunks_exact(4).zip(output.chunks_exact_mut(4)) {
            dst.copy_from_slice(&[src[2], src[1], src[0], src[3]]);
        }
    } else {
        output.copy_from_slice(source);
    }
}

/// Copy a fitted raster and fully define the unused area, including on recycled buffers.
pub(super) fn place_rgba(
    source: &[u8],
    dest: PixelRect,
    output: &mut [u8],
    stride: usize,
    bgra: bool,
) {
    fn black(pixels: &mut [u8]) {
        for pixel in pixels.chunks_exact_mut(4) {
            pixel.copy_from_slice(&[0, 0, 0, 255]);
        }
    }
    let left = dest.x as usize * 4;
    let len = dest.width as usize * 4;
    let top = dest.y as usize * stride;
    let bottom = top + dest.height as usize * stride;
    black(&mut output[..top]);
    black(&mut output[bottom..]);
    for (src, row) in source
        .chunks_exact(len)
        .zip(output[top..bottom].chunks_exact_mut(stride))
    {
        black(&mut row[..left]);
        copy_rgba(src, &mut row[left..left + len], bgra);
        black(&mut row[left + len..]);
    }
}
