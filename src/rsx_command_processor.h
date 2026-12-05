#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace spx3::rsx {

// Bounded front-end for the RSX FIFO method stream. This is not a rasterizer:
// it validates packets and records method state for later GPU/backend stages.
class CommandProcessor {
public:
    static constexpr std::size_t kRegisterBytes = 0x2000;
    static constexpr std::size_t kRegisterCount = kRegisterBytes / 4;
    enum class Result { Complete, TruncatedPacket, InvalidMethod, RegisterOverflow };

    Result Submit(const std::vector<std::uint32_t>& words) noexcept {
        std::size_t cursor = 0;
        while (cursor < words.size()) {
            const std::uint32_t header = words[cursor++];
            const std::uint32_t method = header & 0x1ffcU;
            const std::size_t count = (header >> 18U) & 0x7ffU;
            const bool nonIncrement = (header & 0x40000000U) != 0;
            if (count == 0) return Result::InvalidMethod;
            if ((method & 3U) != 0) return Result::InvalidMethod;
            const std::size_t index = method / 4U;
            if (index >= kRegisterCount) return Result::RegisterOverflow;
            if (count > words.size() - cursor) return Result::TruncatedPacket;
            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t target = index + (nonIncrement ? 0U : i);
                if (target >= kRegisterCount) return Result::RegisterOverflow;
                registers_[target] = words[cursor++];
                ++writes_;
            }
        }
        return Result::Complete;
    }

    std::uint32_t ReadMethod(std::uint32_t method) const noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes) return 0;
        return registers_[method / 4U];
    }
    std::uint64_t MethodWriteCount() const noexcept { return writes_; }
    void Reset() noexcept { registers_.fill(0); writes_ = 0; }

private:
    std::array<std::uint32_t, kRegisterCount> registers_{};
    std::uint64_t writes_ = 0;
};

} // namespace spx3::rsx
