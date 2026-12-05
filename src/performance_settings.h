#pragma once
#include <cstdint>

namespace spx3::performance {

// User-configurable emulation pacing policy. These values are persisted by the UI;
// they do not change host CPU frequency or PS3 clock behavior until connected to
// the scheduler and timing model.
struct Settings {
    std::uint32_t fpsLimit = 0;       // 0 = unlimited
    std::uint32_t clockPercent = 100; // emulated clock scale, not host overclock
    std::uint32_t cycleSkip = 0;      // 0..3
};

constexpr bool IsValidFpsLimit(std::uint32_t value) noexcept {
    return value == 0 || value == 30 || value == 60 || value == 120;
}
constexpr bool IsValidClockPercent(std::uint32_t value) noexcept {
    return value == 75 || value == 90 || value == 100 ||
           value == 110 || value == 125 || value == 150;
}
constexpr bool IsValidCycleSkip(std::uint32_t value) noexcept {
    return value <= 3;
}
constexpr bool SetFpsLimit(Settings& settings, std::uint32_t value) noexcept {
    if (!IsValidFpsLimit(value)) return false;
    settings.fpsLimit = value;
    return true;
}
constexpr bool SetClockPercent(Settings& settings, std::uint32_t value) noexcept {
    if (!IsValidClockPercent(value)) return false;
    settings.clockPercent = value;
    return true;
}
constexpr bool SetCycleSkip(Settings& settings, std::uint32_t value) noexcept {
    if (!IsValidCycleSkip(value)) return false;
    settings.cycleSkip = value;
    return true;
}

} // namespace spx3::performance
