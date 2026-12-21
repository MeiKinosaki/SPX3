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

    struct DirtyMethod {
        std::uint32_t method = 0;
        std::uint32_t value = 0;
    };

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

    // Apply a packet's method writes only after every offset validates.
    // Duplicate offsets are allowed and retain input order, matching FIFO writes.
    bool WriteBatch(const DirtyMethod* writes, std::size_t count) noexcept {
        if (count != 0U && !writes) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if ((writes[i].method & 3U) != 0U || writes[i].method >= kRegisterBytes)
                return false;
        }
        for (std::size_t i = 0; i < count; ++i)
            Write(writes[i].method, writes[i].value);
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

    // Consume a stable snapshot of dirty method indices. The caller can then
    // read each current register value and acknowledge it with ClearDirty().
    // Returning the required count lets renderers size work without allocation.
    std::size_t CollectDirty(std::uint32_t* methods, std::size_t capacity) const noexcept {
        std::size_t count = 0;
        for (std::size_t word = 0; word < dirty_.size(); ++word) {
            std::uint64_t bits = dirty_[word];
            while (bits) {
                unsigned bit = 0;
                for (std::uint64_t probe = bits; (probe & 1U) == 0U; probe >>= 1U) ++bit;
                if (count < capacity && methods)
                    methods[count] = static_cast<std::uint32_t>((word * 64U + bit) * 4U);
                ++count;
                bits &= bits - 1U;
            }
        }
        return count;
    }

    // Copies method/value pairs from the dirty set in one pass. The return
    // value is the total number available, even when capacity is smaller; only
    // the first capacity entries are written. Dirty bits are not cleared here.
    std::size_t CollectDirtyWrites(DirtyMethod* writes, std::size_t capacity) const noexcept {
        std::size_t count = 0;
        for (std::size_t word = 0; word < dirty_.size(); ++word) {
            std::uint64_t bits = dirty_[word];
            while (bits) {
                unsigned bit = 0;
                for (std::uint64_t probe = bits; (probe & 1U) == 0U; probe >>= 1U) ++bit;
                const std::size_t index = word * 64U + bit;
                if (count < capacity && writes) {
                    writes[count].method = static_cast<std::uint32_t>(index * 4U);
                    writes[count].value = registers_[index];
                }
                ++count;
                bits &= bits - 1U;
            }
        }
        return count;
    }

    // Renderer acknowledges a method after consuming its latest value.
    bool ClearDirty(std::uint32_t method) noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes)
            return false;
        const std::size_t index = method / 4U;
        dirty_[index / 64U] &= ~(std::uint64_t(1) << (index % 64U));
        return true;
    }

    // Acknowledge a batch only when every supplied method offset is valid.
    // Validation is completed before any dirty bit is cleared, avoiding a
    // partially acknowledged batch when a caller passes malformed input.
    bool ClearDirtyBatch(const std::uint32_t* methods, std::size_t count) noexcept {
        if (count != 0 && !methods)
            return false;
        for (std::size_t i = 0; i < count; ++i) {
            if ((methods[i] & 3U) != 0 || methods[i] >= kRegisterBytes)
                return false;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t index = methods[i] / 4U;
            dirty_[index / 64U] &= ~(std::uint64_t(1) << (index % 64U));
        }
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
