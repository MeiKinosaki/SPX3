#pragma once

#include <cstdint>

namespace spx3::graphics {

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

// Selection and persistence only; no RSX renderer is implemented yet.
constexpr bool IsBackendImplemented(Backend) noexcept { return false; }

} // namespace spx3::graphics
