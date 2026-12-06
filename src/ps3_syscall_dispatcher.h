#pragma once
#include "ppu_interpreter.h"
#include <cstdint>
#include <unordered_map>

namespace spx3::kernel {
constexpr std::uint64_t kCellEnosys = 0x80010003ULL;

// The dispatcher deliberately registers only services with implemented semantics.
// Unknown LV2 syscall IDs return CELL_ENOSYS; they are never reported as successful.
class SyscallDispatcher {
public:
    using Handler = bool (*)(ppu::State&, void*) noexcept;
    bool Register(std::uint64_t id, Handler handler, void* context = nullptr) {
        if (!handler) return false;
        entries_[id] = Entry{handler, context};
        return true;
    }
    bool Unregister(std::uint64_t id) { return entries_.erase(id) != 0; }
    bool Dispatch(ppu::State& state) const noexcept {
        const auto it = entries_.find(state.gpr[11]);
        if (it == entries_.end()) {
            state.gpr[3] = kCellEnosys;
            return true;
        }
        if (!it->second.handler(state, it->second.context)) {
            state.gpr[3] = kCellEnosys;
        }
        return true;
    }
    std::size_t RegisteredCount() const noexcept { return entries_.size(); }
private:
    struct Entry { Handler handler; void* context; };
    std::unordered_map<std::uint64_t, Entry> entries_;
};
} // namespace spx3::kernel
