#pragma once
#include "ps3_address_space.h"
#include "spu_state.h"
#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <memory>
#include <limits>
#include <vector>

namespace spx3::spu {

enum class StepResult : std::uint8_t { Executed, Stopped, Halted, IllegalInstruction, LocalStoreFault, ChannelBlocked };
enum class RunStop : std::uint8_t { Budget, Stopped, Halted, IllegalInstruction, MemoryFault, ChannelBlocked };

struct RunResult {
    std::uint64_t instructions = 0;
    std::uint32_t pc = 0;
    RunStop reason = RunStop::Budget;
    std::uint32_t stopCode = 0;
};

class Interpreter {
    // Lazily allocated fixed-capacity FIFO: no per-word heap nodes and no
    // allocation after the first use of a channel. Capacity remains bounded.
    class ChannelQueue {
    public:
        bool Push(std::uint32_t value) noexcept {
            if (count_ >= kMaxQueuedWordsPerChannel) return false;
            if (!values_) {
                try { values_ = std::make_unique<std::array<std::uint32_t, kMaxQueuedWordsPerChannel>>(); }
                catch (...) { return false; }
            }
            (*values_)[(head_ + count_) % kMaxQueuedWordsPerChannel] = value;
            ++count_;
            return true;
        }
        bool empty() const noexcept { return count_ == 0U; }
        std::size_t size() const noexcept { return count_; }
        std::uint32_t front() const noexcept { return (*values_)[head_]; }
        void pop_front() noexcept {
            if (count_ == 0U) return;
            head_ = (head_ + 1U) % kMaxQueuedWordsPerChannel;
            --count_;
            if (count_ == 0U) head_ = 0U;
        }
    private:
        std::unique_ptr<std::array<std::uint32_t, kMaxQueuedWordsPerChannel>> values_;
        std::size_t head_ = 0U;
        std::size_t count_ = 0U;
    };
public:
    explicit Interpreter(State& state, memory::AddressSpace* mainMemory = nullptr) noexcept
        : state_(state), mainMemory_(mainMemory) {}

    State& state() noexcept { return state_; }
    const State& state() const noexcept { return state_; }
    bool stopped() const noexcept { return stopped_; }
    bool halted() const noexcept { return halted_; }
    std::uint32_t stop_code() const noexcept { return stopCode_; }
    std::uint64_t total_instructions() const noexcept { return totalInstructions_; }

    // Bound host-fed channel queues so a stalled guest cannot grow memory forever.
    static constexpr std::size_t kMaxQueuedWordsPerChannel = 1024U;
    static constexpr std::size_t kMaxQueuedChannelWords = 4096U;
    static constexpr std::size_t kMaxQueuedOutboundWords = 4096U;

    // Host-side channel injection. Values are consumed in FIFO order by RDCH.
    bool TryPushChannel(std::uint32_t channel, std::uint32_t value) noexcept {
        auto& queue = channels_[channel & 127U];
        if (queue.size() >= kMaxQueuedWordsPerChannel ||
            queuedChannelWords_ >= kMaxQueuedChannelWords) return false;
        if (!queue.Push(value)) return false;
        ++queuedChannelWords_;
        return true;
    }
    // Compatibility wrapper for callers that do not need allocation status.
    void PushChannel(std::uint32_t channel, std::uint32_t value) noexcept {
        (void)TryPushChannel(channel, value);
    }
    std::size_t PendingChannelValues(std::uint32_t channel) const noexcept {
        return channels_[channel & 127U].size();
    }
    std::uint32_t ChannelCount(std::uint32_t channel) const noexcept {
        return static_cast<std::uint32_t>(channels_[channel & 127U].size());
    }

    // Cell MFC channel register identifiers.
    static constexpr unsigned kMfcLsa = 16, kMfcEah = 17, kMfcEal = 18;
    static constexpr unsigned kMfcSize = 19, kMfcTagId = 20, kMfcCommand = 21;
    static constexpr unsigned kMfcTagMask = 22, kMfcTagUpdate = 23, kMfcTagStatus = 24;
    static constexpr std::uint32_t kMfcGet = 0x40, kMfcPut = 0x20;
    static constexpr std::uint32_t kMfcGetList = 0x44, kMfcPutList = 0x24;
    static constexpr std::uint32_t kMfcTagUpdateImmediate = 0;
    static constexpr std::uint32_t kMfcTagUpdateAny = 1;
    static constexpr std::uint32_t kMfcTagUpdateAll = 2;

    struct DmaCommand {
        std::uint32_t localStoreAddress = 0;
        std::uint64_t effectiveAddress = 0;
        std::uint32_t size = 0;
        std::uint32_t tag = 0;
        std::uint32_t opcode = 0;
    };

    // Host-decoded list element. The guest descriptor byte layout is intentionally
    // kept outside this API until its exact MFC list format is implemented.
    struct DmaListElement {
        std::uint32_t localStoreAddress = 0;
        std::uint64_t effectiveAddress = 0;
        std::uint32_t size = 0;
        std::uint32_t opcode = 0;
    };
    static constexpr std::size_t kMaxPendingDmaCommands = 16U;
    static constexpr std::size_t kPressurePendingDmaCommands = 4U;
    void ApplyMemoryPressure(bool active) noexcept { memoryPressure_ = active; }
    bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }
    std::size_t DmaQueueLimit() const noexcept {
        return memoryPressure_ ? kPressurePendingDmaCommands : kMaxPendingDmaCommands;
    }
    std::size_t PendingDmaCommands() const noexcept { return dmaQueueCount_; }
    std::uint32_t CompletedDmaTags() const noexcept { return completedDmaTags_; }
    std::uint32_t DmaTagStatus() const noexcept { return dmaTagStatus_; }
    std::uint32_t DmaFaultCount() const noexcept { return dmaFaultCount_; }
    // Bit mask of tags whose most recently enqueued command completed with an error.
    std::uint32_t FailedDmaTags() const noexcept { return failedDmaTags_; }
    // Returns and clears the selected failed-tag bits for host-side diagnostics.
    std::uint32_t TakeFailedDmaTags(std::uint32_t mask = 0xFFFFFFFFU) noexcept {
        const std::uint32_t selected = failedDmaTags_ & mask;
        failedDmaTags_ &= ~selected;
        return selected;
    }

    // Enqueue a complete list transactionally using fixed queue storage.
    bool EnqueueDmaList(const std::vector<DmaListElement>& elements) noexcept { return EnqueueDmaList(elements.data(), elements.size()); }
    bool EnqueueDmaList(const DmaListElement* elements, std::size_t count) noexcept {
        const std::size_t limit = DmaQueueLimit();
        if (!elements || count == 0U || mfcTagId_ >= 32U || dmaQueueCount_ > limit || count > limit - dmaQueueCount_) return false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = elements[i];
            if ((e.opcode != kMfcGet && e.opcode != kMfcPut) || !AlignedDma(e.localStoreAddress, e.effectiveAddress, e.size)) return false;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = elements[i];
            PushDmaCommand(DmaCommand{e.localStoreAddress, e.effectiveAddress, e.size, mfcTagId_, e.opcode});
        }
        const std::uint32_t bit = 1U << mfcTagId_;
        dmaTagStatus_ &= ~bit; completedDmaTags_ &= ~bit; failedDmaTags_ &= ~bit;
        return true;
    }

    // Decode the aligned, non-stalling GETL/PUTL subset. For list commands,
    // MFC_EAL is the Local Store address of the descriptor array and MFC_Size
    // is the number of 8-byte descriptors (not the array byte length).
    bool EnqueueDmaListFromLocalStore(std::uint32_t opcode) noexcept {
        if ((opcode != kMfcGetList && opcode != kMfcPutList) ||
            mfcTagId_ >= 32U || mfcSize_ == 0U || mfcSize_ > 2048U ||
            (mfcEal_ & 7U) != 0U) return false;

        const std::size_t limit = DmaQueueLimit();
        if (dmaQueueCount_ > limit || mfcSize_ > limit - dmaQueueCount_) return false;
        std::array<DmaListElement, kMaxPendingDmaCommands> elements{};
        std::size_t elementCount = 0;
        std::uint64_t currentLs = mfcLsa_;
        for (std::size_t i = 0; i < mfcSize_; ++i) {
            std::uint8_t descriptor[8]{};
            const std::uint64_t descriptorAddress = static_cast<std::uint64_t>(mfcEal_) + i * 8U;
            if (descriptorAddress > std::numeric_limits<std::uint32_t>::max() || !state_.ReadLocalStore(static_cast<std::uint32_t>(descriptorAddress), descriptor, sizeof(descriptor))) return false;
            const std::uint32_t lts = (std::uint32_t(descriptor[0]) << 24U) | (std::uint32_t(descriptor[1]) << 16U) | (std::uint32_t(descriptor[2]) << 8U) | descriptor[3];
            const std::uint32_t eal = (std::uint32_t(descriptor[4]) << 24U) | (std::uint32_t(descriptor[5]) << 16U) | (std::uint32_t(descriptor[6]) << 8U) | descriptor[7];
            const bool notify = (lts & 0x80000000U) != 0U;
            const std::uint32_t reserved = (lts >> 15U) & 0xFFFFU;
            const std::uint32_t size = lts & 0x7FFFU;
            if (notify || reserved != 0U) return false;
            if (size == 0U) continue;
            if ((size & 15U) != 0U || elementCount >= elements.size() || !AlignedDma(static_cast<std::uint32_t>(currentLs), (std::uint64_t(mfcEah_) << 32U) | eal, size)) return false;
            elements[elementCount++] = DmaListElement{static_cast<std::uint32_t>(currentLs), (std::uint64_t(mfcEah_) << 32U) | eal, size, opcode == kMfcGetList ? kMfcGet : kMfcPut};
            currentLs = (currentLs + size + 15U) & ~std::uint64_t(15U);
            if (currentLs > kLocalStoreSize && i + 1U < mfcSize_) return false;
        }
        if (elementCount == 0U) return false;
        return EnqueueDmaList(elements.data(), elementCount);
    }

    bool EnqueueDma(std::uint32_t opcode) noexcept {
        if ((opcode != kMfcGet && opcode != kMfcPut) ||
            dmaQueueCount_ >= DmaQueueLimit() || mfcSize_ == 0 || mfcTagId_ >= 32U) return false;
        DmaCommand command{mfcLsa_, (std::uint64_t(mfcEah_) << 32U) | mfcEal_,
                           mfcSize_, mfcTagId_, opcode};
        if (!AlignedDma(command.localStoreAddress, command.effectiveAddress, command.size))
            return false;
        if (dmaQueueCount_ >= DmaQueueLimit()) return false;
        PushDmaCommand(command);
        dmaTagStatus_ &= ~(1U << command.tag);
        completedDmaTags_ &= ~(1U << command.tag);
        failedDmaTags_ &= ~(1U << command.tag);
        return true;
    }

    // Execute queued MFC commands in FIFO order, respecting the caller's budget.
    std::uint32_t ProcessDma(std::uint32_t commandBudget = 8U) noexcept {
        std::uint32_t processed = 0;
        while (processed < commandBudget && dmaQueueCount_ != 0U) {
            const auto command = PopDmaCommand();
            bool success = false;
            if (command.opcode == kMfcGet) {
                success = DmaGet(command.localStoreAddress, command.effectiveAddress, command.size);
            } else if (command.opcode == kMfcPut) {
                success = DmaPut(command.localStoreAddress, command.effectiveAddress, command.size);
            }
            // Record failures per command, but complete a tag only after every
            // queued command carrying that tag has finished. List DMA expands to
            // several commands sharing one tag, so completing each element here
            // would expose a premature tag completion to the guest.
            if (!success) {
                ++dmaFaultCount_;
                failedDmaTags_ |= (1U << command.tag);
            }
            const bool tagStillPending = HasPendingDmaTag(command.tag);
            if (!tagStillPending) {
                completedDmaTags_ |= (1U << command.tag);
                dmaTagStatus_ |= (1U << command.tag);
            }
            ++processed;
        }
        return processed;
    }

    bool WriteChannel(std::uint32_t channel, std::uint32_t value) noexcept {
        switch (channel & 127U) {
        case kMfcLsa: mfcLsa_ = value; return true;
        case kMfcEah: mfcEah_ = value; return true;
        case kMfcEal: mfcEal_ = value; return true;
        case kMfcSize: mfcSize_ = value; return true;
        case kMfcTagId: mfcTagId_ = value & 31U; return true;
        case kMfcCommand:
            if (value == kMfcGetList || value == kMfcPutList)
                return EnqueueDmaListFromLocalStore(value);
            return EnqueueDma(value);
        case kMfcTagMask: mfcTagMask_ = value; return true;
        case kMfcTagUpdate:
            if (value > kMfcTagUpdateAll) return false;
            mfcTagUpdateMode_ = value;
            if (value == kMfcTagUpdateImmediate) {
                dmaTagStatus_ = completedDmaTags_ & mfcTagMask_;
            }
            return true;
        default: {
            auto& queue = outboundChannels_[channel & 127U];
            if (queue.size() >= kMaxQueuedWordsPerChannel ||
                queuedOutboundWords_ >= kMaxQueuedOutboundWords) return false;
            if (!queue.Push(value)) return false;
            ++queuedOutboundWords_;
            return true;
        }
        }
    }

    // MFC transfers are deliberately explicit: the host supplies the guest EA
    // address space, while the SPU side always reads/writes its own 256 KiB LS.
    bool DmaGet(std::uint32_t lsAddress, std::uint64_t effectiveAddress, std::size_t size) noexcept {
        if (!mainMemory_ || !AlignedDma(lsAddress, effectiveAddress, size)) return false;
        // MFC transfers are capped at 16 KiB, so a fixed scratch buffer avoids
        // a heap allocation for every DMA command and bounds transient memory.
        std::array<std::uint8_t, kMaxDmaTransferSize> bytes{};
        if (!mainMemory_->Read(effectiveAddress, bytes.data(), size)) return false;
        return state_.WriteLocalStore(lsAddress, bytes.data(), size);
    }
    bool DmaPut(std::uint32_t lsAddress, std::uint64_t effectiveAddress, std::size_t size) noexcept {
        if (!mainMemory_ || !AlignedDma(lsAddress, effectiveAddress, size)) return false;
        std::array<std::uint8_t, kMaxDmaTransferSize> bytes{};
        if (!state_.ReadLocalStore(lsAddress, bytes.data(), size)) return false;
        return mainMemory_->Write(effectiveAddress, bytes.data(), size);
    }

    StepResult Step() noexcept {
        if (stopped_) return StepResult::Stopped;
        if (halted_) return StepResult::Halted;
        const std::uint32_t pc = state_.pc();
        if ((pc & 3U) || pc > kLocalStoreSize - 4U) return StepResult::LocalStoreFault;
        std::uint32_t instruction = 0;
        if (!state_.ReadLocalStore32(pc, instruction)) return StepResult::LocalStoreFault;
        const std::uint32_t op = instruction >> 21U;
        const unsigned rt = instruction & 0x7FU;
        const unsigned ra = (instruction >> 7U) & 0x7FU;
        const unsigned rb = (instruction >> 14U) & 0x7FU;
        const std::uint32_t next = (pc + 4U) & (static_cast<std::uint32_t>(kLocalStoreSize) - 1U);
        std::uint32_t branchTarget = next;
        bool branch = false;

        switch (op) {
        case 0x000: // STOP: stop-and-signal with the 14-bit code.
            stopped_ = true;
            stopCode_ = instruction & 0x3FFFU;
            state_.set_pc(next);
            ++totalInstructions_;
            return StepResult::Stopped;
        case 0x001: case 0x201: // LNOP / NOP
            break;
        case 0x002: // SYNC: order prior and subsequent storage operations.
        case 0x003: // DSYNC: data-storage ordering barrier.
            std::atomic_thread_fence(std::memory_order_seq_cst);
            break;
        case 0x204: // IL
            SetSplatWord(rt, static_cast<std::uint32_t>(SignExtend(instruction >> 7U, 16)));
            break;
        case 0x20C: // ILH
            SetSplatHalf(rt, static_cast<std::uint16_t>((instruction >> 7U) & 0xFFFFU));
            break;
        case 0x208: // ILHU
            SetSplatWord(rt, ((instruction >> 7U) & 0xFFFFU) << 16U);
            break;
        case 0x210: // ILA
            SetSplatWord(rt, (instruction >> 7U) & 0x3FFFFU);
            break;
        case 0x304: // IOHL
            ForWords(rt, [&](unsigned, std::uint32_t v) { return v | ((instruction >> 7U) & 0xFFFFU); });
            break;
        case 0x0E0: // AI
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v + static_cast<std::uint32_t>(SignExtend((instruction >> 7U) & 0x3FFU, 10)); }, ra);
            break;
        case 0x0E8: // AHI
            ForHalves(rt, [&](unsigned, std::uint16_t v) { return static_cast<std::uint16_t>(v + SignExtend((instruction >> 7U) & 0x3FFU, 10)); }, ra);
            break;
        case 0x060: // SFI
            ForWords(rt, [&](unsigned, std::uint32_t v) { return static_cast<std::uint32_t>(SignExtend((instruction >> 7U) & 0x3FFU, 10)) - v; }, ra);
            break;
        case 0x068: // SFHI
            ForHalves(rt, [&](unsigned, std::uint16_t v) { return static_cast<std::uint16_t>(SignExtend((instruction >> 7U) & 0x3FFU, 10) - v); }, ra);
            break;
        case 0x020: // ORI
            ForWords(rt, [&](unsigned, std::uint32_t v) { return v | ((instruction >> 7U) & 0x3FFU); }, ra);
            break;
        case 0x0A0: // ANDI
            ForWords(rt, [&](unsigned, std::uint32_t v) { return v & ((instruction >> 7U) & 0x3FFU); }, ra);
            break;
        case 0x220: // XORI
            ForWords(rt, [&](unsigned, std::uint32_t v) { return v ^ ((instruction >> 7U) & 0x3FFU); }, ra);
            break;
        case 0x028: // ORHI
            ForHalves(rt, [&](unsigned, std::uint16_t v) { return static_cast<std::uint16_t>(v | ((instruction >> 7U) & 0x3FFU)); }, ra);
            break;
        case 0x0A8: // ANDHI
            ForHalves(rt, [&](unsigned, std::uint16_t v) { return static_cast<std::uint16_t>(v & ((instruction >> 7U) & 0x3FFU)); }, ra);
            break;
        case 0x228: // XORHI
            ForHalves(rt, [&](unsigned, std::uint16_t v) { return static_cast<std::uint16_t>(v ^ ((instruction >> 7U) & 0x3FFU)); }, ra);
            break;
        case 0x0C0: // A: four 32-bit lanes
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v + Word(state_.reg(rb), lane); }, ra);
            break;
        case 0x040: // SF: RB - RA
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return Word(state_.reg(rb), lane) - v; }, ra);
            break;
        case 0x0C1: // AND
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v & Word(state_.reg(rb), lane); }, ra);
            break;
        case 0x041: // OR
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v | Word(state_.reg(rb), lane); }, ra);
            break;
        case 0x241: // XOR
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v ^ Word(state_.reg(rb), lane); }, ra);
            break;
        case 0x2C1: // NAND
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return ~(v & Word(state_.reg(rb), lane)); }, ra);
            break;
        case 0x081: // CGT signed word
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return static_cast<std::int32_t>(v) > static_cast<std::int32_t>(Word(state_.reg(rb), lane)) ? 0xFFFFFFFFU : 0U; }, ra);
            break;
        case 0x281: // CLGT unsigned word
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v > Word(state_.reg(rb), lane) ? 0xFFFFFFFFU : 0U; }, ra);
            break;
        case 0x3C1: // CEQ word
            ForWords(rt, [&](unsigned lane, std::uint32_t v) { return v == Word(state_.reg(rb), lane) ? 0xFFFFFFFFU : 0U; }, ra);
            break;
        case 0x1C0: // AI is a common scalar-lane add form; covered above for RI10
            return StepResult::IllegalInstruction;
        case 0x184: case 0x19C: { // LQA/LQR
            const std::int32_t imm = static_cast<std::int32_t>(SignExtend(instruction >> 7U, 18)) * 4;
            const std::uint32_t address = op == 0x184 ? static_cast<std::uint32_t>(imm) : static_cast<std::uint32_t>(pc + imm);
            Register128 value{};
            if (!state_.ReadLocalStore128(address, value)) return StepResult::LocalStoreFault;
            state_.set_reg(rt, value);
            break;
        }
        case 0x104: case 0x11C: { // STQA/STQR
            const std::int32_t imm = static_cast<std::int32_t>(SignExtend(instruction >> 7U, 18)) * 4;
            const std::uint32_t address = op == 0x104 ? static_cast<std::uint32_t>(imm) : static_cast<std::uint32_t>(pc + imm);
            if (!state_.WriteLocalStore128(address, state_.reg(rt))) return StepResult::LocalStoreFault;
            break;
        }
        case 0x1A0: { // LQD, displacement is in quadwords
            const auto displacement = static_cast<std::int32_t>(SignExtend((instruction >> 7U) & 0x3FFU, 10)) * 16;
            const auto address = static_cast<std::uint32_t>(Word(state_.reg(ra), 3) + displacement);
            Register128 value{};
            if (!state_.ReadLocalStore128(address, value)) return StepResult::LocalStoreFault;
            state_.set_reg(rt, value);
            break;
        }
        case 0x120: { // STQD
            const auto displacement = static_cast<std::int32_t>(SignExtend((instruction >> 7U) & 0x3FFU, 10)) * 16;
            const auto address = static_cast<std::uint32_t>(Word(state_.reg(ra), 3) + displacement);
            if (!state_.WriteLocalStore128(address, state_.reg(rt))) return StepResult::LocalStoreFault;
            break;
        }
        case 0x190: case 0x198: case 0x180: case 0x188: // BR/BRSL/BRA/BRASL
            if (op == 0x198 || op == 0x188) SetSplatWord(rt, next);
            branchTarget = (op == 0x180 || op == 0x188)
                ? static_cast<std::uint32_t>(SignExtend(instruction >> 7U, 18) * 4)
                : static_cast<std::uint32_t>(pc + SignExtend(instruction >> 7U, 18) * 4);
            branch = true;
            break;
        case 0x100: case 0x108: case 0x110: case 0x118: { // BRZ/BRNZ/BRHZ/BRHNZ
            const auto scalar = Word(state_.reg(rt), 3);
            const bool zero = (op == 0x110 || op == 0x118) ? (scalar & 0xFFFFU) == 0 : scalar == 0;
            const bool take = (op == 0x100 || op == 0x110) ? zero : !zero;
            if (take) { branchTarget = static_cast<std::uint32_t>(pc + SignExtend(instruction >> 7U, 16) * 4); branch = true; }
            break;
        }
        case 0x1A8: case 0x1A9: case 0x128: case 0x129: case 0x12A: case 0x12B: { // indirect branches
            const auto target = Word(state_.reg(ra), 3) & ~3U;
            bool take = true;
            if (op == 0x128 || op == 0x12A) take = Word(state_.reg(rt), 3) == 0;
            if (op == 0x129 || op == 0x12B) take = Word(state_.reg(rt), 3) != 0;
            if (op == 0x1A9) SetSplatWord(rt, next);
            if (take) { branchTarget = target; branch = true; }
            break;
        }
        case 0x00D: { // RDCH; MFC status and host channels share the channel interface.
            const unsigned channel = (instruction >> 7U) & 0x7FU;
            if (channel == kMfcTagStatus) {
                ProcessDma(16U);
                const std::uint32_t ready = completedDmaTags_ & mfcTagMask_;
                const bool selected = mfcTagMask_ != 0U;
                const bool complete = mfcTagUpdateMode_ == kMfcTagUpdateImmediate ||
                    (mfcTagUpdateMode_ == kMfcTagUpdateAll
                        ? (selected && ready == mfcTagMask_)
                        : (ready != 0U));
                if (!complete) return StepResult::ChannelBlocked;
                dmaTagStatus_ = ready;
                SetSplatWord(rt, ready);
                completedDmaTags_ &= ~ready;
                dmaTagStatus_ = 0;
            } else {
                auto& queue = channels_[channel];
                if (queue.empty()) return StepResult::ChannelBlocked;
                SetSplatWord(rt, queue.front());
                queue.pop_front();
                if (queuedChannelWords_) --queuedChannelWords_;
            }
            break;
        }
        case 0x00F: { // RCHCNT reports available inbound words or completed MFC tag bits.
            const unsigned channel = (instruction >> 7U) & 0x7FU;
            if (channel == kMfcTagStatus) {
                ProcessDma(16U);
                const std::uint32_t ready = completedDmaTags_ & mfcTagMask_;
                const bool selected = mfcTagMask_ != 0U;
                std::uint32_t count = 0;
                for (std::uint32_t bits = ready; bits; bits &= bits - 1U) ++count;
                SetSplatWord(rt, count);
            } else {
                SetSplatWord(rt, ChannelCount(channel));
            }
            break;
        }
        case 0x10D: { // WRCH (host-visible outbound mailbox/channel queue)
            const unsigned channel = (instruction >> 7U) & 0x7FU;
            if (!WriteChannel(channel, Word(state_.reg(rt), 3))) return StepResult::Halted;
            break;
        }
        case 0x1F0: { // ORX: reduce OR of four words
            const auto& a = state_.reg(ra);
            SetSplatWord(rt, Word(a, 0) | Word(a, 1) | Word(a, 2) | Word(a, 3));
            break;
        }
        default:
            return StepResult::IllegalInstruction;
        }

        state_.set_pc(branch ? branchTarget : next);
        ++totalInstructions_;
        return StepResult::Executed;
    }

    RunResult Run(std::uint64_t budget) noexcept {
        RunResult result{};
        while (result.instructions < budget) {
            result.pc = state_.pc();
            const auto step = Step();
            if (step == StepResult::Executed || step == StepResult::Stopped) {
                ++result.instructions;
                if (step == StepResult::Stopped) {
                    result.reason = RunStop::Stopped; result.stopCode = stopCode_; return result;
                }
                continue;
            }
            result.reason = step == StepResult::Halted ? RunStop::Halted :
                (step == StepResult::ChannelBlocked ? RunStop::ChannelBlocked :
                (step == StepResult::LocalStoreFault ? RunStop::MemoryFault : RunStop::IllegalInstruction));
            return result;
        }
        result.pc = state_.pc();
        result.reason = RunStop::Budget;
        return result;
    }

    bool TakeOutboundChannel(std::uint32_t channel, std::uint32_t& value) noexcept {
        auto& queue = outboundChannels_[channel & 127U];
        if (queue.empty()) return false;
        value = queue.front(); queue.pop_front();
        if (queuedOutboundWords_) --queuedOutboundWords_;
        return true;
    }
    void Resume() noexcept { stopped_ = false; halted_ = false; stopCode_ = 0; }

private:
    static std::uint64_t SignExtend(std::uint32_t value, unsigned bits) noexcept {
        const std::uint64_t sign = std::uint64_t(1) << (bits - 1U);
        const std::uint64_t mask = (std::uint64_t(1) << bits) - 1U;
        return (value & sign) ? ((value & mask) | ~mask) : (value & mask);
    }
    static std::uint32_t Word(const Register128& reg, unsigned lane) noexcept {
        const auto o = (lane & 3U) * 4U;
        return (std::uint32_t(reg.bytes[o]) << 24U) | (std::uint32_t(reg.bytes[o+1]) << 16U) |
               (std::uint32_t(reg.bytes[o+2]) << 8U) | reg.bytes[o+3];
    }
    static void PutWord(Register128& reg, unsigned lane, std::uint32_t value) noexcept {
        const auto o = (lane & 3U) * 4U;
        reg.bytes[o] = static_cast<std::uint8_t>(value >> 24U);
        reg.bytes[o+1] = static_cast<std::uint8_t>(value >> 16U);
        reg.bytes[o+2] = static_cast<std::uint8_t>(value >> 8U);
        reg.bytes[o+3] = static_cast<std::uint8_t>(value);
    }
    static void PutHalf(Register128& reg, unsigned lane, std::uint16_t value) noexcept {
        const auto o = (lane & 7U) * 2U;
        reg.bytes[o] = static_cast<std::uint8_t>(value >> 8U);
        reg.bytes[o+1] = static_cast<std::uint8_t>(value);
    }
    void SetSplatWord(unsigned target, std::uint32_t value) noexcept {
        Register128 out{}; for (unsigned i=0;i<4;++i) PutWord(out,i,value); state_.set_reg(target,out);
    }
    void SetSplatHalf(unsigned target, std::uint16_t value) noexcept {
        Register128 out{}; for (unsigned i=0;i<8;++i) PutHalf(out,i,value); state_.set_reg(target,out);
    }
    template<class F> void ForWords(unsigned target, F fn, unsigned source = 0x100U) noexcept {
        const Register128 a = state_.reg(source == 0x100U ? target : source);
        Register128 out{};
        for (unsigned lane=0;lane<4;++lane) PutWord(out,lane,fn(lane,Word(a,lane)));
        state_.set_reg(target,out);
    }
    template<class F> void ForHalves(unsigned target, F fn, unsigned source) noexcept {
        const Register128 a = state_.reg(source);
        Register128 out{};
        for (unsigned lane=0;lane<8;++lane) {
            const auto o=lane*2U;
            const auto v=static_cast<std::uint16_t>((std::uint16_t(a.bytes[o])<<8U)|a.bytes[o+1]);
            PutHalf(out,lane,fn(lane,v));
        }
        state_.set_reg(target,out);
    }
    // One MFC DMA command transfers at most 16 KiB. Larger guest
    // transfers must be split into multiple commands by the caller.
    static constexpr std::size_t kMaxDmaTransferSize = 16U * 1024U;
    static bool AlignedDma(std::uint32_t ls, std::uint64_t ea, std::size_t size) noexcept {
        return size != 0 && size <= kMaxDmaTransferSize && (size & 15U) == 0 &&
            (ls & 15U) == 0 && (ea & 15U) == 0 &&
            ls <= kLocalStoreSize && size <= kLocalStoreSize - ls;
    }

    State& state_;
    memory::AddressSpace* mainMemory_ = nullptr;
    std::array<ChannelQueue, 128> channels_{};
    std::array<ChannelQueue, 128> outboundChannels_{};
    std::array<DmaCommand, kMaxPendingDmaCommands> dmaQueue_{};
    std::size_t dmaQueueHead_ = 0;
    std::size_t dmaQueueCount_ = 0;
    void PushDmaCommand(const DmaCommand& command) noexcept {
        const std::size_t tail = (dmaQueueHead_ + dmaQueueCount_) % kMaxPendingDmaCommands;
        dmaQueue_[tail] = command; ++dmaQueueCount_;
    }
    DmaCommand PopDmaCommand() noexcept {
        const DmaCommand command = dmaQueue_[dmaQueueHead_];
        dmaQueueHead_ = (dmaQueueHead_ + 1U) % kMaxPendingDmaCommands;
        --dmaQueueCount_; return command;
    }
    bool HasPendingDmaTag(std::uint32_t tag) const noexcept {
        for (std::size_t i = 0; i < dmaQueueCount_; ++i) {
            const std::size_t index = (dmaQueueHead_ + i) % kMaxPendingDmaCommands;
            if (dmaQueue_[index].tag == tag) return true;
        }
        return false;
    }
    std::size_t queuedChannelWords_ = 0;
    std::size_t queuedOutboundWords_ = 0;
    std::uint32_t mfcLsa_ = 0, mfcEah_ = 0, mfcEal_ = 0, mfcSize_ = 0;
    std::uint32_t mfcTagId_ = 0, mfcTagMask_ = 0, dmaTagStatus_ = 0, completedDmaTags_ = 0;
    std::uint32_t mfcTagUpdateMode_ = kMfcTagUpdateImmediate;
    std::uint32_t dmaFaultCount_ = 0;
    std::uint32_t failedDmaTags_ = 0;
    bool memoryPressure_ = false;
    bool stopped_ = false;
    bool halted_ = false;
    std::uint32_t stopCode_ = 0;
    std::uint64_t totalInstructions_ = 0;
};

} // namespace spx3::spu
