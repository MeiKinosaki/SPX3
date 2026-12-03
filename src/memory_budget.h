#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace spx3::memory {
constexpr std::uint64_t kLowMemoryTargetBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxIsoReadBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxCoverSourcePixels = 16U * 1024U * 1024U;
constexpr std::size_t kMaxCoverCacheBytes = 24U * 1024U * 1024U;
constexpr std::size_t kMaxIoChunkBytes = 1U * 1024U * 1024U;
constexpr std::size_t kMaxParamSfoBytes = 4U * 1024U * 1024U;

constexpr bool IsWithinLimit(std::size_t requested, std::size_t limit) noexcept {
    return requested <= limit;
}

constexpr bool IsSafeImageSize(std::uint32_t width, std::uint32_t height) noexcept {
    if (width == 0 || height == 0) return false;
    return static_cast<std::uint64_t>(width) * height <= kMaxCoverSourcePixels;
}

constexpr std::size_t ClampIoChunk(std::size_t requested) noexcept {
    return requested < kMaxIoChunkBytes ? requested : kMaxIoChunkBytes;
}
}
