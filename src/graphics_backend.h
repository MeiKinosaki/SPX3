#pragma once

#include <cstdint>

namespace spx3::graphics {

struct ApiVersion {
    std::uint16_t major;
    std::uint16_t minor;
};

constexpr ApiVersion kRequiredVulkanVersion{1, 2};
constexpr ApiVersion kRequiredOpenGLVersion{4, 6};

constexpr bool IsVersionAtLeast(ApiVersion actual, ApiVersion required) noexcept {
    return actual.major > required.major ||
        (actual.major == required.major && actual.minor >= required.minor);
}

enum class Backend : std::uint32_t {
    Direct3D11 = 0,
    Direct3D12 = 1,
    Vulkan12 = 2,
    OpenGL46 = 3
};

constexpr bool IsValidBackend(std::uint32_t value) noexcept {
    return value <= static_cast<std::uint32_t>(Backend::OpenGL46);
}

constexpr const wchar_t* BackendName(Backend backend) noexcept {
    switch (backend) {
    case Backend::Direct3D11: return L"Direct3D 11";
    case Backend::Direct3D12: return L"Direct3D 12";
    case Backend::Vulkan12: return L"Vulkan 1.2";
    case Backend::OpenGL46: return L"OpenGL 4.6";
    }
    return L"Desconhecido";
}

// Runtime detection and RSX rendering are not implemented yet.
constexpr bool IsBackendImplemented(Backend) noexcept { return false; }

} // namespace spx3::graphics
