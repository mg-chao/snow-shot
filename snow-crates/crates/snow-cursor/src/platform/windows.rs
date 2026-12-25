mod crosshair;
mod resources;
mod settings;
mod system;

use std::ffi::c_void;
use std::mem::size_of;
use std::ptr;
use std::time::Instant;

use windows::Win32::Graphics::Gdi::{
    BI_RGB, BITMAP, BITMAPINFO, BITMAPINFOHEADER, CreateCompatibleDC, CreateDIBSection,
    DIB_RGB_COLORS, DeleteDC, DeleteObject, GdiFlush, GetDIBits, GetObjectW, HBITMAP, HDC, HGDIOBJ,
    SelectObject,
};
use windows::Win32::UI::HiDpi::{
    DPI_AWARENESS_CONTEXT, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE, SetThreadDpiAwarenessContext,
};
use windows::Win32::UI::WindowsAndMessaging::{
    CURSOR_SHOWING, CURSORINFO, DI_NORMAL, DrawIconEx, GetCursorInfo, GetIconInfo, HCURSOR, HICON,
};

pub use crosshair::WindowsCrosshairNormalizer;

use crate::CursorCaptureError;
use crate::CursorShapeCapture;
use crate::model::{CursorCompositionMode, CursorShape};
use crate::sampler::CursorProbe;

/// GetCursorInfo supplies the absolute hotspot. Shared cursor artwork is
/// revalidated independently of position changes.
#[derive(Default)]
pub(crate) struct WindowsCursorSampler {
    metrics: settings::CursorMetrics,
    resolver: system::SystemCursorResolver,
}

struct RestoreDpi(DPI_AWARENESS_CONTEXT);

impl RestoreDpi {
    fn per_monitor() -> Self {
        Self(unsafe { SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE) })
    }
}

impl Drop for RestoreDpi {
    fn drop(&mut self) {
        // -1 is a valid context (DPI_AWARENESS_CONTEXT_UNAWARE).
        if !self.0.0.is_null() {
            unsafe { SetThreadDpiAwarenessContext(self.0) };
        }
    }
}

impl WindowsCursorSampler {
    pub(crate) fn new() -> Result<Self, CursorCaptureError> {
        Ok(Self::default())
    }

    pub(crate) fn sample_cursor(&mut self) -> Result<CursorProbe, CursorCaptureError> {
        // A worker may inherit a different DPI context from the Qt UI.
        // Keep the position, monitor lookup and bitmap in desktop pixels.
        let _dpi = RestoreDpi::per_monitor();
        let mut info = CURSORINFO {
            cbSize: size_of::<CURSORINFO>() as u32,
            ..Default::default()
        };

        unsafe { GetCursorInfo(&mut info) }
            .map_err(|_| CursorCaptureError::platform("GetCursorInfo failed"))?;

        let visible = (info.flags.0 & CURSOR_SHOWING.0) != 0;
        let shape = if info.hCursor.is_invalid() {
            CursorShapeCapture::Unavailable
        } else {
            let now = Instant::now();
            let display = self.metrics.at(info.ptScreenPos, now);
            self.resolver.resolve(info.hCursor, display, now)
        };

        Ok(CursorProbe {
            x: info.ptScreenPos.x,
            y: info.ptScreenPos.y,
            visible,
            shape,
        })
    }
}

struct BitmapGuard(HBITMAP);

impl BitmapGuard {
    fn new(handle: HBITMAP) -> Option<Self> {
        (!handle.is_invalid()).then(|| Self(handle))
    }

    fn handle(&self) -> HBITMAP {
        self.0
    }
}

impl Drop for BitmapGuard {
    fn drop(&mut self) {
        let _ = unsafe { DeleteObject(self.0.into()) };
    }
}

struct MemoryDc(HDC);

impl MemoryDc {
    fn new() -> Option<Self> {
        let dc = unsafe { CreateCompatibleDC(None) };
        (!dc.is_invalid()).then(|| Self(dc))
    }
}

impl Drop for MemoryDc {
    fn drop(&mut self) {
        let _ = unsafe { DeleteDC(self.0) };
    }
}

struct SelectedBitmap {
    dc: HDC,
    previous: HGDIOBJ,
}

impl SelectedBitmap {
    fn new(dc: HDC, bitmap: HBITMAP) -> Option<Self> {
        let previous = unsafe { SelectObject(dc, bitmap.into()) };
        let failed = previous.0.is_null() || previous.0 as isize == -1;
        (!failed).then(|| Self { dc, previous })
    }
}

impl Drop for SelectedBitmap {
    fn drop(&mut self) {
        let _ = unsafe { SelectObject(self.dc, self.previous) };
    }
}

#[cfg(test)]
thread_local! {
    static ICON_READS: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// Own the bitmaps returned by GetIconInfo, borrowing the original cursor.
/// Check their size before spending time reading and converting pixels.
struct CursorBitmaps {
    cursor: HCURSOR,
    hotspot_x: u32,
    hotspot_y: u32,
    color: Option<BitmapGuard>,
    mask: Option<BitmapGuard>,
}

impl CursorBitmaps {
    fn new(cursor: HCURSOR) -> Option<Self> {
        #[cfg(test)]
        ICON_READS.set(ICON_READS.get() + 1);

        // Some application cursors can be inspected but cannot be copied.
        let mut info = Default::default();
        unsafe { GetIconInfo(HICON(cursor.0), &mut info) }.ok()?;
        Some(Self {
            cursor,
            hotspot_x: info.xHotspot,
            hotspot_y: info.yHotspot,
            color: BitmapGuard::new(info.hbmColor),
            mask: BitmapGuard::new(info.hbmMask),
        })
    }

    fn dimensions(&self) -> Option<(u32, u32)> {
        if let Some(color) = &self.color {
            return bitmap_dimensions(color.handle());
        }
        // Monochrome masks stack the AND and XOR planes.
        let (width, height) = bitmap_dimensions(self.mask.as_ref()?.handle())?;
        Some((width, height / 2))
    }

    fn decode(&self) -> Option<CursorShape> {
        let mask = self.mask.as_ref().map(BitmapGuard::handle);
        let Some(color) = &self.color else {
            return extract_monochrome_shape(self.hotspot_x, self.hotspot_y, mask?);
        };
        let (width, height, mut rgba) = read_bitmap_rgba(color.handle())?;
        let mode = if rgba.chunks_exact(4).any(|pixel| pixel[3] != 0) {
            // Let User32 apply the original cursor's alpha representation.
            rgba = render_alpha_cursor_rgba(self.cursor, width, height).unwrap_or(rgba);
            CursorCompositionMode::AlphaBlend
        } else {
            // Store the AND bit in alpha for the compositor's AND/XOR operations.
            let (mask_width, mask_height, mask_rgba) = read_bitmap_rgba(mask?)?;
            apply_and_mask(
                &mut rgba,
                width,
                height,
                mask_width,
                mask_height,
                &mask_rgba,
            )?;
            CursorCompositionMode::MaskedColor
        };
        Some(CursorShape::from_rgba(
            self.hotspot_x,
            self.hotspot_y,
            width,
            height,
            mode,
            rgba,
        ))
    }
}

fn extract_monochrome_shape(hotspot_x: u32, hotspot_y: u32, mask: HBITMAP) -> Option<CursorShape> {
    let (width, stacked_height, mask_rgba) = read_bitmap_rgba(mask)?;
    if stacked_height < 2 || stacked_height % 2 != 0 {
        return None;
    }
    let height = stacked_height / 2;
    let mut rgba = vec![0u8; checked_rgba_len(width, height)?];

    // A monochrome hbmMask stacks the AND plane above the XOR plane.
    for y in 0..height {
        for x in 0..width {
            let and_idx = ((y * width + x) * 4) as usize;
            let xor_idx = (((y + height) * width + x) * 4) as usize;
            let and_set = pixel_is_set(&mask_rgba[and_idx..and_idx + 4]);
            let xor_set = pixel_is_set(&mask_rgba[xor_idx..xor_idx + 4]);
            let dst = ((y * width + x) * 4) as usize;
            let value = if xor_set { 255 } else { 0 };
            rgba[dst] = value;
            rgba[dst + 1] = value;
            rgba[dst + 2] = value;
            rgba[dst + 3] = if and_set { 255 } else { 0 };
        }
    }

    Some(CursorShape::from_rgba(
        hotspot_x,
        hotspot_y,
        width,
        height,
        CursorCompositionMode::MaskedColor,
        rgba,
    ))
}

fn render_alpha_cursor_rgba(cursor: HCURSOR, width: u32, height: u32) -> Option<Vec<u8>> {
    let byte_len = checked_rgba_len(width, height)?;
    let width_i32 = i32::try_from(width).ok()?;
    let height_i32 = i32::try_from(height).ok()?;
    let dc = MemoryDc::new()?;
    let mut bits: *mut c_void = ptr::null_mut();
    let bitmap_info = BITMAPINFO {
        bmiHeader: BITMAPINFOHEADER {
            biSize: size_of::<BITMAPINFOHEADER>() as u32,
            biWidth: width_i32,
            biHeight: -height_i32,
            biPlanes: 1,
            biBitCount: 32,
            biCompression: BI_RGB.0,
            ..Default::default()
        },
        ..Default::default()
    };
    let bitmap =
        unsafe { CreateDIBSection(Some(dc.0), &bitmap_info, DIB_RGB_COLORS, &mut bits, None, 0) }
            .ok()?;
    let bitmap = BitmapGuard::new(bitmap)?;
    if bits.is_null() {
        return None;
    }
    let _selection = SelectedBitmap::new(dc.0, bitmap.handle())?;

    unsafe { ptr::write_bytes(bits.cast::<u8>(), 0, byte_len) };
    unsafe {
        DrawIconEx(
            dc.0,
            0,
            0,
            HICON(cursor.0),
            width_i32,
            height_i32,
            0,
            None,
            DI_NORMAL,
        )
    }
    .ok()?;

    // Flush batched drawing before reading the DIB section directly.
    if !unsafe { GdiFlush() }.as_bool() {
        return None;
    }
    let bgra = unsafe { std::slice::from_raw_parts(bits.cast::<u8>(), byte_len) };
    let mut rgba = bgra.to_vec();
    for pixel in rgba.chunks_exact_mut(4) {
        pixel.swap(0, 2);
        // Drawing into transparent black produces premultiplied RGB. The
        // recording model stores straight-alpha RGBA.
        let alpha = u32::from(pixel[3]);
        if alpha > 0 && alpha < 255 {
            for channel in &mut pixel[..3] {
                *channel = ((u32::from(*channel) * 255 + alpha / 2) / alpha).min(255) as u8;
            }
        }
    }

    has_visible_pixel(&rgba).then_some(rgba)
}

fn bitmap_dimensions(bitmap: HBITMAP) -> Option<(u32, u32)> {
    let mut info = BITMAP::default();
    let copied = unsafe {
        GetObjectW(
            bitmap.into(),
            size_of::<BITMAP>() as i32,
            Some((&mut info as *mut BITMAP).cast()),
        )
    };
    if copied != size_of::<BITMAP>() as i32 || info.bmWidth <= 0 || info.bmHeight == 0 {
        return None;
    }

    Some((info.bmWidth as u32, info.bmHeight.unsigned_abs()))
}

fn read_bitmap_rgba(bitmap: HBITMAP) -> Option<(u32, u32, Vec<u8>)> {
    let (width, height) = bitmap_dimensions(bitmap)?;
    let mut bgra = vec![0u8; checked_rgba_len(width, height)?];
    let mut bitmap_info = BITMAPINFO {
        bmiHeader: BITMAPINFOHEADER {
            biSize: size_of::<BITMAPINFOHEADER>() as u32,
            biWidth: i32::try_from(width).ok()?,
            biHeight: -i32::try_from(height).ok()?,
            biPlanes: 1,
            biBitCount: 32,
            biCompression: BI_RGB.0,
            ..Default::default()
        },
        ..Default::default()
    };
    let dc = MemoryDc::new()?;
    let rows = unsafe {
        GetDIBits(
            dc.0,
            bitmap,
            0,
            height,
            Some(bgra.as_mut_ptr().cast()),
            &mut bitmap_info,
            DIB_RGB_COLORS,
        )
    };
    if rows != height as i32 {
        return None;
    }

    for pixel in bgra.chunks_exact_mut(4) {
        pixel.swap(0, 2);
    }
    Some((width, height, bgra))
}

fn apply_and_mask(
    rgba: &mut [u8],
    width: u32,
    height: u32,
    mask_width: u32,
    mask_height: u32,
    mask_rgba: &[u8],
) -> Option<()> {
    if mask_width < width || mask_height < height {
        return None;
    }
    if rgba.len() < checked_rgba_len(width, height)?
        || mask_rgba.len() < checked_rgba_len(mask_width, height)?
    {
        return None;
    }

    for y in 0..height {
        for x in 0..width {
            let mask_idx = ((y * mask_width + x) * 4) as usize;
            let dst_alpha = ((y * width + x) * 4 + 3) as usize;
            rgba[dst_alpha] = if pixel_is_set(&mask_rgba[mask_idx..mask_idx + 4]) {
                255
            } else {
                0
            };
        }
    }
    Some(())
}

fn pixel_is_set(pixel: &[u8]) -> bool {
    pixel[0] > 127 || pixel[1] > 127 || pixel[2] > 127
}

fn checked_rgba_len(width: u32, height: u32) -> Option<usize> {
    (width as usize)
        .checked_mul(height as usize)?
        .checked_mul(4)
}

fn has_visible_pixel(rgba: &[u8]) -> bool {
    rgba.chunks_exact(4).any(|pixel| pixel[3] != 0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use windows::Win32::Foundation::HANDLE;
    use windows::Win32::UI::WindowsAndMessaging::{
        CopyImage, CreateCursor, IDC_ARROW, IDC_CROSS, IMAGE_CURSOR, LR_COPYFROMRESOURCE,
        LoadCursorW,
    };
    use windows::core::Owned;

    fn display(size: u32) -> settings::CursorDisplay {
        settings::CursorDisplay {
            size: Some(size),
            revision: 1,
        }
    }

    // This oracle never installs a cursor or draws to a window/screen DC.
    // DrawIconEx(DI_NORMAL) specifies SRCAND followed by SRCINVERT for non-alpha cursors:
    // https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-drawiconex
    fn draw_cursor_on_dib(cursor: HCURSOR, shape: &CursorShape, rgb: [u8; 3]) -> Vec<u8> {
        let dc = MemoryDc::new().expect("memory DC");
        let info = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: shape.width as i32,
                biHeight: -(shape.height as i32),
                biPlanes: 1,
                biBitCount: 32,
                biCompression: BI_RGB.0,
                ..Default::default()
            },
            ..Default::default()
        };
        let mut bits = ptr::null_mut();
        let bitmap =
            unsafe { CreateDIBSection(Some(dc.0), &info, DIB_RGB_COLORS, &mut bits, None, 0) }
                .expect("offscreen DIB");
        let bitmap = BitmapGuard::new(bitmap).expect("valid bitmap");
        let _selection = SelectedBitmap::new(dc.0, bitmap.handle()).expect("selected bitmap");
        let len = checked_rgba_len(shape.width, shape.height).unwrap();
        assert!(!bits.is_null());
        // Do not retain a Rust slice while GDI writes to the allocation.
        for pixel in
            unsafe { std::slice::from_raw_parts_mut(bits.cast::<u8>(), len) }.chunks_exact_mut(4)
        {
            pixel.copy_from_slice(&[rgb[2], rgb[1], rgb[0], 255]);
        }
        unsafe {
            DrawIconEx(
                dc.0,
                0,
                0,
                HICON(cursor.0),
                shape.width as i32,
                shape.height as i32,
                0,
                None,
                DI_NORMAL,
            )
        }
        .expect("DrawIconEx");
        // Synchronize GDI before directly reading a DIB section's memory.
        assert!(unsafe { GdiFlush() }.as_bool());
        let mut rgba = unsafe { std::slice::from_raw_parts(bits.cast::<u8>(), len) }.to_vec();
        for pixel in rgba.chunks_exact_mut(4) {
            pixel.swap(0, 2);
            pixel[3] = 255; // GDI's destination alpha is not part of the RGB raster operation.
        }
        rgba
    }

    fn assert_masked_cursor_matches_windows(cursor: HCURSOR) {
        let shape = CursorBitmaps::new(cursor)
            .unwrap()
            .decode()
            .expect("native cursor extraction");
        assert_eq!(shape.composition_mode, CursorCompositionMode::MaskedColor);
        assert!(shape.shape_rgba.chunks_exact(4).any(|p| p == [255; 4]));
        for rgb in (0..=255u8).map(|gray| [gray; 3]).chain([
            [255, 0, 0],
            [0, 255, 0],
            [0, 0, 255],
            [37, 91, 163],
        ]) {
            let actual = draw_cursor_on_dib(cursor, &shape, rgb);
            for (index, (mask, pixel)) in shape
                .shape_rgba
                .chunks_exact(4)
                .zip(actual.chunks_exact(4))
                .enumerate()
            {
                let expected = [
                    (rgb[0] & mask[3]) ^ mask[0],
                    (rgb[1] & mask[3]) ^ mask[1],
                    (rgb[2] & mask[3]) ^ mask[2],
                    255,
                ];
                assert_eq!(pixel, expected, "background {rgb:?}, cursor pixel {index}");
            }
        }
    }

    #[test]
    fn sampling_and_crosshair_matching_restore_the_callers_dpi_context() {
        let _native = crate::platform::native_cursor_test();
        use windows::Win32::UI::HiDpi::{
            AreDpiAwarenessContextsEqual, DPI_AWARENESS_CONTEXT_UNAWARE,
            GetThreadDpiAwarenessContext,
        };
        let _restore =
            RestoreDpi(unsafe { SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE) });
        let is_unaware = || {
            unsafe {
                AreDpiAwarenessContextsEqual(
                    GetThreadDpiAwarenessContext(),
                    DPI_AWARENESS_CONTEXT_UNAWARE,
                )
            }
            .as_bool()
        };
        let mut sampler = WindowsCursorSampler::new().unwrap();
        let _ = sampler.sample_cursor();
        assert!(is_unaware());
        let shape = crate::crosshair_cursor_shape(32, 32).unwrap();
        WindowsCrosshairNormalizer::new().normalize_shape(&shape);
        assert!(is_unaware());
    }

    #[test]
    fn system_crosshair_is_replaced_with_alpha_crosshair_without_showing_it() {
        let _native = crate::platform::native_cursor_test();
        let _dpi = RestoreDpi::per_monitor();
        // Shared system handle: do not destroy it. Loading does not display it.
        let cursor = unsafe { LoadCursorW(None, IDC_CROSS) }.expect("system crosshair");
        let (width, height) = CursorBitmaps::new(cursor).unwrap().dimensions().unwrap();
        let mut sampler = WindowsCursorSampler::new().unwrap();
        let captured = sampler
            .resolver
            .resolve(cursor, settings::CursorDisplay::default(), Instant::now())
            .into_shape()
            .unwrap();
        assert_eq!(
            captured,
            crate::crosshair_cursor_shape(width, height).unwrap()
        );
        assert_eq!(captured.composition_mode, CursorCompositionMode::AlphaBlend);
        assert!(
            captured
                .shape_rgba
                .chunks_exact(4)
                .any(|pixel| pixel == [255; 4])
        );
        assert!(
            captured
                .shape_rgba
                .chunks_exact(4)
                .any(|pixel| pixel == [0, 0, 0, 255])
        );
    }

    #[test]
    fn repeated_handles_skip_extraction_and_failed_lookups_retry() {
        let _native = crate::platform::native_cursor_test();
        let _dpi = RestoreDpi::per_monitor();
        let arrow = unsafe { LoadCursorW(None, IDC_ARROW) }.unwrap();
        let cross = unsafe { LoadCursorW(None, IDC_CROSS) }.unwrap();
        let mut sampler = WindowsCursorSampler::new().unwrap();
        let now = Instant::now();
        let mut sample = |handle| sampler.resolver.resolve(handle, display(96), now);
        let first = sample(arrow);
        assert!(first.shape().is_some());
        let reads = ICON_READS.get();
        for _ in 0..60 {
            assert_eq!(sample(arrow), first);
        }
        assert_eq!(ICON_READS.get(), reads);

        let second = sample(cross);
        assert_eq!(
            second.shape(),
            crate::crosshair_cursor_shape(96, 96).as_ref()
        );
        let reads = ICON_READS.get();
        for _ in 0..60 {
            assert_eq!(sample(cross), second);
        }
        assert_eq!(ICON_READS.get(), reads);
        for attempt in 1..=2 {
            assert_eq!(sample(HCURSOR::default()), second);
            assert_eq!(ICON_READS.get(), reads + attempt);
        }
        assert_eq!(sample(arrow).shape_id(), first.shape_id());
    }

    #[test]
    fn native_matcher_replaces_sized_stock_resources() {
        let _native = crate::platform::native_cursor_test();
        let mut matcher = crate::WindowsCrosshairNormalizer::new();
        let cursor = unsafe { LoadCursorW(None, IDC_CROSS) }.expect("system crosshair");
        for size in [32, 48, 64] {
            let stock =
                resources::copied_shape(cursor, size, size).expect("sized system crosshair");
            assert_eq!(
                matcher.normalize_shape(&stock),
                crate::crosshair_cursor_shape(size, size).unwrap()
            );
        }
    }

    #[test]
    fn native_sampler_replaces_copied_and_resized_stock_crosshairs() {
        let _native = crate::platform::native_cursor_test();
        let stock = unsafe { LoadCursorW(None, IDC_CROSS) }.expect("system crosshair");
        let mut sampler = WindowsCursorSampler::new().unwrap();
        // Keep both handles alive so each copy really is a distinct cursor.
        let copies = [32, 48].map(|size| {
            let handle = unsafe {
                CopyImage(
                    HANDLE(stock.0),
                    IMAGE_CURSOR,
                    size,
                    size,
                    LR_COPYFROMRESOURCE,
                )
            }
            .expect("owned crosshair copy");
            (size, unsafe { Owned::new(HCURSOR(handle.0)) })
        });
        for (size, cursor) in &copies {
            assert_ne!(**cursor, stock);
            let captured = sampler
                .resolver
                .resolve(**cursor, display(96), Instant::now())
                .into_shape()
                .unwrap();
            assert_eq!(
                captured,
                crate::crosshair_cursor_shape(*size as u32, *size as u32).unwrap()
            );
        }
    }

    #[test]
    fn checked_rgba_len_rejects_overflow() {
        assert_eq!(checked_rgba_len(2, 3), Some(24));
        if usize::BITS == 32 {
            assert_eq!(checked_rgba_len(u32::MAX, u32::MAX), None);
        }
    }

    #[test]
    fn visible_pixel_detection_uses_alpha() {
        assert!(!has_visible_pixel(&[255, 255, 255, 0, 1, 2, 3, 0]));
        assert!(has_visible_pixel(&[0, 0, 0, 0, 1, 2, 3, 1]));
    }

    #[test]
    fn apply_and_mask_preserves_xor_rgb_and_sets_composition_bit() {
        let mut rgba = vec![10, 20, 30, 0, 40, 50, 60, 0];
        let mask = vec![255, 255, 255, 255, 0, 0, 0, 255];

        apply_and_mask(&mut rgba, 2, 1, 2, 1, &mask).unwrap();

        assert_eq!(&rgba[..4], &[10, 20, 30, 255]);
        assert_eq!(&rgba[4..], &[40, 50, 60, 0]);
    }

    #[test]
    fn application_created_monochrome_cursor_is_extracted_from_original_handle() {
        let _native = crate::platform::native_cursor_test();
        // CreateCursor expects one bit per pixel with scanlines aligned to a
        // 16-bit boundary. These planes describe a 2x2 cursor with all four
        // AND/XOR composition combinations.
        let and_plane: [u8; 4] = [0b0000_0000, 0, 0b1100_0000, 0];
        let xor_plane: [u8; 4] = [0b0100_0000, 0, 0b0100_0000, 0];
        let cursor = unsafe {
            Owned::new(
                CreateCursor(
                    None,
                    1,
                    1,
                    2,
                    2,
                    and_plane.as_ptr().cast(),
                    xor_plane.as_ptr().cast(),
                )
                .expect("CreateCursor should create an application-owned cursor"),
            )
        };

        let shape = CursorBitmaps::new(*cursor)
            .unwrap()
            .decode()
            .expect("original HCURSOR should be extractable");
        let mut sampler = WindowsCursorSampler::new().unwrap();
        let now = Instant::now();
        let mut sample = || sampler.resolver.resolve(*cursor, display(96), now);
        assert_eq!(sample().shape(), Some(&shape));
        let reads = ICON_READS.get();
        for _ in 0..60 {
            assert_eq!(sample().shape(), Some(&shape));
        }
        assert_eq!(ICON_READS.get(), reads);

        assert_eq!((shape.hotspot_x, shape.hotspot_y), (1, 1));
        assert_eq!((shape.width, shape.height), (2, 2));
        assert_eq!(shape.composition_mode, CursorCompositionMode::MaskedColor);
        assert_eq!(shape.shape_rgba.len(), 16);
        assert_eq!(
            shape.shape_rgba.as_ref(),
            &[
                0, 0, 0, 0, 255, 255, 255, 0, 0, 0, 0, 255, 255, 255, 255, 255
            ],
            "the native sampler must preserve black, white, transparent and inverse pixels"
        );
        assert_masked_cursor_matches_windows(*cursor);
    }
}
