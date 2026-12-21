#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include "platform_target.h"

namespace spx3::memory {
constexpr std::uint64_t kLowMemoryTargetBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxIsoReadBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxCoverSourcePixels = 16U * 1024U * 1024U;
constexpr std::size_t kMaxCoverCacheBytes = 24U * 1024U * 1024U;
constexpr std::size_t kMaxCachedCoverBitmaps = 128U;
constexpr std::size_t kPressureCoverCacheLimit = 32U;
constexpr std::size_t kCoverBitmapBytes = 128U * 176U * 4U;
constexpr std::size_t kMaxIoChunkBytes = 1U * 1024U * 1024U;
constexpr std::size_t kMaxParamSfoBytes = 4U * 1024U * 1024U;
constexpr std::uint64_t kMemoryWarningBytes = 3ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMemoryWarningClearBytes = 2800ULL * 1024ULL * 1024ULL;
constexpr std::size_t kDefaultWorkingSetBudgetBytes = platform::DefaultTrackedMemoryBudget();
enum class MemoryProfile { Economy, Balanced, Performance };
struct MemoryProfileLimits {
    std::size_t cover_count;
    std::size_t iso_read_bytes;
    std::size_t io_chunk_bytes;
    std::size_t tracked_budget_bytes;
};
constexpr MemoryProfileLimits LimitsForProfile(MemoryProfile profile) noexcept {
    switch (profile) {
    case MemoryProfile::Economy: return {24U, 4U*1024U*1024U, 256U*1024U, 256U*1024U*1024U};
    case MemoryProfile::Performance: return {128U, 16U*1024U*1024U, 1024U*1024U, 768U*1024U*1024U};
    case MemoryProfile::Balanced:
    default: return {64U, 8U*1024U*1024U, 512U*1024U, 512U*1024U*1024U};
    }
}

struct MemorySnapshot { std::size_t tracked_bytes=0, peak_tracked_bytes=0, allocation_count=0; bool budget_exceeded=false; };
class BudgetTracker {
public:
 explicit constexpr BudgetTracker(std::size_t budget=kDefaultWorkingSetBudgetBytes) noexcept : budget_(budget) {}
 bool TryAcquire(std::size_t bytes) noexcept { if(bytes>budget_ || current_>budget_-bytes){ exceeded_=true; return false; } current_+=bytes; if(current_>peak_) peak_=current_; ++allocations_; return true; }
 void Release(std::size_t bytes) noexcept { current_=bytes>current_?0:current_-bytes; }
 MemorySnapshot Snapshot() const noexcept { return {current_,peak_,allocations_,exceeded_}; }
private: std::size_t budget_,current_=0,peak_=0,allocations_=0; bool exceeded_=false;
};


constexpr std::size_t kPressureIsoReadBytes = 1U * 1024U * 1024U;
constexpr std::size_t kPressureIoChunkBytes = 64U * 1024U;
constexpr std::size_t kCriticalCoverCacheLimit = 8U;
struct AdaptiveMemoryLimits {
    std::size_t cover_count;
    std::size_t iso_read_bytes;
    std::size_t io_chunk_bytes;
    bool defer_background_work;
};
constexpr AdaptiveMemoryLimits LimitsForRuntime(MemoryProfile profile, bool memoryPressure) noexcept {
    const auto base = LimitsForProfile(profile);
    return memoryPressure
        ? AdaptiveMemoryLimits{kCriticalCoverCacheLimit, kPressureIsoReadBytes,
                               kPressureIoChunkBytes, true}
        : AdaptiveMemoryLimits{base.cover_count, base.iso_read_bytes,
                               base.io_chunk_bytes, false};
}
constexpr std::uint64_t kMemoryPressureEnterBytes = 768ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMemoryPressureExitBytes = 640ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kAvailableMemoryPressureEnterBytes = 512ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kAvailableMemoryPressureExitBytes = 768ULL * 1024ULL * 1024ULL;
constexpr bool UpdateMemoryPressureHysteresis(bool active, std::uint64_t workingSetBytes) noexcept {
    return active ? workingSetBytes > kMemoryPressureExitBytes
                  : workingSetBytes >= kMemoryPressureEnterBytes;
}
constexpr bool UpdateMemoryPressureFromSystem(bool active, std::uint64_t workingSetBytes,
                                               std::uint64_t availablePhysicalBytes) noexcept {
    if (active)
        return workingSetBytes > kMemoryPressureExitBytes ||
               availablePhysicalBytes < kAvailableMemoryPressureExitBytes;
    return workingSetBytes >= kMemoryPressureEnterBytes ||
           availablePhysicalBytes <= kAvailableMemoryPressureEnterBytes;
}

constexpr std::size_t CoverCountLimitForProfile(MemoryProfile profile, bool memoryPressure) noexcept {
    const std::size_t configured = LimitsForProfile(profile).cover_count;
    return memoryPressure ? (configured < kPressureCoverCacheLimit ? configured : kPressureCoverCacheLimit) : configured;
}
constexpr std::size_t IsoReadLimitForProfile(MemoryProfile profile) noexcept {
    return LimitsForProfile(profile).iso_read_bytes;
}
constexpr bool IsMemoryWarningLevel(std::uint64_t workingSetBytes) noexcept { return workingSetBytes >= kMemoryWarningBytes; }
constexpr bool UpdateMemoryPressure(bool currentlyActive, std::uint64_t workingSetBytes) noexcept { return currentlyActive ? workingSetBytes > kMemoryWarningClearBytes : IsMemoryWarningLevel(workingSetBytes); }
constexpr std::size_t CoverCacheLimitForWorkingSet(std::uint64_t workingSetBytes) noexcept { return IsMemoryWarningLevel(workingSetBytes) ? kPressureCoverCacheLimit : kMaxCachedCoverBitmaps; }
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
