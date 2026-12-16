//! CPU raster storage with explicit whole-region release. Small buffers use the
//! heap; large buffers own OS pages. Cloning preserves that allocation policy,
//! including when used with `Arc::make_mut` for copy-on-write.
use std::{
    fmt, io,
    ops::{Deref, DerefMut},
};

mod array;
mod pages;

pub use array::RasterArray;

pub const MIN_PAGE_BUFFER_BYTES: usize = 1024 * 1024;

enum Storage {
    Heap(Vec<u8>),
    Pages(pages::PageAllocation),
}

/// Initialized, exclusively mutable bytes. Capacity remains alive until this
/// owner is dropped; `clear` and `truncate` deliberately support active reuse.
pub struct RasterBuffer {
    storage: Storage,
    len: usize,
}

impl RasterBuffer {
    pub fn new() -> Self {
        Self {
            storage: Storage::Heap(Vec::new()),
            len: 0,
        }
    }

    pub fn try_with_capacity(capacity: usize) -> io::Result<Self> {
        if capacity > isize::MAX as usize {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "raster capacity overflow",
            ));
        }
        if capacity >= MIN_PAGE_BUFFER_BYTES {
            // Leave a small initialized SIMD tail so consumers such as swscale
            // can append padding without reallocating an entire large raster.
            let capacity = capacity
                .checked_add(64)
                .filter(|&size| size <= isize::MAX as usize)
                .unwrap_or(capacity);
            return pages::PageAllocation::new(capacity).map(|pages| Self {
                storage: Storage::Pages(pages),
                len: 0,
            });
        }
        let mut bytes = Vec::new();
        bytes
            .try_reserve_exact(capacity)
            .map_err(io::Error::other)?;
        // Keep all capacity initialized so growing a slice never exposes
        // uninitialized bytes, even after truncation and recycling.
        bytes.resize(capacity, 0);
        Ok(Self {
            storage: Storage::Heap(bytes),
            len: 0,
        })
    }

    pub fn with_capacity(capacity: usize) -> Self {
        Self::try_with_capacity(capacity).unwrap_or_else(|_| allocation_failed(capacity))
    }

    pub fn try_zeroed(len: usize) -> io::Result<Self> {
        let mut buffer = Self::try_with_capacity(len)?;
        buffer.len = len;
        Ok(buffer)
    }

    pub fn zeroed(len: usize) -> Self {
        Self::try_zeroed(len).unwrap_or_else(|_| allocation_failed(len))
    }

    pub fn len(&self) -> usize {
        self.len
    }
    pub fn is_empty(&self) -> bool {
        self.len == 0
    }
    pub fn capacity(&self) -> usize {
        match &self.storage {
            Storage::Heap(bytes) => bytes.len(),
            Storage::Pages(pages) => pages.capacity,
        }
    }

    pub fn is_page_backed(&self) -> bool {
        matches!(self.storage, Storage::Pages(_))
    }

    pub fn try_reserve(&mut self, additional: usize) -> io::Result<()> {
        let capacity = self
            .len
            .checked_add(additional)
            .filter(|&size| size <= isize::MAX as usize)
            .ok_or_else(|| {
                io::Error::new(io::ErrorKind::InvalidInput, "raster capacity overflow")
            })?;
        if capacity > self.capacity() {
            // Unknown-length producers grow with bounded headroom; planned raster
            // producers use with_capacity and allocate once.
            let capacity =
                capacity.max(self.capacity().saturating_add(self.capacity() / 8).max(64));
            let mut replacement = Self::try_with_capacity(capacity)?;
            replacement.len = self.len;
            replacement.copy_from_slice(self);
            *self = replacement;
        }
        Ok(())
    }

    pub fn resize(&mut self, len: usize, value: u8) {
        if len > self.len {
            let old_len = self.len;
            let fresh_capacity = len > self.capacity();
            self.try_reserve(len - old_len)
                .unwrap_or_else(|_| allocation_failed(len));
            self.len = len;
            if !fresh_capacity || value != 0 {
                self[old_len..].fill(value);
            }
        } else {
            self.len = len;
        }
    }

    /// Prepare initialized bytes for a producer that overwrites the complete
    /// output. Retained contents are unspecified, avoiding a redundant clear
    /// during capture recycling. This never exposes uninitialized memory.
    pub fn resize_for_overwrite(&mut self, len: usize) {
        if len > self.len {
            self.try_reserve(len - self.len)
                .unwrap_or_else(|_| allocation_failed(len));
        }
        self.len = len;
    }

    pub fn truncate(&mut self, len: usize) {
        self.len = self.len.min(len);
    }
    pub fn clear(&mut self) {
        self.len = 0;
    }

    pub fn extend_from_slice(&mut self, bytes: &[u8]) {
        let old_len = self.len;
        let len = old_len
            .checked_add(bytes.len())
            .expect("raster length overflow");
        self.try_reserve(bytes.len())
            .unwrap_or_else(|_| allocation_failed(len));
        self.len = len;
        self[old_len..].copy_from_slice(bytes);
    }

    pub fn as_slice(&self) -> &[u8] {
        self
    }
    pub fn as_mut_slice(&mut self) -> &mut [u8] {
        self
    }
}

fn allocation_failed(size: usize) -> ! {
    std::alloc::handle_alloc_error(
        std::alloc::Layout::array::<u8>(size).expect("raster allocation exceeds addressable size"),
    )
}

impl Default for RasterBuffer {
    fn default() -> Self {
        Self::new()
    }
}
impl Clone for RasterBuffer {
    fn clone(&self) -> Self {
        Self::from(self.as_slice())
    }
}
impl Deref for RasterBuffer {
    type Target = [u8];
    fn deref(&self) -> &[u8] {
        match &self.storage {
            Storage::Heap(bytes) => &bytes[..self.len],
            Storage::Pages(pages) => pages.as_slice(self.len),
        }
    }
}
impl DerefMut for RasterBuffer {
    fn deref_mut(&mut self) -> &mut [u8] {
        match &mut self.storage {
            Storage::Heap(bytes) => &mut bytes[..self.len],
            Storage::Pages(pages) => pages.as_mut_slice(self.len),
        }
    }
}
impl AsRef<[u8]> for RasterBuffer {
    fn as_ref(&self) -> &[u8] {
        self
    }
}
impl From<Vec<u8>> for RasterBuffer {
    fn from(mut bytes: Vec<u8>) -> Self {
        // Imported vectors can have been truncated while retaining a large
        // heap allocation. Rebuild from live bytes so those allocations are
        // released instead of being initialized and retained as small rasters.
        if bytes.capacity() >= MIN_PAGE_BUFFER_BYTES {
            return Self::from(bytes.as_slice());
        }
        let len = bytes.len();
        bytes.resize(bytes.capacity(), 0);
        Self {
            storage: Storage::Heap(bytes),
            len,
        }
    }
}
impl From<&[u8]> for RasterBuffer {
    fn from(bytes: &[u8]) -> Self {
        if bytes.len() < MIN_PAGE_BUFFER_BYTES {
            // The copy initializes every exposed capacity byte. Avoid clearing
            // the heap destination before replacing its complete contents.
            return Self {
                storage: Storage::Heap(bytes.to_vec()),
                len: bytes.len(),
            };
        }
        let mut buffer = Self::zeroed(bytes.len());
        buffer.copy_from_slice(bytes);
        buffer
    }
}
impl<const N: usize> From<[u8; N]> for RasterBuffer {
    fn from(bytes: [u8; N]) -> Self {
        Self::from(bytes.as_slice())
    }
}
impl fmt::Debug for RasterBuffer {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("RasterBuffer")
            .field("len", &self.len)
            .field("capacity", &self.capacity())
            .field("page_backed", &self.is_page_backed())
            .finish()
    }
}
impl<T: AsRef<[u8]> + ?Sized> PartialEq<T> for RasterBuffer {
    fn eq(&self, other: &T) -> bool {
        self.as_slice() == other.as_ref()
    }
}
impl Eq for RasterBuffer {}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;
    #[test]
    fn threshold_growth_shrink_and_copy_on_write_keep_storage_policy() {
        let mut small = RasterBuffer::from([1, 2, 3]);
        assert!(!small.is_page_backed());
        small.resize(MIN_PAGE_BUFFER_BYTES + 7, 0x5a);
        assert!(small.is_page_backed());
        assert_eq!(&small[..3], &[1, 2, 3]);
        let pointer = small.as_ptr();
        small.truncate(3);
        small.resize(10, 0x7f);
        assert_eq!(pointer, small.as_ptr());
        assert_eq!(&small[3..], &[0x7f; 7]);
        small.resize(MIN_PAGE_BUFFER_BYTES, 0);
        let original = Arc::new(small);
        let mut copy = original.clone();
        Arc::make_mut(&mut copy)[0] = 99;
        assert_eq!(original[0], 1);
        assert_eq!(copy[0], 99);
        assert_ne!(original.as_ptr(), copy.as_ptr());
        assert_eq!(original.is_page_backed(), copy.is_page_backed());
    }
    #[test]
    fn reserve_failure_preserves_pixels_and_capacity() {
        let mut buffer = RasterBuffer::from([1, 2, 3]);
        assert!(buffer.try_reserve(usize::MAX).is_err());
        assert_eq!(buffer, [1, 2, 3]);
        assert_eq!(buffer.capacity(), 3);
    }

    #[test]
    fn truncated_vector_import_discards_oversized_heap_capacity() {
        let mut bytes = Vec::with_capacity(MIN_PAGE_BUFFER_BYTES * 2);
        bytes.extend_from_slice(&[17, 43, 91]);
        let buffer = RasterBuffer::from(bytes);
        assert_eq!(buffer, [17, 43, 91]);
        assert_eq!(buffer.len(), 3);
        assert!(buffer.capacity() < MIN_PAGE_BUFFER_BYTES);
        assert!(!buffer.is_page_backed());

        let empty = RasterBuffer::from(Vec::with_capacity(MIN_PAGE_BUFFER_BYTES));
        assert!(empty.is_empty());
        assert_eq!(empty.capacity(), 0);
    }

    #[test]
    fn copied_rasters_preserve_pixels_storage_threshold_and_initialized_capacity() {
        for len in [
            0,
            3,
            MIN_PAGE_BUFFER_BYTES - 1,
            MIN_PAGE_BUFFER_BYTES,
            MIN_PAGE_BUFFER_BYTES + 7,
        ] {
            let pixels: Vec<u8> = (0..len).map(|index| (index % 251) as u8).collect();
            let imported = RasterBuffer::from(pixels.as_slice());
            let cloned = imported.clone();
            for mut buffer in [imported, cloned] {
                assert_eq!(buffer, pixels);
                assert_eq!(buffer.is_page_backed(), len >= MIN_PAGE_BUFFER_BYTES);
                let capacity = buffer.capacity();
                buffer.resize_for_overwrite(capacity);
                assert_eq!(&buffer[..len], pixels.as_slice());
                assert!(buffer[len..].iter().all(|&byte| byte == 0));
                buffer.truncate(len / 2);
                buffer.resize(len, 0x5a);
                assert_eq!(&buffer[..len / 2], &pixels[..len / 2]);
                assert!(buffer[len / 2..].iter().all(|&byte| byte == 0x5a));
            }
        }

        let mut large = RasterBuffer::zeroed(MIN_PAGE_BUFFER_BYTES);
        large[..3].copy_from_slice(&[17, 43, 91]);
        large.truncate(3);
        let compact = large.clone();
        assert_eq!(compact, [17, 43, 91]);
        assert_eq!(compact.capacity(), 3);
        assert!(!compact.is_page_backed());
    }
}
