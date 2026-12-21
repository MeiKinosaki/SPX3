#pragma once

#include <cstddef>
#include <cstdint>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace spx3::platform {

enum class OperatingSystem : std::uint8_t {
    Windows, Linux, Android, IOS, MacOS, Xbox360, Unknown
};
enum class CpuArchitecture : std::uint8_t { X86_64, X86, Arm64, Arm32, PowerPC, Unknown };

#if defined(_XBOX) || defined(__XENON__)
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::Xbox360;
#elif defined(__ANDROID__)
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::Android;
#elif defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::IOS;
#elif defined(_WIN32)
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::Windows;
#elif defined(__linux__)
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::Linux;
#elif defined(__APPLE__)
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::MacOS;
#else
inline constexpr OperatingSystem kOperatingSystem = OperatingSystem::Unknown;
#endif

#if defined(__x86_64__) || defined(_M_X64)
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::X86_64;
#elif defined(__i386__) || defined(_M_IX86)
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::X86;
#elif defined(__aarch64__) || defined(_M_ARM64)
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::Arm64;
#elif defined(__arm__) || defined(_M_ARM)
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::Arm32;
#elif defined(__powerpc__) || defined(__PPC__) || defined(_M_PPC)
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::PowerPC;
#else
inline constexpr CpuArchitecture kCpuArchitecture = CpuArchitecture::Unknown;
#endif

constexpr const char* OperatingSystemName(OperatingSystem value) noexcept {
    switch (value) {
    case OperatingSystem::Windows: return "Windows";
    case OperatingSystem::Linux: return "Linux";
    case OperatingSystem::Android: return "Android";
    case OperatingSystem::IOS: return "iOS";
    case OperatingSystem::MacOS: return "macOS";
    case OperatingSystem::Xbox360: return "Xbox 360";
    default: return "Unknown";
    }
}
constexpr const char* CpuArchitectureName(CpuArchitecture value) noexcept {
    switch (value) {
    case CpuArchitecture::X86_64: return "x86-64";
    case CpuArchitecture::X86: return "x86";
    case CpuArchitecture::Arm64: return "ARM64";
    case CpuArchitecture::Arm32: return "ARM32";
    case CpuArchitecture::PowerPC: return "PowerPC/Xenon";
    default: return "unknown";
    }
}

// Conservative default for handheld/mobile and low-memory desktop targets.
// This is a policy budget, not a reservation of physical RAM.
constexpr std::size_t DefaultTrackedMemoryBudget(std::size_t physicalRamBytes = 0) noexcept {
    constexpr std::size_t MiB = 1024U * 1024U;
    if (physicalRamBytes != 0 && physicalRamBytes <= 4ULL * 1024ULL * MiB)
        return 192U * MiB;
    if (kOperatingSystem == OperatingSystem::Android || kOperatingSystem == OperatingSystem::IOS)
        return 256U * MiB;
    if (kOperatingSystem == OperatingSystem::Xbox360)
        return 96U * MiB;
    return 512U * MiB;
}

constexpr bool HasX86AvxBaseline() noexcept {
    // The generic x86-64 target intentionally does not require AVX/AVX2.
    return false;
}

} // namespace spx3::platform
