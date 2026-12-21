#pragma once
#include "ps3_address_space.h"
#include "spu_interpreter.h"
#include "spu_state.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spx3::spu {

// The retail Cell exposes six usable SPU/SPE execution units.
constexpr std::size_t kMaxRuntimeUnits = 6U;

// Process-owned SPU execution domain. Each SPU has an independent 256 KiB
// local store, register file, channel queues and instruction stream.
class Runtime {
public:
    struct UnitInfo {
        std::uint32_t id = 0;
        std::string name;
        std::uint32_t entry = 0;
        bool active = false;
        bool stopped = false;
        bool channelBlocked = false;
        std::uint32_t stopCode = 0;
        std::uint64_t instructions = 0;
    };
    struct RunSummary {
        std::uint64_t instructions = 0;
        std::uint32_t unitsScheduled = 0;
        std::uint32_t stoppedUnits = 0;
        std::uint32_t faultedUnits = 0;
        std::uint32_t dmaCommandsProcessed = 0;
        std::uint32_t dmaFaults = 0;
    };

    explicit Runtime(memory::AddressSpace& memory) noexcept : memory_(memory) {}

    // Return 0 when all six hardware SPUs are occupied or allocation fails.
    // This prevents malformed guest requests from creating unbounded 256 KiB
    // local stores and interpreter/channel state on low-memory hosts.
    std::uint32_t CreateUnit(const std::string& name, std::uint32_t entry = 0) {
        if (units_.size() >= kMaxRuntimeUnits || nextId_ == 0U) return 0U;
        const std::uint32_t id = nextId_;
        try {
            auto unit = std::make_unique<Unit>();
            unit->info.id = id;
            unit->info.name = name;
            unit->info.entry = entry & ~3U;
            unit->state.set_pc(unit->info.entry);
            unit->cpu = std::make_unique<Interpreter>(unit->state, &memory_);
            unit->cpu->ApplyMemoryPressure(memoryPressure_);
            const auto inserted = units_.emplace(id, std::move(unit));
            if (!inserted.second) return 0U;
        } catch (...) {
            return 0U;
        }
        ++nextId_;
        return id;
    }

    bool DestroyUnit(std::uint32_t id) noexcept {
        return units_.erase(id) != 0;
    }

    void DestroyAll() noexcept { units_.clear(); }

    // Apply host memory pressure to all existing SPUs; newly created units
    // inherit the same state so their DMA queues cannot exceed the reduced cap.
    void ApplyMemoryPressure(bool active) noexcept {
        memoryPressure_ = active;
        for (auto& item : units_) item.second->cpu->ApplyMemoryPressure(active);
    }
    bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }

    bool LoadProgram(std::uint32_t id, std::uint32_t localStoreAddress,
                     const void* bytes, std::size_t size, std::uint32_t entry) noexcept {
        auto* unit = Find(id);
        if (!unit || !bytes || !size || (localStoreAddress & 3U) ||
            (size & 3U) || localStoreAddress > kLocalStoreSize ||
            size > kLocalStoreSize - localStoreAddress) return false;
        if (!unit->state.WriteLocalStore(localStoreAddress, bytes, size)) return false;
        unit->info.entry = entry & ~3U;
        unit->state.set_pc(unit->info.entry);
        unit->cpu->Resume();
        unit->info.active = true;
        unit->info.stopped = false;
        unit->info.channelBlocked = false;
        unit->faulted = false;
        unit->info.stopCode = 0;
        return true;
    }

    bool LoadProgram(std::uint32_t id, const std::vector<std::uint8_t>& bytes,
                     std::uint32_t entry = 0) noexcept {
        return LoadProgram(id, 0, bytes.data(), bytes.size(), entry);
    }

    bool WriteLocalStore(std::uint32_t id, std::uint32_t address,
                         const void* bytes, std::size_t size) noexcept {
        auto* unit = Find(id);
        return unit && unit->state.WriteLocalStore(address, bytes, size);
    }
    bool ReadLocalStore(std::uint32_t id, std::uint32_t address,
                        void* bytes, std::size_t size) const noexcept {
        const auto* unit = Find(id);
        return unit && unit->state.ReadLocalStore(address, bytes, size);
    }

    bool PushInboundChannel(std::uint32_t id, std::uint32_t channel,
                            std::uint32_t value) {
        auto* unit = Find(id);
        if (!unit) return false;
        if (!unit->cpu->TryPushChannel(channel, value)) return false;
        unit->info.active = true;
        unit->info.channelBlocked = false;
        return true;
    }
    bool ReadOutboundChannel(std::uint32_t id, std::uint32_t channel,
                             std::uint32_t& value) noexcept {
        auto* unit = Find(id);
        return unit && unit->cpu->TakeOutboundChannel(channel, value);
    }

    RunSummary Run(std::uint64_t perUnitBudget = 2048,
                   std::uint64_t totalBudget = 32768) noexcept {
        RunSummary summary{};
        if (units_.empty() || !perUnitBudget || !totalBudget) return summary;
        // At most six hardware SPUs exist. Keep the scheduling order on the
        // stack instead of allocating a temporary vector on every scheduler pass.
        std::array<std::uint32_t, kMaxRuntimeUnits> order{};
        std::size_t orderCount = 0;
        // Include channel-blocked units so their independent MFC queues
        // continue to make progress. Guest instruction execution remains parked.
        for (const auto& item : units_)
            if (item.second->info.active && !item.second->info.stopped &&
                !item.second->faulted)
                order[orderCount++] = item.first;
        if (orderCount == 0U) return summary;
        const std::size_t start = roundRobinCursor_ % orderCount;
        for (std::size_t n = 0; n < orderCount && summary.instructions < totalBudget; ++n) {
            const auto id = order[(start + n) % orderCount];
            auto* unit = Find(id);
            if (!unit) continue;
            // MFC progresses even while the instruction stream is parked on
            // an empty inbound channel. A completed DMA may satisfy a tag-status
            // read, so make the unit runnable again for its next scheduler pass.
            const std::uint32_t dmaProcessed = unit->cpu->ProcessDma(16U);
            summary.dmaCommandsProcessed += dmaProcessed;
            const std::uint32_t dmaFaultsNow = unit->cpu->DmaFaultCount();
            summary.dmaFaults += dmaFaultsNow - unit->reportedDmaFaults;
            unit->reportedDmaFaults = dmaFaultsNow;
            if (unit->info.channelBlocked) {
                if (dmaProcessed != 0U) unit->info.channelBlocked = false;
                if (unit->info.channelBlocked) continue;
            }
            const auto budget = std::min(perUnitBudget, totalBudget - summary.instructions);
            const auto result = unit->cpu->Run(budget);
            summary.instructions += result.instructions;
            unit->info.instructions += result.instructions;
            ++summary.unitsScheduled;
            if (result.reason == RunStop::Stopped) {
                unit->info.stopped = true;
                unit->info.stopCode = result.stopCode;
                ++summary.stoppedUnits;
            } else if (result.reason == RunStop::IllegalInstruction ||
                       result.reason == RunStop::MemoryFault) {
                unit->faulted = true;
                ++summary.faultedUnits;
            } else if (result.reason == RunStop::ChannelBlocked) {
                // Park the context until an inbound channel write arrives.
                unit->info.channelBlocked = true;
            }
        }
        roundRobinCursor_ = (start + 1U) % orderCount;
        return summary;
    }

    bool DmaGet(std::uint32_t id, std::uint32_t lsAddress,
                std::uint64_t effectiveAddress, std::size_t size) noexcept {
        auto* unit = Find(id);
        return unit && unit->cpu->DmaGet(lsAddress, effectiveAddress, size);
    }
    bool DmaPut(std::uint32_t id, std::uint32_t lsAddress,
                std::uint64_t effectiveAddress, std::size_t size) noexcept {
        auto* unit = Find(id);
        return unit && unit->cpu->DmaPut(lsAddress, effectiveAddress, size);
    }

    const UnitInfo* GetUnitInfo(std::uint32_t id) const noexcept {
        const auto* unit = Find(id);
        return unit ? &unit->info : nullptr;
    }
    std::size_t UnitCount() const noexcept { return units_.size(); }

private:
    struct Unit {
        UnitInfo info;
        State state;
        std::unique_ptr<Interpreter> cpu;
        std::uint32_t reportedDmaFaults = 0;
        bool faulted = false;
    };
    Unit* Find(std::uint32_t id) noexcept {
        const auto it = units_.find(id);
        return it == units_.end() ? nullptr : it->second.get();
    }
    const Unit* Find(std::uint32_t id) const noexcept {
        const auto it = units_.find(id);
        return it == units_.end() ? nullptr : it->second.get();
    }

    memory::AddressSpace& memory_;
    std::map<std::uint32_t, std::unique_ptr<Unit>> units_;
    std::uint32_t nextId_ = 1;
    std::size_t roundRobinCursor_ = 0;
    bool memoryPressure_ = false;
};

} // namespace spx3::spu
