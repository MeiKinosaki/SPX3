#pragma once

#include <cstdint>
#include <vector>

#include "rsx_command_processor.h"
#include "rsx_method_state.h"

namespace spx3::rsx {

// Connects FIFO packet decoding to the API-independent RSX method-state mirror.
// Register values are preserved as raw method writes; semantic decoding remains
// the responsibility of later, method-specific RSX components.
class CommandPipeline {
public:
    using Result = CommandProcessor::Result;

    CommandPipeline() noexcept {
        processor_.SetMethodWriteHandler(&MethodState::OnMethodWrite, &state_);
    }

    Result Submit(const std::vector<std::uint32_t>& words) noexcept {
        return processor_.Submit(words);
    }

    std::uint32_t ReadMethod(std::uint32_t method) const noexcept {
        return state_.Read(method);
    }

    bool IsDirty(std::uint32_t method) const noexcept {
        return state_.IsDirty(method);
    }

    bool ClearDirty(std::uint32_t method) noexcept {
        return state_.ClearDirty(method);
    }

    bool ClearDirtyBatch(const std::uint32_t* methods, std::size_t count) noexcept {
        return state_.ClearDirtyBatch(methods, count);
    }

    std::size_t CollectDirty(std::uint32_t* methods, std::size_t capacity) const noexcept {
        return state_.CollectDirty(methods, capacity);
    }

    std::size_t CollectDirtyWrites(MethodState::DirtyMethod* writes,
                                   std::size_t capacity) const noexcept {
        return state_.CollectDirtyWrites(writes, capacity);
    }

    std::uint64_t Generation() const noexcept {
        return state_.Generation();
    }

    std::size_t PendingWordCount() const noexcept {
        return processor_.PendingWordCount();
    }

    std::uint64_t MethodWriteCount() const noexcept {
        return processor_.MethodWriteCount();
    }

    void Reset() noexcept {
        processor_.Reset();
        state_.Reset();
    }

private:
    MethodState state_{};
    CommandProcessor processor_{};
};

} // namespace spx3::rsx
