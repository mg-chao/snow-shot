//! Win32 cursor resource ownership and loading. Only explicitly created cursors
//! are destroyed here. Handles returned by GetCursorInfo and LoadCursorW are borrowed.

use std::ffi::OsString;
use std::mem::size_of_val;
use std::os::windows::ffi::OsStringExt;
use std::path::{Component, Path, Prefix};
use std::sync::LazyLock;
use std::time::{Duration, Instant};

use windows::Win32::Foundation::{
    ERROR_FILE_NOT_FOUND, ERROR_MORE_DATA, ERROR_UNSUPPORTED_TYPE, HANDLE, MAX_PATH,
};
use windows::Win32::Storage::FileSystem::GetDriveTypeW;
use windows::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
use windows::Win32::System::Registry::{
    HKEY_CURRENT_USER, RRF_RT_REG_EXPAND_SZ, RRF_RT_REG_SZ, RegGetValueW,
};
use windows::Win32::System::WindowsProgramming::DRIVE_FIXED;
use windows::Win32::UI::WindowsAndMessaging::{
    CURSOR_CREATION_SCALING_NONE, CopyImage, HCURSOR, IMAGE_CURSOR, LR_COPYFROMRESOURCE,
    LR_DEFAULTSIZE, LR_LOADFROMFILE, LoadImageW,
};
use windows::core::{Owned, PCWSTR, s, w};

use super::{CursorBitmaps, settings::CURSORS};
use crate::{CursorShape, model::MAX_CURSOR_DIMENSION};

pub(super) const RESOURCE_RETRY: Duration = Duration::from_millis(250);

/// A usable fallback can be shown immediately without treating it as final.
pub(super) struct Resolution {
    pub shape: CursorShape,
    pub retry_at: Option<Instant>,
}

impl Resolution {
    pub fn ready(shape: CursorShape) -> Self {
        Self {
            shape,
            retry_at: None,
        }
    }
}

/// Missing or unsupported resources are stable until the scheme changes.
/// A failed load of a configured resource is worth retrying during a recording.
pub(super) enum SchemeImage {
    Loaded(CursorShape),
    /// The live system role no longer contains the configured cursor.
    Overridden,
    Unavailable,
    Retry,
}

/// With no requested size, only verify the system role's default image.
pub(super) fn scheme_shape(role: PCWSTR, live: &CursorShape, size: Option<u32>) -> SchemeImage {
    if size.is_some_and(|size| !(1..=MAX_CURSOR_DIMENSION).contains(&size)) {
        return SchemeImage::Unavailable;
    }
    let mut path = [0u16; MAX_PATH as usize];
    let mut bytes = size_of_val(&path) as u32;
    let status = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            CURSORS,
            role,
            RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
            None,
            Some(path.as_mut_ptr().cast()),
            Some(&mut bytes),
        )
    };
    match status {
        ERROR_FILE_NOT_FOUND | ERROR_UNSUPPORTED_TYPE | ERROR_MORE_DATA => {
            return SchemeImage::Unavailable;
        }
        status if !status.is_ok() => return SchemeImage::Retry,
        _ => {}
    }

    // Avoid network drives and avoid restarting animated themes on capture.
    let Some(end) = path.iter().position(|&c| c == 0) else {
        return SchemeImage::Unavailable;
    };
    let file = OsString::from_wide(&path[..end]);
    if !is_local_cursor_path(Path::new(&file)) {
        return SchemeImage::Unavailable;
    }
    let root = [path[0], path[1], path[2], 0];
    if unsafe { GetDriveTypeW(PCWSTR(root.as_ptr())) } != DRIVE_FIXED {
        return SchemeImage::Unavailable;
    }
    load_scheme_file(PCWSTR(path.as_ptr()), live, size)
}

fn load_scheme_file(path: PCWSTR, live: &CursorShape, size: Option<u32>) -> SchemeImage {
    // SetSystemCursor can replace a role without changing its registry value.
    // Compare like with like: USER32's default bitmap and the default entry
    // loaded from the file. The physical entry may have a different hotspot.
    let nominal = load_default_shape(path);
    verified_shape(live, nominal, || match size {
        Some(size) => load_at_physical_size(path, size),
        None => Some(live.clone()),
    })
}

pub(super) fn verified_shape(
    live: &CursorShape,
    nominal: Option<CursorShape>,
    load: impl FnOnce() -> Option<CursorShape>,
) -> SchemeImage {
    match nominal {
        None => SchemeImage::Retry,
        Some(reference) if reference != *live => SchemeImage::Overridden,
        Some(_) => load().map_or(SchemeImage::Retry, SchemeImage::Loaded),
    }
}

fn load_default_shape(path: PCWSTR) -> Option<CursorShape> {
    let image = unsafe {
        LoadImageW(
            None,
            path,
            IMAGE_CURSOR,
            0,
            0,
            LR_LOADFROMFILE | LR_DEFAULTSIZE,
        )
    }
    .ok()?;
    let cursor = unsafe { Owned::new(HCURSOR(image.0)) };
    CursorBitmaps::new(*cursor)?.decode()
}

fn is_local_cursor_path(file: &Path) -> bool {
    let Some(Component::Prefix(prefix)) = file.components().next() else {
        return false;
    };
    matches!(prefix.kind(), Prefix::Disk(_))
        && file.is_absolute()
        && file
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("cur"))
}

type SetScaling = unsafe extern "system" fn(u32) -> u32;

// Windows 10 has no cursor creation scaling override. Resolve the Windows 11 API once.
static SET_SCALING: LazyLock<Option<SetScaling>> = LazyLock::new(|| {
    let user32 = unsafe { GetModuleHandleW(w!("user32.dll")) }.ok()?;
    // SAFETY: the documented signature is UINT WINAPI (UINT). User32 is linked by
    // the sampler and stays loaded for the process lifetime.
    unsafe { GetProcAddress(user32, s!("SetThreadCursorCreationScaling")) }
        .map(|proc| unsafe { std::mem::transmute::<_, SetScaling>(proc) })
});

fn load_at_physical_size(path: PCWSTR, size: u32) -> Option<CursorShape> {
    // Load exactly the requested physical entry, restoring the caller's settings
    // even when the load fails. Decode only after restoring the thread.
    let previous = SET_SCALING.map(|set| unsafe { set(CURSOR_CREATION_SCALING_NONE) });
    let image = unsafe {
        LoadImageW(
            None,
            path,
            IMAGE_CURSOR,
            size as i32,
            size as i32,
            LR_LOADFROMFILE,
        )
    };
    if let (Some(set), Some(previous)) = (*SET_SCALING, previous) {
        unsafe { set(previous) };
    }
    let cursor = unsafe { Owned::new(HCURSOR(image.ok()?.0)) };
    decode_sized(*cursor, size, size)
}

pub(super) fn copied_shape(cursor: HCURSOR, width: u32, height: u32) -> Option<CursorShape> {
    if !(1..=MAX_CURSOR_DIMENSION).contains(&width) || !(1..=MAX_CURSOR_DIMENSION).contains(&height)
    {
        return None;
    }
    // No LR_COPYRETURNORG: this explicitly sized copy is owned by this call.
    let handle = unsafe {
        CopyImage(
            HANDLE(cursor.0),
            IMAGE_CURSOR,
            width as i32,
            height as i32,
            LR_COPYFROMRESOURCE,
        )
    }
    .ok()?;
    let cursor = unsafe { Owned::new(HCURSOR(handle.0)) };
    decode_sized(*cursor, width, height)
}

fn decode_sized(cursor: HCURSOR, width: u32, height: u32) -> Option<CursorShape> {
    let image = CursorBitmaps::new(cursor)?;
    if image.dimensions()? != (width, height)
        || image.hotspot_x >= width
        || image.hotspot_y >= height
    {
        return None;
    }
    image.decode()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_drive_qualified_static_cursor_paths_are_loaded() {
        for (file, expected) in [
            (r"C:\Windows\Cursors\arrow.cur", true),
            (r"d:\Custom Theme\arrow.CUR", true),
            (r"C:\Windows\Cursors\wait.ani", false),
            (r"\\server\theme\cursor.cur", false),
            (r"\\?\C:\theme\cursor.cur", false),
            (r"C:cursor.cur", false),
            (r"theme\cursor.cur", false),
            ("", false),
        ] {
            assert_eq!(is_local_cursor_path(Path::new(file)), expected);
        }
    }

    #[test]
    fn sized_resource_uses_the_artwork_and_hotspot_of_the_matching_entry() {
        let _native = crate::platform::native_cursor_test();
        let _dpi = super::super::RestoreDpi::per_monitor();
        use std::io::Write;
        use windows::core::HSTRING;

        // A two-entry .cur file. The larger image has its own color and a
        // hotspot that cannot be obtained by tripling the smaller one.
        let mut directory = vec![0, 0, 2, 0, 2, 0];
        let mut images = Vec::new();
        for (size, hotspot, bgra) in [
            (32u32, [1, 0, 1, 0], [255, 0, 0, 255]),
            (96, [7, 0, 4, 0], [0, 0, 255, 255]),
        ] {
            let pixels = (size * size) as usize;
            let offset = 6 + 2 * 16 + images.len() as u32;
            let length = 40 + pixels * 4 + pixels / 8;
            directory.extend([size as u8, size as u8, 0, 0]);
            directory.extend(hotspot);
            directory.extend((length as u32).to_le_bytes());
            directory.extend(offset.to_le_bytes());
            // BITMAPINFOHEADER followed by BGRA pixels and an empty AND mask.
            for field in [40, size, size * 2, (32 << 16) | 1, 0, 0, 0, 0, 0, 0] {
                images.extend(field.to_le_bytes());
            }
            images.extend(bgra.repeat(pixels));
            images.resize(images.len() + pixels / 8, 0);
        }
        let path = std::env::temp_dir().join(format!("snow-cursor-{}.cur", std::process::id()));
        let mut file = std::fs::File::create_new(&path).unwrap();
        file.write_all(&directory).unwrap();
        file.write_all(&images).unwrap();
        drop(file);
        let name = HSTRING::from(path.as_path());
        let file = PCWSTR(name.as_ptr());
        let nominal = load_default_shape(file).unwrap();
        let replacement = CursorShape::from_rgba(
            nominal.hotspot_x,
            nominal.hotspot_y,
            nominal.width,
            nominal.height,
            nominal.composition_mode,
            [0, 255, 0, 255].repeat((nominal.width * nominal.height) as usize),
        );
        let loaded = load_scheme_file(file, &nominal, Some(96));
        let overridden = load_scheme_file(file, &replacement, Some(96));
        std::fs::remove_file(path).unwrap();
        assert!(matches!(overridden, SchemeImage::Overridden));
        let SchemeImage::Loaded(shape) = loaded else {
            panic!("expected a verified scheme image");
        };
        assert_eq!((shape.width, shape.height), (96, 96));
        assert_eq!((shape.hotspot_x, shape.hotspot_y), (7, 4));
        assert_eq!(&shape.shape_rgba[..4], &[255, 0, 0, 255]);
    }
}
