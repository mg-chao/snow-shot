// SPDX-License-Identifier: Apache-2.0
#ifndef SNOW_MEMORY_PIXEL_BUFFER_H
#define SNOW_MEMORY_PIXEL_BUFFER_H

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace snow::memory {

// Small images benefit from heap size classes. Megabyte-sized rasters instead
// own whole VM regions, so their last owner returns pages without waiting for
// allocator cache eviction. Keep this policy paired across allocation/release.
inline constexpr std::size_t kMappedPixelBufferMinimum = 1024 * 1024;

inline void releasePixelBuffer(std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr)
        return;
    if (size < kMappedPixelBufferMinimum) {
        std::free(data);
        return;
    }
#if defined(_WIN32)
    VirtualFree(data, 0, MEM_RELEASE);
#else
    munmap(data, size);
#endif
}

namespace detail {
struct PixelBufferDeleter {
    std::size_t size = 0;
    void operator()(std::uint8_t* data) const noexcept {
        releasePixelBuffer(data, size);
    }
};
} // namespace detail

using PixelBuffer = std::unique_ptr<std::uint8_t[], detail::PixelBufferDeleter>;

// Zero-initialized, exclusively owned bytes. Failure returns a null buffer;
// never fall back to a caching heap for a failed large VM allocation.
[[nodiscard]] inline PixelBuffer allocatePixelBuffer(std::size_t size) noexcept {
    if (size == 0 || size > PTRDIFF_MAX)
        return {};
    void* data;
    if (size < kMappedPixelBufferMinimum) {
        data = std::calloc(size, 1);
    } else {
#if defined(_WIN32)
        data = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
        data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (data == MAP_FAILED)
            return {};
#endif
    }
    return PixelBuffer(static_cast<std::uint8_t*>(data), detail::PixelBufferDeleter{size});
}
} // namespace snow::memory
#endif
