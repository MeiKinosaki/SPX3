#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>
#include "ps3_address_space.h"

namespace spx3::ppu {
struct State {
    std::array<std::uint64_t, 32> gpr{};
    // Cell PPU floating-point register file (FPR0-FPR31, IEEE-754 binary64).
    std::array<double, 32> fpr{};
    std::uint32_t fpscr = 0;
    std::uint64_t pc = 0;
    std::uint64_t lr = 0;
    std::uint64_t ctr = 0;
    // Deterministic guest time-base counter; advanced by the emulated scheduler.
    std::uint64_t timeBase = 0;
    std::uint32_t cr = 0;
    std::uint32_t xer = 0;
    bool halted = false;
    std::uint64_t srr0 = 0;
    std::uint64_t srr1 = 0;
    std::uint64_t dar = 0;
    std::uint32_t dsisr = 0;
    std::uint64_t msr = 0;
    std::uint64_t reservationAddress = 0;
    std::uint8_t reservationSize = 0;
    bool reservationValid = false;
    std::uint64_t exception_vector = 0x700;
};
enum class StepResult { Executed, Halted, InvalidInstruction, MemoryFault, Exception };
class Interpreter {
public:
    static constexpr std::size_t kDefaultStandaloneMemoryBudgetBytes = 256U * 1024U * 1024U;
    explicit Interpreter(std::size_t memorySize) noexcept {
        (void)TryResizeMemory(memorySize);
    }
    Interpreter(std::size_t memorySize, std::size_t memoryBudgetBytes) noexcept
        : memoryBudgetBytes_(memoryBudgetBytes), normalMemoryBudgetBytes_(memoryBudgetBytes) {
        (void)TryResizeMemory(memorySize);
    }
    bool SetMemoryBudgetBytes(std::size_t bytes) noexcept {
        if (memory_.size() > bytes) return false;
        normalMemoryBudgetBytes_ = bytes;
        memoryBudgetBytes_ = memoryPressure_
            ? std::max(memory_.size(), std::min(normalMemoryBudgetBytes_, kPressureStandaloneMemoryBudgetBytes))
            : normalMemoryBudgetBytes_;
        return true;
    }
    static constexpr std::size_t kPressureStandaloneMemoryBudgetBytes = 64U * 1024U * 1024U;
    void ApplyMemoryPressure(bool active) noexcept {
        memoryPressure_ = active;
        memoryBudgetBytes_ = active
            ? std::max(memory_.size(), std::min(normalMemoryBudgetBytes_, kPressureStandaloneMemoryBudgetBytes))
            : normalMemoryBudgetBytes_;
        if (addressSpace_) addressSpace_->ApplyMemoryPressure(active);
    }
    bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }
    std::size_t MemoryBudgetBytes() const noexcept { return memoryBudgetBytes_; }
    bool TryResizeMemory(std::size_t bytes) noexcept {
        if (bytes > memoryBudgetBytes_) return false;
        try {
            std::vector<std::uint8_t> replacement(bytes, 0);
            memory_.swap(replacement);
        } catch (...) {
            return false;
        }
        return true;
    }
    explicit Interpreter(memory::AddressSpace& addressSpace) noexcept : addressSpace_(&addressSpace) {}
    State& state() noexcept { return state_; }
    const State& state() const noexcept { return state_; }
    void AdvanceTimeBase(std::uint64_t ticks) noexcept { state_.timeBase += ticks; }
    std::vector<std::uint8_t>& memory() noexcept { return memory_; }
    const std::vector<std::uint8_t>& memory() const noexcept { return memory_; }
    using SyscallHandler = bool (*)(State&, void*) noexcept;
    void SetSyscallHandler(SyscallHandler handler, void* context = nullptr) noexcept {
        syscallHandler_ = handler;
        syscallContext_ = context;
    }
    bool Read32(std::uint64_t address, std::uint32_t& value) const noexcept {
        if (addressSpace_) return addressSpace_->Read32(address, value);
        if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 4 || (address & 3U)) return false;
        const auto p = static_cast<std::size_t>(address);
        value = (std::uint32_t(memory_[p]) << 24) | (std::uint32_t(memory_[p+1]) << 16) |
                (std::uint32_t(memory_[p+2]) << 8) | std::uint32_t(memory_[p+3]);
        return true;
    }
    bool Read64(std::uint64_t address, std::uint64_t& value) const noexcept {
        if (addressSpace_) {
            std::array<std::uint8_t, 8> bytes{};
            if (!addressSpace_->Read(address, bytes.data(), bytes.size()) || (address & 3U)) return false;
            value = 0;
            for (const auto byte : bytes) value = (value << 8) | byte;
            return true;
        }
        if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 8 || (address & 3U)) return false;
        const auto p = static_cast<std::size_t>(address);
        value = 0;
        for (unsigned i = 0; i < 8; ++i) value = (value << 8) | memory_[p + i];
        return true;
    }
    void InvalidateReservationForWrite(std::uint64_t address, std::size_t length) noexcept {
        if (!state_.reservationValid || length == 0U) return;
        const std::uint64_t reserved = state_.reservationAddress;
        const std::uint64_t reservedSize = state_.reservationSize ? state_.reservationSize : 4U;
        if (address <= reserved ? reserved - address < length : address - reserved < reservedSize)
            state_.reservationValid = false;
    }
    bool Write64(std::uint64_t address, std::uint64_t value) noexcept {
        if (address & 3U) return false;
        if (addressSpace_) {
            std::array<std::uint8_t, 8> bytes{};
            for (unsigned i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(value >> (56U - i * 8U));
            if (!addressSpace_->Write(address, bytes.data(), bytes.size())) return false;
        } else {
            if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 8) return false;
            const auto p = static_cast<std::size_t>(address);
            for (unsigned i = 0; i < 8; ++i) memory_[p + i] = static_cast<std::uint8_t>(value >> (56U - i * 8U));
        }
        InvalidateReservationForWrite(address, 8U);
        return true;
    }
    bool Write32(std::uint64_t address, std::uint32_t value) noexcept {
        if (address & 3U) return false;
        if (addressSpace_) {
            if (!addressSpace_->Write32(address, value)) return false;
        } else {
            if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 4) return false;
            const auto p = static_cast<std::size_t>(address);
            memory_[p] = static_cast<std::uint8_t>(value >> 24);
            memory_[p+1] = static_cast<std::uint8_t>(value >> 16);
            memory_[p+2] = static_cast<std::uint8_t>(value >> 8);
            memory_[p+3] = static_cast<std::uint8_t>(value);
        }
        InvalidateReservationForWrite(address, 4U);
        return true;
    }
    // Commit a multiword guest store as one address-space transaction. This
    // prevents resource-limit failures from leaving an STMW prefix visible.
    bool WriteBytes(std::uint64_t address, const std::uint8_t* bytes,
                    std::size_t length) noexcept {
        if (!bytes && length != 0U) return false;
        if (addressSpace_) {
            if (!addressSpace_->Write(address, bytes, length)) return false;
        } else {
            if (address > memory_.size() ||
                memory_.size() - static_cast<std::size_t>(address) < length) return false;
            if (length != 0U)
                std::memcpy(memory_.data() + static_cast<std::size_t>(address), bytes, length);
        }
        InvalidateReservationForWrite(address, length);
        return true;
    }
    bool CanReadRange(std::uint64_t address, std::size_t length) const noexcept {
        if (addressSpace_) return addressSpace_->IsMapped(address, length, memory::Access::Read);
        return address <= memory_.size() && memory_.size() - static_cast<std::size_t>(address) >= length;
    }
    bool CanWriteRange(std::uint64_t address, std::size_t length) const noexcept {
        if (addressSpace_) return addressSpace_->IsMapped(address, length, memory::Access::Write);
        return address <= memory_.size() && memory_.size() - static_cast<std::size_t>(address) >= length;
    }
    bool Read8(std::uint64_t address, std::uint8_t& value) const noexcept {
        if (addressSpace_) return addressSpace_->Read(address, &value, 1);
        if (!CanReadRange(address, 1)) return false;
        value = memory_[static_cast<std::size_t>(address)]; return true;
    }
    bool Read16(std::uint64_t address, std::uint16_t& value) const noexcept {
        if ((address & 1U) || !CanReadRange(address, 2)) return false;
        std::uint8_t bytes[2]{};
        if (addressSpace_) { if (!addressSpace_->Read(address, bytes, 2)) return false; }
        else { bytes[0] = memory_[static_cast<std::size_t>(address)]; bytes[1] = memory_[static_cast<std::size_t>(address) + 1]; }
        value = static_cast<std::uint16_t>((std::uint16_t(bytes[0]) << 8) | bytes[1]); return true;
    }
    bool Write8(std::uint64_t address, std::uint8_t value) noexcept {
        if (addressSpace_) {
            if (!addressSpace_->Write(address, &value, 1)) return false;
        } else {
            if (!CanWriteRange(address, 1)) return false;
            memory_[static_cast<std::size_t>(address)] = value;
        }
        InvalidateReservationForWrite(address, 1U);
        return true;
    }
    bool Write16(std::uint64_t address, std::uint16_t value) noexcept {
        if ((address & 1U) || !CanWriteRange(address, 2)) return false;
        const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)};
        if (addressSpace_) {
            if (!addressSpace_->Write(address, bytes, 2)) return false;
        } else {
            memory_[static_cast<std::size_t>(address)] = bytes[0];
            memory_[static_cast<std::size_t>(address) + 1] = bytes[1];
        }
        InvalidateReservationForWrite(address, 2U);
        return true;
    }
    static std::uint64_t RotateLeft64(std::uint64_t value, unsigned shift) noexcept {
        shift &= 63U;
        return shift ? ((value << shift) | (value >> (64U - shift))) : value;
    }
    static unsigned CountLeadingZeros32(std::uint32_t value) noexcept {
        if (!value) return 32U;
        unsigned count = 0;
        for (std::uint32_t bit = 0x80000000U; (value & bit) == 0; bit >>= 1U) ++count;
        return count;
    }
    static unsigned CountLeadingZeros64(std::uint64_t value) noexcept {
        if (!value) return 64U;
        unsigned count = 0;
        for (std::uint64_t bit = 0x8000000000000000ULL; (value & bit) == 0; bit >>= 1U) ++count;
        return count;
    }
    static std::uint64_t Mask64(unsigned begin, unsigned end) noexcept {
        std::uint64_t mask = 0;
        for (unsigned bit = 0; bit < 64; ++bit) {
            const bool selected = begin <= end ? (bit >= begin && bit <= end)
                                                : (bit >= begin || bit <= end);
            if (selected) mask |= (std::uint64_t(1) << (63U - bit));
        }
        return mask;
    }
    static std::uint64_t Mask32(unsigned mb, unsigned me) noexcept {
        std::uint64_t mask = 0;
        for (unsigned bit = 0; bit < 32; ++bit) {
            const bool selected = mb <= me ? (bit >= mb && bit <= me) : (bit >= mb || bit <= me);
            if (selected) mask |= (std::uint64_t(1) << (31U - bit));
        }
        return mask;
    }
    bool ReadSpecialRegister(unsigned spr, std::uint64_t& value) const noexcept {
        switch (spr) {
        case 1: value = state_.xer; return true;
        case 26: value = state_.srr0; return true;
        case 27: value = state_.srr1; return true;
        case 19: value = state_.dar; return true;
        case 18: value = state_.dsisr; return true;
        case 8: value = state_.lr; return true;
        case 9: value = state_.ctr; return true;
        default: return false;
        }
    }
    bool WriteSpecialRegister(unsigned spr, std::uint64_t value) noexcept {
        switch (spr) {
        case 1: state_.xer = static_cast<std::uint32_t>(value); return true;
        case 18: state_.dsisr = static_cast<std::uint32_t>(value); return true;
        case 19: state_.dar = value; return true;
        case 26: state_.srr0 = value; return true;
        case 27: state_.srr1 = value; return true;
        case 8: state_.lr = value; return true;
        case 9: state_.ctr = value; return true;
        default: return false;
        }
    }
    bool BranchCondition(unsigned bo, unsigned bi) noexcept {
        bool ctrOk = true;
        bool condOk = true;
        if ((bo & 0x04U) == 0) {
            --state_.ctr;
            ctrOk = ((state_.ctr != 0) != ((bo & 0x02U) != 0));
        }
        if ((bo & 0x10U) == 0) {
            const bool crBit = ((state_.cr >> (31U - (bi & 31U))) & 1U) != 0;
            condOk = crBit == ((bo & 0x08U) != 0);
        }
        return ctrOk && condOk;
    }
    void SetCrField(unsigned field, std::uint64_t lhs, std::uint64_t rhs, bool signedCompare) noexcept {
        const std::uint32_t shift = 28U - ((field & 7U) * 4U);
        std::uint32_t nibble = 0;
        if (lhs == rhs) nibble = 0x2U;
        else if (signedCompare ? static_cast<std::int64_t>(lhs) < static_cast<std::int64_t>(rhs) : lhs < rhs) nibble = 0x8U;
        else nibble = 0x4U;
        // CR field bit 0 mirrors the sticky XER[SO] summary bit.
        if ((state_.xer & (1U << 31U)) != 0) nibble |= 0x1U;
        state_.cr = (state_.cr & ~(0xFU << shift)) | (nibble << shift);
    }
    static std::uint32_t FloatBits(float value) noexcept {
        std::uint32_t bits = 0; std::memcpy(&bits, &value, sizeof(bits)); return bits;
    }
    static float BitsFloat(std::uint32_t bits) noexcept {
        float value = 0.0F; std::memcpy(&value, &bits, sizeof(value)); return value;
    }
    static std::uint64_t DoubleBits(double value) noexcept {
        std::uint64_t bits = 0; std::memcpy(&bits, &value, sizeof(bits)); return bits;
    }
    static double BitsDouble(std::uint64_t bits) noexcept {
        double value = 0.0; std::memcpy(&value, &bits, sizeof(value)); return value;
    }
    void SetFloatingCr(unsigned field, double lhs, double rhs) noexcept {
        const unsigned shift = 28U - ((field & 7U) * 4U);
        const std::uint32_t condition = (std::isnan(lhs) || std::isnan(rhs)) ? 1U :
            (lhs < rhs ? 8U : (lhs > rhs ? 4U : 2U));
        state_.cr = (state_.cr & ~(0xFU << shift)) | (condition << shift);
        state_.fpscr = (state_.fpscr & ~(0xFU << 12U)) | (condition << 12U);
    }
    StepResult FloatingMemory(unsigned primary, unsigned frt, unsigned ra,
                              std::int64_t displacement, std::uint64_t current) noexcept {
        const std::uint64_t address = (ra ? state_.gpr[ra] : 0) +
                                      static_cast<std::uint64_t>(displacement);
        const unsigned alignment = (primary == 48U || primary == 49U ||
                                     primary == 52U || primary == 53U) ? 4U : 8U;
        if ((address & (alignment - 1U)) != 0U)
            return RaiseAlignmentException(address, current);
        if (primary == 48U || primary == 49U) {
            std::uint32_t bits = 0;
            if (!Read32(address, bits)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.fpr[frt] = static_cast<double>(BitsFloat(bits));
        } else if (primary == 50U || primary == 51U) {
            std::uint64_t bits = 0;
            if (!Read64(address, bits)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.fpr[frt] = BitsDouble(bits);
        } else if (primary == 52U || primary == 53U) {
            if (!Write32(address, FloatBits(static_cast<float>(state_.fpr[frt])))) {
                state_.dar = address; return RaiseException(0x300, 0x42000000U);
            }
        } else if (!Write64(address, DoubleBits(state_.fpr[frt]))) {
            state_.dar = address; return RaiseException(0x300, 0x42000000U);
        }
        if ((primary & 1U) != 0U) {
            if (ra == 0U) return StepResult::InvalidInstruction;
            state_.gpr[ra] = address;
        }
        return StepResult::Executed;
    }
    StepResult ExecuteFloating(std::uint32_t op, unsigned primary) noexcept {
        const unsigned frt = (op >> 21U) & 31U, fra = (op >> 16U) & 31U;
        const unsigned frb = (op >> 11U) & 31U, frc = (op >> 6U) & 31U;
        const unsigned xo10 = (op >> 1U) & 1023U;
        const unsigned xo5 = (op >> 1U) & 31U;
        const bool single = primary == 59U;
        const auto roundSingle = [](double v) noexcept { return static_cast<double>(static_cast<float>(v)); };
        const double a = state_.fpr[fra], b = state_.fpr[frb], c = state_.fpr[frc];
        if (primary == 63U && (xo10 == 0U || xo10 == 32U)) {
            SetFloatingCr((op >> 23U) & 7U, a, b); return StepResult::Executed;
        }
        double value = 0.0;
        if (!single) {
            switch (xo5) {
            case 12U: value = roundSingle(b); break;       // frsp
            case 40U: value = -b; break;                   // fneg
            case 72U: value = b; break;                    // fmr
            case 136U: value = -std::fabs(b); break;       // fnabs
            case 264U: value = std::fabs(b); break;        // fabs
            case 22U: value = std::sqrt(b); break;         // fsqrt
            case 23U: value = a >= 0.0 ? c : b; break;     // fsel
            default:
                switch (xo5) {
                case 18U: value = a / b; break;            // fdiv
                case 20U: value = a - b; break;            // fsub
                case 21U: value = a + b; break;            // fadd
                case 25U: value = a * c; break;            // fmul
                case 28U: value = (a * c) - b; break;      // fmsub
                case 29U: value = (a * c) + b; break;      // fmadd
                case 30U: value = -((a * c) - b); break;   // fnmsub
                case 31U: value = -((a * c) + b); break;   // fnmadd
                default: return StepResult::InvalidInstruction;
                }
                break;
            }
        } else {
            switch (xo5) {
            case 18U: value = a / b; break;                // fdivs
            case 20U: value = a - b; break;                // fsubs
            case 21U: value = a + b; break;                // fadds
            case 22U: value = std::sqrt(b); break;         // fsqrts
            case 25U: value = a * c; break;                // fmuls
            case 28U: value = (a * c) - b; break;          // fmsubs
            case 29U: value = (a * c) + b; break;          // fmadds
            case 30U: value = -((a * c) - b); break;       // fnmsubs
            case 31U: value = -((a * c) + b); break;       // fnmadds
            default: return StepResult::InvalidInstruction;
            }
            value = roundSingle(value);
        }
        state_.fpr[frt] = value;
        return StepResult::Executed;
    }
    StepResult RaiseExceptionAt(std::uint64_t vector, std::uint32_t syndrome,
                                std::uint64_t savedPc) noexcept {
        state_.srr0 = savedPc;
        state_.srr1 = state_.msr;
        state_.msr = 0;
        // DSISR is architecturally updated by data-storage and alignment
        // interrupts, not by unrelated program/system-call exceptions.
        if (vector == 0x300U || vector == 0x600U) state_.dsisr = syndrome;
        state_.exception_vector = vector;
        state_.pc = vector;
        return StepResult::Exception;
    }
    StepResult RaiseAlignmentException(std::uint64_t address, std::uint64_t savedPc) noexcept {
        state_.dar = address;
        std::uint32_t instruction = 0U;
        std::uint32_t syndrome = 0U;
        if (Read32(savedPc, instruction)) {
            const unsigned primary = instruction >> 26U;
            // Book III, 5.5.8: encode the instruction fields used by
            // alignment handlers in DSISR (D/DS form versus X form).
            if (primary == 31U) {
                syndrome = ((instruction & 0x00000006U) << 14U) |
                           ((instruction & 0x02000000U) >> 8U) |
                           ((instruction & 0x01E00000U) >> 11U) |
                           ((instruction & 0x03E00000U) >> 16U) |
                           ((instruction & 0x001F0000U) >> 16U);
            } else {
                syndrome = ((instruction & 0x00000003U) << 18U) |
                           ((instruction & 0x04000000U) >> 12U) |
                           ((instruction & 0x78000000U) >> 17U) |
                           ((instruction & 0x03E00000U) >> 16U) |
                           ((instruction & 0x001F0000U) >> 16U);
            }
        }
        return RaiseExceptionAt(0x600U, syndrome, savedPc);
    }
    StepResult RaiseException(std::uint64_t vector, std::uint32_t syndrome = 0) noexcept {
        // Data-storage exceptions are raised after the current instruction has
        // advanced PC; save the instruction address. Other exceptions preserve
        // the current PC (notably instruction-fetch and system-call boundaries).
        const std::uint64_t savedPc = vector == 0x300U && state_.pc >= 4U
            ? state_.pc - 4U : state_.pc;
        return RaiseExceptionAt(vector, syndrome, savedPc);
    }
    StepResult Step() noexcept {
        if (state_.halted) return StepResult::Halted;
        std::uint32_t op = 0;
        if (!Read32(state_.pc, op)) {
            // Instruction-storage faults use vector 0x400. DAR/DSISR describe
            // data-storage accesses and must remain untouched by instruction fetch.
            return RaiseExceptionAt(0x400U, 0U, state_.pc);
        }
        const std::uint64_t current = state_.pc;
        state_.pc += 4;
        const unsigned primary = op >> 26;
        const unsigned rt = (op >> 21) & 31U, ra = (op >> 16) & 31U, rb = (op >> 11) & 31U;
        const std::uint16_t uimm = static_cast<std::uint16_t>(op);
        const std::int64_t simm = static_cast<std::int16_t>(uimm);
        switch (primary) {
        case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55:
            return FloatingMemory(primary, rt, ra, simm, current);
        case 59: case 63:
            return ExecuteFloating(op, primary);
        case 17: { // sc: enter the PS3 system-call boundary
            if (syscallHandler_ && syscallHandler_(state_, syscallContext_))
                return StepResult::Executed;
            return RaiseException(0xC00, 0);
        }
        case 7: state_.gpr[rt] = static_cast<std::uint64_t>(static_cast<std::int64_t>(ra ? state_.gpr[ra] : 0) * simm); return StepResult::Executed; // mulli
        case 8: { // subfic: SI - RA, XER[CA] indicates no borrow
            const std::uint64_t lhs = static_cast<std::uint64_t>(simm);
            const std::uint64_t rhs = state_.gpr[ra];
            const std::uint64_t result = lhs - rhs;
            constexpr std::uint32_t kXerCarry = 1U << 29;
            if (lhs >= rhs) state_.xer |= kXerCarry;
            else state_.xer &= ~kXerCarry;
            state_.gpr[rt] = result;
            return StepResult::Executed;
        }
        case 10: { // cmpwi / cmpdi unsigned immediate comparison
            const unsigned field = (op >> 23U) & 7U;
            const bool is64 = (op & (1U << 21U)) != 0;
            const std::uint64_t lhs = is64 ? state_.gpr[ra] :
                static_cast<std::uint32_t>(state_.gpr[ra]);
            SetCrField(field, lhs, uimm, false);
            return StepResult::Executed;
        }
        case 11: { // cmpwi / cmpdi signed immediate comparison
            const unsigned field = (op >> 23U) & 7U;
            const bool is64 = (op & (1U << 21U)) != 0;
            const std::uint64_t lhs = is64 ? state_.gpr[ra] :
                static_cast<std::uint64_t>(static_cast<std::int64_t>(
                    static_cast<std::int32_t>(state_.gpr[ra])));
            SetCrField(field, lhs, static_cast<std::uint64_t>(simm), true);
            return StepResult::Executed;
        }
        case 12: // addic: add signed immediate and update XER[CA]
        case 13: { // addic.: same operation, also updates CR0
            const std::uint64_t lhs = ra ? state_.gpr[ra] : 0;
            const std::uint64_t rhs = static_cast<std::uint64_t>(simm);
            const std::uint64_t result = lhs + rhs;
            constexpr std::uint32_t kXerCarry = 1U << 29;
            if (result < lhs) state_.xer |= kXerCarry;
            else state_.xer &= ~kXerCarry;
            state_.gpr[rt] = result;
            if (primary == 13U) SetCrField(0, result, 0, true);
            return StepResult::Executed;
        }
        case 14: state_.gpr[rt] = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm); return StepResult::Executed; // addi
        case 15: state_.gpr[rt] = (ra ? state_.gpr[ra] : 0) + (static_cast<std::uint64_t>(simm) << 16); return StepResult::Executed; // addis
        case 24: state_.gpr[ra] = state_.gpr[rt] | uimm; return StepResult::Executed; // ori
        case 25: state_.gpr[ra] = state_.gpr[rt] | (std::uint64_t(uimm) << 16); return StepResult::Executed; // oris
        case 26: state_.gpr[ra] = state_.gpr[rt] ^ uimm; return StepResult::Executed; // xori
        case 27: state_.gpr[ra] = state_.gpr[rt] ^ (std::uint64_t(uimm) << 16); return StepResult::Executed; // xoris
        case 28: state_.gpr[ra] = state_.gpr[rt] & uimm; state_.cr = (state_.cr & 0x0fffffffU) | ((state_.gpr[ra] == 0 ? 2U : (state_.gpr[ra] >> 63 ? 8U : 4U)) << 28); return StepResult::Executed; // andi.
        case 29: state_.gpr[ra] = state_.gpr[rt] & (std::uint64_t(uimm) << 16); state_.cr = (state_.cr & 0x0fffffffU) | ((state_.gpr[ra] == 0 ? 2U : (state_.gpr[ra] >> 63 ? 8U : 4U)) << 28); return StepResult::Executed; // andis.
        case 32: { // lwz
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            std::uint32_t value = 0; if (!Read32(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value; return StepResult::Executed;
        }
        case 33: { // lwzu (update form; RA must not be zero or equal RT)
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            std::uint32_t value = 0;
            if (!Read32(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value;
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 34: { // lbz
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            std::uint8_t value = 0;
            if (!Read8(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value; return StepResult::Executed;
        }
        case 35: { // lbzu
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            std::uint8_t value = 0;
            if (!Read8(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value;
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 40: { // lhz
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            std::uint16_t value = 0;
            if (!Read16(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value; return StepResult::Executed;
        }
        case 41: { // lhzu
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            std::uint16_t value = 0;
            if (!Read16(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
            state_.gpr[rt] = value;
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 42: { // lha: load halfword algebraic (sign-extended)
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            std::uint16_t raw = 0;
            if (!Read16(address, raw)) {
                state_.dar = address;
                return RaiseException(0x300, 0x40000000U);
            }
            state_.gpr[rt] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(raw)));
            return StepResult::Executed;
        }
        case 43: { // lhau: load halfword algebraic with update
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            std::uint16_t raw = 0;
            if (!Read16(address, raw)) {
                state_.dar = address;
                return RaiseException(0x300, 0x40000000U);
            }
            state_.gpr[rt] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(raw)));
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 36: { // stw
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            if (!Write32(address, static_cast<std::uint32_t>(state_.gpr[rt]))) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            return StepResult::Executed;
        }
        case 37: { // stwu (update form; RA must not be zero or equal RT)
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            if (!Write32(address, static_cast<std::uint32_t>(state_.gpr[rt]))) {
                state_.dar = address;
                return RaiseException(0x300, 0x42000000U);
            }
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 46: { // lmw: load multiple words, big-endian
            const std::uint64_t base = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            const std::uint64_t count = 32U - rt;
            if ((base & 3U) != 0U) return RaiseAlignmentException(base, current);
            if (!CanReadRange(base, static_cast<std::size_t>(count * 4U))) {
                state_.dar = base;
                return RaiseException(0x300, 0x40000000U);
            }
            for (unsigned reg = rt; reg < 32; ++reg) {
                std::uint32_t value = 0;
                if (!Read32(base + (reg - rt) * 4U, value)) {
                    state_.dar = base + (reg - rt) * 4U;
                    return RaiseException(0x300, 0x40000000U);
                }
                state_.gpr[reg] = value;
            }
            return StepResult::Executed;
        }
        case 47: { // stmw: store multiple words, big-endian
            const std::uint64_t base = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            const std::uint64_t count = 32U - rt;
            if ((base & 3U) != 0U) return RaiseAlignmentException(base, current);
            if (!CanWriteRange(base, static_cast<std::size_t>(count * 4U))) {
                state_.dar = base;
                return RaiseException(0x300, 0x42000000U);
            }
            std::array<std::uint8_t, 128U> transfer{};
            for (unsigned reg = rt; reg < 32; ++reg) {
                const std::uint32_t value = static_cast<std::uint32_t>(state_.gpr[reg]);
                const std::size_t offset = static_cast<std::size_t>(reg - rt) * 4U;
                transfer[offset] = static_cast<std::uint8_t>(value >> 24U);
                transfer[offset + 1U] = static_cast<std::uint8_t>(value >> 16U);
                transfer[offset + 2U] = static_cast<std::uint8_t>(value >> 8U);
                transfer[offset + 3U] = static_cast<std::uint8_t>(value);
            }
            if (!WriteBytes(base, transfer.data(), static_cast<std::size_t>(count * 4U))) {
                state_.dar = base;
                return RaiseException(0x300, 0x42000000U);
            }
            return StepResult::Executed;
        }
        case 16: { // bc / bcl
            const unsigned bo = (op >> 21) & 31U;
            const unsigned bi = (op >> 16) & 31U;
            const std::int32_t displacement = static_cast<std::int16_t>(op & 0xFFFCU);
            if (op & 1U) state_.lr = current + 4;
            if (BranchCondition(bo, bi))
                state_.pc = (op & 2U) ? static_cast<std::uint64_t>(static_cast<std::int64_t>(displacement)) : current + displacement;
            return StepResult::Executed;
        }
        case 38: { // stb
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if (!Write8(address, static_cast<std::uint8_t>(state_.gpr[rt]))) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            return StepResult::Executed;
        }
        case 39: { // stbu
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if (!Write8(address, static_cast<std::uint8_t>(state_.gpr[rt]))) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 44: { // sth
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            if (!Write16(address, static_cast<std::uint16_t>(state_.gpr[rt]))) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            return StepResult::Executed;
        }
        case 45: { // sthu
            if (ra == 0 || ra == rt) return StepResult::InvalidInstruction;
            const std::uint64_t address = state_.gpr[ra] + static_cast<std::uint64_t>(simm);
            if ((address & 1U) != 0U) return RaiseAlignmentException(address, current);
            if (!Write16(address, static_cast<std::uint16_t>(state_.gpr[rt]))) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 58: { // ld / ldu / lwa (DS-form)
            const unsigned dsXo = op & 3U;
            if (dsXo == 3U || (dsXo == 1U && (ra == 0U || ra == rt))) return StepResult::InvalidInstruction;
            const std::int64_t displacement = static_cast<std::int16_t>(op & 0xFFFCU);
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(displacement);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            if (dsXo == 2U) {
                std::uint32_t value = 0;
                if (!Read32(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
                state_.gpr[rt] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(value)));
            } else {
                std::uint64_t value = 0;
                if (!Read64(address, value)) { state_.dar = address; return RaiseException(0x300, 0x40000000U); }
                state_.gpr[rt] = value;
            }
            if (dsXo == 1U) state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 62: { // std / stdu (DS-form)
            const unsigned dsXo = op & 3U;
            if (dsXo > 1U || (dsXo == 1U && (ra == 0U || ra == rt))) return StepResult::InvalidInstruction;
            const std::int64_t displacement = static_cast<std::int16_t>(op & 0xFFFCU);
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(displacement);
            if ((address & 3U) != 0U) return RaiseAlignmentException(address, current);
            if (!Write64(address, state_.gpr[rt])) { state_.dar = address; return RaiseException(0x300, 0x42000000U); }
            if (dsXo == 1U) state_.gpr[ra] = address;
            return StepResult::Executed;
        }
        case 18: { // b / bl
            const std::int32_t displacement = static_cast<std::int32_t>(op & 0x03fffffcU);
            const std::int64_t signedDisplacement = (displacement & 0x02000000) ? (std::int64_t(displacement) - 0x04000000LL) : displacement;
            if (op & 1U) state_.lr = current + 4;
            state_.pc = (op & 2U) ? static_cast<std::uint64_t>(signedDisplacement) : current + signedDisplacement;
            return StepResult::Executed;
        }
        case 19: {
            const unsigned xo = (op >> 1) & 1023U;
            if (xo == 0U) { // mcrf: copy one CR field to another
                const unsigned destination = (op >> 23U) & 7U;
                const unsigned source = (op >> 18U) & 7U;
                const unsigned destinationShift = 28U - destination * 4U;
                const unsigned sourceShift = 28U - source * 4U;
                const std::uint32_t field = (state_.cr >> sourceShift) & 0xFU;
                state_.cr = (state_.cr & ~(0xFU << destinationShift)) |
                            (field << destinationShift);
                return StepResult::Executed;
            }
            if (xo == 50U) { // rfi: privileged return from interrupt
                // RFI has no operands: every bit other than the primary opcode
                // and XO must be zero (canonical encoding 0x4C000064).
                if (op != 0x4C000064U) return StepResult::InvalidInstruction;
                // MSR[PR] is bit 14 in architectural MSR numbering.
                constexpr std::uint64_t kMsrProblemState = 1ULL << (63U - 14U);
                if (state_.msr & kMsrProblemState)
                    return RaiseExceptionAt(0x700U, 0U, current);
                state_.msr = state_.srr1;
                state_.pc = state_.srr0;
                return StepResult::Executed;
            }
            if (xo == 150U) { // isync: serialize prior memory-visible execution effects.
                std::atomic_thread_fence(std::memory_order_seq_cst);
                return StepResult::Executed;
            }
            if (xo == 16U || xo == 528U) { // bclr / bcctr
                const unsigned bo = (op >> 21U) & 31U;
                const unsigned bi = (op >> 16U) & 31U;
                const std::uint64_t target = (xo == 16U ? state_.lr : state_.ctr) & ~std::uint64_t(3);
                if (xo == 528U && (bo & 0x04U) == 0U)
                    return StepResult::InvalidInstruction; // bcctr cannot decrement/test CTR
                bool take = true;
                if ((bo & 0x10U) == 0U) {
                    const bool bit = ((state_.cr >> (31U - bi)) & 1U) != 0U;
                    take = bit == ((bo & 0x08U) != 0U);
                }
                if (op & 1U) state_.lr = current + 4U;
                if (take) state_.pc = target;
                return StepResult::Executed;
            }
            // CR logical instructions use architectural bit numbering (0 is MSB).
            if (xo == 33U || xo == 129U || xo == 193U || xo == 225U ||
                xo == 257U || xo == 289U || xo == 417U || xo == 449U) {
                const unsigned bt = (op >> 21U) & 31U;
                const unsigned ba = (op >> 16U) & 31U;
                const unsigned bb = (op >> 11U) & 31U;
                const bool a = ((state_.cr >> (31U - ba)) & 1U) != 0U;
                const bool b = ((state_.cr >> (31U - bb)) & 1U) != 0U;
                bool value = false;
                switch (xo) {
                case 33U: value = !(a || b); break;       // crnor
                case 129U: value = a && !b; break;       // crandc
                case 193U: value = a != b; break;        // crxor
                case 225U: value = !(a && b); break;     // crnand
                case 257U: value = a && b; break;        // crand
                case 289U: value = a == b; break;        // creqv
                case 417U: value = a || !b; break;       // crorc
                case 449U: value = a || b; break;        // cror
                default: return StepResult::InvalidInstruction;
                }
                const std::uint32_t mask = 1U << (31U - bt);
                state_.cr = value ? (state_.cr | mask) : (state_.cr & ~mask);
                return StepResult::Executed;
            }
            return StepResult::InvalidInstruction;
        }
        case 20: case 21: case 23: { // rlwimi / rlwinm / rlwnm
            const unsigned sh = primary == 23U
                ? static_cast<unsigned>(state_.gpr[rb] & 31U)
                : ((op >> 11) & 31U);
            const unsigned mb = (op >> 6) & 31U;
            const unsigned me = (op >> 1) & 31U;
            const std::uint32_t source = static_cast<std::uint32_t>(state_.gpr[rt]);
            const std::uint32_t rotated = sh
                ? ((source << sh) | (source >> (32U - sh))) : source;
            const std::uint32_t mask = static_cast<std::uint32_t>(Mask32(mb, me));
            if (primary == 20U)
                state_.gpr[ra] = (state_.gpr[ra] & ~std::uint64_t(mask)) | (rotated & mask);
            else
                state_.gpr[ra] = rotated & mask;
            if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
            return StepResult::Executed;
        }
        case 30: { // PPC64 rotate-left-doubleword immediate forms (MD)
            const unsigned xo = (op >> 2) & 7U;
            if (xo > 3U) return StepResult::InvalidInstruction;
            const unsigned shift = ((op >> 11) & 31U) | ((op & 2U) << 4U);
            const unsigned maskBegin = ((op >> 6) & 31U) | (op & 0x20U);
            const unsigned effectiveBegin = xo == 1U ? 0U : maskBegin;
            const unsigned maskEnd = xo == 1U ? maskBegin :
                ((xo == 2U || xo == 3U) ? ((63U - shift) & 63U) : 63U);
            const std::uint64_t rotated = shift
                ? ((state_.gpr[rt] << shift) | (state_.gpr[rt] >> (64U - shift)))
                : state_.gpr[rt];
            const std::uint64_t mask = Mask64(effectiveBegin, maskEnd);
            if (xo == 3U) state_.gpr[ra] = (state_.gpr[ra] & ~mask) | (rotated & mask);
            else state_.gpr[ra] = rotated & mask;
            if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
            return StepResult::Executed;
        }
        case 31: {
            const unsigned xo = (op >> 1) & 1023U;
            if (xo == 15U) { // isel: select a GPR source using one CR bit
                const unsigned conditionBit = (op >> 6U) & 31U;
                const bool condition = ((state_.cr >> (31U - conditionBit)) & 1U) != 0U;
                const std::uint64_t sourceA = ra == 0U ? 0U : state_.gpr[ra];
                state_.gpr[rt] = condition ? sourceA : state_.gpr[rb];
                return StepResult::Executed;
            }
            // The interpreter has no modeled CPU data/instruction cache.
            // These cache-management and prefetch operations therefore have
            // no guest-visible effect in the coherent backing-memory model.
            if (xo == 54U || xo == 86U || xo == 246U || xo == 278U || xo == 982U) {
                return StepResult::Executed; // dcbst, dcbf, dcbtst, dcbt, icbi
            }
            if (xo == 512U) { // mcrxr: move XER summary bits into a CR field and clear them
                const unsigned field = (op >> 23U) & 7U;
                const unsigned shift = 28U - field * 4U;
                const std::uint32_t xerMask = (1U << 31U) | (1U << 30U) | (1U << 29U);
                const std::uint32_t nibble =
                    ((state_.xer >> 28U) & 0x8U) |
                    ((state_.xer >> 28U) & 0x4U) |
                    ((state_.xer >> 28U) & 0x2U);
                state_.cr = (state_.cr & ~(0xFU << shift)) | (nibble << shift);
                state_.xer &= ~xerMask;
                return StepResult::Executed;
            }
            if (xo == 19U) { // mfcr: copy the complete condition register to a GPR
                state_.gpr[rt] = state_.cr;
                return StepResult::Executed;
            }
            if (xo == 144U) { // mtcrf: write only CR fields selected by FXM
                const std::uint32_t fieldMask = (op >> 12U) & 0xFFU;
                const std::uint32_t source = static_cast<std::uint32_t>(state_.gpr[rt]);
                for (unsigned field = 0; field < 8U; ++field) {
                    if ((fieldMask & (1U << (7U - field))) == 0U) continue;
                    const unsigned shift = 28U - field * 4U;
                    const std::uint32_t mask = 0xFU << shift;
                    state_.cr = (state_.cr & ~mask) | (source & mask);
                }
                return StepResult::Executed;
            }
            if (xo == 20U) { // lwarx: reserve one aligned 32-bit guest word
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                std::uint32_t value = 0;
                if ((address & 3U) != 0U) {
                    state_.reservationValid = false;
                    return RaiseAlignmentException(address, current);
                }
                if (!Read32(address, value)) {
                    state_.dar = address;
                    state_.reservationValid = false;
                    return RaiseException(0x300U, 0x40000000U);
                }
                state_.gpr[rt] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(value)));
                state_.reservationAddress = address;
                state_.reservationSize = 4U;
                state_.reservationValid = true;
                return StepResult::Executed;
            }
            if (xo == 84U) { // ldarx: reserve one aligned 64-bit guest doubleword
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                std::uint64_t value = 0;
                if ((address & 7U) != 0U) {
                    state_.reservationValid = false;
                    state_.reservationSize = 0U;
                    return RaiseAlignmentException(address, current);
                }
                if (!Read64(address, value)) {
                    state_.dar = address;
                    state_.reservationValid = false;
                    state_.reservationSize = 0U;
                    return RaiseException(0x300U, 0x40000000U);
                }
                state_.gpr[rt] = value;
                state_.reservationAddress = address;
                state_.reservationSize = 8U;
                state_.reservationValid = true;
                return StepResult::Executed;
            }
            if (xo == 214U) { // stdcx.: conditional 64-bit store
                if ((op & 1U) == 0U) return StepResult::InvalidInstruction;
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                if ((address & 7U) != 0U) {
                    state_.reservationValid = false;
                    state_.reservationSize = 0U;
                    return RaiseAlignmentException(address, current);
                }
                const bool canStore = state_.reservationValid && state_.reservationSize == 8U &&
                                      state_.reservationAddress == address;
                state_.reservationValid = false;
                state_.reservationSize = 0U;
                if (canStore && !Write64(address, state_.gpr[rt])) {
                    state_.dar = address;
                    return RaiseException(0x300U, 0x42000000U);
                }
                const std::uint32_t so = state_.xer & (1U << 31U);
                const std::uint32_t cr0 = (canStore ? 0x2U : 0U) | (so ? 0x1U : 0U);
                state_.cr = (state_.cr & ~(0xFU << 28U)) | (cr0 << 28U);
                return StepResult::Executed;
            }
            if (xo == 150U) { // stwcx.: conditional store using the local reservation
                if ((op & 1U) == 0U) return StepResult::InvalidInstruction;
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                if ((address & 3U) != 0U) {
                    state_.reservationValid = false;
                    state_.reservationSize = 0U;
                    return RaiseAlignmentException(address, current);
                }
                const bool canStore = state_.reservationValid && state_.reservationAddress == address &&
                                      state_.reservationSize == 4U;
                state_.reservationValid = false;
                state_.reservationSize = 0U;
                if (canStore && !Write32(address, static_cast<std::uint32_t>(state_.gpr[rt]))) {
                    state_.dar = address;
                    return RaiseException(0x300U, 0x42000000U);
                }
                const unsigned shift = 28U;
                const std::uint32_t so = state_.xer & (1U << 31U);
                const std::uint32_t cr0 = (canStore ? 0x2U : 0U) | (so ? 0x1U : 0U);
                state_.cr = (state_.cr & ~(0xFU << shift)) | (cr0 << shift);
                return StepResult::Executed;
            }
            // Indexed integer loads/stores used heavily by PPC64 code.

            // Indexed integer loads/stores used heavily by PPC64 code.
            if (xo == 21U || xo == 53U || xo == 23U || xo == 55U ||
                xo == 87U || xo == 119U || xo == 279U || xo == 311U ||
                xo == 343U || xo == 375U) {
                const bool update = xo == 53U || xo == 55U || xo == 119U || xo == 311U || xo == 375U;
                if (update && (ra == 0U || ra == rt)) return StepResult::InvalidInstruction;
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + state_.gpr[rb];
                std::uint64_t value = 0;
                bool ok = false;
                const unsigned accessAlignment = (xo == 87U || xo == 119U) ? 1U :
                    ((xo == 279U || xo == 311U || xo == 343U || xo == 375U) ? 2U :
                    ((xo == 21U || xo == 53U) ? 4U : 4U));
                if ((address & (accessAlignment - 1U)) != 0U)
                    return RaiseAlignmentException(address, current);
                if (xo == 21U || xo == 53U) ok = Read64(address, value);
                else if (xo == 23U || xo == 55U) { std::uint32_t v=0; ok=Read32(address,v); value=v; }
                else if (xo == 87U || xo == 119U) { std::uint8_t v=0; ok=Read8(address,v); value=v; }
                else { std::uint16_t v=0; ok=Read16(address,v); value=(xo == 343U || xo == 375U) ? static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(v))) : v; }
                if (!ok) { state_.dar=address; return RaiseException(0x300,0x40000000U); }
                state_.gpr[rt]=value;
                if (update) state_.gpr[ra]=address;
                return StepResult::Executed;
            }
            if (xo == 149U || xo == 181U || xo == 151U || xo == 183U ||
                xo == 215U || xo == 247U || xo == 407U || xo == 439U) {
                const bool update = xo == 181U || xo == 183U || xo == 247U || xo == 439U;
                if (update && (ra == 0U || ra == rt)) return StepResult::InvalidInstruction;
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + state_.gpr[rb];
                bool ok = false;
                const unsigned accessAlignment = (xo == 215U || xo == 247U) ? 1U :
                    ((xo == 407U || xo == 439U) ? 2U : 4U);
                if ((address & (accessAlignment - 1U)) != 0U)
                    return RaiseAlignmentException(address, current);
                if (xo == 149U || xo == 181U) ok=Write64(address,state_.gpr[rt]);
                else if (xo == 151U || xo == 183U) ok=Write32(address,static_cast<std::uint32_t>(state_.gpr[rt]));
                else if (xo == 215U || xo == 247U) ok=Write8(address,static_cast<std::uint8_t>(state_.gpr[rt]));
                else ok=Write16(address,static_cast<std::uint16_t>(state_.gpr[rt]));
                if (!ok) { state_.dar=address; return RaiseException(0x300,0x42000000U); }
                if (update) state_.gpr[ra]=address;
                return StepResult::Executed;
            }
            if (xo == 535U || xo == 567U || xo == 599U || xo == 631U ||
                xo == 663U || xo == 695U || xo == 727U || xo == 759U) {
                // Indexed floating-point loads/stores: lfsx/u, lfdx/u, stfsx/u, stfdx/u.
                const bool update = xo == 567U || xo == 631U || xo == 695U || xo == 759U;
                const bool load = xo == 535U || xo == 567U || xo == 599U || xo == 631U;
                const bool single = xo == 535U || xo == 567U || xo == 663U || xo == 695U;
                const std::size_t width = single ? 4U : 8U;
                if (update && (ra == 0U || ra == rt)) return StepResult::InvalidInstruction;
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                if ((address & (width - 1U)) != 0U) {
                    return RaiseAlignmentException(address, current);
                }
                if (load) {
                    if (single) {
                        std::uint32_t bits = 0;
                        if (!Read32(address, bits)) {
                            state_.dar = address;
                            return RaiseException(0x300U, 0x40000000U);
                        }
                        float value = 0.0F;
                        std::memcpy(&value, &bits, sizeof(value));
                        state_.fpr[rt] = static_cast<double>(value);
                    } else {
                        std::uint64_t bits = 0;
                        if (!Read64(address, bits)) {
                            state_.dar = address;
                            return RaiseException(0x300U, 0x40000000U);
                        }
                        std::memcpy(&state_.fpr[rt], &bits, sizeof(bits));
                    }
                } else {
                    bool ok = false;
                    if (single) {
                        const float value = static_cast<float>(state_.fpr[rt]);
                        std::uint32_t bits = 0;
                        std::memcpy(&bits, &value, sizeof(bits));
                        ok = Write32(address, bits);
                    } else {
                        std::uint64_t bits = 0;
                        std::memcpy(&bits, &state_.fpr[rt], sizeof(bits));
                        ok = Write64(address, bits);
                    }
                    if (!ok) {
                        state_.dar = address;
                        return RaiseException(0x300U, 0x42000000U);
                    }
                }
                if (update) state_.gpr[ra] = address;
                return StepResult::Executed;
            }
            if (xo == 534U || xo == 790U) { // lwbrx / lhbrx: indexed byte-reversed loads
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                if ((xo == 534U && (address & 3U) != 0U) ||
                    (xo == 790U && (address & 1U) != 0U)) {
                    return RaiseAlignmentException(address, current);
                }
                if (xo == 534U) {
                    std::uint32_t value = 0;
                    if (!Read32(address, value)) {
                        state_.dar = address;
                        return RaiseException(0x300U, 0x40000000U);
                    }
                    state_.gpr[rt] = ((value & 0x000000FFU) << 24U) |
                                     ((value & 0x0000FF00U) << 8U) |
                                     ((value & 0x00FF0000U) >> 8U) |
                                     ((value & 0xFF000000U) >> 24U);
                } else {
                    std::uint16_t value = 0;
                    if (!Read16(address, value)) {
                        state_.dar = address;
                        return RaiseException(0x300U, 0x40000000U);
                    }
                    state_.gpr[rt] = static_cast<std::uint16_t>((value << 8U) | (value >> 8U));
                }
                return StepResult::Executed;
            }
            if (xo == 662U || xo == 918U) { // stwbrx / sthbrx: indexed byte-reversed stores
                const std::uint64_t address = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                if ((xo == 662U && (address & 3U) != 0U) ||
                    (xo == 918U && (address & 1U) != 0U)) {
                    return RaiseAlignmentException(address, current);
                }
                bool ok = false;
                if (xo == 662U) {
                    const std::uint32_t value = static_cast<std::uint32_t>(state_.gpr[rt]);
                    const std::uint32_t reversed = ((value & 0x000000FFU) << 24U) |
                                                   ((value & 0x0000FF00U) << 8U) |
                                                   ((value & 0x00FF0000U) >> 8U) |
                                                   ((value & 0xFF000000U) >> 24U);
                    ok = Write32(address, reversed);
                } else {
                    const std::uint16_t value = static_cast<std::uint16_t>(state_.gpr[rt]);
                    ok = Write16(address, static_cast<std::uint16_t>((value << 8U) | (value >> 8U)));
                }
                if (!ok) {
                    state_.dar = address;
                    return RaiseException(0x300U, 0x42000000U);
                }
                return StepResult::Executed;
            }
            if (xo == 1014U) { // dcbz: zero the aligned 128-byte Cell PPU cache block
                const std::uint64_t effectiveAddress = (ra ? state_.gpr[ra] : 0U) + state_.gpr[rb];
                constexpr std::uint64_t kPpuCacheLineBytes = 128U;
                const std::uint64_t blockAddress = effectiveAddress & ~(kPpuCacheLineBytes - 1U);
                if (!CanWriteRange(blockAddress, static_cast<std::size_t>(kPpuCacheLineBytes))) {
                    state_.dar = effectiveAddress;
                    return RaiseException(0x300U, 0x42000000U);
                }
                for (std::uint64_t offset = 0; offset < kPpuCacheLineBytes; ++offset) {
                    if (!Write8(blockAddress + offset, 0U)) {
                        state_.dar = effectiveAddress;
                        return RaiseException(0x300U, 0x42000000U);
                    }
                }
                return StepResult::Executed;
            }
            if (xo == 598U) { // sync
                std::atomic_thread_fence(std::memory_order_seq_cst);
                return StepResult::Executed;
            }
            if (xo == 854U) { // eieio
                std::atomic_thread_fence(std::memory_order_seq_cst);
                return StepResult::Executed;
            }
            if (xo == 19U) { state_.gpr[rt] = state_.cr; return StepResult::Executed; } // mfcr
            if (xo == 83U) { // mfmsr is privileged on PowerPC
                constexpr std::uint64_t kMsrProblemState = 1ULL << (63U - 14U);
                if (state_.msr & kMsrProblemState)
                    return RaiseExceptionAt(0x700U, 0U, current);
                state_.gpr[rt] = state_.msr;
                return StepResult::Executed;
            }
            if (xo == 146U) { // mtmsr is privileged
                constexpr std::uint64_t kMsrProblemState = 1ULL << (63U - 14U);
                if (state_.msr & kMsrProblemState)
                    return RaiseExceptionAt(0x700U, 0U, current);
                state_.msr = state_.gpr[rt];
                return StepResult::Executed;
            }
            if (xo == 144U) { // mtcrf
                const unsigned fxm = (op >> 12) & 0xFFU;
                const std::uint32_t source = static_cast<std::uint32_t>(state_.gpr[rt]);
                for (unsigned field = 0; field < 8; ++field) {
                    if (fxm & (1U << (7U - field))) {
                        const unsigned shift = 28U - field * 4U;
                        state_.cr = (state_.cr & ~(0xFU << shift)) | (source & (0xFU << shift));
                    }
                }
                return StepResult::Executed;
            }
            if (xo == 371U) { // mftb: read the upper or lower guest time-base register
                const unsigned tbr = ((op >> 16) & 31U) | (((op >> 11) & 31U) << 5);
                if (tbr == 268U) state_.gpr[rt] = static_cast<std::uint32_t>(state_.timeBase);
                else if (tbr == 269U) state_.gpr[rt] = static_cast<std::uint32_t>(state_.timeBase >> 32U);
                else return StepResult::InvalidInstruction;
                return StepResult::Executed;
            }
            if (xo == 339U) { // mfspr
                const unsigned spr = ((op >> 16) & 31U) | (((op >> 11) & 31U) << 5);
                // Exception-save and data-storage registers are supervisor-only.
                if (spr == 18U || spr == 19U || spr == 26U || spr == 27U) {
                    constexpr std::uint64_t kMsrProblemState = 1ULL << (63U - 14U);
                    if (state_.msr & kMsrProblemState)
                        return RaiseExceptionAt(0x700U, 0U, current);
                }
                std::uint64_t value = 0;
                if (!ReadSpecialRegister(spr, value)) return StepResult::InvalidInstruction;
                state_.gpr[rt] = value;
                return StepResult::Executed;
            }
            if (xo == 467U) { // mtspr
                const unsigned spr = ((op >> 16) & 31U) | (((op >> 11) & 31U) << 5);
                // XER/LR/CTR are user-accessible; exception-save and
                // data-storage registers are supervisor-only.
                if (spr == 18U || spr == 19U || spr == 26U || spr == 27U) {
                    constexpr std::uint64_t kMsrProblemState = 1ULL << (63U - 14U);
                    if (state_.msr & kMsrProblemState)
                        return RaiseExceptionAt(0x700U, 0U, current);
                }
                if (!WriteSpecialRegister(spr, state_.gpr[rt])) return StepResult::InvalidInstruction;
                return StepResult::Executed;
            }
            if (xo == 202U) { // addze: RA + XER[CA]
                const std::uint64_t lhs = state_.gpr[ra];
                const std::uint64_t carry = (state_.xer >> 29) & 1U;
                const std::uint64_t result = lhs + carry;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                if (carry && result == 0) state_.xer |= kXerCarry;
                else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 234U) { // addme: RA + XER[CA] - 1
                const std::uint64_t lhs = state_.gpr[ra];
                const std::uint64_t carry = (state_.xer >> 29) & 1U;
                const std::uint64_t result = lhs + carry - 1U;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                if (lhs != 0 || carry != 0) state_.xer |= kXerCarry;
                else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 200U) { // subfze: 0 - RA - (1 - CA)
                const std::uint64_t rhs = state_.gpr[ra];
                const std::uint64_t carryIn = (state_.xer >> 29) & 1U;
                const std::uint64_t borrow = 1U - carryIn;
                const std::uint64_t result = 0ULL - rhs - borrow;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                if (rhs == 0 && borrow == 0) state_.xer |= kXerCarry;
                else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 136U) { // subfe: RB - RA - (1 - CA)
                const std::uint64_t lhs = state_.gpr[rb], rhs = state_.gpr[ra];
                const std::uint64_t carryIn = (state_.xer >> 29) & 1U;
                const std::uint64_t borrow = 1U - carryIn;
                const std::uint64_t result = lhs - rhs - borrow;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                const bool noBorrow = borrow ? (lhs > rhs) : (lhs >= rhs);
                if (noBorrow) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 8U) { // subfc: RB - RA, XER[CA] indicates no borrow
                const std::uint64_t lhs = state_.gpr[rb], rhs = state_.gpr[ra];
                const std::uint64_t result = lhs - rhs;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                if (lhs >= rhs) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 10U) { // addc: RA + RB with carry-out
                const std::uint64_t lhs = state_.gpr[ra], rhs = state_.gpr[rb];
                const std::uint64_t result = lhs + rhs;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                if (result < lhs) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 26U) { // cntlzw
                const std::uint32_t v=static_cast<std::uint32_t>(state_.gpr[rt]);
                state_.gpr[ra]=CountLeadingZeros32(v);
                if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
                return StepResult::Executed;
            }
            if (xo == 122U) { // popcntb: count set bits independently in each byte
                const std::uint64_t source = state_.gpr[rt];
                std::uint64_t result = 0;
                for (unsigned byte = 0; byte < 8U; ++byte) {
                    std::uint8_t value = static_cast<std::uint8_t>(source >> (byte * 8U));
                    value = static_cast<std::uint8_t>(value - ((value >> 1U) & 0x55U));
                    value = static_cast<std::uint8_t>((value & 0x33U) + ((value >> 2U) & 0x33U));
                    value = static_cast<std::uint8_t>((value + (value >> 4U)) & 0x0FU);
                    result |= std::uint64_t(value) << (byte * 8U);
                }
                state_.gpr[ra] = result;
                return StepResult::Executed;
            }
            if (xo == 378U) { // popcntw: count set bits independently in each word
                const std::uint64_t source = state_.gpr[rt];
                std::uint64_t result = 0;
                for (unsigned word = 0; word < 2U; ++word) {
                    std::uint32_t value = static_cast<std::uint32_t>(source >> (word * 32U));
                    value = value - ((value >> 1U) & 0x55555555U);
                    value = (value & 0x33333333U) + ((value >> 2U) & 0x33333333U);
                    value = (value + (value >> 4U)) & 0x0F0F0F0FU;
                    value = value + (value >> 8U);
                    value = value + (value >> 16U);
                    result |= std::uint64_t(value & 0x3FU) << (word * 32U);
                }
                state_.gpr[ra] = result;
                return StepResult::Executed;
            }
            if (xo == 506U) { // popcntd: count all set bits in the doubleword
                std::uint64_t value = state_.gpr[rt];
                value = value - ((value >> 1U) & 0x5555555555555555ULL);
                value = (value & 0x3333333333333333ULL) + ((value >> 2U) & 0x3333333333333333ULL);
                value = (value + (value >> 4U)) & 0x0F0F0F0F0F0F0F0FULL;
                value = value + (value >> 8U);
                value = value + (value >> 16U);
                value = value + (value >> 32U);
                state_.gpr[ra] = value & 0x7FU;
                return StepResult::Executed;
            }
            if (xo == 58U) { // cntlzd
                const std::uint64_t v=state_.gpr[rt];
                state_.gpr[ra]=CountLeadingZeros64(v);
                if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
                return StepResult::Executed;
            }
            if (xo == 922U) { state_.gpr[ra]=static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(state_.gpr[rt]))); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // extsh
            if (xo == 954U) { state_.gpr[ra]=static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(state_.gpr[rt]))); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // extsb
            if (xo == 986U) { state_.gpr[ra]=static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(state_.gpr[rt]))); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // extsw
            if (xo == 27U) { // sld: any high shift bit makes the result zero
                const std::uint64_t amount = state_.gpr[rb];
                state_.gpr[ra] = (amount & ~std::uint64_t(63U)) ? 0U : state_.gpr[rt] << amount;
                return StepResult::Executed;
            }
            if (xo == 539U) { // srd
                const std::uint64_t amount = state_.gpr[rb];
                state_.gpr[ra] = (amount & ~std::uint64_t(63U)) ? 0U : state_.gpr[rt] >> amount;
                return StepResult::Executed;
            }
            if (xo == 824U) { // srawi
                const unsigned amount = (op >> 11U) & 31U;
                const std::int32_t value = static_cast<std::int32_t>(state_.gpr[rt]);
                const std::uint32_t raw = static_cast<std::uint32_t>(value);
                const std::uint32_t shifted = amount == 0U ? raw :
                    (value < 0 ? ((raw >> amount) | (~std::uint32_t(0) << (32U - amount)))
                               : (raw >> amount));
                state_.gpr[ra] = shifted;
                constexpr std::uint32_t kXerCarry = 1U << 29U;
                const bool discarded = value < 0 && amount != 0U &&
                    (raw & ((std::uint32_t(1) << amount) - 1U)) != 0U;
                if (discarded) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                if (op & 1U) SetCrField(0, shifted, 0, true);
                return StepResult::Executed;
            }
            if (xo == 413U || xo == 445U) { // sradi
                const unsigned amount = ((op >> 11U) & 31U) | ((op & 2U) << 4U);
                const std::int64_t value = static_cast<std::int64_t>(state_.gpr[rt]);
                const std::uint64_t raw = state_.gpr[rt];
                const std::uint64_t shifted = amount == 0U ? raw :
                    (value < 0 ? ((raw >> amount) | (~std::uint64_t(0) << (64U - amount)))
                               : (raw >> amount));
                state_.gpr[ra] = shifted;
                constexpr std::uint32_t kXerCarry = 1U << 29U;
                const bool discarded = value < 0 && amount != 0U &&
                    (raw & ((std::uint64_t(1) << amount) - 1U)) != 0U;
                if (discarded) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                if (op & 1U) SetCrField(0, shifted, 0, true);
                return StepResult::Executed;
            }
            if (xo == 792U) { // sraw: shift counts >= 32 produce sign fill
                const std::uint64_t amount = state_.gpr[rb];
                const std::int32_t value = static_cast<std::int32_t>(state_.gpr[rt]);
                const std::uint32_t result = amount >= 32U
                    ? (value < 0 ? 0xFFFFFFFFU : 0U)
                    : static_cast<std::uint32_t>(value >> amount);
                state_.gpr[ra] = result;
                constexpr std::uint32_t kXerCarry = 1U << 29;
                const bool discarded = value < 0 && amount != 0U &&
                    (amount >= 32U || (static_cast<std::uint32_t>(value) & ((1U << amount) - 1U)) != 0U);
                if (discarded) state_.xer |= kXerCarry; else state_.xer &= ~kXerCarry;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 794U) { const unsigned sh=static_cast<unsigned>(state_.gpr[rb]&63U); state_.gpr[ra]=static_cast<std::uint64_t>(static_cast<std::int64_t>(state_.gpr[rt]) >> sh); return StepResult::Executed; } // srad
            if (xo == 233U) { // mulld
                state_.gpr[rt] = state_.gpr[ra] * state_.gpr[rb];
                if (op & 1U) SetCrField(0, state_.gpr[rt], 0, true);
                return StepResult::Executed;
            }
            if (xo == 235U) { // mullw: signed 32-bit product, sign-extended to 64 bits
                const std::int64_t lhs = static_cast<std::int32_t>(state_.gpr[ra]);
                const std::int64_t rhs = static_cast<std::int32_t>(state_.gpr[rb]);
                const std::int64_t product = lhs * rhs;
                state_.gpr[rt] = static_cast<std::uint64_t>(product);
                if (op & 1U) SetCrField(0, state_.gpr[rt], 0, true);
                return StepResult::Executed;
            }
            if (xo == 457U || xo == 459U || xo == 489U || xo == 491U) {
                const bool word=(xo==459U || xo==491U), isUnsigned=(xo==457U || xo==459U);
                if (word) {
                    const std::uint32_t lhs=static_cast<std::uint32_t>(state_.gpr[ra]), rhs=static_cast<std::uint32_t>(state_.gpr[rb]);
                    if (!rhs || (!isUnsigned && lhs==0x80000000U && rhs==0xFFFFFFFFU)) return StepResult::InvalidInstruction;
                    const std::uint32_t q=isUnsigned ? lhs/rhs : static_cast<std::uint32_t>(static_cast<std::int32_t>(lhs)/static_cast<std::int32_t>(rhs));
                    state_.gpr[rt]=static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(q)));
                } else {
                    const std::uint64_t lhs=state_.gpr[ra], rhs=state_.gpr[rb];
                    if (!rhs || (!isUnsigned && lhs==0x8000000000000000ULL && rhs==UINT64_MAX)) return StepResult::InvalidInstruction;
                    state_.gpr[rt]=isUnsigned ? lhs/rhs : static_cast<std::uint64_t>(static_cast<std::int64_t>(lhs)/static_cast<std::int64_t>(rhs));
                }
                return StepResult::Executed;
            }
            if (xo == 104U) { // neg
                const std::uint64_t result = 0ULL - state_.gpr[ra];
                state_.gpr[rt] = result;
                if (op & 1U) SetCrField(0, result, 0, true);
                return StepResult::Executed;
            }
            if (xo == 40U) { // subf
                state_.gpr[rt] = state_.gpr[rb] - state_.gpr[ra];
                if (op & 1U) SetCrField(0, state_.gpr[rt], 0, true);
                return StepResult::Executed;
            }
            if (xo == 266U) { // add
                state_.gpr[rt] = state_.gpr[ra] + state_.gpr[rb];
                if (op & 1U) SetCrField(0, state_.gpr[rt], 0, true);
                return StepResult::Executed;
            }
            if (xo == 0U || xo == 32U) { // cmpw/cmpd and cmplw/cmpld
                const unsigned field = (op >> 23U) & 7U;
                const bool is64 = (op & (1U << 21U)) != 0;
                const bool signedCompare = xo == 0U;
                std::uint64_t lhs = state_.gpr[ra], rhs = state_.gpr[rb];
                if (!is64) {
                    if (signedCompare) {
                        lhs = static_cast<std::uint64_t>(static_cast<std::int64_t>(
                            static_cast<std::int32_t>(lhs)));
                        rhs = static_cast<std::uint64_t>(static_cast<std::int64_t>(
                            static_cast<std::int32_t>(rhs)));
                    } else {
                        lhs = static_cast<std::uint32_t>(lhs);
                        rhs = static_cast<std::uint32_t>(rhs);
                    }
                }
                SetCrField(field, lhs, rhs, signedCompare);
                return StepResult::Executed;
            }
            if (xo == 28U) { state_.gpr[ra] = state_.gpr[rt] & state_.gpr[rb]; if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // and
            if (xo == 60U) { state_.gpr[ra] = state_.gpr[rt] & ~state_.gpr[rb]; if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // andc
            if (xo == 124U) { state_.gpr[ra] = ~(state_.gpr[rt] | state_.gpr[rb]); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // nor
            if (xo == 316U) { state_.gpr[ra] = state_.gpr[rt] ^ state_.gpr[rb]; if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // xor
            if (xo == 536U) { // srw: a shift count with bit 5 set yields zero
                const std::uint64_t amount = state_.gpr[rb];
                state_.gpr[ra] = (amount & ~std::uint64_t(31U)) ? 0U :
                    static_cast<std::uint32_t>(state_.gpr[rt]) >> amount;
                if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
                return StepResult::Executed;
            }
            if (xo == 24U) { // slw
                const std::uint64_t amount = state_.gpr[rb];
                state_.gpr[ra] = (amount & ~std::uint64_t(31U)) ? 0U :
                    static_cast<std::uint32_t>(state_.gpr[rt]) << amount;
                if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true);
                return StepResult::Executed;
            }
            if (xo == 476U) { state_.gpr[ra] = ~(state_.gpr[rt] & state_.gpr[rb]); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // nand
            if (xo == 284U) { state_.gpr[ra] = ~(state_.gpr[rt] ^ state_.gpr[rb]); if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // eqv
            if (xo == 412U) { state_.gpr[ra] = state_.gpr[rt] | ~state_.gpr[rb]; if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // orc
            if (xo == 444U) { state_.gpr[ra] = state_.gpr[rt] | state_.gpr[rb]; if (op & 1U) SetCrField(0, state_.gpr[ra], 0, true); return StepResult::Executed; } // or
            return StepResult::InvalidInstruction;
        }
        default: return StepResult::InvalidInstruction;
        }
    }
    struct RunResult {
        std::uint64_t instructions = 0;
        StepResult stopReason = StepResult::Executed;
        std::uint64_t stopPc = 0;
        bool budgetExhausted = false;
    };
    // Executes the existing decoded PPU core against the same shared guest
    // address space used by the executable loader. This is a bounded CPU
    // execution primitive, not a complete PS3 scheduler or game-boot claim.
    RunResult Run(std::uint64_t instructionBudget) noexcept {
        RunResult result;
        while (result.instructions < instructionBudget) {
            result.stopPc = state_.pc;
            result.stopReason = Step();
            if (result.stopReason != StepResult::Executed) return result;
            ++result.instructions;
            // The bounded interpreter uses one deterministic time-base tick
            // per completed guest instruction until a cycle-accurate scheduler
            // supplies hardware-specific timing.
            AdvanceTimeBase(1U);
        }
        result.stopPc = state_.pc;
        result.budgetExhausted = true;
        return result;
    }
private:
    State state_{};
    std::vector<std::uint8_t> memory_;
    std::size_t memoryBudgetBytes_ = kDefaultStandaloneMemoryBudgetBytes;
    std::size_t normalMemoryBudgetBytes_ = kDefaultStandaloneMemoryBudgetBytes;
    bool memoryPressure_ = false;
    memory::AddressSpace* addressSpace_ = nullptr;
    SyscallHandler syscallHandler_ = nullptr;
    void* syscallContext_ = nullptr;
};
} // namespace spx3::ppu
