#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <vector>

namespace spx3::spu {

constexpr std::size_t kLocalStoreSize = 256U * 1024U;
constexpr std::size_t kRegisterCount = 128U;
constexpr std::size_t kRegisterBytes = 16U;

struct Register128 {
    std::array<std::uint8_t, kRegisterBytes> bytes{};
};

class State {
public:
    State() : local_store_(kLocalStoreSize, 0) {}

    void ClearLocalStore() noexcept { std::fill(local_store_.begin(), local_store_.end(), 0); }

    std::uint32_t pc() const noexcept { return pc_; }
    void set_pc(std::uint32_t value) noexcept { pc_ = value & ~3U; }

    const Register128& reg(std::size_t index) const noexcept {
        return registers_[index % kRegisterCount];
    }
    void set_reg(std::size_t index, const Register128& value) noexcept {
        registers_[index % kRegisterCount] = value;
    }

    // Executes one 32-bit-lane vector add (SPU AI/A semantics without decode).
    void ExecuteAddWord(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t lane = 0; lane < 4; ++lane) {
            const std::size_t offset = lane * 4;
            const std::uint32_t av =
                (static_cast<std::uint32_t>(a.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(a.bytes[offset + 3]);
            const std::uint32_t bv =
                (static_cast<std::uint32_t>(b.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(b.bytes[offset + 3]);
            const std::uint32_t sum = av + bv;
            result.bytes[offset] = static_cast<std::uint8_t>(sum >> 24U);
            result.bytes[offset + 1] = static_cast<std::uint8_t>(sum >> 16U);
            result.bytes[offset + 2] = static_cast<std::uint8_t>(sum >> 8U);
            result.bytes[offset + 3] = static_cast<std::uint8_t>(sum);
        }
        registers_[target % kRegisterCount] = result;
    }

    void ExecuteAnd(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t i = 0; i < kRegisterBytes; ++i)
            result.bytes[i] = static_cast<std::uint8_t>(a.bytes[i] & b.bytes[i]);
        registers_[target % kRegisterCount] = result;
    }

    void ExecuteSubWord(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t lane = 0; lane < 4; ++lane) {
            const std::size_t offset = lane * 4;
            const std::uint32_t av =
                (static_cast<std::uint32_t>(a.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(a.bytes[offset + 3]);
            const std::uint32_t bv =
                (static_cast<std::uint32_t>(b.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(b.bytes[offset + 3]);
            const std::uint32_t difference = av - bv;
            result.bytes[offset] = static_cast<std::uint8_t>(difference >> 24U);
            result.bytes[offset + 1] = static_cast<std::uint8_t>(difference >> 16U);
            result.bytes[offset + 2] = static_cast<std::uint8_t>(difference >> 8U);
            result.bytes[offset + 3] = static_cast<std::uint8_t>(difference);
        }
        registers_[target % kRegisterCount] = result;
    }

    void ExecuteOr(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t i = 0; i < kRegisterBytes; ++i)
            result.bytes[i] = static_cast<std::uint8_t>(a.bytes[i] | b.bytes[i]);
        registers_[target % kRegisterCount] = result;
    }

    // Compare four unsigned 32-bit lanes for equality; true lanes become 0xFFFFFFFF.
    void ExecuteCompareEqualWord(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t lane = 0; lane < 4; ++lane) {
            const std::size_t offset = lane * 4;
            const std::uint32_t av =
                (static_cast<std::uint32_t>(a.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(a.bytes[offset + 3]);
            const std::uint32_t bv =
                (static_cast<std::uint32_t>(b.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(b.bytes[offset + 3]);
            const std::uint32_t mask = av == bv ? 0xFFFFFFFFU : 0U;
            result.bytes[offset] = static_cast<std::uint8_t>(mask >> 24U);
            result.bytes[offset + 1] = static_cast<std::uint8_t>(mask >> 16U);
            result.bytes[offset + 2] = static_cast<std::uint8_t>(mask >> 8U);
            result.bytes[offset + 3] = static_cast<std::uint8_t>(mask);
        }
        registers_[target % kRegisterCount] = result;
    }

    // Signed four-lane greater-than comparison; true lanes become 0xFFFFFFFF.
    void ExecuteCompareGreaterSignedWord(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t lane = 0; lane < 4; ++lane) {
            const std::size_t offset = lane * 4;
            const std::uint32_t au =
                (static_cast<std::uint32_t>(a.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(a.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(a.bytes[offset + 3]);
            const std::uint32_t bu =
                (static_cast<std::uint32_t>(b.bytes[offset]) << 24U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 1]) << 16U) |
                (static_cast<std::uint32_t>(b.bytes[offset + 2]) << 8U) |
                static_cast<std::uint32_t>(b.bytes[offset + 3]);
            const std::int32_t av = static_cast<std::int32_t>(au);
            const std::int32_t bv = static_cast<std::int32_t>(bu);
            const std::uint32_t mask = av > bv ? 0xFFFFFFFFU : 0U;
            result.bytes[offset] = static_cast<std::uint8_t>(mask >> 24U);
            result.bytes[offset + 1] = static_cast<std::uint8_t>(mask >> 16U);
            result.bytes[offset + 2] = static_cast<std::uint8_t>(mask >> 8U);
            result.bytes[offset + 3] = static_cast<std::uint8_t>(mask);
        }
        registers_[target % kRegisterCount] = result;
    }

    void ExecuteXor(std::size_t target, std::size_t lhs, std::size_t rhs) noexcept {
        Register128 result{};
        const auto& a = registers_[lhs % kRegisterCount];
        const auto& b = registers_[rhs % kRegisterCount];
        for (std::size_t i = 0; i < kRegisterBytes; ++i)
            result.bytes[i] = static_cast<std::uint8_t>(a.bytes[i] ^ b.bytes[i]);
        registers_[target % kRegisterCount] = result;
    }

    bool ReadLocalStore(std::uint32_t address, void* output, std::size_t size) const noexcept {
        if (output == nullptr || size == 0 || address > kLocalStoreSize ||
            size > kLocalStoreSize - address) return false;
        auto* dst = static_cast<std::uint8_t*>(output);
        for (std::size_t i = 0; i < size; ++i) dst[i] = local_store_[address + i];
        return true;
    }

    bool WriteLocalStore(std::uint32_t address, const void* input, std::size_t size) noexcept {
        if (input == nullptr || size == 0 || address > kLocalStoreSize ||
            size > kLocalStoreSize - address) return false;
        const auto* src = static_cast<const std::uint8_t*>(input);
        for (std::size_t i = 0; i < size; ++i) local_store_[address + i] = src[i];
        return true;
    }

    bool ReadLocalStore128(std::uint32_t address, Register128& value) const noexcept {
        return ReadLocalStore(address, value.bytes.data(), value.bytes.size());
    }

    bool WriteLocalStore128(std::uint32_t address, const Register128& value) noexcept {
        return WriteLocalStore(address, value.bytes.data(), value.bytes.size());
    }

    bool ReadLocalStore32(std::uint32_t address, std::uint32_t& value) const noexcept {
        if ((address & 3U) != 0U) return false;
        std::uint8_t bytes[4]{};
        if (!ReadLocalStore(address, bytes, sizeof(bytes))) return false;
        value = (static_cast<std::uint32_t>(bytes[0]) << 24U) |
                (static_cast<std::uint32_t>(bytes[1]) << 16U) |
                (static_cast<std::uint32_t>(bytes[2]) << 8U) |
                static_cast<std::uint32_t>(bytes[3]);
        return true;
    }

    bool WriteLocalStore32(std::uint32_t address, std::uint32_t value) noexcept {
        if ((address & 3U) != 0U) return false;
        const std::uint8_t bytes[4] = {
            static_cast<std::uint8_t>(value >> 24U),
            static_cast<std::uint8_t>(value >> 16U),
            static_cast<std::uint8_t>(value >> 8U),
            static_cast<std::uint8_t>(value)
        };
        return WriteLocalStore(address, bytes, sizeof(bytes));
    }

private:
    std::array<Register128, kRegisterCount> registers_{};
    std::vector<std::uint8_t> local_store_;
    std::uint32_t pc_ = 0;
};

} // namespace spx3::spu
