#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace spx3::ppu {
struct State {
    std::array<std::uint64_t, 32> gpr{};
    std::uint64_t pc = 0;
    std::uint64_t lr = 0;
    std::uint64_t ctr = 0;
    std::uint32_t cr = 0;
    std::uint32_t xer = 0;
    bool halted = false;
};
enum class StepResult { Executed, Halted, InvalidInstruction, MemoryFault };
class Interpreter {
public:
    explicit Interpreter(std::size_t memorySize) : memory_(memorySize, 0) {}
    State& state() noexcept { return state_; }
    const State& state() const noexcept { return state_; }
    std::vector<std::uint8_t>& memory() noexcept { return memory_; }
    const std::vector<std::uint8_t>& memory() const noexcept { return memory_; }
    bool Read32(std::uint64_t address, std::uint32_t& value) const noexcept {
        if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 4 || (address & 3U)) return false;
        const auto p = static_cast<std::size_t>(address);
        value = (std::uint32_t(memory_[p]) << 24) | (std::uint32_t(memory_[p+1]) << 16) |
                (std::uint32_t(memory_[p+2]) << 8) | std::uint32_t(memory_[p+3]);
        return true;
    }
    bool Write32(std::uint64_t address, std::uint32_t value) noexcept {
        if (address > memory_.size() || memory_.size() - static_cast<std::size_t>(address) < 4 || (address & 3U)) return false;
        const auto p = static_cast<std::size_t>(address);
        memory_[p] = static_cast<std::uint8_t>(value >> 24);
        memory_[p+1] = static_cast<std::uint8_t>(value >> 16);
        memory_[p+2] = static_cast<std::uint8_t>(value >> 8);
        memory_[p+3] = static_cast<std::uint8_t>(value);
        return true;
    }
    StepResult Step() noexcept {
        if (state_.halted) return StepResult::Halted;
        std::uint32_t op = 0;
        if (!Read32(state_.pc, op)) return StepResult::MemoryFault;
        const std::uint64_t current = state_.pc;
        state_.pc += 4;
        const unsigned primary = op >> 26;
        const unsigned rt = (op >> 21) & 31U, ra = (op >> 16) & 31U, rb = (op >> 11) & 31U;
        const std::uint16_t uimm = static_cast<std::uint16_t>(op);
        const std::int64_t simm = static_cast<std::int16_t>(uimm);
        switch (primary) {
        case 14: state_.gpr[rt] = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm); return StepResult::Executed; // addi
        case 15: state_.gpr[rt] = (ra ? state_.gpr[ra] : 0) + (static_cast<std::uint64_t>(simm) << 16); return StepResult::Executed; // addis
        case 24: state_.gpr[ra] = state_.gpr[rt] | uimm; return StepResult::Executed; // ori
        case 25: state_.gpr[ra] = state_.gpr[rt] | (std::uint64_t(uimm) << 16); return StepResult::Executed; // oris
        case 26: state_.gpr[ra] = state_.gpr[rt] ^ uimm; return StepResult::Executed; // xori
        case 28: state_.gpr[ra] = state_.gpr[rt] & uimm; state_.cr = (state_.cr & 0x0fffffffU) | ((state_.gpr[ra] == 0 ? 2U : (state_.gpr[ra] >> 63 ? 8U : 4U)) << 28); return StepResult::Executed; // andi.
        case 32: { // lwz
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            std::uint32_t value = 0; if (!Read32(address, value)) return StepResult::MemoryFault;
            state_.gpr[rt] = value; return StepResult::Executed;
        }
        case 36: { // stw
            const std::uint64_t address = (ra ? state_.gpr[ra] : 0) + static_cast<std::uint64_t>(simm);
            if (!Write32(address, static_cast<std::uint32_t>(state_.gpr[rt]))) return StepResult::MemoryFault;
            return StepResult::Executed;
        }
        case 18: { // b / bl
            const std::int32_t displacement = static_cast<std::int32_t>(op & 0x03fffffcU);
            const std::int64_t signedDisplacement = (displacement & 0x02000000) ? (std::int64_t(displacement) - 0x04000000LL) : displacement;
            if (op & 1U) state_.lr = current + 4;
            state_.pc = (op & 2U) ? static_cast<std::uint64_t>(signedDisplacement) : current + signedDisplacement;
            return StepResult::Executed;
        }
        case 19: { // bclr (including canonical blr)
            if (((op >> 1) & 1023U) != 16U) return StepResult::InvalidInstruction;
            const std::uint64_t target = state_.lr & ~std::uint64_t(3);
            if (op & 1U) state_.lr = current + 4;
            state_.pc = target;
            return StepResult::Executed;
        }
        case 31: {
            const unsigned xo = (op >> 1) & 1023U;
            if (xo == 266U) { // add
                const std::uint64_t result = state_.gpr[ra] + state_.gpr[rb];
                state_.gpr[rt] = result;
                if (op & 1U) state_.cr = (state_.cr & 0x0fffffffU) | ((result == 0 ? 2U : (result >> 63 ? 8U : 4U)) << 28);
                return StepResult::Executed;
            }
            if (xo == 444U) { state_.gpr[ra] = state_.gpr[rt] | state_.gpr[rb]; return StepResult::Executed; } // or
            return StepResult::InvalidInstruction;
        }
        default: return StepResult::InvalidInstruction;
        }
    }
private:
    State state_{};
    std::vector<std::uint8_t> memory_;
};
} // namespace spx3::ppu
