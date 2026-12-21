#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "rsx_method_state.h"

namespace spx3::rsx {

// Incremental RSX FIFO method decoder. Incomplete packets are retained between
// submissions; register state changes only after a complete packet validates.
class CommandProcessor {
public:
    static constexpr std::size_t kRegisterBytes = 0x2000;
    static constexpr std::size_t kRegisterCount = kRegisterBytes / 4;
    static constexpr std::size_t kMaximumPacketWords = 2048;
    enum class Result { Complete, TruncatedPacket, InvalidMethod, RegisterOverflow, UnsupportedPacketType };

    using MethodWriteHandler = void (*)(std::uint32_t method, std::uint32_t value, void* context) noexcept;

    // Allows the RSX frontend to observe decoded method writes without coupling
    // this FIFO parser to a graphics API or allocating per packet.
    void SetMethodWriteHandler(MethodWriteHandler handler, void* context = nullptr) noexcept {
        writeHandler_ = handler;
        writeContext_ = context;
    }

    // Directly mirror validated FIFO writes into the renderer-facing method
    // state. The caller owns the MethodState lifetime and must detach it before
    // destroying that object.
    void AttachMethodState(MethodState& state) noexcept {
        SetMethodWriteHandler(&MethodState::OnMethodWrite, &state);
    }
    void DetachMethodState() noexcept {
        SetMethodWriteHandler(nullptr, nullptr);
    }

    Result Submit(const std::vector<std::uint32_t>& words) noexcept {
        return Submit(words.data(), words.size());
    }

    // Pointer/count entry point avoids requiring callers to build a temporary
    // vector for command streams already stored in a bounded or mapped buffer.
    Result Submit(const std::uint32_t* words, std::size_t wordCount) noexcept {
        if (wordCount != 0U && !words) return Result::InvalidMethod;
        std::size_t cursor = 0;
        while (cursor < wordCount || pendingCount_ != 0) {
            if (pendingCount_ == 0) {
                const std::uint32_t header = words[cursor++];
                // Bit 31 selects a FIFO control-flow packet (jump/call), not a
                // method-write packet. Do not decode its payload as registers.
                if ((header & 0x80000000U) != 0)
                    return Result::UnsupportedPacketType;
                const std::size_t count = (header >> 18U) & 0x7ffU;
                if (count == 0) return Result::InvalidMethod;
                pending_[0] = header;
                pendingCount_ = 1;
                pendingExpected_ = count + 1U;
            }

            const std::size_t needed = pendingExpected_ - pendingCount_;
            const std::size_t available = wordCount - cursor;
            const std::size_t copied = needed < available ? needed : available;
            for (std::size_t i = 0; i < copied; ++i)
                pending_[pendingCount_ + i] = words[cursor + i];
            pendingCount_ += copied;
            cursor += copied;

            if (pendingCount_ != pendingExpected_)
                return Result::TruncatedPacket;

            const Result result = ApplyPacket(pending_.data(), pendingExpected_);
            pendingCount_ = 0;
            pendingExpected_ = 0;
            if (result != Result::Complete) return result;
        }
        return Result::Complete;
    }

    std::uint32_t ReadMethod(std::uint32_t method) const noexcept {
        if ((method & 3U) != 0 || method >= kRegisterBytes) return 0;
        return registers_[method / 4U];
    }
    std::uint64_t MethodWriteCount() const noexcept { return writes_; }
    std::size_t PendingWordCount() const noexcept { return pendingCount_; }
    void Reset() noexcept {
        registers_.fill(0);
        pending_.fill(0);
        pendingCount_ = 0;
        pendingExpected_ = 0;
        writes_ = 0;
    }

private:
    Result ApplyPacket(const std::uint32_t* packet, std::size_t packetWords) noexcept {
        if (!packet || packetWords < 2) return Result::InvalidMethod;
        const std::uint32_t header = packet[0];
        if ((header & 0x80000000U) != 0)
            return Result::UnsupportedPacketType;
        const std::uint32_t method = header & 0x1ffcU;
        const std::size_t count = (header >> 18U) & 0x7ffU;
        const bool nonIncrement = (header & 0x40000000U) != 0;
        if (count == 0 || count + 1U != packetWords || (method & 3U) != 0)
            return Result::InvalidMethod;
        const std::size_t first = method / 4U;
        const std::size_t last = first + (nonIncrement ? 0U : count - 1U);
        if (first >= kRegisterCount || last >= kRegisterCount)
            return Result::RegisterOverflow;

        // Validate the whole packet before committing any register writes.
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t target = first + (nonIncrement ? 0U : i);
            const std::uint32_t value = packet[i + 1U];
            registers_[target] = value;
            if (writeHandler_)
                writeHandler_(static_cast<std::uint32_t>(target * 4U), value, writeContext_);
        }
        writes_ += count;
        return Result::Complete;
    }

    std::array<std::uint32_t, kRegisterCount> registers_{};
    std::array<std::uint32_t, kMaximumPacketWords> pending_{};
    std::size_t pendingCount_ = 0;
    std::size_t pendingExpected_ = 0;
    std::uint64_t writes_ = 0;
    MethodWriteHandler writeHandler_ = nullptr;
    void* writeContext_ = nullptr;
};

} // namespace spx3::rsx
