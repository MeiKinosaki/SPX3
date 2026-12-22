#pragma once
#include "ppu_interpreter.h"
#include "ps3_address_space.h"
#include "ps3_syscall_dispatcher.h"
#include "prx_module_manager.h"
#include "spu_runtime.h"
#include "spu_elf_loader.h"
#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spx3::lv2 {

enum class ThreadStatus : std::uint8_t { Ready, Running, Sleeping, Exited, Detached };
struct ThreadInfo {
    std::uint64_t id = 0;
    std::uint64_t entry = 0;
    std::uint64_t stackBase = 0;
    std::uint64_t stackSize = 0;
    std::uint64_t returnValue = 0;
    std::uint64_t wakeTick = 0;
    std::uint32_t priority = 1001;
    ThreadStatus status = ThreadStatus::Ready;
    std::string name;
};

class Runtime {
public:
    Runtime(memory::AddressSpace& memory, kernel::SyscallDispatcher& services,
            kernel::ProcessIdentity& process) noexcept
        : memory_(memory), services_(services), process_(process), modules_(memory), spu_(memory) {}

    // Propagate host memory pressure to every currently running PPU thread.
    // The shared AddressSpace also constrains future guest-page commitments.
    void ApplyMemoryPressure(bool active) noexcept {
        memory_.ApplyMemoryPressure(active);
        for (auto& item : threads_)
            if (item.second->cpu) item.second->cpu->ApplyMemoryPressure(active);
        memoryPressure_ = active;
    }
    bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }

    bool StartProcess(const ppu::State& initial, std::uint64_t stackBase,
                      std::uint64_t stackSize, const std::string& name = "main") {
        // Starting a new process first tears down the previous process domain.
        // If PRX dependencies or guest-memory release failures prevent complete
        // unloading, refuse to start over stale module mappings.
        StopProcess();
        if (modules_.ModuleCount() != 0) return false;
        spu_.DestroyAll();
        mutexes_.clear();
        nextMutexId_ = 1;
        nextThreadId_ = 1;
        lastScheduledThreadId_ = 0;
        tick_ = 0;
        auto thread = std::make_unique<Thread>();
        thread->info.id = nextThreadId_++;
        thread->info.entry = initial.pc;
        thread->info.stackBase = stackBase;
        thread->info.stackSize = stackSize;
        thread->info.priority = 1001;
        thread->info.name = name;
        thread->cpu = std::make_unique<ppu::Interpreter>(memory_);
        thread->cpu->state() = initial;
        thread->context.runtime = this;
        thread->context.threadId = thread->info.id;
        thread->cpu->SetSyscallHandler(&Runtime::DispatchSyscall, &thread->context);
        mainThreadId_ = thread->info.id;
        process_.processId = 1;
        schedulerOrder_.reserve(1);
        threads_.emplace(thread->info.id, std::move(thread));
        return true;
    }

    void StopProcess() noexcept {
        for (auto& item : threads_) {
            auto& thread = *item.second;
            if (thread.info.stackBase && thread.info.id != mainThreadId_)
                memory_.Free(thread.info.stackBase);
        }
        modules_.UnloadAll();
        spu_.DestroyAll();
        mutexes_.clear();
        threads_.clear();
        mainThreadId_ = 0;
        currentThreadId_ = 0;
    }

    struct RunSummary {
        std::uint64_t instructions = 0;
        std::uint64_t threadSwitches = 0;
        // runnableThreads counts Ready/Running threads only. Sleeping threads
        // are reported separately so callers do not mistake blocked work for
        // immediately schedulable work.
        std::uint64_t runnableThreads = 0;
        std::uint64_t sleepingThreads = 0;
        std::uint64_t exitedThreads = 0;
        std::uint64_t faultedThreads = 0;
        std::uint64_t yieldedThreads = 0;
        std::uint64_t spuInstructions = 0;
        std::uint32_t spuUnitsScheduled = 0;
        std::uint32_t spuFaultedUnits = 0;
        bool processExited = false;
    };

    RunSummary Run(std::uint64_t instructionBudgetPerThread = 20000,
                   std::uint64_t totalBudget = 200000) {
        RunSummary summary;
        if (threads_.empty()) { summary.processExited = true; return summary; }
        ++tick_;
        WakeSleepingThreads();
        // Reuse capacity across scheduler ticks; grow only when a thread is
        // created, never while the emulation hot path is scheduling.
        auto& order = schedulerOrder_;
        order.clear();
        for (const auto& item : threads_)
            if (item.second->info.status == ThreadStatus::Ready ||
                item.second->info.status == ThreadStatus::Running)
                order.push_back(item.first);
        // Apply transitive priority inheritance for mutex owners before
        // selecting the runnable order. Lower numeric values are higher priority.
        for (auto& item : threads_)
            item.second->effectivePriority = item.second->info.priority;
        for (std::size_t pass = 0; pass < threads_.size(); ++pass) {
            bool changed = false;
            for (const auto& item : mutexes_) {
                const auto& mutex = item.second;
                auto owner = threads_.find(mutex.owner);
                if (owner == threads_.end()) continue;
                for (const auto waiterId : mutex.waiters) {
                    const auto waiter = threads_.find(waiterId);
                    if (waiter != threads_.end() &&
                        waiter->second->effectivePriority < owner->second->effectivePriority) {
                        owner->second->effectivePriority = waiter->second->effectivePriority;
                        changed = true;
                    }
                }
            }
            if (!changed) break;
        }
        std::sort(order.begin(), order.end(), [this](std::uint64_t a, std::uint64_t b) {
            const auto x = EffectivePriority(a);
            const auto y = EffectivePriority(b);
            return x == y ? a < b : x < y;
        });
        // Rotate each equal-priority group after the last thread that
        // actually received a timeslice, preventing permanent ID-order bias.
        for (std::size_t first = 0; first < order.size();) {
            std::size_t last = first + 1U;
            const auto priority = EffectivePriority(order[first]);
            while (last < order.size() &&
                   EffectivePriority(order[last]) == priority) ++last;
            const auto previous = std::find(order.begin() + first, order.begin() + last,
                                            lastScheduledThreadId_);
            if (previous != order.begin() + last && previous + 1 != order.begin() + last)
                std::rotate(order.begin() + first, previous + 1, order.begin() + last);
            first = last;
        }
        for (const auto id : order) {
            if (summary.instructions >= totalBudget) break;
            auto it = threads_.find(id);
            if (it == threads_.end()) continue;
            Thread& thread = *it->second;
            if (thread.info.status != ThreadStatus::Ready &&
                thread.info.status != ThreadStatus::Running) continue;
            currentThreadId_ = id;
            lastScheduledThreadId_ = id;
            thread.info.status = ThreadStatus::Running;
            const auto budget = std::min(instructionBudgetPerThread,
                                         totalBudget - summary.instructions);
            auto result = thread.cpu->Run(budget);
            summary.instructions += result.instructions;
            if (thread.exitRequested) {
                thread.info.status = thread.detached ? ThreadStatus::Detached : ThreadStatus::Exited;
                thread.info.returnValue = thread.exitValue;
                if (thread.detached && thread.info.stackBase) {
                    memory_.Free(thread.info.stackBase);
                    thread.info.stackBase = 0;
                    thread.info.stackSize = 0;
                }
                ReleaseOwnedMutexes(id);
                ReleaseJoiners(id);
            } else if (thread.blockRequested) {
                thread.info.status = ThreadStatus::Sleeping;
                thread.blockRequested = false;
            } else if (thread.yieldRequested || result.stopReason == ppu::StepResult::Halted) {
                thread.cpu->state().halted = false;
                thread.info.status = ThreadStatus::Ready;
                thread.yieldRequested = false;
                ++summary.yieldedThreads;
            } else if (result.stopReason == ppu::StepResult::InvalidInstruction ||
                       result.stopReason == ppu::StepResult::MemoryFault ||
                       result.stopReason == ppu::StepResult::Exception) {
                ++summary.faultedThreads;
                thread.info.status = thread.detached ? ThreadStatus::Detached : ThreadStatus::Exited;
                thread.info.returnValue = kernel::kCellEnosys;
                if (thread.detached && thread.info.stackBase) {
                    memory_.Free(thread.info.stackBase);
                    thread.info.stackBase = 0;
                    thread.info.stackSize = 0;
                }
                ReleaseOwnedMutexes(id);
                ReleaseJoiners(id);
            } else {
                thread.info.status = ThreadStatus::Ready;
            }
            ++summary.threadSwitches;
        }
        currentThreadId_ = 0;
        for (const auto& item : threads_) {
            if (item.second->info.status == ThreadStatus::Ready ||
                item.second->info.status == ThreadStatus::Running)
                ++summary.runnableThreads;
            else if (item.second->info.status == ThreadStatus::Sleeping)
                ++summary.sleepingThreads;
            if (item.second->info.status == ThreadStatus::Exited ||
                item.second->info.status == ThreadStatus::Detached)
                ++summary.exitedThreads;
        }
        const auto main = threads_.find(mainThreadId_);
        summary.processExited = main == threads_.end() ||
            main->second->info.status == ThreadStatus::Exited ||
            main->second->info.status == ThreadStatus::Detached;
        // Schedule Cell SPUs in the same process timeslice as PPU threads.
        const auto spuSummary = spu_.Run(2048, 32768);
        summary.spuInstructions = spuSummary.instructions;
        summary.spuUnitsScheduled = spuSummary.unitsScheduled;
        summary.spuFaultedUnits = spuSummary.faultedUnits;
        return summary;
    }

    bool ProcessRunning() const noexcept {
        const auto it = threads_.find(mainThreadId_);
        return it != threads_.end() &&
            it->second->info.status != ThreadStatus::Exited &&
            it->second->info.status != ThreadStatus::Detached;
    }
    loader::PrxLoadResult LoadModule(const std::filesystem::path& path) {
        return modules_.Load(path);
    }
    loader::PrxModuleManager::DirectoryLoadSummary LoadModuleDirectory(
        const std::filesystem::path& directory, bool recursive = true) {
        return modules_.LoadDirectory(directory, recursive);
    }
    bool HasModule(const std::filesystem::path& path) const noexcept {
        return modules_.Find(path) != nullptr;
    }
    bool UnloadModule(const std::filesystem::path& path) noexcept {
        return modules_.Unload(path);
    }
    bool ResolveModuleSymbol(const std::string& name, std::uint64_t& address) const noexcept {
        return modules_.Resolve(name, address);
    }
    std::size_t LoadedModuleCount() const noexcept { return modules_.ModuleCount(); }
    std::size_t ExportedModuleSymbolCount() const noexcept { return modules_.ExportCount(); }
    // Shared Cell SPU execution domain for this LV2 process.
    loader::SpuLoadResult LoadSpuExecutable(const std::vector<std::uint8_t>& image,
                                               const std::string& name) {
        return loader::LoadSpuElf(spu_, image, name);
    }
    spu::Runtime& SpuRuntime() noexcept { return spu_; }
    const spu::Runtime& SpuRuntime() const noexcept { return spu_; }
    spu::Runtime::RunSummary RunSpu(std::uint64_t perUnitBudget = 2048,
                                    std::uint64_t totalBudget = 32768) noexcept {
        return spu_.Run(perUnitBudget, totalBudget);
    }
    std::uint64_t MainThreadId() const noexcept { return mainThreadId_; }
    std::size_t ThreadCount() const noexcept { return threads_.size(); }
    const ThreadInfo* FindThread(std::uint64_t id) const noexcept {
        const auto it = threads_.find(id);
        return it == threads_.end() ? nullptr : &it->second->info;
    }

private:
    struct ThreadContext { Runtime* runtime = nullptr; std::uint64_t threadId = 0; };
    struct Thread {
        ThreadInfo info;
        std::uint32_t effectivePriority = 1001;
        std::unique_ptr<ppu::Interpreter> cpu;
        ThreadContext context;
        bool exitRequested = false;
        bool yieldRequested = false;
        bool detached = false;
        bool blockRequested = false;
        std::uint64_t exitValue = 0;
        std::uint64_t joinTarget = 0;
        std::uint64_t joinerId = 0;
        std::uint64_t waitingMutexId = 0;
    };

    std::uint32_t EffectivePriority(std::uint64_t id) const noexcept {
        const auto it = threads_.find(id);
        return it == threads_.end() ? 0xFFFFFFFFU : it->second->effectivePriority;
    }

    static bool DispatchSyscall(ppu::State& state, void* opaque) noexcept {
        auto* context = static_cast<ThreadContext*>(opaque);
        return context && context->runtime &&
            context->runtime->DispatchThreadSyscall(state, context->threadId);
    }
    bool DispatchThreadSyscall(ppu::State& state, std::uint64_t callerId) noexcept {
        switch (state.gpr[11]) {
        case 41: return ThreadExit(state, callerId);
        case 43: return ThreadYield(state, callerId);
        case 44: return ThreadJoin(state, callerId);
        case 45: return ThreadDetach(state);
        case 46: return ThreadGetJoinState(state);
        case 47: return ThreadSetPriority(state);
        case 48: return ThreadGetPriority(state);
        case 49: return ThreadGetStackInformation(state);
        case 52: return ThreadCreate(state);
        case 90: return MutexCreate(state);
        case 91: return MutexDestroy(state);
        case 92: return MutexLock(state, callerId, false);
        case 93: return MutexLock(state, callerId, true);
        case 94: return MutexUnlock(state, callerId);
        default: return services_.Dispatch(state);
        }
    }
    struct MutexInfo {
        std::uint64_t id = 0;
        std::uint64_t owner = 0;
        std::deque<std::uint64_t> waiters;
    };

    bool MutexCreate(ppu::State& state) noexcept {
        const auto output = state.gpr[3];
        const auto attributes = state.gpr[4];
        if (!memory_.IsMapped(output, 8, memory::Access::Write) ||
            !memory_.IsMapped(attributes, 16, memory::Access::Read)) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        std::uint32_t protocol = 0, recursive = 0;
        if (!memory_.Read32(attributes, protocol) ||
            !memory_.Read32(attributes + 4, recursive) ||
            protocol != 0U || recursive != 0U) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        const std::uint64_t id = nextMutexId_++;
        try {
            MutexInfo mutex;
            mutex.id = id;
            mutexes_.emplace(id, std::move(mutex));
        } catch (...) {
            state.gpr[3] = kernel::kCellEnomem;
            return true;
        }
        if (!memory_.Write64(output, id)) {
            mutexes_.erase(id);
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        state.gpr[3] = 0;
        return true;
    }

    bool MutexDestroy(ppu::State& state) noexcept {
        const auto it = mutexes_.find(state.gpr[3]);
        if (it == mutexes_.end()) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        // A valid mutex that is still owned or has waiters is busy, not an
        // invalid handle. Keep it registered so blocked threads retain a
        // consistent synchronization object.
        if (it->second.owner != 0U || !it->second.waiters.empty()) {
            state.gpr[3] = kernel::kCellEbusy;
            return true;
        }
        mutexes_.erase(it);
        state.gpr[3] = 0;
        return true;
    }

    bool MutexWaitWouldDeadlock(std::uint64_t waiterId, std::uint64_t ownerId) const noexcept {
        std::uint64_t current = ownerId;
        for (std::size_t depth = 0; depth <= threads_.size(); ++depth) {
            if (current == waiterId) return true;
            const auto thread = threads_.find(current);
            if (thread == threads_.end() || thread->second->waitingMutexId == 0U) return false;
            const auto mutex = mutexes_.find(thread->second->waitingMutexId);
            if (mutex == mutexes_.end() || mutex->second.owner == 0U) return false;
            current = mutex->second.owner;
        }
        return true;
    }

    bool MutexLock(ppu::State& state, std::uint64_t callerId, bool tryOnly) noexcept {
        const auto it = mutexes_.find(state.gpr[3]);
        if (it == mutexes_.end()) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        auto& mutex = it->second;
        if (!mutex.owner) {
            mutex.owner = callerId;
            state.gpr[3] = 0;
            return true;
        }
        if (mutex.owner == callerId) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        if (tryOnly) {
            state.gpr[3] = kernel::kCellEbusy;
            return true;
        }
        if (MutexWaitWouldDeadlock(callerId, mutex.owner)) {
            state.gpr[3] = 0x80010008ULL; // CELL_EDEADLK
            return true;
        }
        auto thread = threads_.find(callerId);
        if (thread == threads_.end()) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        if (std::find(mutex.waiters.begin(), mutex.waiters.end(), callerId) == mutex.waiters.end()) {
            try {
                mutex.waiters.push_back(callerId);
            } catch (...) {
                state.gpr[3] = kernel::kCellEnomem;
                return true;
            }
        }
        thread->second->waitingMutexId = mutex.id;
        thread->second->blockRequested = true;
        state.halted = true;
        return true;
    }

    bool MutexUnlock(ppu::State& state, std::uint64_t callerId) noexcept {
        const auto it = mutexes_.find(state.gpr[3]);
        if (it == mutexes_.end() || it->second.owner != callerId) {
            state.gpr[3] = kernel::kCellEinval;
            return true;
        }
        auto& mutex = it->second;
        mutex.owner = 0;
        while (!mutex.waiters.empty()) {
            const auto next = mutex.waiters.front();
            mutex.waiters.pop_front();
            const auto thread = threads_.find(next);
            if (thread == threads_.end() ||
                thread->second->info.status == ThreadStatus::Exited ||
                thread->second->info.status == ThreadStatus::Detached) continue;
            mutex.owner = next;
            thread->second->waitingMutexId = 0;
            thread->second->cpu->state().gpr[3] = 0;
            thread->second->cpu->state().halted = false;
            thread->second->info.status = ThreadStatus::Ready;
            break;
        }
        state.gpr[3] = 0;
        return true;
    }

    void ReleaseOwnedMutexes(std::uint64_t threadId) noexcept {
        const auto exiting = threads_.find(threadId);
        if (exiting != threads_.end()) exiting->second->waitingMutexId = 0;
        for (auto& item : mutexes_) {
            auto& mutex = item.second;
            if (mutex.owner != threadId) {
                mutex.waiters.erase(std::remove(mutex.waiters.begin(),
                    mutex.waiters.end(), threadId), mutex.waiters.end());
                continue;
            }
            mutex.owner = 0;
            while (!mutex.waiters.empty()) {
                const auto next = mutex.waiters.front();
                mutex.waiters.pop_front();
                const auto waiter = threads_.find(next);
                if (waiter == threads_.end() ||
                    waiter->second->info.status == ThreadStatus::Exited ||
                    waiter->second->info.status == ThreadStatus::Detached) continue;
                mutex.owner = next;
                waiter->second->waitingMutexId = 0;
                waiter->second->cpu->state().gpr[3] = 0;
                waiter->second->cpu->state().halted = false;
                waiter->second->info.status = ThreadStatus::Ready;
                break;
            }
        }
    }

    bool ThreadCreate(ppu::State& state) noexcept {
        // LV2 _sys_ppu_thread_create (52): r4 -> { entry:u32, tls:u32 }.
        const std::uint64_t outputId = state.gpr[3], parameter = state.gpr[4];
        const std::uint64_t argument = state.gpr[5], argument4 = state.gpr[6];
        const std::uint32_t priority = static_cast<std::uint32_t>(state.gpr[7]);
        const std::uint64_t requestedStack = state.gpr[8], flags = state.gpr[9];
        const std::uint64_t nameAddress = state.gpr[10];
        std::uint32_t entry = 0, tls = 0;
        if (!memory_.IsMapped(outputId, 8, memory::Access::Write) ||
            !memory_.Read32(parameter, entry) || !memory_.Read32(parameter + 4, tls) ||
            !memory_.IsMapped(entry, 4, memory::Access::Read) ||
            priority < 0x100U || priority > 3071U || (flags & ~0x3ULL) != 0) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        const std::uint64_t stackSize = std::max<std::uint64_t>(requestedStack, 64U * 1024U);
        if (stackSize > 8U * 1024U * 1024U ||
            stackSize > UINT64_MAX - 0xFFFFULL) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        const std::uint64_t rounded = (stackSize + 0xFFFFULL) & ~0xFFFFULL;
        std::uint32_t stackBase = 0;
        if (!memory_.Allocate(rounded, 0x10000ULL, stackBase)) {
            state.gpr[3] = kernel::kCellEnomem; return true;
        }

        try {
            std::string name = "ppu-thread";
            if (nameAddress && memory_.IsMapped(nameAddress, 1, memory::Access::Read)) {
                name.clear();
                for (std::size_t i = 0; i < 32; ++i) {
                    std::uint8_t ch = 0;
                    if (!memory_.Read(nameAddress + i, &ch, 1) || !ch) break;
                    name.push_back(static_cast<char>(ch));
                }
                if (name.empty()) name = "ppu-thread";
            }

            auto thread = std::make_unique<Thread>();
            const std::uint64_t id = nextThreadId_;
            thread->info.id = id;
            thread->info.entry = entry;
            thread->info.stackBase = stackBase;
            thread->info.stackSize = rounded;
            thread->info.priority = priority;
            thread->info.name = std::move(name);
            thread->cpu = std::make_unique<ppu::Interpreter>(memory_);
            auto& child = thread->cpu->state();
            child.pc = entry;
            child.gpr[1] = (static_cast<std::uint64_t>(stackBase) + rounded - 0x100ULL) & ~15ULL;
            child.gpr[3] = argument;
            child.gpr[4] = argument4;
            child.gpr[13] = tls;
            thread->context.runtime = this;
            thread->context.threadId = id;
            thread->cpu->SetSyscallHandler(&Runtime::DispatchSyscall, &thread->context);

            // Reserve scheduler scratch before publishing the thread so Run()
            // never needs to grow its runnable-order buffer on the hot path.
            schedulerOrder_.reserve(threads_.size() + 1U);
            // Publish the fully initialized thread, then publish its guest ID.
            const auto inserted = threads_.emplace(id, std::move(thread));
            if (!inserted.second) {
                memory_.Free(stackBase);
                state.gpr[3] = kernel::kCellEnomem;
                return true;
            }
            if (!memory_.Write64(outputId, id)) {
                threads_.erase(id);
                memory_.Free(stackBase);
                state.gpr[3] = kernel::kCellEinval;
                return true;
            }
            ++nextThreadId_;
        } catch (...) {
            memory_.Free(stackBase);
            state.gpr[3] = kernel::kCellEnomem;
            return true;
        }
        state.gpr[3] = 0;
        return true;
    }
    bool ThreadExit(ppu::State& state, std::uint64_t callerId) noexcept {
        auto it = threads_.find(callerId);
        if (it == threads_.end()) { state.gpr[3] = kernel::kCellEinval; return true; }
        it->second->exitRequested = true;
        it->second->exitValue = state.gpr[3];
        ReleaseOwnedMutexes(callerId);
        state.halted = true;
        return true;
    }
    bool ThreadYield(ppu::State& state, std::uint64_t callerId) noexcept {
        auto it = threads_.find(callerId);
        if (it == threads_.end()) { state.gpr[3] = kernel::kCellEinval; return true; }
        it->second->yieldRequested = true;
        state.halted = true;
        state.gpr[3] = 0;
        return true;
    }
    bool ThreadJoinWouldDeadlock(std::uint64_t callerId, std::uint64_t targetId) const noexcept {
        std::uint64_t current = targetId;
        for (std::size_t depth = 0; depth <= threads_.size(); ++depth) {
            if (current == callerId) return true;
            const auto thread = threads_.find(current);
            if (thread == threads_.end() || thread->second->joinTarget == 0U)
                return false;
            current = thread->second->joinTarget;
        }
        // A pre-existing cycle is also unsafe to extend.
        return true;
    }

    bool ThreadJoin(ppu::State& state, std::uint64_t callerId) noexcept {
        const auto targetId = state.gpr[3];
        const auto output = state.gpr[4];
        auto target = threads_.find(targetId);
        auto caller = threads_.find(callerId);
        if (target == threads_.end() || caller == threads_.end() || targetId == callerId ||
            target->second->detached || target->second->joinerId != 0 ||
            !memory_.IsMapped(output, 8, memory::Access::Write)) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        if (target->second->info.status != ThreadStatus::Exited &&
            ThreadJoinWouldDeadlock(callerId, targetId)) {
            state.gpr[3] = 0x80010008ULL; // CELL_EDEADLK
            return true;
        }
        target->second->joinerId = callerId;
        if (target->second->info.status != ThreadStatus::Exited) {
            caller->second->blockRequested = true;
            caller->second->joinTarget = targetId;
            state.halted = true;
            return true;
        }
        const bool written = memory_.Write64(output, target->second->info.returnValue);
        if (!written) target->second->joinerId = 0;
        if (written && target->second->info.stackBase) {
            memory_.Free(target->second->info.stackBase);
            target->second->info.stackBase = 0;
            target->second->info.stackSize = 0;
        }
        state.gpr[3] = written ? 0 : kernel::kCellEinval;
        return true;
    }
    bool ThreadDetach(ppu::State& state) noexcept {
        auto it = threads_.find(state.gpr[3]);
        if (it == threads_.end() || it->first == mainThreadId_ ||
            it->second->joinerId != 0) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        it->second->detached = true;
        if (it->second->info.status == ThreadStatus::Exited) {
            it->second->info.status = ThreadStatus::Detached;
            if (it->second->info.stackBase) {
                memory_.Free(it->second->info.stackBase);
                it->second->info.stackBase = 0;
                it->second->info.stackSize = 0;
            }
        }
        state.gpr[3] = 0;
        return true;
    }
    bool ThreadGetJoinState(ppu::State& state) noexcept {
        const auto output = state.gpr[3];
        if (!memory_.IsMapped(output, 4, memory::Access::Write)) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        state.gpr[3] = memory_.Write32(output, 1) ? 0 : kernel::kCellEinval;
        return true;
    }
    bool ThreadGetPriority(ppu::State& state) noexcept {
        const auto id = state.gpr[3], output = state.gpr[4];
        const auto it = threads_.find(id);
        if (it == threads_.end() || !memory_.IsMapped(output, 4, memory::Access::Write)) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        state.gpr[3] = memory_.Write32(output, it->second->info.priority) ? 0 : kernel::kCellEinval;
        return true;
    }
    bool ThreadSetPriority(ppu::State& state) noexcept {
        const auto id = state.gpr[3];
        const auto priority = static_cast<std::uint32_t>(state.gpr[4]);
        const auto it = threads_.find(id);
        if (it == threads_.end() || priority < 0x100U || priority > 3071U) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        it->second->info.priority = priority;
        state.gpr[3] = 0;
        return true;
    }
    bool ThreadGetStackInformation(ppu::State& state) noexcept {
        const auto id = state.gpr[3], output = state.gpr[4];
        const auto it = threads_.find(id);
        if (it == threads_.end() || !memory_.IsMapped(output, 16, memory::Access::Write)) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        if (!memory_.Write64(output, it->second->info.stackBase) ||
            !memory_.Write64(output + 8, it->second->info.stackSize)) {
            state.gpr[3] = kernel::kCellEinval; return true;
        }
        state.gpr[3] = 0;
        return true;
    }
    void WakeSleepingThreads() noexcept {
        for (auto& item : threads_) {
            Thread& thread = *item.second;
            if (thread.info.status != ThreadStatus::Sleeping) continue;
            if (thread.joinTarget) {
                const auto target = threads_.find(thread.joinTarget);
                if (target != threads_.end() &&
                    (target->second->info.status == ThreadStatus::Exited ||
                     target->second->info.status == ThreadStatus::Detached)) {
                    const bool written = memory_.Write64(
                        thread.cpu->state().gpr[4], target->second->info.returnValue);
                    thread.cpu->state().gpr[3] = written ? 0 : kernel::kCellEinval;
                    if (!written) target->second->joinerId = 0;
                    if (written && target->second->info.stackBase) {
                        memory_.Free(target->second->info.stackBase);
                        target->second->info.stackBase = 0;
                        target->second->info.stackSize = 0;
                    }
                    thread.cpu->state().halted = false;
                    thread.joinTarget = 0;
                    thread.info.status = ThreadStatus::Ready;
                }
            } else if (tick_ >= thread.info.wakeTick) {
                thread.info.status = ThreadStatus::Ready;
            }
        }
    }
    void ReleaseJoiners(std::uint64_t targetId) noexcept {
        for (auto& item : threads_) {
            Thread& thread = *item.second;
            if (thread.info.status != ThreadStatus::Sleeping || thread.joinTarget != targetId) continue;
            const auto target = threads_.find(targetId);
            if (target != threads_.end()) {
                const bool written = memory_.Write64(
                    thread.cpu->state().gpr[4], target->second->info.returnValue);
                thread.cpu->state().gpr[3] = written ? 0 : kernel::kCellEinval;
                if (!written) target->second->joinerId = 0;
                if (written && target->second->info.stackBase) {
                    memory_.Free(target->second->info.stackBase);
                    target->second->info.stackBase = 0;
                    target->second->info.stackSize = 0;
                }
            }
            thread.cpu->state().halted = false;
            thread.joinTarget = 0;
            thread.info.status = ThreadStatus::Ready;
        }
    }

    memory::AddressSpace& memory_;
    kernel::SyscallDispatcher& services_;
    kernel::ProcessIdentity& process_;
    loader::PrxModuleManager modules_;
    spu::Runtime spu_;
    std::map<std::uint64_t, std::unique_ptr<Thread>> threads_;
    std::vector<std::uint64_t> schedulerOrder_;
    std::uint64_t nextThreadId_ = 1;
    std::uint64_t mainThreadId_ = 0;
    std::uint64_t currentThreadId_ = 0;
    std::uint64_t lastScheduledThreadId_ = 0;
    std::uint64_t tick_ = 0;
    std::uint64_t nextMutexId_ = 1;
    std::map<std::uint64_t, MutexInfo> mutexes_;
    bool memoryPressure_ = false;
};

} // namespace spx3::lv2
