#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace spx3::rsx {

// Graphics-API-independent mirror of validated RSX method writes. This is a
// state-transfer boundary for a future renderer, not a hardware register map.
class MethodState {
public:
    static constexpr std::size_t kRegisterBytes = 0x2000;
    static constexpr std::size_t kRegisterCount = kRegisterBytes / 4;
    static constexpr std::size_t kDirtyWordCount = (kRegisterCount + 63) / 64;

    bool Write(std::uint32_t method, std::uint32_t value) noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes)
            return false;
        const std::size_t index = method / 4U;
        if (registers_[index] != value) {
            registers_[index] = value;
            dirty_[index / 64U] |= (std::uint64_t(1) << (index % 64U));
            ++generation_;
        }
        return true;
    }

    std::uint32_t Read(std::uint32_t method) const noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes)
            return 0;
        return registers_[method / 4U];
    }

    bool IsDirty(std::uint32_t method) const noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes)
            return false;
        const std::size_t index = method / 4U;
        return (dirty_[index / 64U] & (std::uint64_t(1) << (index % 64U))) != 0;
    }

    // Renderer acknowledges a method after consuming its latest value.
    bool ClearDirty(std::uint32_t method) noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes)
            return false;
        const std::size_t index = method / 4U;
        dirty_[index / 64U] &= ~(std::uint64_t(1) << (index % 64U));
        return true;
    }

    const std::array<std::uint32_t, kRegisterCount>& Registers() const noexcept {
        return registers_;
    }
    std::uint64_t Generation() const noexcept { return generation_; }

    void Reset() noexcept {
        registers_.fill(0);
        dirty_.fill(0);
        generation_ = 0;
    }

    static void OnMethodWrite(std::uint32_t method, std::uint32_t value,
                              void* context) noexcept {
        if (context)
            static_cast<MethodState*>(context)->Write(method, value);
    }

private:
    std::array<std::uint32_t, kRegisterCount> registers_{};
    std::array<std::uint64_t, kDirtyWordCount> dirty_{};
    std::uint64_t generation_ = 0;
};

} // namespace spx3::rsx
