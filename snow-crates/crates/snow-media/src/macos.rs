//! Immutable CoreVideo leases. Native consumers borrow the buffer for the lease lifetime.
use crate::{
    ColorDescription, ColorPrimaries, ColorRange, CpuFrame, PixelFormat, PlaneLayout,
    TransferFunction,
    geometry::{PixelRect, PixelSize},
};
use objc2_core_foundation::{CFRetained, CFString};
use objc2_core_video::*;
use std::ptr::NonNull;
use std::sync::{Arc, Mutex};

#[derive(Debug, thiserror::Error)]
pub enum PixelBufferError {
    #[error("unsupported CoreVideo pixel format: {0:#x}")]
    Unsupported(u32),
    #[error("CoreVideo buffer lock failed: {0}")]
    Lock(i32),
    #[error("invalid CoreVideo buffer layout")]
    Layout,
    #[error("unsupported CoreVideo color attachment: {0}")]
    Color(String),
    #[error(transparent)]
    Conversion(#[from] crate::CpuFormatError),
}

struct Storage {
    buffer: CFRetained<CVPixelBuffer>,
    mapping: Mutex<()>,
}
// SAFETY: Ownership is retained, acquisition has completed, and callers promise
// no further writes. CPU access is serialized and only read-only locks are exposed.
unsafe impl Send for Storage {}
unsafe impl Sync for Storage {}

#[derive(Clone)]
pub struct PixelBuffer {
    storage: Arc<Storage>,
    size: PixelSize,
    format: PixelFormat,
    color: ColorDescription,
}

/// An exclusively owned CoreVideo buffer mapped for immutable packed access.
pub struct MappedPackedPixels {
    storage: Arc<Storage>,
    bytes: NonNull<u8>,
    len: usize,
}

// SAFETY: The retained buffer is locked read-only for the complete lifetime
// of this view, and no other lease can access the buffer through this owner.
unsafe impl Send for MappedPackedPixels {}
unsafe impl Sync for MappedPackedPixels {}

impl AsRef<[u8]> for MappedPackedPixels {
    fn as_ref(&self) -> &[u8] {
        // SAFETY: The byte layout was validated while acquiring the read lock.
        unsafe { std::slice::from_raw_parts(self.bytes.as_ptr(), self.len) }
    }
}

impl Drop for MappedPackedPixels {
    fn drop(&mut self) {
        unsafe {
            CVPixelBufferUnlockBaseAddress(&self.storage.buffer, CVPixelBufferLockFlags::ReadOnly);
        }
    }
}

/// CoreVideo signaling for video-range BT.709 with sRGB transfer and left-sited 4:2:0.
/// Matrix and chroma position are absent from the portable ColorDescription.
pub fn srgb_nv12_attachments() -> [(&'static CFString, &'static CFString); 5] {
    unsafe {
        [
            (
                kCVImageBufferColorPrimariesKey,
                kCVImageBufferColorPrimaries_ITU_R_709_2,
            ),
            (
                kCVImageBufferTransferFunctionKey,
                kCVImageBufferTransferFunction_sRGB,
            ),
            (
                kCVImageBufferYCbCrMatrixKey,
                kCVImageBufferYCbCrMatrix_ITU_R_709_2,
            ),
            (
                kCVImageBufferChromaLocationTopFieldKey,
                kCVImageBufferChromaLocation_Left,
            ),
            (
                kCVImageBufferChromaLocationBottomFieldKey,
                kCVImageBufferChromaLocation_Left,
            ),
        ]
    }
}

impl PixelBuffer {
    /// Verify the complete recording contract even when a producer supplied
    /// fallback primaries and transfer without attaching them to the surface.
    pub fn is_srgb_nv12(&self) -> bool {
        self.format == PixelFormat::Nv12
            && self.color == ColorDescription::SRGB_VIDEO
            && srgb_nv12_attachments()
                .into_iter()
                .all(|(key, expected)| unsafe {
                    self.storage
                        .buffer
                        .attachment(key, std::ptr::null_mut())
                        .and_then(|value| value.downcast::<CFString>().ok())
                        .is_some_and(|value| &*value == expected)
                })
    }

    pub fn size(&self) -> PixelSize {
        self.size
    }
    pub fn format(&self) -> PixelFormat {
        self.format
    }
    pub fn color(&self) -> ColorDescription {
        self.color
    }
    /// Explicit CPU readback with requested channel order; HDR remains float.
    pub fn to_cpu_format(&self, format: PixelFormat) -> Result<CpuFrame, PixelBufferError> {
        if self.format != format
            && !matches!(
                (self.format, format),
                (PixelFormat::Bgra8, PixelFormat::Rgba8) | (PixelFormat::Rgba8, PixelFormat::Bgra8)
            )
        {
            return Err(crate::CpuFormatError::Unsupported.into());
        }
        Ok(self.to_cpu()?.into_format(format)?)
    }
    /// # Safety
    /// The producer must have completed its writes. Neither the caller nor any
    /// native consumer may modify the buffer until every clone of this lease is dropped.
    #[allow(non_upper_case_globals)]
    pub unsafe fn from_retained(
        buffer: CFRetained<CVPixelBuffer>,
        mut color: ColorDescription,
    ) -> Result<Self, PixelBufferError> {
        let format = match CVPixelBufferGetPixelFormatType(&buffer) {
            kCVPixelFormatType_32BGRA => PixelFormat::Bgra8,
            kCVPixelFormatType_32RGBA => PixelFormat::Rgba8,
            kCVPixelFormatType_64RGBAHalf => PixelFormat::Rgba16Float,
            kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
            | kCVPixelFormatType_420YpCbCr8BiPlanarFullRange => PixelFormat::Nv12,
            kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
            | kCVPixelFormatType_420YpCbCr10BiPlanarFullRange => PixelFormat::P010,
            other => return Err(PixelBufferError::Unsupported(other)),
        };
        color = read_color(&buffer, color)?;
        let size = PixelSize::new(
            u32::try_from(CVPixelBufferGetWidth(&buffer)).map_err(|_| PixelBufferError::Layout)?,
            u32::try_from(CVPixelBufferGetHeight(&buffer)).map_err(|_| PixelBufferError::Layout)?,
        )
        .map_err(|_| PixelBufferError::Layout)?;
        Ok(Self {
            storage: Arc::new(Storage {
                buffer,
                mapping: Mutex::new(()),
            }),
            size,
            format,
            color,
        })
    }

    /// # Safety
    /// Do not mutate the buffer. Retain this lease until asynchronous native reads complete.
    pub unsafe fn native_buffer(&self) -> &CVPixelBuffer {
        &self.storage.buffer
    }

    /// Borrow packed BGRA in place when the buffer has no other leases or row padding.
    /// Return the original lease on unsupported layouts so callers can still copy it.
    pub fn try_into_mapped_bgra(mut self) -> Result<MappedPackedPixels, Self> {
        let Some(storage) = Arc::get_mut(&mut self.storage) else {
            return Err(self);
        };
        let buffer = &storage.buffer;
        let row_bytes = self.size.width as usize * 4;
        let Some(len) = self.size.byte_len(4).ok() else {
            return Err(self);
        };
        if self.format != PixelFormat::Bgra8
            || CVPixelBufferIsPlanar(buffer)
            || CVPixelBufferGetBytesPerRow(buffer) != row_bytes
            || unsafe { CVPixelBufferLockBaseAddress(buffer, CVPixelBufferLockFlags::ReadOnly) }
                != 0
        {
            return Err(self);
        }
        let bytes = NonNull::new(CVPixelBufferGetBaseAddress(buffer).cast::<u8>());
        if let Some(bytes) = bytes.filter(|bytes| bytes.as_ptr().cast::<u32>().is_aligned())
            && len <= isize::MAX as usize
        {
            return Ok(MappedPackedPixels {
                storage: self.storage,
                bytes,
                len,
            });
        }
        unsafe { CVPixelBufferUnlockBaseAddress(buffer, CVPixelBufferLockFlags::ReadOnly) };
        Err(self)
    }

    /// Copy packed planes into owned CPU memory, omitting native row padding.
    pub fn to_cpu(&self) -> Result<CpuFrame, PixelBufferError> {
        let _guard = self
            .storage
            .mapping
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let buffer = &self.storage.buffer;
        let result =
            unsafe { CVPixelBufferLockBaseAddress(buffer, CVPixelBufferLockFlags::ReadOnly) };
        if result != 0 {
            return Err(PixelBufferError::Lock(result));
        }
        struct Unlock<'a>(&'a CVPixelBuffer);
        impl Drop for Unlock<'_> {
            fn drop(&mut self) {
                unsafe {
                    CVPixelBufferUnlockBaseAddress(self.0, CVPixelBufferLockFlags::ReadOnly);
                }
            }
        }
        let _unlock = Unlock(buffer);
        let planar = CVPixelBufferIsPlanar(buffer);
        let count = if planar {
            CVPixelBufferGetPlaneCount(buffer)
        } else {
            1
        };
        let expected = if matches!(self.format, PixelFormat::Nv12 | PixelFormat::P010) {
            2
        } else {
            1
        };
        if count != expected {
            return Err(PixelBufferError::Layout);
        }
        let mut total_bytes = 0usize;
        let mut sources = Vec::with_capacity(count);
        let mut planes = Vec::with_capacity(count);
        for index in 0..count {
            let (width, height, stride, ptr) = if planar {
                (
                    CVPixelBufferGetWidthOfPlane(buffer, index),
                    CVPixelBufferGetHeightOfPlane(buffer, index),
                    CVPixelBufferGetBytesPerRowOfPlane(buffer, index),
                    CVPixelBufferGetBaseAddressOfPlane(buffer, index),
                )
            } else {
                (
                    self.size.width as usize,
                    self.size.height as usize,
                    CVPixelBufferGetBytesPerRow(buffer),
                    CVPixelBufferGetBaseAddress(buffer),
                )
            };
            let unit = match self.format {
                PixelFormat::Rgba8 | PixelFormat::Bgra8 => 4,
                PixelFormat::Rgba16Float => 8,
                PixelFormat::Nv12 => {
                    if index == 0 {
                        1
                    } else {
                        2
                    }
                }
                PixelFormat::P010 => {
                    if index == 0 {
                        2
                    } else {
                        4
                    }
                }
            };
            let row_bytes = width.checked_mul(unit).ok_or(PixelBufferError::Layout)?;
            let plane = PlaneLayout {
                offset: total_bytes,
                width,
                height,
                stride,
                row_bytes,
            };
            let readable = plane.required_bytes().ok_or(PixelBufferError::Layout)?;
            if ptr.is_null() {
                return Err(PixelBufferError::Layout);
            }
            let source = unsafe { std::slice::from_raw_parts(ptr.cast::<u8>(), readable) };
            let length = row_bytes
                .checked_mul(height)
                .ok_or(PixelBufferError::Layout)?;
            total_bytes = total_bytes
                .checked_add(length)
                .ok_or(PixelBufferError::Layout)?;
            sources.push((source, stride));
            planes.push(PlaneLayout {
                stride: row_bytes,
                ..plane
            });
        }
        let mut bytes = snow_memory::RasterBuffer::try_with_capacity(total_bytes)
            .map_err(|_| PixelBufferError::Layout)?;
        for (plane, (source, source_stride)) in planes.iter().zip(sources) {
            for row in 0..plane.height {
                bytes.extend_from_slice(
                    &source[row * source_stride..row * source_stride + plane.row_bytes],
                );
            }
        }
        Ok(CpuFrame {
            size: self.size,
            format: self.format,
            color: self.color,
            planes,
            bytes: bytes.into(),
        })
    }

    /// Write tightly packed 8-bit pixels into `destination`.
    /// `swap_red_blue` exchanges channels while copying, instead of a second pass.
    pub fn copy_packed(
        &self,
        destination: &mut [u8],
        swap_red_blue: bool,
    ) -> Result<(), PixelBufferError> {
        self.copy_packed_to_canvas(destination, self.size, swap_red_blue)
    }

    /// Read directly into a possibly larger packed canvas in a single mapping.
    pub fn copy_packed_to_canvas(
        &self,
        destination: &mut [u8],
        canvas: PixelSize,
        swap_red_blue: bool,
    ) -> Result<(), PixelBufferError> {
        self.copy_packed_region_to_canvas(
            PixelRect::from_size((self.size.width, self.size.height)),
            destination,
            canvas,
            swap_red_blue,
        )
    }

    /// Copy only the requested rectangle while the native read lock is held.
    pub fn copy_packed_region(
        &self,
        rect: PixelRect,
        destination: &mut [u8],
        swap_red_blue: bool,
    ) -> Result<(), PixelBufferError> {
        let canvas = PixelSize {
            width: rect.width,
            height: rect.height,
        };
        self.copy_packed_region_to_canvas(rect, destination, canvas, swap_red_blue)
    }

    fn copy_packed_region_to_canvas(
        &self,
        rect: PixelRect,
        destination: &mut [u8],
        canvas: PixelSize,
        swap_red_blue: bool,
    ) -> Result<(), PixelBufferError> {
        if !matches!(self.format, PixelFormat::Bgra8 | PixelFormat::Rgba8) {
            return Err(crate::CpuFormatError::Unsupported.into());
        }
        if rect.width == 0
            || rect.height == 0
            || rect
                .x
                .checked_add(rect.width)
                .is_none_or(|right| right > self.size.width)
            || rect
                .y
                .checked_add(rect.height)
                .is_none_or(|bottom| bottom > self.size.height)
        {
            return Err(PixelBufferError::Layout);
        }
        let _guard = self
            .storage
            .mapping
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        let buffer = &self.storage.buffer;
        let result =
            unsafe { CVPixelBufferLockBaseAddress(buffer, CVPixelBufferLockFlags::ReadOnly) };
        if result != 0 {
            return Err(PixelBufferError::Lock(result));
        }
        struct Unlock<'a>(&'a CVPixelBuffer);
        impl Drop for Unlock<'_> {
            fn drop(&mut self) {
                unsafe {
                    CVPixelBufferUnlockBaseAddress(self.0, CVPixelBufferLockFlags::ReadOnly);
                }
            }
        }
        let _unlock = Unlock(buffer);
        if CVPixelBufferIsPlanar(buffer) {
            return Err(PixelBufferError::Layout);
        }
        let width = rect.width as usize;
        let height = rect.height as usize;
        let stride = CVPixelBufferGetBytesPerRow(buffer);
        let row_bytes = width.checked_mul(4).ok_or(PixelBufferError::Layout)?;
        if stride < self.size.width as usize * 4 {
            return Err(PixelBufferError::Layout);
        }
        let ptr = CVPixelBufferGetBaseAddress(buffer);
        if ptr.is_null() {
            return Err(PixelBufferError::Layout);
        }
        let readable = stride
            .checked_mul(height.saturating_sub(1))
            .and_then(|value| value.checked_add(row_bytes))
            .ok_or(PixelBufferError::Layout)?;
        let first = stride
            .checked_mul(rect.y as usize)
            .and_then(|start| start.checked_add(rect.x as usize * 4))
            .filter(|start| {
                start
                    .checked_add(readable)
                    .is_some_and(|end| end <= isize::MAX as usize)
            })
            .ok_or(PixelBufferError::Layout)?;
        // The rectangle lies inside the non-planar buffer and excludes trailing padding.
        let source = unsafe { std::slice::from_raw_parts(ptr.cast::<u8>().add(first), readable) };
        let size = PixelSize {
            width: rect.width,
            height: rect.height,
        };
        crate::convert::copy_packed_to_canvas(
            source,
            stride,
            size,
            destination,
            canvas,
            swap_red_blue,
        )
        .map_err(|_| PixelBufferError::Layout)
    }
}

fn read_color(
    buffer: &CVPixelBuffer,
    mut fallback: ColorDescription,
) -> Result<ColorDescription, PixelBufferError> {
    unsafe {
        let string = |key: &CFString| -> Result<Option<CFRetained<CFString>>, PixelBufferError> {
            buffer
                .attachment(key, std::ptr::null_mut())
                .map(|v| {
                    v.downcast::<CFString>()
                        .map_err(|_| PixelBufferError::Color(key.to_string()))
                })
                .transpose()
        };
        if let Some(value) = string(kCVImageBufferColorPrimariesKey)? {
            fallback.primaries = if &*value == kCVImageBufferColorPrimaries_ITU_R_709_2 {
                ColorPrimaries::Bt709
            } else if &*value == kCVImageBufferColorPrimaries_P3_D65 {
                ColorPrimaries::DisplayP3
            } else if &*value == kCVImageBufferColorPrimaries_ITU_R_2020 {
                ColorPrimaries::Bt2020
            } else {
                return Err(PixelBufferError::Color(value.to_string()));
            };
        }
        if let Some(value) = string(kCVImageBufferTransferFunctionKey)? {
            fallback.transfer = if &*value == kCVImageBufferTransferFunction_sRGB {
                TransferFunction::Srgb
            } else if &*value == kCVImageBufferTransferFunction_Linear {
                TransferFunction::Linear
            } else if &*value == kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ {
                TransferFunction::Pq
            } else if &*value == kCVImageBufferTransferFunction_ITU_R_2100_HLG {
                TransferFunction::Hlg
            } else if &*value == kCVImageBufferTransferFunction_ITU_R_709_2 {
                TransferFunction::Bt709
            } else {
                return Err(PixelBufferError::Color(value.to_string()));
            };
        }
        let format = CVPixelBufferGetPixelFormatType(buffer);
        if format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
            || format == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
        {
            fallback.range = ColorRange::Full;
        }
        if format == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
            || format == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
        {
            fallback.range = ColorRange::Video;
        }
        Ok(fallback)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use objc2_core_foundation::{CFDictionary, CFNumber, CFType};
    use std::ptr::NonNull;

    fn bgra_with_row_alignment(width: usize, height: usize) -> PixelBuffer {
        let alignment = CFNumber::new_i64(64);
        let attrs = CFDictionary::<CFType, CFType>::from_slices(
            &[unsafe { kCVPixelBufferBytesPerRowAlignmentKey }.as_ref()],
            &[alignment.as_ref()],
        );
        let mut out = std::ptr::null_mut();
        let status = unsafe {
            CVPixelBufferCreate(
                None,
                width,
                height,
                kCVPixelFormatType_32BGRA,
                Some(attrs.as_opaque()),
                NonNull::from(&mut out),
            )
        };
        assert_eq!(status, 0, "pixel buffer allocation");
        let buffer = unsafe { CFRetained::from_raw(NonNull::new(out).unwrap()) };
        let image = unsafe { PixelBuffer::from_retained(buffer, ColorDescription::SRGB).unwrap() };
        let stride = unsafe { CVPixelBufferGetBytesPerRow(image.native_buffer()) };
        unsafe {
            assert_eq!(
                CVPixelBufferLockBaseAddress(
                    image.native_buffer(),
                    CVPixelBufferLockFlags::empty()
                ),
                0
            );
            let ptr = CVPixelBufferGetBaseAddress(image.native_buffer()).cast::<u8>();
            for y in 0..height {
                for x in 0..width {
                    let pixel = ptr.add(y * stride + x * 4);
                    pixel.write(x as u8);
                    pixel.add(1).write(y as u8);
                    pixel.add(2).write(7);
                    pixel.add(3).write(255);
                }
            }
            CVPixelBufferUnlockBaseAddress(image.native_buffer(), CVPixelBufferLockFlags::empty());
        }
        image
    }

    #[test]
    fn packed_copy_drops_padding_and_swaps_in_one_pass() {
        let image = bgra_with_row_alignment(3, 2);
        assert_ne!(
            unsafe { CVPixelBufferGetBytesPerRow(image.native_buffer()) },
            3 * 4
        );
        let mut packed = vec![0; 3 * 2 * 4];
        image.copy_packed(&mut packed, false).unwrap();
        assert_eq!(packed, image.to_cpu().unwrap().bytes.as_slice());
        let mut swapped = vec![0; packed.len()];
        image.copy_packed(&mut swapped, true).unwrap();
        let mut reference = packed.clone();
        crate::convert::swap_red_blue(&mut reference);
        assert_eq!(swapped, reference);
        assert!(image.copy_packed(&mut [0; 4], false).is_err());
    }

    #[test]
    fn packed_canvas_replicates_visible_edges_of_an_odd_frame() {
        let image = bgra_with_row_alignment(3, 3);
        let canvas = PixelSize::new(4, 4).unwrap();
        let mut dst = [0; 4 * 4 * 4];
        image.copy_packed_to_canvas(&mut dst, canvas, true).unwrap();
        for (i, pixel) in dst.chunks_exact(4).enumerate() {
            let x = (i % 4).min(2) as u8;
            let y = (i / 4).min(2) as u8;
            assert_eq!(pixel, [7, y, x, 255]);
        }
        assert!(
            image
                .copy_packed_to_canvas(&mut dst[..36], canvas, false)
                .is_err()
        );
    }

    #[test]
    fn packed_region_respects_origin_pitch_and_bounds() {
        let image = bgra_with_row_alignment(5, 4);
        let rect = PixelRect {
            x: 1,
            y: 2,
            width: 2,
            height: 2,
        };
        let mut dst = [0; 16];
        image.copy_packed_region(rect, &mut dst, false).unwrap();
        assert_eq!(
            dst,
            [1, 2, 7, 255, 2, 2, 7, 255, 1, 3, 7, 255, 2, 3, 7, 255]
        );
        image.copy_packed_region(rect, &mut dst, true).unwrap();
        assert_eq!(&dst[..4], &[7, 2, 1, 255]);
        assert!(image.copy_packed_region(rect, &mut [0; 20], false).is_err());
        for bad in [
            PixelRect {
                x: u32::MAX,
                ..rect
            },
            PixelRect { y: 3, ..rect },
            PixelRect { width: 0, ..rect },
        ] {
            assert!(image.copy_packed_region(bad, &mut dst, false).is_err());
        }
    }

    #[test]
    fn mapping_requires_unique_tightly_packed_storage() {
        let padded = bgra_with_row_alignment(3, 2);
        assert!(padded.try_into_mapped_bgra().is_err());

        let packed = bgra_with_row_alignment(16, 2);
        let mut expected = vec![0; 16 * 2 * 4];
        packed.copy_packed(&mut expected, false).unwrap();
        assert!(packed.clone().try_into_mapped_bgra().is_err());
        let mapped = packed.try_into_mapped_bgra().ok().unwrap();
        assert_eq!(mapped.as_ref(), expected);
    }
}
