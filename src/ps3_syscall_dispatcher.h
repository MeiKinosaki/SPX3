#pragma once
#include "ppu_interpreter.h"
#include "ps3_address_space.h"
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace spx3::kernel {
constexpr std::uint64_t kCellEnosys = 0x80010003ULL;
constexpr std::uint64_t kCellEinval = 0x80010002ULL;
constexpr std::uint64_t kCellEnomem = 0x80010004ULL;
constexpr std::uint64_t kCellEbusy = 0x8001000AULL;

// The dispatcher deliberately registers only services with implemented semantics.
// Unknown LV2 syscall IDs return CELL_ENOSYS; they are never reported as successful.
struct ProcessIdentity {
    std::uint32_t processId = 1;
    std::uint32_t parentProcessId = 0;
};

struct MemoryServicesContext { memory::AddressSpace* addressSpace = nullptr; };

class SyscallDispatcher {
public:
    static bool ProcessGetPid(ppu::State& state, void* context) noexcept {
        const auto* identity = static_cast<const ProcessIdentity*>(context);
        if (!identity) return false;
        state.gpr[3] = identity->processId;
        return true;
    }
    static bool ProcessGetParentPid(ppu::State& state, void* context) noexcept {
        const auto* identity = static_cast<const ProcessIdentity*>(context);
        if (!identity) return false;
        state.gpr[3] = identity->parentProcessId;
        return true;
    }
    static bool MemoryAllocate(ppu::State& state, void* context) noexcept {
        auto* services = static_cast<MemoryServicesContext*>(context);
        if (!services || !services->addressSpace) return false;
        const auto size = state.gpr[3];
        const auto flags = state.gpr[4];
        const auto output = state.gpr[5];
        const std::uint64_t alignment = flags == 0x200ULL ? 0x10000ULL :
            (flags == 0x400ULL || flags == 0 ? 0x100000ULL : 0ULL);
        if (!alignment || !size || size % alignment != 0 ||
            size > 0xFFFFFFFFULL ||
            !services->addressSpace->IsMapped(output, 4, memory::Access::Write)) {
            state.gpr[3] = kCellEinval;
            return true;
        }
        std::uint32_t address = 0;
        if (!services->addressSpace->Allocate(size, alignment, address)) { state.gpr[3] = kCellEnomem; return true; }
        if (!services->addressSpace->Write32(output, address)) { services->addressSpace->Free(address); state.gpr[3] = kCellEinval; return true; }
        state.gpr[3] = 0;
        return true;
    }
    static bool MemoryFree(ppu::State& state, void* context) noexcept {
        auto* services = static_cast<MemoryServicesContext*>(context);
        if (!services || !services->addressSpace) return false;
        state.gpr[3] = services->addressSpace->Free(state.gpr[3]) ? 0 : kCellEinval;
        return true;
    }
    bool RegisterMemoryServices(MemoryServicesContext& context) {
        return Register(348, &MemoryAllocate, &context) && Register(349, &MemoryFree, &context);
    }
    bool RegisterProcessServices(ProcessIdentity& identity) {
        return Register(1, &ProcessGetPid, &identity) &&
               Register(18, &ProcessGetParentPid, &identity);
    }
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
