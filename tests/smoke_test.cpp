#include "param_sfo.h"
#include "ps3_game_loader.h"
#include <filesystem>
#include <fstream>
#include "ps3_iso.h"
#include "ps3_udf.h"
#include "ps3_iso_metadata.h"
#include "memory_budget.h"
#include "platform_target.h"
#include "ps3_address_space.h"
#include "ppu_interpreter.h"
#include "lv2_runtime.h"
#include "spu_state.h"
#include "spu_interpreter.h"
#include "self_container.h"
#include "rsx_command_processor.h"
#include "rsx_command_pipeline.h"
#include "rsx_software_renderer.h"
#include "performance_settings.h"
#include "game_format.h"
#include "graphics_backend.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

namespace {
void Put16(std::vector<unsigned char>& b, size_t p, uint16_t v) {
    b[p] = static_cast<unsigned char>(v & 0xff);
    b[p + 1] = static_cast<unsigned char>((v >> 8) & 0xff);
}
void Put32(std::vector<unsigned char>& b, size_t p, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[p + i] = static_cast<unsigned char>((v >> (8 * i)) & 0xff);
}
std::vector<unsigned char> MakeFixture() {
    const std::vector<std::string> keys = {"TITLE", "TITLE_ID", "APP_VER", "CONTENT_ID", "CATEGORY"};
    const std::vector<std::string> values = {
        "Sample PS3 Game", "BLUS12345", "01.02", "UP0001-BLUS12345_00-SAMPLE000000000", "DG"
    };
    const size_t key_table = 20 + keys.size() * 16;
    std::string key_bytes;
    std::vector<uint16_t> key_offsets;
    for (const auto& key : keys) {
        key_offsets.push_back(static_cast<uint16_t>(key_bytes.size()));
        key_bytes += key;
        key_bytes.push_back('\0');
    }
    const size_t data_table = key_table + key_bytes.size();
    std::vector<uint32_t> data_offsets;
    size_t data_size = 0;
    for (const auto& value : values) {
        data_offsets.push_back(static_cast<uint32_t>(data_size));
        data_size += value.size() + 1;
    }
    std::vector<unsigned char> b(data_table + data_size, 0);
    Put32(b, 0, 0x46535000U);
    Put32(b, 8, static_cast<uint32_t>(key_table));
    Put32(b, 12, static_cast<uint32_t>(data_table));
    Put32(b, 16, static_cast<uint32_t>(keys.size()));
    size_t value_offset = 0;
    for (size_t i = 0; i < keys.size(); ++i) {
        const size_t entry = 20 + i * 16;
        Put16(b, entry, key_offsets[i]);
        Put32(b, entry + 4, static_cast<uint32_t>(values[i].size() + 1));
        Put32(b, entry + 8, static_cast<uint32_t>(values[i].size() + 1));
        Put32(b, entry + 12, data_offsets[i]);
        for (char ch : values[i]) b[data_table + value_offset++] = static_cast<unsigned char>(ch);
        ++value_offset;
    }
    for (size_t i = 0; i < key_bytes.size(); ++i) b[key_table + i] = static_cast<unsigned char>(key_bytes[i]);
    return b;
}
}
int main() {
#define SPX3_TEST_FAIL() do { std::fprintf(stderr, "SMOKE_FAIL line %d\\n", __LINE__); return EXIT_FAILURE; } while (false)
    // AddressSpace multi-range page commits are atomic and their rollback
    // must preserve pages that existed before the transaction.
    {
        spx3::memory::AddressSpace guest({
            {0x00000000ULL, 256ULL * 1024ULL * 1024ULL, true, true},
            {0xC0000000ULL, 256ULL * 1024ULL * 1024ULL, true, true},
            {0xE0000000ULL, 256ULL * 1024ULL, true, true}
        }, 2U * spx3::memory::AddressSpace::kPageSize);
        std::vector<std::pair<std::uint64_t, std::uint64_t>> tooManyPages{
            {0x1000U, 16U}, {0x2000U, 16U}, {0x3000U, 16U}
        };
        std::vector<std::uint64_t> committed;
        if (guest.CommitRanges(tooManyPages, committed) ||
            guest.CommittedBytes() != 0U || !committed.empty())
            SPX3_TEST_FAIL();
        // Preflight must reject ranges CommitRanges cannot commit because
        // they are unmapped or lack write permission.
        const spx3::memory::AddressSpace accessGuest({
            {0x4000ULL, 0x1000ULL, true, false},
            {0x5000ULL, 0x1000ULL, true, true}
        });
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> readOnlyRange{{0x4000U, 16U}};
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> unmappedRange{{0x6000U, 16U}};
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> writableRange{{0x5000U, 16U}};
        if (accessGuest.CanCommitRanges(readOnlyRange) ||
            accessGuest.CanCommitRanges(unmappedRange) ||
            !accessGuest.CanCommitRanges(writableRange))
            SPX3_TEST_FAIL();

        const std::uint8_t original = 0xA5U;
        if (!guest.Write(0x1000U, &original, 1U)) SPX3_TEST_FAIL();
        const auto priorPageCount = guest.CommittedPageCount();
        std::vector<std::pair<std::uint64_t, std::uint64_t>> oneNewPage{{0x2000U, 16U}};
        if (!guest.CommitRanges(oneNewPage, committed) || committed.size() != 1U ||
            guest.CommittedPageCount() != priorPageCount + 1U)
            SPX3_TEST_FAIL();
        guest.RollbackCommittedPages(committed);
        std::uint8_t preserved = 0U;
        if (guest.CommittedPageCount() != priorPageCount ||
            !guest.Read(0x1000U, &preserved, 1U) || preserved != original)
            SPX3_TEST_FAIL();
    }

    // Failed guest stores must not invalidate an unrelated or overlapping
    // reservation: only a completed write has reservation side effects.
    {
        spx3::memory::AddressSpace guest({
            {0x1000ULL, 0x1000ULL, true, false},
            {0x2000ULL, 0x1000ULL, true, true}
        });
        spx3::ppu::Interpreter cpu(guest);
        auto& state = cpu.state();
        state.reservationValid = true;
        state.reservationAddress = 0x1000ULL;
        state.reservationSize = 8U;
        if (cpu.Write8(0x1000ULL, 0x11U) || !state.reservationValid)
            SPX3_TEST_FAIL();
        if (cpu.Write16(0x1000ULL, 0x2233U) || !state.reservationValid)
            SPX3_TEST_FAIL();
        if (cpu.Write32(0x1000ULL, 0x44556677U) || !state.reservationValid)
            SPX3_TEST_FAIL();
        if (cpu.Write64(0x1000ULL, 0x8899AABBCCDDEEFFULL) || !state.reservationValid)
            SPX3_TEST_FAIL();
        state.reservationAddress = 0x2000ULL;
        if (!cpu.Write32(0x2000ULL, 0x12345678U) || state.reservationValid)
            SPX3_TEST_FAIL();
    }

    // PPU 64-bit reservation sequence: LDARX captures an aligned doubleword,
    // and STDCX. commits only while the matching 8-byte reservation survives.
    {
        spx3::ppu::Interpreter cpu(128U);
        auto& state = cpu.state();
        state.gpr[4] = 0x20U;
        state.gpr[5] = 0U;
        const std::uint64_t original = 0x1122334455667788ULL;
        if (!cpu.Write64(0x20U, original)) SPX3_TEST_FAIL();
        const std::uint32_t ldarx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (84U << 1U);
        const std::uint32_t stdcx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (214U << 1U) | 1U;
        if (!cpu.Write32(0U, ldarx) || !cpu.Write32(4U, stdcx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            state.gpr[3] != original || !state.reservationValid ||
            state.reservationSize != 8U || state.reservationAddress != 0x20U)
            SPX3_TEST_FAIL();
        state.gpr[3] = 0xA1A2A3A4A5A6A7A8ULL;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            state.reservationValid || state.reservationSize != 0U ||
            ((state.cr >> 28U) & 0x2U) == 0U)
            SPX3_TEST_FAIL();
        std::uint64_t stored = 0U;
        if (!cpu.Read64(0x20U, stored) || stored != state.gpr[3])
            SPX3_TEST_FAIL();
    }

    // An intervening overlapping write invalidates LDARX; STDCX. then fails
    // without changing guest memory and reports CR0[EQ] = 0.
    {
        spx3::ppu::Interpreter cpu(128U);
        auto& state = cpu.state();
        state.gpr[4] = 0x20U;
        state.gpr[5] = 0U;
        const std::uint32_t ldarx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (84U << 1U);
        const std::uint32_t stdcx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (214U << 1U) | 1U;
        if (!cpu.Write64(0x20U, 0x0102030405060708ULL) ||
            !cpu.Write32(0U, ldarx) || !cpu.Write32(4U, stdcx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            !state.reservationValid || !cpu.Write8(0x27U, 0xFFU) ||
            state.reservationValid)
            SPX3_TEST_FAIL();
        state.gpr[3] = 0xFFEEDDCCBBAA0099ULL;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            ((state.cr >> 28U) & 0x2U) != 0U)
            SPX3_TEST_FAIL();
        std::uint64_t after = 0U;
        if (!cpu.Read64(0x20U, after) || after != 0x01020304050607FFULL)
            SPX3_TEST_FAIL();
    }

    // PPU 32-bit reservation sequence: LWARX sign-extends the loaded word,
    // and STWCX. stores only while the matching four-byte reservation survives.
    {
        spx3::ppu::Interpreter cpu(128U);
        auto& state = cpu.state();
        state.gpr[4] = 0x20U;
        state.gpr[5] = 0U;
        const std::uint32_t original = 0x89ABCDEFU;
        if (!cpu.Write32(0x20U, original)) SPX3_TEST_FAIL();
        const std::uint32_t lwarx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (20U << 1U);
        const std::uint32_t stwcx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (150U << 1U) | 1U;
        if (!cpu.Write32(0U, lwarx) || !cpu.Write32(4U, stwcx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            state.gpr[3] != 0xFFFFFFFF89ABCDEFULL || !state.reservationValid ||
            state.reservationSize != 4U || state.reservationAddress != 0x20U)
            SPX3_TEST_FAIL();
        state.gpr[3] = 0x12345678U;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            state.reservationValid || state.reservationSize != 0U ||
            ((state.cr >> 28U) & 0x2U) == 0U)
            SPX3_TEST_FAIL();
        std::uint32_t stored = 0U;
        if (!cpu.Read32(0x20U, stored) || stored != 0x12345678U)
            SPX3_TEST_FAIL();
    }

    // A 64-bit reservation cannot authorize a 32-bit conditional store.
    {
        spx3::ppu::Interpreter cpu(128U);
        auto& state = cpu.state();
        state.gpr[4] = 0x20U;
        state.gpr[5] = 0U;
        state.reservationValid = true;
        state.reservationAddress = 0x20U;
        state.reservationSize = 8U;
        const std::uint32_t stwcx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (150U << 1U) | 1U;
        if (!cpu.Write32(0U, stwcx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            state.reservationValid || ((state.cr >> 28U) & 0x2U) != 0U)
            SPX3_TEST_FAIL();
        std::uint32_t unchanged = 1U;
        if (!cpu.Read32(0x20U, unchanged) || unchanged != 0U)
            SPX3_TEST_FAIL();
    }

    // Guest accesses may span adjacent regions when each byte is permitted;
    // crossing into a protected region must still fail atomically.
    {
        spx3::memory::AddressSpace guest({
            {0U, 0x1000U, true, true},
            {0x1000U, 0x1000U, true, true}
        });
        const std::uint8_t payload[4] = {0x12U, 0x34U, 0x56U, 0x78U};
        std::uint8_t restored[4]{};
        if (!guest.Write(0x0FFEU, payload, sizeof(payload)) ||
            !guest.Read(0x0FFEU, restored, sizeof(restored)) ||
            !std::equal(std::begin(payload), std::end(payload), std::begin(restored)))
            SPX3_TEST_FAIL();
    }
    {
        spx3::memory::AddressSpace guest({
            {0U, 0x1000U, true, true},
            {0x1000U, 0x1000U, false, true}
        });
        const std::uint8_t payload[4] = {1U, 2U, 3U, 4U};
        std::uint8_t restored[4]{};
        if (guest.Read(0x0FFEU, restored, sizeof(restored)) ||
            !guest.Write(0x0FFEU, payload, sizeof(payload)))
            SPX3_TEST_FAIL();
    }
    {
        spx3::memory::AddressSpace guest({
            {0U, 0x1000U, true, true},
            {0x1000U, 0x1000U, true, false}
        });
        const std::uint8_t payload[4] = {0xAAU, 0xBBU, 0xCCU, 0xDDU};
        if (guest.Write(0x0FFEU, payload, sizeof(payload))) SPX3_TEST_FAIL();
        std::uint8_t firstRegion[2]{};
        if (!guest.Read(0x0FFEU, firstRegion, sizeof(firstRegion)) ||
            firstRegion[0] != 0U || firstRegion[1] != 0U)
            SPX3_TEST_FAIL();
    }

    // A hole between otherwise adjacent-looking regions is never mapped.
    {
        spx3::memory::AddressSpace guest({
            {0U, 0x1000U, true, true},
            {0x1001U, 0x0FFFU, true, true}
        });
        const std::uint8_t payload[4] = {0x10U, 0x20U, 0x30U, 0x40U};
        std::uint8_t restored[4]{};
        if (guest.IsMapped(0x0FFEU, sizeof(payload), spx3::memory::Access::Read) ||
            guest.Read(0x0FFEU, restored, sizeof(restored)) ||
            guest.Write(0x0FFEU, payload, sizeof(payload)))
            SPX3_TEST_FAIL();
    }
    {
        spx3::memory::AddressSpace guest;
        if (guest.IsMapped(UINT64_MAX - 1U, 4U, spx3::memory::Access::Read) ||
            guest.IsMapped(UINT64_MAX - 1U, 4U, spx3::memory::Access::Write))
            SPX3_TEST_FAIL();
    }

    // Impossible multi-page writes are rejected before page-list allocation.
    {
        spx3::memory::AddressSpace guest(
            {{0U, 1ULL << 40U, true, true}},
            spx3::memory::AddressSpace::kPageSize);
        std::array<std::uint8_t, 2U * spx3::memory::AddressSpace::kPageSize> payload{};
        if (guest.Write(0U, payload.data(), payload.size()) ||
            guest.CommittedPageCount() != 0U)
            SPX3_TEST_FAIL();
    }

    // Reservation ranges reject arithmetic overflow before narrowing sizes.
    {
        spx3::memory::AddressSpace guest;
        if (guest.ReserveRange(UINT64_MAX - 1U, 4U) ||
            !guest.ReserveRange(0x1000U, 16U) ||
            guest.ReserveRange(0x1008U, 8U) ||
            !guest.UnreserveRange(0x1000U))
            SPX3_TEST_FAIL();
    }

    // PPU data accesses must honor guest-region read/write permissions and
    // report the effective address plus the correct DSI syndrome.
    {
        {
            spx3::memory::AddressSpace guest({
                {0U, 0x1000U, true, true},
                {0x1000U, 0x1000U, false, true}
            });
            spx3::ppu::Interpreter cpu(guest);
            auto& state = cpu.state();
            state.gpr[4] = 0x1000U;
            state.gpr[3] = 0xDEADBEEFU;
            const std::uint32_t lwz = (32U << 26U) | (3U << 21U) | (4U << 16U);
            if (!cpu.Write32(0U, lwz) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                state.exception_vector != 0x300U || state.dar != 0x1000U ||
                state.dsisr != 0x40000000U || state.gpr[3] != 0xDEADBEEFU)
                SPX3_TEST_FAIL();
        }
        {
            spx3::memory::AddressSpace guest({
                {0U, 0x1000U, true, true},
                {0x1000U, 0x1000U, true, false}
            });
            spx3::ppu::Interpreter cpu(guest);
            auto& state = cpu.state();
            state.gpr[4] = 0x1000U;
            state.gpr[3] = 0x12345678U;
            const std::uint32_t stw = (36U << 26U) | (3U << 21U) | (4U << 16U);
            if (!cpu.Write32(0U, stw) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                state.exception_vector != 0x300U || state.dar != 0x1000U ||
                state.dsisr != 0x42000000U)
                SPX3_TEST_FAIL();
            std::uint32_t unchanged = 1U;
            if (!guest.Read32(0x1000U, unchanged) || unchanged != 0U)
                SPX3_TEST_FAIL();
        }
    }

    // Indexed 64-bit PPU loads report DSI without changing RT or an update RA.
    {
        const unsigned loadXos[] = {21U, 53U}; // LDX, LDUX
        for (const unsigned xo : loadXos) {
            spx3::memory::AddressSpace guest({{0U, 0x1000U, true, true}});
            spx3::ppu::Interpreter cpu(guest);
            auto& state = cpu.state();
            state.gpr[3] = 0xAABBCCDDEEFF0011ULL;
            state.gpr[4] = 0x2004U;
            state.gpr[5] = 0U;
            const std::uint32_t instruction = (31U << 26U) | (3U << 21U) |
                (4U << 16U) | (5U << 11U) | (xo << 1U);
            if (!cpu.Write32(0U, instruction) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                state.exception_vector != 0x300U || state.dar != 0x2004U ||
                state.dsisr != 0x40000000U ||
                state.gpr[3] != 0xAABBCCDDEEFF0011ULL || state.gpr[4] != 0x2004U)
                SPX3_TEST_FAIL();
        }
    }

    // Indexed 64-bit PPU stores report DSI without changing RT or an update RA.
    {
        const unsigned storeXos[] = {149U, 181U}; // STDX, STDUX
        for (const unsigned xo : storeXos) {
            spx3::memory::AddressSpace guest({{0U, 0x1000U, true, true}});
            spx3::ppu::Interpreter cpu(guest);
            auto& state = cpu.state();
            state.gpr[3] = 0x1122334455667788ULL;
            state.gpr[4] = 0x2004U;
            state.gpr[5] = 0U;
            const std::uint32_t instruction = (31U << 26U) | (3U << 21U) |
                (4U << 16U) | (5U << 11U) | (xo << 1U);
            if (!cpu.Write32(0U, instruction) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                state.exception_vector != 0x300U || state.dar != 0x2004U ||
                state.dsisr != 0x42000000U ||
                state.gpr[3] != 0x1122334455667788ULL || state.gpr[4] != 0x2004U)
                SPX3_TEST_FAIL();
        }
    }

    // Cache maintenance/prefetch operations are coherent no-ops while the
    // interpreter has no distinct guest cache; they must not alter registers.
    {
        const std::uint32_t cacheOps[] = {
            54U, 86U, 246U, 278U, 982U // dcbst, dcbf, dcbtst, dcbt, icbi
        };
        for (const unsigned xo : cacheOps) {
            spx3::ppu::Interpreter cpu(64U);
            auto& state = cpu.state();
            state.gpr[1] = 0x20U;
            state.gpr[2] = 0x08U;
            state.gpr[3] = 0xCAFEBABE12345678ULL;
            state.cr = 0xA5A55A5AU;
            const std::uint32_t instruction = (31U << 26U) | (1U << 16U) |
                                              (2U << 11U) | (xo << 1U);
            if (!cpu.Write32(0U, instruction) ||
                !cpu.Write32(0x20U, 0x11223344U) ||
                cpu.Step() != spx3::ppu::StepResult::Executed ||
                state.pc != 4U || state.gpr[1] != 0x20U ||
                state.gpr[2] != 0x08U ||
                state.gpr[3] != 0xCAFEBABE12345678ULL ||
                state.cr != 0xA5A55A5AU)
                SPX3_TEST_FAIL();
            std::uint32_t memoryValue = 0U;
            if (!cpu.Read32(0x20U, memoryValue) || memoryValue != 0x11223344U)
                SPX3_TEST_FAIL();
        }
    }

    // DCBZ commits a complete 128-byte cache line as one write transaction.
    {
        spx3::ppu::Interpreter cpu(512U);
        auto& state = cpu.state();
        const std::uint32_t dcbz = (31U << 26U) | (1U << 16U) |
                                   (2U << 11U) | (1014U << 1U);
        state.gpr[1] = 0x40U;
        state.gpr[2] = 0U;
        for (std::uint32_t i = 0; i < 128U; ++i)
            if (!cpu.Write8(i, 0xA5U)) SPX3_TEST_FAIL();
        state.reservationValid = true;
        state.reservationAddress = 0x20U;
        state.reservationSize = 4U;
        if (!cpu.Write32(0x100U, dcbz) ||
            (state.pc = 0x100U, cpu.Step()) != spx3::ppu::StepResult::Executed ||
            state.reservationValid)
            SPX3_TEST_FAIL();
        for (std::uint32_t i = 0; i < 128U; ++i) {
            std::uint8_t value = 0xFFU;
            if (!cpu.Read8(i, value) || value != 0U) SPX3_TEST_FAIL();
        }
    }
    {
        spx3::ppu::Interpreter cpu(64U);
        auto& state = cpu.state();
        const std::uint32_t dcbz = (31U << 26U) | (1U << 16U) |
                                   (2U << 11U) | (1014U << 1U);
        state.gpr[1] = 0x40U;
        state.gpr[2] = 0U;
        state.reservationValid = true;
        state.reservationAddress = 0x20U;
        state.reservationSize = 4U;
        if (!cpu.Write8(0U, 0x5AU) || !cpu.Write32(0x3CU, dcbz)) SPX3_TEST_FAIL();
        state.pc = 0x3CU;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.dar != 0x40U || !state.reservationValid)
            SPX3_TEST_FAIL();
        std::uint8_t value = 0U;
        if (!cpu.Read8(0U, value) || value != 0x5AU) SPX3_TEST_FAIL();
    }

    // PPU ordering instructions are recognized and advance execution without
    // modifying general-purpose or condition registers in the interpreter model.
    {
        const std::uint32_t barriers[] = {
            (19U << 26U) | (150U << 1U), // isync
            (31U << 26U) | (598U << 1U), // sync / lwsync encoding class
            (31U << 26U) | (854U << 1U)  // eieio
        };
        for (const std::uint32_t instruction : barriers) {
            spx3::ppu::Interpreter cpu(64U);
            auto& state = cpu.state();
            state.gpr[3] = 0x1122334455667788ULL;
            state.cr = 0xA5A55A5AU;
            if (!cpu.Write32(0U, instruction) ||
                cpu.Step() != spx3::ppu::StepResult::Executed ||
                state.pc != 4U || state.gpr[3] != 0x1122334455667788ULL ||
                state.cr != 0xA5A55A5AU)
                SPX3_TEST_FAIL();
        }
    }

    // Conditional stores require natural alignment and raise the alignment
    // exception rather than silently reporting a failed reservation.
    {
        spx3::ppu::Interpreter cpu(128U);
        auto& state = cpu.state();
        state.pc = 0U;
        state.gpr[4] = 0x24U;
        state.gpr[5] = 0U;
        state.reservationValid = true;
        state.reservationAddress = 0x20U;
        state.reservationSize = 8U;
        const std::uint32_t stdcx = (31U << 26U) | (3U << 21U) |
            (4U << 16U) | (5U << 11U) | (214U << 1U) | 1U;
        if (!cpu.Write32(0U, stdcx) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.exception_vector != 0x600U || state.dar != 0x24U ||
            state.reservationValid || state.reservationSize != 0U)
            SPX3_TEST_FAIL();
    }

    // Instruction-fetch faults are ISI (0x400), not data-storage (0x300).
    // They must not overwrite DAR/DSISR, which belong to data accesses.
    {
        spx3::ppu::Interpreter cpu(16);
        auto& state = cpu.state();
        state.pc = 0x1000U;
        state.dar = 0x1122334455667788ULL;
        state.dsisr = 0xA5A55A5AU;
        state.msr = 0x12345678U;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.exception_vector != 0x400U || state.pc != 0x400U ||
            state.srr0 != 0x1000U || state.srr1 != 0x12345678U ||
            state.dar != 0x1122334455667788ULL ||
            state.dsisr != 0xA5A55A5AU || state.msr != 0U)
            SPX3_TEST_FAIL();
    }

    // PPU data-storage faults: load/store syndrome, DAR, saved PC/MSR,
    // and update-form base registers must be precise on a failed access.
    {
        constexpr std::uint64_t initialMsr = 0x12345678U;
        spx3::ppu::Interpreter cpu(128);
        auto& state = cpu.state();
        state.pc = 0U;
        state.msr = initialMsr;
        state.dar = 0x11111111U;
        state.dsisr = 0x22222222U;
        state.gpr[4] = 0x1000U; // outside standalone memory
        state.gpr[3] = 0xAABBCCDDU;
        const std::uint32_t lwz = (32U << 26U) | (3U << 21U) | (4U << 16U);
        if (!cpu.Write32(0U, lwz) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.exception_vector != 0x300U || state.pc != 0x300U ||
            state.srr0 != 0U || state.srr1 != initialMsr ||
            state.dar != 0x1000U || state.dsisr != 0x40000000U ||
            state.gpr[3] != 0xAABBCCDDU || state.msr != 0U)
            SPX3_TEST_FAIL();

        state.pc = 4U;
        state.msr = initialMsr;
        state.dar = 0x33333333U;
        state.dsisr = 0x44444444U;
        state.gpr[4] = 0x1000U;
        const std::uint32_t stw = (36U << 26U) | (3U << 21U) | (4U << 16U);
        if (!cpu.Write32(4U, stw) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.exception_vector != 0x300U || state.pc != 0x300U ||
            state.srr0 != 4U || state.srr1 != initialMsr ||
            state.dar != 0x1000U || state.dsisr != 0x42000000U ||
            state.msr != 0U)
            SPX3_TEST_FAIL();

        // lwzu must not update RA when its memory read faults.
        state.pc = 8U;
        state.msr = initialMsr;
        state.gpr[4] = 0x1000U;
        const std::uint32_t lwzu = (33U << 26U) | (3U << 21U) | (4U << 16U) | 4U;
        if (!cpu.Write32(8U, lwzu) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            state.dar != 0x1004U || state.dsisr != 0x40000000U ||
            state.srr0 != 8U || state.gpr[4] != 0x1000U)
            SPX3_TEST_FAIL();
    }

    // Plaintext debug SELF reconstruction fixture (not a retail/decryption test).
    {
        std::vector<std::uint8_t> self(268U, 0);
        auto be16 = [&self](std::size_t p, std::uint16_t v) {
            self[p] = static_cast<std::uint8_t>(v >> 8U);
            self[p + 1] = static_cast<std::uint8_t>(v);
        };
        auto be32 = [&self](std::size_t p, std::uint32_t v) {
            for (unsigned i = 0; i < 4; ++i)
                self[p + i] = static_cast<std::uint8_t>(v >> ((3U - i) * 8U));
        };
        auto be64 = [&self](std::size_t p, std::uint64_t v) {
            for (unsigned i = 0; i < 8; ++i)
                self[p + i] = static_cast<std::uint8_t>(v >> ((7U - i) * 8U));
        };
        self[0]='S'; self[1]='C'; self[2]='E'; self[3]=0;
        be16(8, 0x8000U); // Debug/fSELF marker.
        be64(16, 264U); be64(24, 268U);
        be64(32, 1U);       // ext header version
        be64(40, 0U);       // program identification header
        be64(48, 112U);     // embedded ELF header
        be64(56, 176U);     // SELF program header table
        be64(64, 0U);       // section header table
        be64(72, 232U);     // segment extension table
        // ELF64 PPC64 big-endian ET_EXEC header.
        self[112]=0x7f; self[113]='E'; self[114]='L'; self[115]='F';
        self[116]=2; self[117]=2; self[118]=1;
        be16(128, 2); be16(130, 21); be32(132, 1);
        be64(136, 0x1000); be64(144, 64); be64(152, 0);
        be16(164, 64); be16(166, 56); be16(168, 1);
        // One executable PT_LOAD, data reconstructed at ELF file offset 0x1000.
        be32(176, 1); be32(180, 1); be64(184, 0x1000);
        be64(192, 0x1000); be64(200, 0x1000);
        be64(208, 4); be64(216, 4); be64(224, 0x1000);
        be64(232, 264); be64(240, 4); be32(248, 1); be32(252, 0); be64(256, 0);
        self[264]=0x60; self[265]=0x00; self[266]=0x00; self[267]=0x00;
        const auto rebuilt = spx3::loader::ReconstructDebugSelfElf(self);
        if (rebuilt.status != spx3::loader::SelfParseStatus::Ready ||
            rebuilt.entry != 0x1000 || rebuilt.loadedBytes != 4 ||
            rebuilt.elf.size() != 0x1004 || rebuilt.elf[0x1000] != 0x60)
            SPX3_TEST_FAIL();
        // A PT_LOAD that advertises file bytes must not be accepted when
        // its SELF segment payload is absent.
        auto missingPayload = self;
        const auto writeFixtureBe64 = [](std::vector<std::uint8_t>& target,
                                         std::size_t offset, std::uint64_t value) {
            for (unsigned i = 0; i < 8U; ++i)
                target[offset + i] = static_cast<std::uint8_t>(value >> ((7U - i) * 8U));
        };
        writeFixtureBe64(missingPayload, 240U, 0U);
        const auto missing = spx3::loader::ReconstructDebugSelfElf(missingPayload);
        if (missing.status != spx3::loader::SelfParseStatus::InvalidElfLayout ||
            !missing.elf.empty())
            SPX3_TEST_FAIL();

        // Payload data may not point back into the SELF header.
        auto headerOverlap = self;
        writeFixtureBe64(headerOverlap, 240U, 4U);
        writeFixtureBe64(headerOverlap, 232U, 112U);
        const auto overlap = spx3::loader::ReconstructDebugSelfElf(headerOverlap);
        if (overlap.status != spx3::loader::SelfParseStatus::InvalidElfLayout ||
            !overlap.elf.empty())
            SPX3_TEST_FAIL();

        auto retail = self;
        retail[8]=0; retail[9]=0;
        const auto rejected = spx3::loader::ReconstructDebugSelfElf(retail);
        if (rejected.status != spx3::loader::SelfParseStatus::RetailEncrypted)
            SPX3_TEST_FAIL();
    }

    // Compile-time platform abstraction invariants.
    if (spx3::platform::HasX86AvxBaseline()) SPX3_TEST_FAIL();
    if (spx3::platform::OperatingSystemName(spx3::platform::OperatingSystem::Android)[0] != 'A') SPX3_TEST_FAIL();
    if (spx3::platform::CpuArchitectureName(spx3::platform::CpuArchitecture::Arm64)[0] != 'A') SPX3_TEST_FAIL();
    if (spx3::platform::DefaultTrackedMemoryBudget(4ULL * 1024ULL * 1024ULL * 1024ULL) != 192U * 1024U * 1024U) SPX3_TEST_FAIL();
    if (spx3::platform::DefaultTrackedMemoryBudget(8ULL * 1024ULL * 1024ULL * 1024ULL) != 512U * 1024U * 1024U) SPX3_TEST_FAIL();

    // RSX software framebuffer allocations obey a conservative host-memory budget.
    {
        spx3::rsx::SoftwareRenderer renderer;
        if (renderer.MemoryBudgetBytes() != spx3::rsx::SoftwareRenderer::kDefaultFramebufferBudgetBytes) SPX3_TEST_FAIL();
        if (!renderer.Resize(1280, 720)) SPX3_TEST_FAIL();
        const auto oldPixels = renderer.PixelCount();
        if (renderer.Resize(4096, 4096) || renderer.PixelCount() != oldPixels ||
            renderer.Width() != 1280 || renderer.Height() != 720) SPX3_TEST_FAIL();
        if (renderer.SetMemoryBudgetBytes(1024U * 1024U)) SPX3_TEST_FAIL();
        spx3::rsx::SoftwareRenderer small(8U * 1024U * 1024U);
        if (!small.Resize(1024, 1024) || small.Resize(1440, 900)) SPX3_TEST_FAIL();
        if (small.Width() != 1024 || small.Height() != 1024) SPX3_TEST_FAIL();

        // Release oversized framebuffers during pressure and recover afterwards.
        spx3::rsx::SoftwareRenderer pressureRenderer;
        if (!pressureRenderer.Resize(1920, 1080)) SPX3_TEST_FAIL();
        pressureRenderer.ApplyMemoryPressure(true);
        if (!pressureRenderer.IsMemoryPressureActive() ||
            pressureRenderer.MemoryBudgetBytes() != spx3::rsx::SoftwareRenderer::kPressureFramebufferBudgetBytes ||
            pressureRenderer.PixelCount() != 0U ||
            pressureRenderer.Width() != 0U || pressureRenderer.Height() != 0U)
            SPX3_TEST_FAIL();
        pressureRenderer.ApplyMemoryPressure(false);
        if (pressureRenderer.IsMemoryPressureActive() ||
            pressureRenderer.MemoryBudgetBytes() != spx3::rsx::SoftwareRenderer::kDefaultFramebufferBudgetBytes ||
            !pressureRenderer.Resize(1920, 1080))
            SPX3_TEST_FAIL();
    }

    // RSX software rasterizer writes interpolated pixels and honors depth testing.
    {
        spx3::rsx::SoftwareRenderer renderer;
        if (!renderer.Resize(4U, 4U)) SPX3_TEST_FAIL();
        renderer.Clear(0.0f, 0.0f, 0.0f, 1.0f, 1.0f);
        const spx3::rsx::SoftwareRenderer::Vertex redA{0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex redB{4.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex redC{0.0f, 4.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f};
        if (!renderer.DrawTriangle(redA, redB, redC) ||
            renderer.ColorData()[0] != 0xFFFF0000U ||
            renderer.DepthData()[0] != 0.5f || renderer.DrawCalls() != 1U)
            SPX3_TEST_FAIL();

        const spx3::rsx::SoftwareRenderer::Vertex farBlueA{0.0f, 0.0f, 0.75f, 0.0f, 0.0f, 1.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex farBlueB{4.0f, 0.0f, 0.75f, 0.0f, 0.0f, 1.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex farBlueC{0.0f, 4.0f, 0.75f, 0.0f, 0.0f, 1.0f, 1.0f};
        if (!renderer.DrawTriangle(farBlueA, farBlueB, farBlueC) ||
            renderer.ColorData()[0] != 0xFFFF0000U || renderer.DepthData()[0] != 0.5f)
            SPX3_TEST_FAIL();

        const spx3::rsx::SoftwareRenderer::Vertex nearBlueA{0.0f, 0.0f, 0.25f, 0.0f, 0.0f, 1.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex nearBlueB{4.0f, 0.0f, 0.25f, 0.0f, 0.0f, 1.0f, 1.0f};
        const spx3::rsx::SoftwareRenderer::Vertex nearBlueC{0.0f, 4.0f, 0.25f, 0.0f, 0.0f, 1.0f, 1.0f};
        if (!renderer.DrawTriangle(nearBlueA, nearBlueB, nearBlueC) ||
            renderer.ColorData()[0] != 0xFF0000FFU || renderer.DepthData()[0] != 0.25f ||
            renderer.DrawCalls() != 3U)
            SPX3_TEST_FAIL();

        // Reversed winding must rasterize the same covered pixel.
        spx3::rsx::SoftwareRenderer reversed;
        if (!reversed.Resize(4U, 4U) ||
            !reversed.DrawTriangle(redA, redC, redB) ||
            reversed.ColorData()[0] != 0xFFFF0000U)
            SPX3_TEST_FAIL();
    }

    // PPU standalone memory growth is bounded and failed growth is non-destructive.
    {
        spx3::ppu::Interpreter cpu(16U, 32U);
        cpu.memory()[0] = 0x5AU;
        if (cpu.MemoryBudgetBytes() != 32U || cpu.TryResizeMemory(64U) ||
            cpu.memory().size() != 16U || cpu.memory()[0] != 0x5AU) SPX3_TEST_FAIL();
        if (!cpu.TryResizeMemory(32U) || cpu.memory().size() != 32U) SPX3_TEST_FAIL();
        if (cpu.SetMemoryBudgetBytes(16U)) SPX3_TEST_FAIL();
    }

    // PPU guest address-space page commitment obeys a runtime-adjustable cap.
    {
        spx3::memory::AddressSpace guest({{0x00000000ULL, 256ULL * 1024ULL * 1024ULL, true, true}},
            2U * spx3::memory::AddressSpace::kPageSize);
        const std::uint8_t value = 0xA5U;
        if (!guest.Write(0x1000U, &value, 1U) ||
            !guest.Write(0x2000U, &value, 1U) ||
            guest.Write(0x3000U, &value, 1U) ||
            guest.CommittedBytes() != 2U * spx3::memory::AddressSpace::kPageSize)
            SPX3_TEST_FAIL();
        if (guest.SetMaximumCommittedBytes(spx3::memory::AddressSpace::kPageSize) ||
            !guest.SetMaximumCommittedBytes(2U * spx3::memory::AddressSpace::kPageSize))
            SPX3_TEST_FAIL();
    }

    // Single-page writes avoid temporary allocation; cross-page writes remain
    // all-or-nothing when the commitment budget cannot cover the second page.
    {
        using spx3::memory::AddressSpace;
        const auto page = AddressSpace::kPageSize;
        AddressSpace guest({{0, 4U * page, true, true}}, page);
        const std::uint8_t first[] = {0x11U, 0x22U, 0x33U, 0x44U};
        std::uint8_t readback[sizeof(first)]{};
        if (!guest.Write(0x100U, first, sizeof(first)) ||
            !guest.Write(0x200U, first, sizeof(first)) ||
            guest.CommittedPageCount() != 1U ||
            !guest.Read(0x100U, readback, sizeof(readback)) ||
            std::memcmp(first, readback, sizeof(first)) != 0)
            SPX3_TEST_FAIL();
        if (guest.Write(page - 2U, first, sizeof(first)) ||
            guest.CommittedPageCount() != 1U)
            SPX3_TEST_FAIL();
        if (!guest.SetMaximumCommittedBytes(2U * page) ||
            !guest.Write(page - 2U, first, sizeof(first)) ||
            guest.CommittedPageCount() != 2U)
            SPX3_TEST_FAIL();
        std::uint8_t crossingReadback[sizeof(first)]{};
        if (!guest.Read(page - 2U, crossingReadback, sizeof(crossingReadback)) ||
            std::memcmp(first, crossingReadback, sizeof(first)) != 0)
            SPX3_TEST_FAIL();
    }

    // RSX releases a framebuffer that exceeds the emergency pressure budget.
    {
        spx3::rsx::SoftwareRenderer renderer;
        if (!renderer.Resize(1600U, 900U) || renderer.PixelCount() == 0U) SPX3_TEST_FAIL();
        renderer.ApplyMemoryPressure(true);
        if (!renderer.IsMemoryPressureActive() || renderer.PixelCount() != 0U ||
            renderer.Width() != 0U || renderer.MemoryBudgetBytes() !=
                spx3::rsx::SoftwareRenderer::kPressureFramebufferBudgetBytes)
            SPX3_TEST_FAIL();
        renderer.ApplyMemoryPressure(false);
        if (renderer.IsMemoryPressureActive() || renderer.MemoryBudgetBytes() !=
                spx3::rsx::SoftwareRenderer::kDefaultFramebufferBudgetBytes ||
            !renderer.Resize(1600U, 900U)) SPX3_TEST_FAIL();
    }

    // Adaptive PPU limits reduce future guest-memory commitment without discarding live pages.
    {
        spx3::memory::AddressSpace guest({}, 256U * 1024U * 1024U);
        spx3::ppu::Interpreter cpu(guest);
        cpu.ApplyMemoryPressure(true);
        if (!cpu.IsMemoryPressureActive() || !guest.IsMemoryPressureActive() ||
            guest.MaximumCommittedBytes() != spx3::memory::AddressSpace::kPressureCommitBudgetBytes)
            SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(false);
        if (cpu.IsMemoryPressureActive() || guest.IsMemoryPressureActive() ||
            guest.MaximumCommittedBytes() != 256U * 1024U * 1024U) SPX3_TEST_FAIL();
    }
    {
        spx3::ppu::Interpreter cpu(16U, 128U * 1024U * 1024U);
        cpu.ApplyMemoryPressure(true);
        if (cpu.MemoryBudgetBytes() != spx3::ppu::Interpreter::kPressureStandaloneMemoryBudgetBytes ||
            cpu.TryResizeMemory(65U * 1024U * 1024U)) SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(false);
        if (cpu.MemoryBudgetBytes() != 128U * 1024U * 1024U) SPX3_TEST_FAIL();
    }

    // Adaptive pressure response reduces transient I/O and cache work with hysteresis.
    {
        using namespace spx3::memory;
        const auto normal = LimitsForRuntime(MemoryProfile::Balanced, false);
        const auto pressured = LimitsForRuntime(MemoryProfile::Balanced, true);
        if (normal.defer_background_work || !pressured.defer_background_work) SPX3_TEST_FAIL();
        if (pressured.cover_count != 8U || pressured.iso_read_bytes != 1U * 1024U * 1024U ||
            pressured.io_chunk_bytes != 64U * 1024U) SPX3_TEST_FAIL();
        if (UpdateMemoryPressureHysteresis(false, kMemoryPressureEnterBytes - 1)) SPX3_TEST_FAIL();
        if (!UpdateMemoryPressureHysteresis(false, kMemoryPressureEnterBytes)) SPX3_TEST_FAIL();
        if (!UpdateMemoryPressureHysteresis(true, kMemoryPressureExitBytes + 1)) SPX3_TEST_FAIL();
        if (UpdateMemoryPressureHysteresis(true, kMemoryPressureExitBytes)) SPX3_TEST_FAIL();
    }

    // System-wide free RAM can independently activate pressure protection.
    if (!spx3::memory::UpdateMemoryPressureFromSystem(false, 100U * 1024U * 1024U,
            spx3::memory::kAvailableMemoryPressureEnterBytes)) SPX3_TEST_FAIL();
    if (spx3::memory::UpdateMemoryPressureFromSystem(false, 100U * 1024U * 1024U,
            spx3::memory::kAvailableMemoryPressureEnterBytes + 1U)) SPX3_TEST_FAIL();
    if (!spx3::memory::UpdateMemoryPressureFromSystem(true, 100U * 1024U * 1024U,
            spx3::memory::kAvailableMemoryPressureExitBytes - 1U)) SPX3_TEST_FAIL();
    if (spx3::memory::UpdateMemoryPressureFromSystem(true, 100U * 1024U * 1024U,
            spx3::memory::kAvailableMemoryPressureExitBytes)) SPX3_TEST_FAIL();
    if (!spx3::memory::UpdateMemoryPressureFromSystem(true, 700U * 1024U * 1024U,
            spx3::memory::kAvailableMemoryPressureExitBytes + 1U)) SPX3_TEST_FAIL();

    // Low-memory policy boundaries and overflow-safe image dimension checks.
    if (!spx3::memory::IsWithinLimit(spx3::memory::kMaxIsoReadBytes, spx3::memory::kMaxIsoReadBytes)) SPX3_TEST_FAIL();
    if (spx3::memory::IsWithinLimit(spx3::memory::kMaxIsoReadBytes + 1, spx3::memory::kMaxIsoReadBytes)) SPX3_TEST_FAIL();
    if (!spx3::memory::IsSafeImageSize(4096, 4096) || spx3::memory::IsSafeImageSize(32768, 32768)) SPX3_TEST_FAIL();
    if (spx3::memory::ClampIoChunk(spx3::memory::kMaxIoChunkBytes * 2) != spx3::memory::kMaxIoChunkBytes) SPX3_TEST_FAIL();
    if (spx3::memory::IsMemoryWarningLevel(spx3::memory::kMemoryWarningBytes - 1)) SPX3_TEST_FAIL();
    if (!spx3::memory::IsMemoryWarningLevel(spx3::memory::kMemoryWarningBytes)) SPX3_TEST_FAIL();
    if (spx3::memory::CoverCacheLimitForWorkingSet(0) != spx3::memory::kMaxCachedCoverBitmaps) SPX3_TEST_FAIL();
    if (spx3::memory::CoverCacheLimitForWorkingSet(spx3::memory::kMemoryWarningBytes) != 32U) SPX3_TEST_FAIL();
    if (!spx3::memory::UpdateMemoryPressure(false, spx3::memory::kMemoryWarningBytes)) SPX3_TEST_FAIL();
    if (spx3::memory::UpdateMemoryPressure(true, spx3::memory::kMemoryWarningClearBytes)) SPX3_TEST_FAIL();
    if (!spx3::memory::UpdateMemoryPressure(true, spx3::memory::kMemoryWarningClearBytes + 1)) SPX3_TEST_FAIL();
    if (spx3::memory::UpdateMemoryPressure(false, spx3::memory::kMemoryWarningBytes - 1)) SPX3_TEST_FAIL();
    if (spx3::memory::kMaxCachedCoverBitmaps * spx3::memory::kCoverBitmapBytes > spx3::memory::kMaxCoverCacheBytes) SPX3_TEST_FAIL();
    spx3::memory::BudgetTracker budget(1024);
    if (!budget.TryAcquire(700) || budget.TryAcquire(400)) SPX3_TEST_FAIL();
    auto snapshot = budget.Snapshot();
    if (snapshot.tracked_bytes != 700 || snapshot.peak_tracked_bytes != 700 || !snapshot.budget_exceeded) SPX3_TEST_FAIL();
    budget.Release(300);
    snapshot = budget.Snapshot();
    if (snapshot.tracked_bytes != 400 || snapshot.peak_tracked_bytes != 700) SPX3_TEST_FAIL();

    const auto parsed = spx3::ParseParamSfo(MakeFixture());
    if (parsed.title != "Sample PS3 Game" || parsed.title_id != "BLUS12345") SPX3_TEST_FAIL();
    if (parsed.app_version != "01.02" || parsed.category != "DG") SPX3_TEST_FAIL();
    if (parsed.content_id != "UP0001-BLUS12345_00-SAMPLE000000000") SPX3_TEST_FAIL();
    if (!spx3::ParseParamSfo({}).title.empty()) SPX3_TEST_FAIL();
    auto truncated = MakeFixture();
    truncated.resize(30);
    const auto bad = spx3::ParseParamSfo(truncated);
    if (!bad.title.empty() || !bad.title_id.empty()) SPX3_TEST_FAIL();
    auto invalid_magic = MakeFixture();
    invalid_magic[1] = 0;
    if (!spx3::ParseParamSfo(invalid_magic).title.empty()) SPX3_TEST_FAIL();
    auto invalid_key_table = MakeFixture();
    Put32(invalid_key_table, 8, 0xFFFFFFFFU);
    if (!spx3::ParseParamSfo(invalid_key_table).title.empty()) SPX3_TEST_FAIL();
    // File extension classification: CHD is recognized, not yet decoded or booted.
    if (spx3::ClassifyGameFile(L"game.iso") != spx3::GameFileFormat::Iso) SPX3_TEST_FAIL();
    if (spx3::ClassifyGameFile(L"D:\\PS3\\GAME.CHD") != spx3::GameFileFormat::Chd) SPX3_TEST_FAIL();
    if (spx3::ClassifyGameFile(L"update.PKG") != spx3::GameFileFormat::Pkg) SPX3_TEST_FAIL();
    if (spx3::ClassifyGameFile(L"game.chd.tmp") != spx3::GameFileFormat::Unknown) SPX3_TEST_FAIL();
    if (spx3::ClassifyGameFile(L"folder.iso\\file") != spx3::GameFileFormat::Unknown) SPX3_TEST_FAIL();
    if (spx3::ClassifyGameFile(L"unknown.bin") != spx3::GameFileFormat::Unknown) SPX3_TEST_FAIL();

    // Graphics backend preference validation; these are not working renderers.
    if (!spx3::graphics::IsValidBackend(0) || !spx3::graphics::IsValidBackend(3)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsValidBackend(4)) SPX3_TEST_FAIL();
    if (spx3::graphics::BackendName(spx3::graphics::Backend::Vulkan12)[0] != L'V') SPX3_TEST_FAIL();
    if (spx3::graphics::IsBackendImplemented(spx3::graphics::Backend::Direct3D11)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsBackendImplemented(spx3::graphics::Backend::Direct3D12)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsBackendImplemented(spx3::graphics::Backend::Vulkan12)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsBackendImplemented(spx3::graphics::Backend::OpenGL46)) SPX3_TEST_FAIL();

    // Exact minimum API versions: Vulkan 1.2 and OpenGL 4.6.
    if (!spx3::graphics::IsVersionAtLeast({1, 2}, spx3::graphics::kRequiredVulkanVersion)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsVersionAtLeast({1, 1}, spx3::graphics::kRequiredVulkanVersion)) SPX3_TEST_FAIL();
    if (!spx3::graphics::IsVersionAtLeast({1, 3}, spx3::graphics::kRequiredVulkanVersion)) SPX3_TEST_FAIL();
    if (!spx3::graphics::IsVersionAtLeast({4, 6}, spx3::graphics::kRequiredOpenGLVersion)) SPX3_TEST_FAIL();
    if (spx3::graphics::IsVersionAtLeast({4, 5}, spx3::graphics::kRequiredOpenGLVersion)) SPX3_TEST_FAIL();
    if (!spx3::graphics::IsVersionAtLeast({4, 6}, spx3::graphics::kRequiredOpenGLVersion)) SPX3_TEST_FAIL();

    // Minimal ISO 9660 descriptor fixture (recognition only).
    std::vector<unsigned char> isoProbe(17 * spx3::kPs3IsoSectorSize, 0);
    const size_t isoDescriptor = 16 * spx3::kPs3IsoSectorSize;
    isoProbe[isoDescriptor] = 1;
    isoProbe[isoDescriptor + 1] = 'C';
    isoProbe[isoDescriptor + 2] = 'D';
    isoProbe[isoDescriptor + 3] = '0';
    isoProbe[isoDescriptor + 4] = '0';
    isoProbe[isoDescriptor + 5] = '1';
    isoProbe[isoDescriptor + 6] = 1;
    const auto isoResult = spx3::InspectPs3Iso(isoProbe, isoProbe.size());
    if (isoResult.filesystem != spx3::Ps3IsoFilesystem::Iso9660 ||
        !isoResult.has_volume_descriptor) SPX3_TEST_FAIL();

    // UDF recognition sequence plus a descriptor-tag checksum at LBA 256.
    std::vector<unsigned char> udfProbe(257 * spx3::kPs3IsoSectorSize, 0);
    const size_t udfSequence = 17 * spx3::kPs3IsoSectorSize;
    udfProbe[udfSequence + 1] = 'N';
    udfProbe[udfSequence + 2] = 'S';
    udfProbe[udfSequence + 3] = 'R';
    udfProbe[udfSequence + 4] = '0';
    udfProbe[udfSequence + 5] = '2';
    const size_t anchor = 256 * spx3::kPs3IsoSectorSize;
    udfProbe[anchor] = 2; // Anchor Volume Descriptor Pointer tag ID
    unsigned int tagChecksum = 0;
    for (size_t i = 0; i < 16; ++i) if (i != 4) tagChecksum += udfProbe[anchor + i];
    udfProbe[anchor + 4] = static_cast<unsigned char>(tagChecksum & 0xff);
    const auto udfResult = spx3::InspectPs3Iso(udfProbe, udfProbe.size());
    if (udfResult.filesystem != spx3::Ps3IsoFilesystem::Udf ||
        !udfResult.has_udf_anchor) SPX3_TEST_FAIL();

    // Recognition alone is not a mount: malformed anchor contents and a
    // truncated image must not be accepted as a usable UDF volume.
    const spx3::IsoReadAt udfReadAt = [&udfProbe](std::uint64_t offset,
            std::size_t length, std::vector<unsigned char>& output) {
        if (offset > udfProbe.size() || length > udfProbe.size() - offset) return false;
        output.assign(udfProbe.begin() + static_cast<std::size_t>(offset),
            udfProbe.begin() + static_cast<std::size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume malformedUdf;
    if (malformedUdf.Open(udfReadAt, udfProbe.size())) SPX3_TEST_FAIL();
    spx3::UdfVolume truncatedUdf;
    if (truncatedUdf.Open(udfReadAt, 256ULL * spx3::kPs3IsoSectorSize)) SPX3_TEST_FAIL();

    // Positive UDF fixture: mount a physical partition and traverse a
    // three-level PS3_GAME/USRDIR tree to read EBOOT.ELF.
    const size_t udfSector = spx3::kPs3IsoSectorSize;
    std::vector<unsigned char> validUdf(500U * udfSector, 0);
    const auto put16 = [](std::vector<unsigned char>& b, size_t p, uint16_t v) {
        b[p] = static_cast<unsigned char>(v); b[p + 1] = static_cast<unsigned char>(v >> 8);
    };
    const auto put32 = [](std::vector<unsigned char>& b, size_t p, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) b[p + i] = static_cast<unsigned char>(v >> (8U * i));
    };
    const auto put64 = [&put32](std::vector<unsigned char>& b, size_t p, uint64_t v) {
        put32(b, p, static_cast<uint32_t>(v)); put32(b, p + 4, static_cast<uint32_t>(v >> 32));
    };
    const auto udfCrc = [](const unsigned char* data, size_t length) {
        uint16_t crc = 0;
        for (size_t i = 0; i < length; ++i) {
            crc ^= static_cast<uint16_t>(data[i]) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) :
                                       static_cast<uint16_t>(crc << 1);
        }
        return crc;
    };
    const auto finishTag = [&put16, &udfCrc](std::vector<unsigned char>& b,
            size_t at, uint16_t id, size_t descriptorLength) {
        put16(b, at, id); put16(b, at + 2, 2);
        put16(b, at + 6, 1);
        put16(b, at + 10, static_cast<uint16_t>(descriptorLength - 16));
        put16(b, at + 8, udfCrc(b.data() + at + 16, descriptorLength - 16));
        unsigned sum = 0;
        for (size_t i = 0; i < 16; ++i) if (i != 4) sum += b[at + i];
        b[at + 4] = static_cast<unsigned char>(sum);
    };
    const size_t udfAnchor = 256U * udfSector;
    put32(validUdf, udfAnchor + 16, static_cast<uint32_t>(3U * udfSector));
    put32(validUdf, udfAnchor + 20, 300);
    finishTag(validUdf, udfAnchor, 2, udfSector);

    const size_t vds = 300U * udfSector;
    // Partition Descriptor, partition number 0, physical blocks 400..499.
    put16(validUdf, vds + 22, 0);
    put32(validUdf, vds + 188, 400);
    put32(validUdf, vds + 192, 100);
    finishTag(validUdf, vds, 5, udfSector);
    // Logical Volume Descriptor with one Type-1 physical partition map.
    const size_t lvd = vds + udfSector;
    put32(validUdf, lvd + 212, static_cast<uint32_t>(udfSector));
    put32(validUdf, lvd + 248, static_cast<uint32_t>(udfSector));
    put32(validUdf, lvd + 252, 1); // FSD, partition-relative block 1
    put16(validUdf, lvd + 256, 0);
    put32(validUdf, lvd + 264, 6);
    put32(validUdf, lvd + 268, 1);
    validUdf[lvd + 440] = 1; validUdf[lvd + 441] = 6;
    put16(validUdf, lvd + 442, 1); put16(validUdf, lvd + 444, 0);
    finishTag(validUdf, lvd, 6, udfSector);
    finishTag(validUdf, vds + 2U * udfSector, 8, udfSector);

    const size_t partition = 400U * udfSector;
    const size_t fsd = partition + udfSector;
    put32(validUdf, fsd + 404, 2); // root directory ICB
    put16(validUdf, fsd + 408, 0);
    finishTag(validUdf, fsd, 256, udfSector);

    const auto putFileEntry = [&](uint32_t relativeBlock, bool directory,
            uint64_t informationLength, uint32_t dataBlock, uint32_t dataLength) {
        const size_t at = partition + static_cast<size_t>(relativeBlock) * udfSector;
        validUdf[at + 27] = directory ? 4 : 5;
        put16(validUdf, at + 34, 0); // short allocation descriptors
        put64(validUdf, at + 56, informationLength);
        put32(validUdf, at + 168, 0);
        put32(validUdf, at + 172, 8);
        put32(validUdf, at + 176, dataLength);
        put32(validUdf, at + 180, dataBlock);
        finishTag(validUdf, at, 261, udfSector);
    };
    // A minimal valid PPC64 ELF, stored across five UDF data blocks.
    std::vector<unsigned char> udfElf(0x2004U, 0U);
    const auto put16be = [&udfElf](size_t p, uint16_t v) {
        udfElf[p] = static_cast<unsigned char>(v >> 8U);
        udfElf[p + 1U] = static_cast<unsigned char>(v);
    };
    const auto put32be = [&udfElf](size_t p, uint32_t v) {
        for (unsigned i = 0; i < 4U; ++i)
            udfElf[p + i] = static_cast<unsigned char>(v >> ((3U - i) * 8U));
    };
    const auto put64be = [&udfElf](size_t p, uint64_t v) {
        for (unsigned i = 0; i < 8U; ++i)
            udfElf[p + i] = static_cast<unsigned char>(v >> ((7U - i) * 8U));
    };
    udfElf[0] = 0x7f; udfElf[1] = 'E'; udfElf[2] = 'L'; udfElf[3] = 'F';
    udfElf[4] = 2U; udfElf[5] = 2U; udfElf[6] = 1U;
    put16be(16U, 2U); put16be(18U, 21U); put32be(20U, 1U);
    put64be(24U, 0x1000U); put64be(32U, 64U);
    put16be(52U, 64U); put16be(54U, 56U); put16be(56U, 2U);
    put32be(64U, 1U); put32be(68U, 5U);
    put64be(72U, 0x1000U); put64be(80U, 0x1000U);
    put64be(96U, 12U); put64be(104U, 20U); put64be(112U, 0x1000U);
    put32be(120U, 1U); put32be(124U, 6U);
    put64be(128U, 0x2000U); put64be(136U, 0x2000U);
    put64be(144U, 0x2000U); put64be(152U, 4U);
    put64be(160U, 8U); put64be(168U, 0x1000U);
    put32be(0x1000U, (14U << 26U) | (3U << 21U) | 0x1234U);
    put32be(0x1004U, (14U << 26U) | (11U << 21U) | 41U);
    put32be(0x1008U, 0x44000002U);
    udfElf[0x2000U]=0xDEU; udfElf[0x2001U]=0xADU;
    udfElf[0x2002U]=0xBEU; udfElf[0x2003U]=0xEFU;
    const auto udfSfo = MakeFixture();

    putFileEntry(2, true, udfSector, 3, static_cast<uint32_t>(udfSector));
    putFileEntry(4, true, udfSector, 5, static_cast<uint32_t>(udfSector));
    putFileEntry(6, true, udfSector, 7, static_cast<uint32_t>(udfSector));
    putFileEntry(8, false, udfElf.size(), 9, static_cast<uint32_t>(udfElf.size()));
    putFileEntry(14, false, udfSfo.size(), 15, static_cast<uint32_t>(udfSfo.size()));

    const auto putFid = [&](uint32_t directoryBlock, size_t& cursor,
            const std::string& name, uint32_t targetBlock) {
        const size_t at = partition + static_cast<size_t>(directoryBlock) * udfSector + cursor;
        const size_t rawLength = 38U + 1U + name.size();
        const size_t recordLength = (rawLength + 3U) & ~size_t(3U);
        put32(validUdf, at + 20, static_cast<uint32_t>(udfSector));
        put32(validUdf, at + 24, targetBlock);
        put16(validUdf, at + 28, 0);
        validUdf[at + 19] = static_cast<unsigned char>(1U + name.size());
        validUdf[at + 38] = 8; // CS0, 8-bit characters
        for (size_t i = 0; i < name.size(); ++i)
            validUdf[at + 39 + i] = static_cast<unsigned char>(name[i]);
        finishTag(validUdf, at, 257, recordLength);
        cursor += recordLength;
    };
    size_t rootCursor = 0, gameCursor = 0, usrCursor = 0;
    putFid(3, rootCursor, "PS3_GAME", 4);
    putFid(5, gameCursor, "USRDIR", 6);
    putFid(5, gameCursor, "PARAM.SFO", 14);
    putFid(7, usrCursor, "EBOOT.ELF", 8);
    std::copy(udfElf.begin(), udfElf.end(),
        validUdf.begin() + partition + 9U * udfSector);
    std::copy(udfSfo.begin(), udfSfo.end(),
        validUdf.begin() + partition + 15U * udfSector);

    const spx3::IsoReadAt validUdfReadAt = [&validUdf](uint64_t offset,
            size_t length, std::vector<unsigned char>& output) {
        if (offset > validUdf.size() || length > validUdf.size() - offset) return false;
        output.assign(validUdf.begin() + static_cast<size_t>(offset),
            validUdf.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume mountedUdf;
    if (!mountedUdf.Open(validUdfReadAt, validUdf.size())) SPX3_TEST_FAIL();
    spx3::UdfFileEntry udfEboot, udfParam;
    if (!mountedUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", udfEboot) ||
        udfEboot.directory || udfEboot.informationLength != udfElf.size() ||
        !mountedUdf.FindFile("PS3_GAME/PARAM.SFO", udfParam) ||
        udfParam.directory || udfParam.informationLength != udfSfo.size()) SPX3_TEST_FAIL();
    std::vector<unsigned char> extractedUdfEboot, extractedUdfSfo;
    if (!mountedUdf.ReadFile(udfEboot, extractedUdfEboot) ||
        extractedUdfEboot != udfElf ||
        !mountedUdf.ReadFile(udfParam, extractedUdfSfo) ||
        extractedUdfSfo != udfSfo) SPX3_TEST_FAIL();

    // Exercise the actual ISO loader against the synthetic UDF volume.
    const auto udfIsoPath = std::filesystem::temp_directory_path() /
        "spx3-valid-udf-loader-smoke.iso";
    {
        std::ofstream output(udfIsoPath, std::ios::binary | std::ios::trunc);
        if (!output || !output.write(reinterpret_cast<const char*>(validUdf.data()),
                static_cast<std::streamsize>(validUdf.size()))) SPX3_TEST_FAIL();
    }
    spx3::memory::AddressSpace udfGuest;
    spx3::ppu::State udfState{};
    const auto udfLoaded = spx3::loader::LoadPs3GameIso(udfIsoPath, udfGuest, udfState);
    std::array<std::uint8_t, 8U> udfBss{};
    if (udfLoaded.status != spx3::loader::GameLoadStatus::ReadyForPpu ||
        udfLoaded.entry != 0x1000U || udfLoaded.loadedBytes != 28U ||
        udfLoaded.metadata.title != "Sample PS3 Game" ||
        udfLoaded.metadata.title_id != "BLUS12345" || udfState.pc != 0x1000U ||
        udfState.gpr[1] == 0U ||
        !udfGuest.Read(0x2004U, udfBss.data(), udfBss.size()) ||
        !std::all_of(udfBss.begin(), udfBss.end(),
            [](std::uint8_t value) { return value == 0U; })) SPX3_TEST_FAIL();
    std::error_code udfCleanupError;
    std::filesystem::remove(udfIsoPath, udfCleanupError);

    // Reject file extents that escape the mounted physical partition, even
    // when the referenced bytes would still fall inside the ISO image.
    auto escapingUdfExtent = validUdf;
    const size_t ebootEntry = partition + 8U * udfSector;
    put32(escapingUdfExtent, ebootEntry + 180U, 99U);
    finishTag(escapingUdfExtent, ebootEntry, 261U, udfSector);
    const spx3::IsoReadAt escapingUdfReadAt = [&escapingUdfExtent](uint64_t offset,
            size_t length, std::vector<unsigned char>& output) {
        if (offset > escapingUdfExtent.size() ||
            length > escapingUdfExtent.size() - offset) return false;
        output.assign(escapingUdfExtent.begin() + static_cast<size_t>(offset),
            escapingUdfExtent.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume escapingUdf;
    spx3::UdfFileEntry rejectedUdfFile;
    if (!escapingUdf.Open(escapingUdfReadAt, escapingUdfExtent.size()) ||
        escapingUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // Unsupported allocation descriptor formats must not be interpreted as
    // short recorded extents.
    auto unsupportedUdfAllocation = validUdf;
    put16(unsupportedUdfAllocation, ebootEntry + 34U, 3U);
    finishTag(unsupportedUdfAllocation, ebootEntry, 261U, udfSector);
    const spx3::IsoReadAt unsupportedUdfReadAt = [&unsupportedUdfAllocation](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > unsupportedUdfAllocation.size() ||
            length > unsupportedUdfAllocation.size() - offset) return false;
        output.assign(unsupportedUdfAllocation.begin() + static_cast<size_t>(offset),
            unsupportedUdfAllocation.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume unsupportedUdf;
    if (!unsupportedUdf.Open(unsupportedUdfReadAt, unsupportedUdfAllocation.size()) ||
        unsupportedUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // Extent type 1 denotes allocated but unrecorded space; it must never
    // be treated as ordinary bytes at the physical image offset.
    auto unrecordedUdfExtent = validUdf;
    put32(unrecordedUdfExtent, ebootEntry + 176U, 0x40000000U |
        static_cast<std::uint32_t>(udfElf.size()));
    finishTag(unrecordedUdfExtent, ebootEntry, 261U, udfSector);
    const spx3::IsoReadAt unrecordedUdfReadAt = [&unrecordedUdfExtent](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > unrecordedUdfExtent.size() ||
            length > unrecordedUdfExtent.size() - offset) return false;
        output.assign(unrecordedUdfExtent.begin() + static_cast<size_t>(offset),
            unrecordedUdfExtent.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume unrecordedUdf;
    if (!unrecordedUdf.Open(unrecordedUdfReadAt, unrecordedUdfExtent.size()) ||
        unrecordedUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // Directory File Identifier Descriptors are untrusted metadata too:
    // changing a name byte without updating its descriptor CRC must stop traversal.
    auto corruptUdfFid = validUdf;
    const size_t rootFid = partition + 3U * udfSector;
    corruptUdfFid[rootFid + 39U] ^= 0x01U;
    const spx3::IsoReadAt corruptUdfFidReadAt = [&corruptUdfFid](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > corruptUdfFid.size() ||
            length > corruptUdfFid.size() - offset) return false;
        output.assign(corruptUdfFid.begin() + static_cast<size_t>(offset),
            corruptUdfFid.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume corruptFidUdf;
    if (!corruptFidUdf.Open(corruptUdfFidReadAt, corruptUdfFid.size()) ||
        corruptFidUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // The descriptor tag checksum is independent of its descriptor CRC.
    // Reject a FID whose tag header was modified without recomputing the checksum.
    auto corruptUdfFidTag = validUdf;
    corruptUdfFidTag[rootFid + 4U] ^= 0x01U;
    const spx3::IsoReadAt corruptUdfFidTagReadAt = [&corruptUdfFidTag](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > corruptUdfFidTag.size() ||
            length > corruptUdfFidTag.size() - offset) return false;
        output.assign(corruptUdfFidTag.begin() + static_cast<size_t>(offset),
            corruptUdfFidTag.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume corruptFidTagUdf;
    if (!corruptFidTagUdf.Open(corruptUdfFidTagReadAt, corruptUdfFidTag.size()) ||
        corruptFidTagUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // Unsupported CS0 compression identifiers must not resolve to a path name,
    // even when the descriptor CRC and tag checksum are otherwise valid.
    auto unsupportedUdfNameCompression = validUdf;
    unsupportedUdfNameCompression[rootFid + 38U] = 0xFFU;
    finishTag(unsupportedUdfNameCompression, rootFid, 257U, udfSector);
    const spx3::IsoReadAt unsupportedUdfNameReadAt = [&unsupportedUdfNameCompression](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > unsupportedUdfNameCompression.size() ||
            length > unsupportedUdfNameCompression.size() - offset) return false;
        output.assign(unsupportedUdfNameCompression.begin() + static_cast<size_t>(offset),
            unsupportedUdfNameCompression.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume unsupportedNameUdf;
    if (!unsupportedNameUdf.Open(unsupportedUdfNameReadAt,
            unsupportedUdfNameCompression.size()) ||
        unsupportedNameUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    // UTF-16 CS0 names with odd payload lengths or unpaired surrogates
    // are malformed and must not be accepted as directory path components.
    auto oddUtf16UdfName = validUdf;
    oddUtf16UdfName[rootFid + 38U] = 16U;
    oddUtf16UdfName[rootFid + 19U] = 2U; // compression byte + one payload byte
    finishTag(oddUtf16UdfName, rootFid, 257U, udfSector);
    const spx3::IsoReadAt oddUtf16UdfNameReadAt = [&oddUtf16UdfName](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > oddUtf16UdfName.size() ||
            length > oddUtf16UdfName.size() - offset) return false;
        output.assign(oddUtf16UdfName.begin() + static_cast<size_t>(offset),
            oddUtf16UdfName.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume oddUtf16NameUdf;
    if (!oddUtf16NameUdf.Open(oddUtf16UdfNameReadAt, oddUtf16UdfName.size()) ||
        oddUtf16NameUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    auto unpairedSurrogateUdfName = validUdf;
    unpairedSurrogateUdfName[rootFid + 38U] = 16U;
    unpairedSurrogateUdfName[rootFid + 19U] = 3U;
    unpairedSurrogateUdfName[rootFid + 39U] = 0xD8U;
    unpairedSurrogateUdfName[rootFid + 40U] = 0x00U;
    finishTag(unpairedSurrogateUdfName, rootFid, 257U, udfSector);
    const spx3::IsoReadAt unpairedSurrogateReadAt = [&unpairedSurrogateUdfName](
            uint64_t offset, size_t length, std::vector<unsigned char>& output) {
        if (offset > unpairedSurrogateUdfName.size() ||
            length > unpairedSurrogateUdfName.size() - offset) return false;
        output.assign(unpairedSurrogateUdfName.begin() + static_cast<size_t>(offset),
            unpairedSurrogateUdfName.begin() + static_cast<size_t>(offset) + length);
        return true;
    };
    spx3::UdfVolume unpairedSurrogateUdf;
    if (!unpairedSurrogateUdf.Open(unpairedSurrogateReadAt,
            unpairedSurrogateUdfName.size()) ||
        unpairedSurrogateUdf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", rejectedUdfFile))
        SPX3_TEST_FAIL();

    const auto tooSmall = spx3::InspectPs3Iso(isoProbe, 16 * spx3::kPs3IsoSectorSize);
    if (tooSmall.filesystem != spx3::Ps3IsoFilesystem::Unknown) SPX3_TEST_FAIL();
    udfProbe[anchor + 4] ^= 0xFF;
    const auto badAnchor = spx3::InspectPs3Iso(udfProbe, udfProbe.size());
    if (badAnchor.filesystem != spx3::Ps3IsoFilesystem::Unknown) SPX3_TEST_FAIL();
    // Synthetic ISO9660 tree: /PS3_GAME/PARAM.SFO.
    std::vector<unsigned char> disc(21 * spx3::kPs3IsoSectorSize, 0);
    const size_t pvd = 16 * spx3::kPs3IsoSectorSize;
    disc[pvd] = 1;
    disc[pvd + 1] = 'C'; disc[pvd + 2] = 'D'; disc[pvd + 3] = '0';
    disc[pvd + 4] = '0'; disc[pvd + 5] = '1'; disc[pvd + 6] = 1;
    auto putIsoRecord = [&disc](size_t at, uint32_t lba, uint32_t size,
                                unsigned char flags, const std::string& name) -> size_t {
        const size_t length = 33 + name.size();
        disc[at] = static_cast<unsigned char>(length);
        for (int i = 0; i < 4; ++i) {
            disc[at + 2 + i] = static_cast<unsigned char>((lba >> (8 * i)) & 0xff);
            disc[at + 6 + i] = static_cast<unsigned char>((lba >> (8 * (3 - i))) & 0xff);
            disc[at + 10 + i] = static_cast<unsigned char>((size >> (8 * i)) & 0xff);
            disc[at + 14 + i] = static_cast<unsigned char>((size >> (8 * (3 - i))) & 0xff);
        }
        disc[at + 25] = flags;
        disc[at + 32] = static_cast<unsigned char>(name.size());
        for (size_t i = 0; i < name.size(); ++i) disc[at + 33 + i] = static_cast<unsigned char>(name[i]);
        return length;
    };
    putIsoRecord(pvd + 156, 18, spx3::kPs3IsoSectorSize, 2, std::string(1, '\0'));
    size_t rootAt = 18 * spx3::kPs3IsoSectorSize;
    rootAt += putIsoRecord(rootAt, 18, spx3::kPs3IsoSectorSize, 2, std::string(1, '\0'));
    rootAt += putIsoRecord(rootAt, 18, spx3::kPs3IsoSectorSize, 2, std::string(1, '\1'));
    putIsoRecord(rootAt, 19, spx3::kPs3IsoSectorSize, 2, "PS3_GAME");
    size_t gameAt = 19 * spx3::kPs3IsoSectorSize;
    gameAt += putIsoRecord(gameAt, 19, spx3::kPs3IsoSectorSize, 2, std::string(1, '\0'));
    gameAt += putIsoRecord(gameAt, 18, spx3::kPs3IsoSectorSize, 2, std::string(1, '\1'));
    putIsoRecord(gameAt, 20, 64, 0, "PARAM.SFO");
    spx3::IsoFileEntry sfoEntry;
    const bool foundSfo = spx3::FindPs3ParamSfoInIso(
        [&disc](uint64_t offset, size_t size, std::vector<unsigned char>& out) {
            if (offset > disc.size() || size > disc.size() - static_cast<size_t>(offset)) return false;
            out.assign(disc.begin() + static_cast<size_t>(offset),
                       disc.begin() + static_cast<size_t>(offset) + size);
            return true;
        }, disc.size(), sfoEntry);
    if (!foundSfo || sfoEntry.extent_lba != 20 || sfoEntry.size != 64 || sfoEntry.directory)
        SPX3_TEST_FAIL();
    auto brokenRead = spx3::FindPs3ParamSfoInIso(
        [](uint64_t, size_t, std::vector<unsigned char>&) { return false; }, disc.size(), sfoEntry);
    if (brokenRead) SPX3_TEST_FAIL();

    // Parse real PARAM.SFO fixture bytes reached through the ISO directory tree.
    const auto sfoFixture = MakeFixture();
    if (sfoFixture.size() > spx3::kPs3IsoSectorSize) SPX3_TEST_FAIL();
    const size_t sfoOffset = 20 * spx3::kPs3IsoSectorSize;
    std::copy(sfoFixture.begin(), sfoFixture.end(), disc.begin() + sfoOffset);
    // Update the ISO directory record with the exact SFO length.
    const size_t sfoRecord = gameAt;
    const uint32_t fixtureSize = static_cast<uint32_t>(sfoFixture.size());
    for (int i = 0; i < 4; ++i) {
        disc[sfoRecord + 10 + i] = static_cast<unsigned char>((fixtureSize >> (8 * i)) & 0xff);
        disc[sfoRecord + 14 + i] = static_cast<unsigned char>((fixtureSize >> (8 * (3 - i))) & 0xff);
    }
    spx3::ParamSfoMetadata isoMetadata;
    const bool parsedIsoMetadata = spx3::ReadPs3ParamSfoMetadataFromIso(
        [&disc](uint64_t offset, size_t size, std::vector<unsigned char>& out) {
            if (offset > disc.size() || size > disc.size() - static_cast<size_t>(offset)) return false;
            out.assign(disc.begin() + static_cast<size_t>(offset),
                       disc.begin() + static_cast<size_t>(offset) + size);
            return true;
        }, disc.size(), isoMetadata);
    if (!parsedIsoMetadata || isoMetadata.title != "Sample PS3 Game" ||
        isoMetadata.title_id != "BLUS12345" || isoMetadata.app_version != "01.02") {
        std::fprintf(stderr, "ISO SFO metadata test failed: parsed=%d title='%s' id='%s' version='%s'\\n",
            parsedIsoMetadata ? 1 : 0, isoMetadata.title.c_str(),
            isoMetadata.title_id.c_str(), isoMetadata.app_version.c_str());
        SPX3_TEST_FAIL();
    }
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Economy, false) != 24U) SPX3_TEST_FAIL();
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Performance, false) != 128U) SPX3_TEST_FAIL();
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Performance, true) != 32U) SPX3_TEST_FAIL();
    if (spx3::memory::IsoReadLimitForProfile(spx3::memory::MemoryProfile::Economy) != 4U * 1024U * 1024U) SPX3_TEST_FAIL();
    if (spx3::memory::IsoReadLimitForProfile(spx3::memory::MemoryProfile::Balanced) != 8U * 1024U * 1024U) SPX3_TEST_FAIL();

    // PPU interpreter smoke coverage: addi, add, store/load, branch and invalid opcode.
    {
        spx3::ppu::Interpreter cpu(256);
        auto put = [&cpu](std::uint64_t at, std::uint32_t instruction) {
            return cpu.Write32(at, instruction);
        };
        if (!put(0, (14U << 26) | (3U << 21) | 5U)) SPX3_TEST_FAIL(); // addi r3,0,5
        if (!put(4, (14U << 26) | (4U << 21) | 7U)) SPX3_TEST_FAIL(); // addi r4,0,7
        if (!put(8, (31U << 26) | (5U << 21) | (3U << 16) | (4U << 11) | (266U << 1))) SPX3_TEST_FAIL(); // add r5,r3,r4
        if (!put(12, (36U << 26) | (5U << 21) | 64U)) SPX3_TEST_FAIL(); // stw r5,64(0)
        if (!put(16, (32U << 26) | (6U << 21) | 64U)) SPX3_TEST_FAIL(); // lwz r6,64(0)
        if (!put(20, 0x48000008U)) SPX3_TEST_FAIL(); // b +8
        if (!put(24, 0xFFFFFFFFU)) SPX3_TEST_FAIL(); // skipped illegal word
        if (!put(28, 0xFC000002U)) SPX3_TEST_FAIL(); // unsupported floating-point XO
        for (int n=0;n<6;++n) if (cpu.Step()!=spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[3]!=5 || cpu.state().gpr[4]!=7 || cpu.state().gpr[5]!=12 || cpu.state().gpr[6]!=12) SPX3_TEST_FAIL();
        if (cpu.state().pc!=28) SPX3_TEST_FAIL();
        if (cpu.Step()!=spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
        if (cpu.state().pc!=32) SPX3_TEST_FAIL();
    }

    // PPU update-form word loads/stores update RA only after successful memory access.
    {
        spx3::ppu::Interpreter cpu(256);
        cpu.state().gpr[3] = 64;
        cpu.state().gpr[4] = 0xA1B2C3D4U;
        const std::uint32_t stwu = (37U << 26) | (4U << 21) | (3U << 16) | 8U;
        if (!cpu.Write32(0, stwu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[3] != 72) SPX3_TEST_FAIL();
        std::uint32_t stored = 0;
        if (!cpu.Read32(72, stored) || stored != 0xA1B2C3D4U) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 72;
        const std::uint32_t lwzu = (33U << 26) | (5U << 21) | (3U << 16) | 0U;
        if (!cpu.Write32(4, lwzu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xA1B2C3D4U || cpu.state().gpr[3] != 72) SPX3_TEST_FAIL();

        cpu.state().pc = 8;
        cpu.state().gpr[3] = 64;
        const std::uint32_t invalidUpdate = (33U << 26) | (3U << 21) | (3U << 16);
        if (!cpu.Write32(8, invalidUpdate) || cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
    }

    // PPU byte update forms load/store one byte and update RA after success.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 20;
        cpu.state().gpr[4] = 0xAB;
        const std::uint32_t stbu = (39U << 26) | (4U << 21) | (3U << 16) | 2U;
        if (!cpu.Write32(0, stbu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[3] != 22) SPX3_TEST_FAIL();
        std::uint32_t word = 0;
        if (!cpu.Read32(20, word) || word != 0x0000AB00U) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 22;
        const std::uint32_t lbzu = (35U << 26) | (5U << 21) | (3U << 16);
        if (!cpu.Write32(4, lbzu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xAB || cpu.state().gpr[3] != 22) SPX3_TEST_FAIL();

        cpu.state().pc = 8;
        const std::uint32_t invalidUpdate = (35U << 26) | (3U << 21) | (3U << 16);
        if (!cpu.Write32(8, invalidUpdate) || cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
    }

    // PPU halfword update forms preserve big-endian order and update RA.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 40;
        cpu.state().gpr[4] = 0xBEEFU;
        const std::uint32_t sthu = (45U << 26) | (4U << 21) | (3U << 16) | 2U;
        if (!cpu.Write32(0, sthu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[3] != 42) SPX3_TEST_FAIL();
        std::uint32_t stored = 0;
        if (!cpu.Read32(40, stored) || stored != 0x0000BEEFU) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        const std::uint32_t lhzu = (41U << 26) | (5U << 21) | (3U << 16);
        if (!cpu.Write32(4, lhzu) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xBEEFU || cpu.state().gpr[3] != 42) SPX3_TEST_FAIL();

        cpu.state().pc = 8;
        const std::uint32_t invalidUpdate = (41U << 26) | (3U << 21) | (3U << 16);
        if (!cpu.Write32(8, invalidUpdate) || cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
    }

    // PPU LHA/LHAU sign-extend big-endian halfwords to 64-bit GPRs.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.memory()[50] = 0x80;
        cpu.memory()[51] = 0x01;
        cpu.state().gpr[3] = 48;
        const std::uint32_t lha = (42U << 26) | (4U << 21) | (3U << 16) | 2U;
        if (!cpu.Write32(0, lha) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0xFFFFFFFFFFFF8001ULL || cpu.state().gpr[3] != 48) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        const std::uint32_t lhau = (43U << 26) | (5U << 21) | (3U << 16) | 2U;
        if (!cpu.Write32(4, lhau) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xFFFFFFFFFFFF8001ULL || cpu.state().gpr[3] != 50) SPX3_TEST_FAIL();

        cpu.state().pc = 8;
        const std::uint32_t invalidUpdate = (43U << 26) | (3U << 21) | (3U << 16);
        if (!cpu.Write32(8, invalidUpdate) || cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
    }

    // PPU STB/STH stores use guest big-endian byte order and fault safely.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 32;
        cpu.state().gpr[4] = 0xA1B2C3D4U;
        const std::uint32_t stb = (38U << 26) | (4U << 21) | (3U << 16) | 1U;
        if (!cpu.Write32(0, stb) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.memory()[33] != 0xD4) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        const std::uint32_t sth = (44U << 26) | (4U << 21) | (3U << 16) | 2U;
        if (!cpu.Write32(4, sth) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.memory()[34] != 0xC3 || cpu.memory()[35] != 0xD4) SPX3_TEST_FAIL();

        cpu.state().pc = 8;
        cpu.state().gpr[3] = 127;
        const std::uint32_t badSth = (44U << 26) | (4U << 21) | (3U << 16);
        if (!cpu.Write32(8, badSth) || cpu.Step() != spx3::ppu::StepResult::Exception) SPX3_TEST_FAIL();
        if (cpu.state().dar != 127) SPX3_TEST_FAIL();
    }

    // PPU mftb reads the low and high halves of the deterministic guest time base.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().timeBase = 0x12345678ABCDEF01ULL;
        const std::uint32_t mftbl = (31U << 26) | (6U << 21) |
            (12U << 16) | (8U << 11) | (371U << 1);
        const std::uint32_t mftbu = (31U << 26) | (7U << 21) |
            (13U << 16) | (8U << 11) | (371U << 1);
        if (!cpu.Write32(0, mftbl) || !cpu.Write32(4, mftbu) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[6] != 0xABCDEF01U)
            SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[7] != 0x12345678U)
            SPX3_TEST_FAIL();
        cpu.AdvanceTimeBase(0x100000002ULL);
        cpu.state().pc = 0;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[6] != 0xABCDEF03U)
            SPX3_TEST_FAIL();

        cpu.state().timeBase = 0x55U;
        cpu.state().pc = 8;
        const std::uint32_t addi = (14U << 26) | (4U << 21) | 0x1234U;
        const std::uint32_t runMftbl = (31U << 26) | (8U << 21) |
            (12U << 16) | (8U << 11) | (371U << 1);
        if (!cpu.Write32(8, addi) || !cpu.Write32(12, runMftbl))
            SPX3_TEST_FAIL();
        const auto run = cpu.Run(2);
        if (run.instructions != 2U || !run.budgetExhausted ||
            cpu.state().gpr[4] != 0x1234U || cpu.state().gpr[8] != 0x56U ||
            cpu.state().timeBase != 0x57U)
            SPX3_TEST_FAIL();
    }

    // PPU ADDIC / ADDIC. update XER carry and CR0.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 0xFFFFFFFFFFFFFFFFULL;
        const std::uint32_t addic = (12U << 26) | (4U << 21) | (3U << 16) | 1U;
        if (!cpu.Write32(0, addic) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();

        cpu.state().gpr[3] = 5;
        const std::uint32_t addicDot = (13U << 26) | (5U << 21) | (3U << 16) | 0xFFFEU;
        if (!cpu.Write32(4, addicDot) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 3 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();
        if (((cpu.state().cr >> 28) & 0xFU) != 0x4U) SPX3_TEST_FAIL();
    }

    // PPU ADDC and SUBFC carry semantics.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 0xFFFFFFFFFFFFFFFFULL;
        cpu.state().gpr[4] = 1;
        const std::uint32_t addc = (31U << 26) | (5U << 21) | (3U << 16) | (4U << 11) | (10U << 1);
        if (!cpu.Write32(0, addc) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 2;
        cpu.state().gpr[4] = 7;
        const std::uint32_t subfc = (31U << 26) | (6U << 21) | (3U << 16) | (4U << 11) | (8U << 1);
        if (!cpu.Write32(4, subfc) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[6] != 5 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();
    }

    // PPU ADDZE and ADDME use the XER carry bit.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 0xFFFFFFFFFFFFFFFFULL;
        cpu.state().xer = 1U << 29;
        const std::uint32_t addze = (31U << 26) | (4U << 21) | (3U << 16) | (202U << 1);
        if (!cpu.Write32(0, addze) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 9;
        cpu.state().xer = 0;
        const std::uint32_t addme = (31U << 26) | (5U << 21) | (3U << 16) | (234U << 1);
        if (!cpu.Write32(4, addme) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 8 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();
    }

    // PPU SUBFE uses XER[CA] as inverted borrow input.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 9;
        cpu.state().gpr[4] = 4;
        cpu.state().xer = 1U << 29; // CA=1: no incoming borrow
        const std::uint32_t subfe = (31U << 26) | (5U << 21) | (3U << 16) | (4U << 11) | (136U << 1);
        if (!cpu.Write32(0, subfe) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xFFFFFFFFFFFFFFFBULL || (cpu.state().xer & (1U << 29)) != 0) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 9;
        cpu.state().gpr[4] = 4;
        cpu.state().xer = 0; // CA=0: subtract an additional one
        if (!cpu.Write32(4, subfe) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0xFFFFFFFFFFFFFFFAULL || (cpu.state().xer & (1U << 29)) != 0) SPX3_TEST_FAIL();
    }

    // PPU SUBFZE: zero minus RA minus inverted carry-in.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 0;
        cpu.state().xer = 1U << 29; // CA=1, no borrow-in
        const std::uint32_t subfze = (31U << 26) | (4U << 21) | (3U << 16) | (200U << 1);
        if (!cpu.Write32(0, subfze) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 1;
        cpu.state().xer = 0; // CA=0, subtract one more
        if (!cpu.Write32(4, subfze) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0xFFFFFFFFFFFFFFFEULL || (cpu.state().xer & (1U << 29)) != 0) SPX3_TEST_FAIL();
    }

    // PPU SUBFIC sets XER[CA] when the subtraction has no borrow.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 5;
        const std::uint32_t subfic = (8U << 26) | (4U << 21) | (3U << 16) | 3U;
        if (!cpu.Write32(0, subfic) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0xFFFFFFFFFFFFFFFEULL || (cpu.state().xer & (1U << 29)) != 0) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 2;
        const std::uint32_t subficNoBorrow = (8U << 26) | (5U << 21) | (3U << 16) | 5U;
        if (!cpu.Write32(4, subficNoBorrow) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 3 || (cpu.state().xer & (1U << 29)) == 0) SPX3_TEST_FAIL();
    }

    // PPU NEG computes the two's-complement negation.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 7;
        const std::uint32_t neg = (31U << 26) | (4U << 21) | (3U << 16) | (104U << 1);
        if (!cpu.Write32(0, neg) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0xFFFFFFFFFFFFFFF9ULL) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 0;
        const std::uint32_t negRecord = neg | 1U;
        if (!cpu.Write32(4, negRecord) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0 || ((cpu.state().cr >> 28) & 0xFU) != 0x2U) SPX3_TEST_FAIL();
    }

    // PPU XORIS and ANDIS immediate forms.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[3] = 0x1234000000000000ULL;
        const std::uint32_t xoris = (27U << 26) | (3U << 21) | (4U << 16) | 0x00FFU;
        if (!cpu.Write32(0, xoris) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[4] != 0x1234000000FF0000ULL) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        cpu.state().gpr[3] = 0x00000000FFFF0000ULL;
        const std::uint32_t andis = (29U << 26) | (3U << 21) | (5U << 16) | 0x00FFU;
        if (!cpu.Write32(4, andis) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[5] != 0x0000000000FF0000ULL) SPX3_TEST_FAIL();
        if (((cpu.state().cr >> 28) & 0xFU) != 0x4U) SPX3_TEST_FAIL();
    }

    // Conditional branch and compare instruction coverage.
    {
        spx3::ppu::Interpreter cpu(128);
        const std::uint32_t cmpwi = (11U << 26) | (3U << 16) | 5U;
        const std::uint32_t bcEq = (16U << 26) | (12U << 21) | (2U << 16) | 8U;
        if (!cpu.Write32(0, cmpwi) || !cpu.Write32(4, bcEq) ||
            !cpu.Write32(8, 0xFFFFFFFFU) || !cpu.Write32(12, 0xFC000002U)) SPX3_TEST_FAIL();
        cpu.state().gpr[3] = 5;
        if (cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (((cpu.state().cr >> 28) & 0xFU) != 0x2U) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().pc != 12) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) SPX3_TEST_FAIL();
    }

    // 64-bit PowerPC load/store and byte/halfword access coverage.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[7] = 0x1122334455667788ULL;
        if (!cpu.Write32(0, (62U << 26) | (7U << 21) | 64U)) SPX3_TEST_FAIL(); // std r7,64(0)
        if (!cpu.Write32(4, (58U << 26) | (8U << 21) | 64U)) SPX3_TEST_FAIL(); // ld r8,64(0)
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.Step()!=spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[8] != 0x1122334455667788ULL) SPX3_TEST_FAIL();
        std::uint64_t loaded = 0;
        if (!cpu.Read64(64, loaded) || loaded != cpu.state().gpr[7]) SPX3_TEST_FAIL();
        if (cpu.Read64(124, loaded)) SPX3_TEST_FAIL();
    }

    // PPU special-register and rotate-mask tests.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().lr = 0x40;
        // mfspr r9,LR (SPR field encoding is split between bits 11..20)
        const std::uint32_t mflr = (31U << 26) | (9U << 21) | (8U << 16) | (339U << 1);
        if (!cpu.Write32(0, mflr)) SPX3_TEST_FAIL();
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().gpr[9]!=0x40) SPX3_TEST_FAIL();
        // mtspr r10,DAR and mtspr r11,DSISR.
        cpu.state().gpr[10] = 0x123456789ABCDEF0ULL;
        cpu.state().gpr[11] = 0xA5A55A5AU;
        const std::uint32_t mtdar = (31U << 26) | (10U << 21) | (19U << 16) | (467U << 1);
        const std::uint32_t mtdsisr = (31U << 26) | (11U << 21) | (18U << 16) | (467U << 1);
        if (!cpu.Write32(8, mtdar) || !cpu.Write32(12, mtdsisr)) SPX3_TEST_FAIL();
        cpu.state().pc = 8;
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().dar!=0x123456789ABCDEF0ULL) SPX3_TEST_FAIL();
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().dsisr!=0xA5A55A5AU) SPX3_TEST_FAIL();
        cpu.state().gpr[3] = 0x000000FFU;
        // rlwinm r4,r3,8,0,31
        const std::uint32_t rlwinm = (21U << 26) | (3U << 21) | (4U << 16) | (8U << 11) | (0U << 6) | (31U << 1);
        if (!cpu.Write32(4, rlwinm)) SPX3_TEST_FAIL();
        cpu.state().pc = 4;
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().gpr[4]!=0xFF00U) SPX3_TEST_FAIL();
    }

    // PPU mfspr must trap when problem state reads supervisor-only registers.
    {
        spx3::ppu::Interpreter cpu(128);
        constexpr std::uint64_t problemState = 1ULL << (63U - 14U);
        cpu.state().pc = 0x20U;
        cpu.state().msr = problemState | 0x1234U;
        cpu.state().gpr[12] = 0xDEADBEEFCAFEBABEULL;
        // mfspr r12,SRR0
        const std::uint32_t mfsrr0 =
            (31U << 26U) | (12U << 21U) | (26U << 16U) | (339U << 1U);
        if (!cpu.Write32(0x20U, mfsrr0) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x700U ||
            cpu.state().pc != 0x700U ||
            cpu.state().srr0 != 0x20U ||
            cpu.state().srr1 != (problemState | 0x1234U) ||
            cpu.state().gpr[12] != 0xDEADBEEFCAFEBABEULL)
            SPX3_TEST_FAIL();

        // User-accessible LR remains readable in problem state.
        cpu.state().pc = 0x24U;
        cpu.state().msr = problemState;
        cpu.state().lr = 0x88U;
        const std::uint32_t mflr = (31U << 26U) | (9U << 21U) |
            (8U << 16U) | (339U << 1U);
        if (!cpu.Write32(0x24U, mflr) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[9] != 0x88U)
            SPX3_TEST_FAIL();
    }

    // PPU machine-state register access and problem-state privilege checks.
    {
        spx3::ppu::Interpreter cpu(128);
        constexpr std::uint64_t problemState = 1ULL << (63U - 14U);
        cpu.state().msr = 0x0000000000001234ULL;
        // mfmsr r5
        const std::uint32_t mfmsr = (31U << 26U) | (5U << 21U) | (83U << 1U);
        // mtmsr r6
        const std::uint32_t mtmsr = (31U << 26U) | (6U << 21U) | (146U << 1U);
        cpu.state().gpr[6] = 0x0000000000005678ULL;
        if (!cpu.Write32(0U, mfmsr) || !cpu.Write32(4U, mtmsr)) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[5] != 0x1234ULL) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().msr != 0x5678ULL) SPX3_TEST_FAIL();

        // Problem state must trap before either reading or changing MSR.
        cpu.state().pc = 0U;
        cpu.state().msr = problemState | 0x1234ULL;
        cpu.state().gpr[5] = 0xDEADBEEFULL;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x700U ||
            cpu.state().srr0 != 0U ||
            cpu.state().msr != 0U) SPX3_TEST_FAIL();

        cpu.state().pc = 4U;
        cpu.state().msr = problemState | 0x1234ULL;
        cpu.state().gpr[6] = 0x9999ULL;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x700U ||
            cpu.state().srr0 != 4U ||
            cpu.state().msr != 0U) SPX3_TEST_FAIL();
    }

    // PPU exception entry and data-address fault reporting.
    {
        spx3::ppu::Interpreter cpu(1024);
        cpu.state().pc = 0x1000;
        cpu.state().dar = 0x55U;
        cpu.state().dsisr = 0xA5A5U;
        const auto result = cpu.Step();
        if (result != spx3::ppu::StepResult::Exception) SPX3_TEST_FAIL();
        if (cpu.state().pc != 0x400U || cpu.state().srr0 != 0x1000U ||
            cpu.state().dar != 0x55U || cpu.state().dsisr != 0xA5A5U) SPX3_TEST_FAIL();
        cpu.state().srr0 = 0x20;
        if (!cpu.Write32(0x80, (19U << 26) | (50U << 1))) SPX3_TEST_FAIL();
        cpu.state().pc = 0x80;
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().pc != 0x20) SPX3_TEST_FAIL();
    }

    // PPU RFI restores SRR1 into MSR; MTMSR writes MSR without branching.
    {
        spx3::ppu::Interpreter cpu(256);
        cpu.state().msr = 0x12345678ULL;
        cpu.state().pc = 0x100;
        if (cpu.Step() != spx3::ppu::StepResult::Exception) SPX3_TEST_FAIL();
        if (cpu.state().srr1 != 0x12345678ULL || cpu.state().msr != 0) SPX3_TEST_FAIL();
        cpu.state().srr0 = 0x40;
        cpu.state().srr1 = 0x87654321ULL;
        if (!cpu.Write32(0x80, (19U << 26) | (50U << 1))) SPX3_TEST_FAIL();
        cpu.state().pc = 0x80;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().pc != 0x40 || cpu.state().msr != 0x87654321ULL) SPX3_TEST_FAIL();

        cpu.state().gpr[5] = 0xABCDEF01ULL;
        const std::uint32_t mtmsr = (31U << 26) | (5U << 21) | (146U << 1);
        if (!cpu.Write32(0x40, mtmsr)) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().msr != 0xABCDEF01ULL || cpu.state().pc != 0x44) SPX3_TEST_FAIL();

        // RFI is privileged: problem state must trap without restoring SRR0/SRR1.
        constexpr std::uint64_t problemState = 1ULL << (63U - 14U);
        cpu.state().pc = 0x80;
        cpu.state().msr = problemState | 0x55AAULL;
        cpu.state().srr0 = 0x120;
        cpu.state().srr1 = 0xCAFEBABEULL;
        if (!cpu.Write32(0x80, 0x4C000064U) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x700U ||
            cpu.state().srr0 != 0x80U ||
            cpu.state().srr1 != (problemState | 0x55AAULL) ||
            cpu.state().msr != 0U || cpu.state().pc != 0x700U)
            SPX3_TEST_FAIL();

        // Nonzero reserved operand fields do not encode a valid RFI.
        cpu.state().pc = 0x84;
        cpu.state().msr = 0x1234U;
        if (!cpu.Write32(0x84, 0x4C200064U) ||
            cpu.Step() != spx3::ppu::StepResult::InvalidInstruction ||
            cpu.state().msr != 0x1234U || cpu.state().pc != 0x88U)
            SPX3_TEST_FAIL();
    }

    // Performance configuration ranges and rejection of unsupported values.
    {
        spx3::performance::Settings settings;
        if (settings.fpsLimit != 0 || settings.clockPercent != 100 ||
            settings.cycleSkip != 0) SPX3_TEST_FAIL();
        if (!spx3::performance::SetFpsLimit(settings, 60) ||
            settings.fpsLimit != 60) SPX3_TEST_FAIL();
        if (spx3::performance::SetFpsLimit(settings, 59) ||
            settings.fpsLimit != 60) SPX3_TEST_FAIL();
        if (!spx3::performance::SetClockPercent(settings, 125) ||
            settings.clockPercent != 125) SPX3_TEST_FAIL();
        if (spx3::performance::SetClockPercent(settings, 200) ||
            settings.clockPercent != 125) SPX3_TEST_FAIL();
        if (!spx3::performance::SetCycleSkip(settings, 3) ||
            settings.cycleSkip != 3) SPX3_TEST_FAIL();
        if (spx3::performance::SetCycleSkip(settings, 4) ||
            settings.cycleSkip != 3) SPX3_TEST_FAIL();
    }

    // RSX FIFO packet decoding and bounded method-register state.
    {
        spx3::rsx::CommandProcessor rsx;
        // Incrementing packet: method 0x100, two 32-bit values.
        const std::vector<std::uint32_t> packet = {
            (2U << 18U) | 0x100U, 0x11223344U, 0x55667788U
        };
        if (rsx.Submit(packet) != spx3::rsx::CommandProcessor::Result::Complete) SPX3_TEST_FAIL();
        if (rsx.ReadMethod(0x100U) != 0x11223344U ||
            rsx.ReadMethod(0x104U) != 0x55667788U ||
            rsx.MethodWriteCount() != 2U) SPX3_TEST_FAIL();

        // Non-incrementing packet repeatedly writes the same method.
        const std::vector<std::uint32_t> repeated = {
            0x40000000U | (2U << 18U) | 0x200U, 0xAAU, 0xBBU
        };
        if (rsx.Submit(repeated) != spx3::rsx::CommandProcessor::Result::Complete ||
            rsx.ReadMethod(0x200U) != 0xBBU) SPX3_TEST_FAIL();

        if (rsx.Submit({(2U << 18U) | 0x300U, 0x1U}) !=
            spx3::rsx::CommandProcessor::Result::TruncatedPacket) SPX3_TEST_FAIL();
        // A truncated FIFO packet remains pending; reset before submitting an
        // unrelated packet so its words are not consumed as the old payload.
        rsx.Reset();
        if (rsx.Submit({(2U << 18U) | 0x1ffcU, 0x1U, 0x2U}) !=
            spx3::rsx::CommandProcessor::Result::RegisterOverflow) SPX3_TEST_FAIL();
        if (rsx.Submit({0U, 0x1U}) !=
            spx3::rsx::CommandProcessor::Result::InvalidMethod) SPX3_TEST_FAIL();
        rsx.Reset();
        if (rsx.ReadMethod(0x100U) != 0 || rsx.MethodWriteCount() != 0) SPX3_TEST_FAIL();
    }

    // The RSX frontend can submit mapped FIFO words without a temporary vector.
    {
        spx3::rsx::CommandPipeline pipeline;
        const std::uint32_t fifoWords[] = {
            (2U << 18U) | 0x180U, 0x12345678U, 0x9ABCDEF0U
        };
        if (pipeline.Submit(fifoWords, 3U) !=
            spx3::rsx::CommandProcessor::Result::Complete ||
            pipeline.ReadMethod(0x180U) != 0x12345678U ||
            pipeline.ReadMethod(0x184U) != 0x9ABCDEF0U ||
            pipeline.MethodWriteCount() != 2U) SPX3_TEST_FAIL();
    }

    // Sparse PS3 address-space tests.
    {
        spx3::memory::AddressSpace guest;
        std::uint32_t word=0xFFFFFFFFU;
        if(!guest.Read32(0x1000,word)||word!=0){std::fprintf(stderr,"AS1 read zero\\n");SPX3_TEST_FAIL();}
        if(!guest.Write32(0x1000,0x12345678U)||!guest.Read32(0x1000,word)||word!=0x12345678U){std::fprintf(stderr,"AS2 word=%x\\n",word);SPX3_TEST_FAIL();}
        const std::uint8_t payload[4]={0xAA,0xBB,0xCC,0xDD};std::uint8_t restored[4]={};
        if(!guest.Write(0x1FFE,payload,4)||!guest.Read(0x1FFE,restored,4)){std::fprintf(stderr,"AS3 cross page\\n");SPX3_TEST_FAIL();}
        for(unsigned i=0;i<4;++i)if(payload[i]!=restored[i]){std::fprintf(stderr,"AS4 byte %u\\n",i);SPX3_TEST_FAIL();}
        if(guest.Read32(0x10000000ULL,word)){std::fprintf(stderr,"AS5 unmapped\\n");SPX3_TEST_FAIL();}
        if(guest.CommittedPageCount()!=2||guest.CommittedBytes()!=2*spx3::memory::AddressSpace::kPageSize){std::fprintf(stderr,"AS6 pages=%zu bytes=%zu\\n",guest.CommittedPageCount(),guest.CommittedBytes());SPX3_TEST_FAIL();}
        spx3::memory::AddressSpace protectedSpace({{0x1000,0x1000,true,false}});
        const std::uint8_t byte=1;
        if(protectedSpace.Write(0x1000,&byte,1)||!protectedSpace.Read(0x1000,&restored[0],1)){std::fprintf(stderr,"AS7 permissions\\n");SPX3_TEST_FAIL();}
        spx3::memory::AddressSpace capped({{0x1000,0x10000,true,true}},4096);
        if(!capped.Write(0x1000,&byte,1))SPX3_TEST_FAIL();
        if(capped.Write(0x2000,&byte,1))SPX3_TEST_FAIL();
        if(capped.CommittedBytes()!=4096||capped.MaximumCommittedBytes()!=4096)SPX3_TEST_FAIL();
    }
    // PPU LMW/STMW transfer GPRs in big-endian word order.
    {
        spx3::ppu::Interpreter cpu(256);
        cpu.state().gpr[30] = 0x1122334455667788ULL;
        cpu.state().gpr[31] = 0xAABBCCDDEEFF0011ULL;
        const std::uint32_t stmw = (47U << 26U) | (30U << 21U) | 64U;
        if (!cpu.Write32(0, stmw) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.memory()[64] != 0x55 || cpu.memory()[67] != 0x88 ||
            cpu.memory()[68] != 0xEE || cpu.memory()[71] != 0x11) SPX3_TEST_FAIL();
        cpu.state().gpr[30] = 0;
        cpu.state().gpr[31] = 0;
        cpu.state().pc = 4;
        const std::uint32_t lmw = (46U << 26U) | (30U << 21U) | 64U;
        if (!cpu.Write32(4, lmw) || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        if (cpu.state().gpr[30] != 0x55667788U || cpu.state().gpr[31] != 0xEEFF0011U) SPX3_TEST_FAIL();
        cpu.state().pc = 8;
        const std::uint32_t badLmw = (46U << 26U) | (30U << 21U) | 254U;
        if (!cpu.Write32(8, badLmw) || cpu.Step() != spx3::ppu::StepResult::Exception) SPX3_TEST_FAIL();
        if (cpu.state().dar != 254U) SPX3_TEST_FAIL();
    }

    // STMW must not expose a partial register prefix when the sparse
    // address-space page budget cannot commit the complete transfer.
    {
        spx3::memory::AddressSpace guest(
            {{0x1000ULL, 0x3000ULL, true, true}},
            spx3::memory::AddressSpace::kPageSize);
        spx3::ppu::Interpreter cpu(guest);
        constexpr std::uint32_t sentinel = 0xDEADBEEFU;
        if (!guest.Write32(0x1FFCU, sentinel)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1000U;
        cpu.state().gpr[1] = 0x1000U;
        cpu.state().gpr[30] = 0x11223344U;
        cpu.state().gpr[31] = 0x55667788U;
        const std::uint32_t stmw = (47U << 26U) | (30U << 21U) |
                                   (1U << 16U) | 0x0FFCU;
        if (!guest.Write32(0x1000U, stmw) ||
            cpu.Step() != spx3::ppu::StepResult::Exception)
            SPX3_TEST_FAIL();
        std::uint32_t preserved = 0U;
        if (!guest.Read32(0x1FFCU, preserved) || preserved != sentinel ||
            cpu.state().exception_vector != 0x300U ||
            cpu.state().dar != 0x1FFCU ||
            cpu.state().dsisr != 0x42000000U ||
            cpu.state().srr0 != 0x1000U)
            SPX3_TEST_FAIL();
        if (guest.CommittedBytes() != spx3::memory::AddressSpace::kPageSize)
            SPX3_TEST_FAIL();
    }

    // Indexed update loads/stores must preserve RA on faults and only
    // publish the effective address after a successful memory operation.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        cpu.state().gpr[ra] = 0x1000U;
        cpu.state().gpr[rb] = 4U;
        cpu.state().gpr[rt] = 0xAABBCCDDU;

        // lwzux r3,r1,r2: a failed load must not change RT or update RA.
        const std::uint32_t lwzux = (31U << 26U) | (rt << 21U) |
                                    (ra << 16U) | (rb << 11U) | (55U << 1U);
        if (!cpu.Write32(0U, lwzux) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x300U ||
            cpu.state().dar != 0x1004U ||
            cpu.state().dsisr != 0x40000000U ||
            cpu.state().srr0 != 0U ||
            cpu.state().gpr[ra] != 0x1000U ||
            cpu.state().gpr[rt] != 0xAABBCCDDU)
            SPX3_TEST_FAIL();

        // stwux r3,r1,r2: failed write must preserve RA and report store DSI.
        cpu.state().pc = 4U;
        cpu.state().msr = 0U;
        const std::uint32_t stwux = (31U << 26U) | (rt << 21U) |
                                    (ra << 16U) | (rb << 11U) | (183U << 1U);
        if (!cpu.Write32(4U, stwux) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x300U ||
            cpu.state().dar != 0x1004U ||
            cpu.state().dsisr != 0x42000000U ||
            cpu.state().srr0 != 4U ||
            cpu.state().gpr[ra] != 0x1000U)
            SPX3_TEST_FAIL();
    }

    // Indexed byte/halfword operations: endian order, sign extension,
    // update-form base writes, and byte/halfword stores.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        const auto encode = [](unsigned target, unsigned base, unsigned index, unsigned xo) {
            return (31U << 26U) | (target << 21U) | (base << 16U) |
                   (index << 11U) | (xo << 1U);
        };
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rb] = 4U;
        if (!cpu.Write8(68U, 0xFEU) || !cpu.Write16(70U, 0xFF80U))
            SPX3_TEST_FAIL();

        const std::uint32_t lbzx = encode(rt, ra, rb, 87U);
        if (!cpu.Write32(0U, lbzx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFEU || cpu.state().gpr[ra] != 64U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 4U;
        const std::uint32_t lbzux = encode(rt, ra, rb, 119U);
        if (!cpu.Write32(4U, lbzux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFEU || cpu.state().gpr[ra] != 68U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 8U;
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rb] = 6U;
        const std::uint32_t lhzx = encode(rt, ra, rb, 279U);
        if (!cpu.Write32(8U, lhzx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFF80U || cpu.state().gpr[ra] != 64U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 12U;
        cpu.state().gpr[rb] = 6U;
        const std::uint32_t lhzux = encode(rt, ra, rb, 311U);
        if (!cpu.Write32(12U, lhzux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFF80U || cpu.state().gpr[ra] != 70U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 16U;
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rb] = 6U;
        const std::uint32_t lhax = encode(rt, ra, rb, 343U);
        if (!cpu.Write32(16U, lhax) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFFFFFFFFFFFFFF80ULL)
            SPX3_TEST_FAIL();

        cpu.state().pc = 20U;
        cpu.state().gpr[rb] = 6U;
        const std::uint32_t lhaux = encode(rt, ra, rb, 375U);
        if (!cpu.Write32(20U, lhaux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0xFFFFFFFFFFFFFF80ULL ||
            cpu.state().gpr[ra] != 70U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 24U;
        cpu.state().gpr[rb] = 4U;
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rt] = 0xA1B2C3D4U;
        const std::uint32_t stbx = encode(rt, ra, rb, 215U);
        if (!cpu.Write32(24U, stbx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed)
            SPX3_TEST_FAIL();
        std::uint8_t byte = 0U;
        if (!cpu.Read8(68U, byte) || byte != 0xD4U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 28U;
        cpu.state().gpr[ra] = 72U;
        const std::uint32_t stbux = encode(rt, ra, rb, 247U);
        if (!cpu.Write32(28U, stbux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[ra] != 76U ||
            !cpu.Read8(76U, byte) || byte != 0xD4U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 32U;
        cpu.state().gpr[ra] = 64U;
        const std::uint32_t sthx = encode(rt, ra, rb, 407U);
        if (!cpu.Write32(32U, sthx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed)
            SPX3_TEST_FAIL();
        std::uint16_t half = 0U;
        if (!cpu.Read16(68U, half) || half != 0xC3D4U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 36U;
        cpu.state().gpr[ra] = 80U;
        const std::uint32_t sthux = encode(rt, ra, rb, 439U);
        if (!cpu.Write32(36U, sthux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[ra] != 84U ||
            !cpu.Read16(84U, half) || half != 0xC3D4U)
            SPX3_TEST_FAIL();
    }

    // Indexed byte/halfword faults must preserve destination and update bases.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        const auto encode = [](unsigned target, unsigned base, unsigned index, unsigned xo) {
            return (31U << 26U) | (target << 21U) | (base << 16U) |
                   (index << 11U) | (xo << 1U);
        };
        cpu.state().gpr[ra] = 0x2000U;
        cpu.state().gpr[rb] = 4U;
        cpu.state().gpr[rt] = 0x12345678U;
        const unsigned loadXos[] = {87U, 119U, 279U, 311U, 343U, 375U};
        for (unsigned n = 0; n < sizeof(loadXos) / sizeof(loadXos[0]); ++n) {
            cpu.state().pc = n * 4U;
            cpu.state().msr = 0U;
            cpu.state().gpr[ra] = 0x2000U;
            cpu.state().gpr[rt] = 0x12345678U;
            const auto instruction = encode(rt, ra, rb, loadXos[n]);
            if (!cpu.Write32(cpu.state().pc, instruction) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                cpu.state().exception_vector != 0x300U ||
                cpu.state().dar != 0x2004U ||
                cpu.state().dsisr != 0x40000000U ||
                cpu.state().gpr[rt] != 0x12345678U ||
                cpu.state().gpr[ra] != 0x2000U)
                SPX3_TEST_FAIL();
        }

        const unsigned storeXos[] = {215U, 247U, 407U, 439U};
        for (unsigned n = 0; n < sizeof(storeXos) / sizeof(storeXos[0]); ++n) {
            cpu.state().pc = 32U + n * 4U;
            cpu.state().msr = 0U;
            cpu.state().gpr[ra] = 0x2000U;
            cpu.state().gpr[rt] = 0xAABBCCDDU;
            const auto instruction = encode(rt, ra, rb, storeXos[n]);
            if (!cpu.Write32(cpu.state().pc, instruction) ||
                cpu.Step() != spx3::ppu::StepResult::Exception ||
                cpu.state().exception_vector != 0x300U ||
                cpu.state().dar != 0x2004U ||
                cpu.state().dsisr != 0x42000000U ||
                cpu.state().gpr[ra] != 0x2000U ||
                cpu.state().gpr[rt] != 0xAABBCCDDU)
                SPX3_TEST_FAIL();
        }
    }

    // Byte-reversed indexed loads/stores preserve the guest big-endian memory
    // model while reversing the value at the instruction boundary.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        const auto encode = [](unsigned target, unsigned base, unsigned index, unsigned xo) {
            return (31U << 26U) | (target << 21U) | (base << 16U) |
                   (index << 11U) | (xo << 1U);
        };
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rb] = 4U;
        if (!cpu.Write32(68U, 0x11223344U) ||
            !cpu.Write16(72U, 0x5566U))
            SPX3_TEST_FAIL();

        const auto lwbrx = encode(rt, ra, rb, 534U);
        if (!cpu.Write32(0U, lwbrx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0x44332211U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 4U;
        cpu.state().gpr[rb] = 8U;
        const auto lhbrx = encode(rt, ra, rb, 790U);
        if (!cpu.Write32(4U, lhbrx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0x6655U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 8U;
        cpu.state().gpr[rb] = 12U;
        cpu.state().gpr[rt] = 0xA1B2C3D4U;
        const auto stwbrx = encode(rt, ra, rb, 662U);
        if (!cpu.Write32(8U, stwbrx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed)
            SPX3_TEST_FAIL();
        std::uint32_t word = 0U;
        if (!cpu.Read32(76U, word) || word != 0xD4C3B2A1U)
            SPX3_TEST_FAIL();

        cpu.state().pc = 12U;
        cpu.state().gpr[rb] = 16U;
        const auto sthbrx = encode(rt, ra, rb, 918U);
        if (!cpu.Write32(12U, sthbrx) ||
            cpu.Step() != spx3::ppu::StepResult::Executed)
            SPX3_TEST_FAIL();
        std::uint16_t half = 0U;
        if (!cpu.Read16(80U, half) || half != 0xD4C3U)
            SPX3_TEST_FAIL();
    }

    // Non-update indexed lwzx/stwx faults must report the effective
    // address without modifying the destination/source registers.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        cpu.state().gpr[ra] = 0x2000U;
        cpu.state().gpr[rb] = 8U;
        cpu.state().gpr[rt] = 0x13579BDFU;
        const std::uint32_t lwzx = (31U << 26U) | (rt << 21U) |
                                   (ra << 16U) | (rb << 11U) | (23U << 1U);
        if (!cpu.Write32(0U, lwzx) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().dar != 0x2008U ||
            cpu.state().dsisr != 0x40000000U ||
            cpu.state().gpr[rt] != 0x13579BDFU)
            SPX3_TEST_FAIL();

        cpu.state().pc = 4U;
        cpu.state().msr = 0U;
        const std::uint32_t stwx = (31U << 26U) | (rt << 21U) |
                                   (ra << 16U) | (rb << 11U) | (151U << 1U);
        if (!cpu.Write32(4U, stwx) ||
            cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().dar != 0x2008U ||
            cpu.state().dsisr != 0x42000000U ||
            cpu.state().gpr[ra] != 0x2000U ||
            cpu.state().gpr[rt] != 0x13579BDFU)
            SPX3_TEST_FAIL();
    }

    // Successful indexed update operations publish the effective address.
    {
        spx3::ppu::Interpreter cpu(256);
        constexpr unsigned ra = 1U, rb = 2U, rt = 3U;
        cpu.state().gpr[ra] = 64U;
        cpu.state().gpr[rb] = 4U;
        if (!cpu.Write32(68U, 0x12345678U)) SPX3_TEST_FAIL();
        const std::uint32_t lwzux = (31U << 26U) | (rt << 21U) |
                                    (ra << 16U) | (rb << 11U) | (55U << 1U);
        if (!cpu.Write32(0U, lwzux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[rt] != 0x12345678U ||
            cpu.state().gpr[ra] != 68U)
            SPX3_TEST_FAIL();
        cpu.state().pc = 4U;
        cpu.state().gpr[ra] = 80U;
        cpu.state().gpr[rb] = 4U;
        cpu.state().gpr[rt] = 0xCAFEBABEU;
        const std::uint32_t stwux = (31U << 26U) | (rt << 21U) |
                                    (ra << 16U) | (rb << 11U) | (183U << 1U);
        if (!cpu.Write32(4U, stwux) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[ra] != 84U)
            SPX3_TEST_FAIL();
        std::uint32_t stored = 0U;
        if (!cpu.Read32(84U, stored) || stored != 0xCAFEBABEU)
            SPX3_TEST_FAIL();
    }

    // PPU fetch/load/store uses the shared sparse PS3 address space.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        const std::uint32_t addiR3 = (14U << 26U) | (3U << 21U) | 0x1234U;
        const std::uint32_t stwR3 = (36U << 26U) | (3U << 21U) | 0x2000U;
        const std::uint32_t lwzR4 = (32U << 26U) | (4U << 21U) | 0x2000U;
        if (!guest.Write32(0x1000, addiR3) || !guest.Write32(0x1004, stwR3) ||
            !guest.Write32(0x1008, lwzR4)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1000;
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().gpr[3] != 0x1234U) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        std::uint32_t stored = 0;
        if (!guest.Read32(0x2000, stored) || stored != 0x1234U) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().gpr[4] != 0x1234U) SPX3_TEST_FAIL();
        if (!guest.Write32(0x2004, 0xA1B2C3D4U)) SPX3_TEST_FAIL();
        const std::uint32_t lbzR5 = (34U << 26U) | (5U << 21U) | 0x2004U;
        const std::uint32_t lhzR6 = (40U << 26U) | (6U << 21U) | 0x2006U;
        const std::uint32_t stbR5 = (38U << 26U) | (5U << 21U) | 0x2008U;
        const std::uint32_t sthR6 = (44U << 26U) | (6U << 21U) | 0x200AU;
        if (!guest.Write32(0x100C, lbzR5) || !guest.Write32(0x1010, lhzR6) ||
            !guest.Write32(0x1014, stbR5) || !guest.Write32(0x1018, sthR6)) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().gpr[5] != 0xA1U) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().gpr[6] != 0xC3D4U) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        std::uint8_t storedByte = 0; std::uint16_t storedHalf = 0;
        if (!guest.Read(0x2008, &storedByte, 1) || storedByte != 0xA1U ||
            !guest.Read(0x200A, &storedByte, 1) || storedByte != 0xC3U ||
            !guest.Read(0x200B, &storedByte, 1) || storedByte != 0xD4U) SPX3_TEST_FAIL();
        (void)storedHalf;
        cpu.state().pc = 0x10000000ULL;
        cpu.state().dar = 0xBEEFU;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x400U ||
            cpu.state().dar != 0xBEEFU ||
            cpu.state().srr0 != 0x10000000ULL) SPX3_TEST_FAIL();
    }

    // Shared-memory LHA/LHAU sign extension and update semantics.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        if (!guest.Write32(0x3000, 0x00008001U)) SPX3_TEST_FAIL();
        const std::uint32_t lha = (42U << 26U) | (6U << 21U) | 0x3002U;
        const std::uint32_t lhau = (43U << 26U) | (7U << 21U) | (8U << 16U) | 2U;
        if (!guest.Write32(0x1000, lha) || !guest.Write32(0x1004, lhau)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1000;
        cpu.state().gpr[8] = 0x3000;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[6] != 0xFFFFFFFFFFFF8001ULL) SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[7] != 0xFFFFFFFFFFFF8001ULL ||
            cpu.state().gpr[8] != 0x3002ULL) SPX3_TEST_FAIL();
        const std::uint32_t badLha = (42U << 26U) | (9U << 21U) | 0x3001U;
        if (!guest.Write32(0x1008, badLha)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1008;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x600U ||
            cpu.state().pc != 0x600U || cpu.state().srr0 != 0x1008U ||
            cpu.state().dar != 0x3001ULL) SPX3_TEST_FAIL();
    }


    // Misaligned halfword/word operations must take the alignment vector (0x600),
    // save the faulting PC in SRR0 and leave the target GPR or memory untouched.
    {
        spx3::ppu::Interpreter cpu(128);
        const std::uint32_t lhzMisaligned = (40U << 26U) | (6U << 21U) | 0x21U;
        const std::uint32_t stwMisaligned = (36U << 26U) | (7U << 21U) | 0x32U;
        cpu.state().gpr[6] = 0xAAAAAAAAAAAAAAAAULL;
        cpu.state().gpr[7] = 0x12345678U;
        if (!cpu.Write32(0U, lhzMisaligned) || !cpu.Write32(4U, stwMisaligned))
            SPX3_TEST_FAIL();
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x600U || cpu.state().pc != 0x600U ||
            cpu.state().srr0 != 0U || cpu.state().dar != 0x21U ||
            cpu.state().gpr[6] != 0xAAAAAAAAAAAAAAAAULL)
            SPX3_TEST_FAIL();
        cpu.state().pc = 4U;
        cpu.state().msr = 0U;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x600U || cpu.state().pc != 0x600U ||
            cpu.state().srr0 != 4U || cpu.state().dar != 0x32U)
            SPX3_TEST_FAIL();
    }


    // DSISR records the faulting instruction for alignment interrupts, while
    // unrelated exceptions must leave DAR/DSISR available to the handler.
    {
        spx3::ppu::Interpreter cpu(128);
        const std::uint32_t lhzMisaligned = (40U << 26U) | (6U << 21U) | 0x21U;
        if (!cpu.Write32(0U, lhzMisaligned)) SPX3_TEST_FAIL();
        cpu.state().gpr[6] = 0xCAFEBABEULL;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0x600U ||
            cpu.state().dar != 0x21U ||
            cpu.state().dsisr != (((lhzMisaligned & 0x78000000U) >> 17U) |
                                  ((lhzMisaligned & 0x03E00000U) >> 16U) |
                                  ((lhzMisaligned & 0x001F0000U) >> 16U)) ||
            cpu.state().gpr[6] != 0xCAFEBABEULL)
            SPX3_TEST_FAIL();

        constexpr std::uint64_t savedDar = 0x123456789ABCDEF0ULL;
        constexpr std::uint32_t savedDsisr = 0xA55A5AA5U;
        cpu.state().dar = savedDar;
        cpu.state().dsisr = savedDsisr;
        cpu.state().pc = 4U;
        if (!cpu.Write32(4U, 17U << 26U)) SPX3_TEST_FAIL(); // sc
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().exception_vector != 0xC00U ||
            cpu.state().dar != savedDar || cpu.state().dsisr != savedDsisr)
            SPX3_TEST_FAIL();
    }

    // LMW/STMW use the same sparse guest address space as scalar accesses.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        cpu.state().gpr[30] = 0x1122334455667788ULL;
        cpu.state().gpr[31] = 0xAABBCCDDEEFF0011ULL;
        const std::uint32_t stmw = (47U << 26U) | (30U << 21U) | 0x4000U;
        if (!guest.Write32(0x1000, stmw)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1000;
        if (cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        std::uint32_t word = 0;
        if (!guest.Read32(0x4000, word) || word != 0x55667788U ||
            !guest.Read32(0x4004, word) || word != 0xEEFF0011U) SPX3_TEST_FAIL();
        cpu.state().gpr[30] = 0;
        cpu.state().gpr[31] = 0;
        const std::uint32_t lmw = (46U << 26U) | (30U << 21U) | 0x4000U;
        if (!guest.Write32(0x1004, lmw)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1004;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[30] != 0x55667788U ||
            cpu.state().gpr[31] != 0xEEFF0011U) SPX3_TEST_FAIL();
    }

    // Scalar byte/halfword PPU transfers are routed through shared guest memory.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        if (!guest.Write32(0x5000, 0x80FF7E01U)) SPX3_TEST_FAIL();
        const std::uint32_t lbz = (34U << 26U) | (5U << 21U) | 0x5000U;
        const std::uint32_t lhz = (40U << 26U) | (6U << 21U) | 0x5000U;
        const std::uint32_t stb = (38U << 26U) | (5U << 21U) | 0x5004U;
        const std::uint32_t sth = (44U << 26U) | (6U << 21U) | 0x5006U;
        if (!guest.Write32(0x1100, lbz) || !guest.Write32(0x1104, lhz) ||
            !guest.Write32(0x1108, stb) || !guest.Write32(0x110C, sth)) SPX3_TEST_FAIL();
        cpu.state().pc = 0x1100;
        for (unsigned i = 0; i < 4; ++i)
            if (cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        std::uint8_t byte = 0;
        std::uint16_t half = 0;
        if (cpu.state().gpr[5] != 0x80U || cpu.state().gpr[6] != 0x80FFU ||
            !guest.Read(0x5004, &byte, 1) || byte != 0x80U ||
            !guest.Read16(0x5006, half) || half != 0x80FFU) SPX3_TEST_FAIL();
    }

    // Update-form byte and halfword operations update RA only after success.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        if (!guest.Write32(0x6000, 0x0000007FU)) SPX3_TEST_FAIL();
        const std::uint32_t lbzu = (35U << 26U) | (4U << 21U) | (5U << 16U) | 1U;
        const std::uint32_t stbu = (39U << 26U) | (6U << 21U) | (5U << 16U) | 1U;
        const std::uint32_t lhzu = (41U << 26U) | (7U << 21U) | (8U << 16U) | 2U;
        const std::uint32_t sthu = (45U << 26U) | (9U << 21U) | (8U << 16U) | 2U;
        if (!guest.Write32(0x1200, lbzu) || !guest.Write32(0x1204, stbu) ||
            !guest.Write32(0x1208, lhzu) || !guest.Write32(0x120C, sthu)) SPX3_TEST_FAIL();
        cpu.state().gpr[5] = 0x6000;
        cpu.state().gpr[6] = 0xAB;
        cpu.state().gpr[8] = 0x6002;
        cpu.state().gpr[9] = 0xBEEF;
        cpu.state().pc = 0x1200;
        for (unsigned i = 0; i < 4; ++i)
            if (cpu.Step() != spx3::ppu::StepResult::Executed) SPX3_TEST_FAIL();
        std::uint8_t byte = 0;
        std::uint16_t half = 0;
        if (cpu.state().gpr[4] != 0x00U || cpu.state().gpr[5] != 0x6002U ||
            cpu.state().gpr[8] != 0x6006U ||
            !guest.Read(0x6002, &byte, 1) || byte != 0xABU ||
            !guest.Read16(0x6006, half) || half != 0xBEEFU) SPX3_TEST_FAIL();
    }

    // Update-form loads/stores must preserve RA when the memory access faults.
    {
        spx3::memory::AddressSpace guest;
        spx3::ppu::Interpreter cpu(guest);
        const std::uint32_t lbzuFault = (35U << 26U) | (4U << 21U) | (5U << 16U) | 1U;
        const std::uint32_t sthuFault = (45U << 26U) | (9U << 21U) | (8U << 16U) | 1U;
        if (!guest.Write32(0x1300, lbzuFault) || !guest.Write32(0x1304, sthuFault))
            SPX3_TEST_FAIL();
        cpu.state().gpr[5] = 0x50000000;
        cpu.state().gpr[8] = 0x50000000;
        cpu.state().gpr[9] = 0x1234;
        cpu.state().pc = 0x1300;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().gpr[5] != 0x50000000 || cpu.state().dar != 0x50000001)
            SPX3_TEST_FAIL();
        cpu.state().pc = 0x1304;
        if (cpu.Step() != spx3::ppu::StepResult::Exception ||
            cpu.state().gpr[8] != 0x50000000 || cpu.state().dar != 0x50000001)
            SPX3_TEST_FAIL();
    }

    // PPC64 MD rotate-doubleword forms: rldicl, rldicr and rldimi.
    {
        spx3::ppu::Interpreter cpu(128);
        auto md = [](unsigned rs, unsigned ra, unsigned sh, unsigned mb,
                     unsigned xo, bool record = false) {
            return (30U << 26U) | (rs << 21U) | (ra << 16U) |
                   ((sh & 31U) << 11U) | ((mb & 31U) << 6U) |
                   ((xo & 7U) << 2U) | ((sh & 32U) >> 4U) |
                   (mb & 32U) | (record ? 1U : 0U);
        };
        cpu.state().gpr[3] = 0x8123456789ABCDEFULL;
        if (!cpu.Write32(0, md(3, 4, 8, 8, 0)) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[4] != 0x00456789ABCDEF81ULL) SPX3_TEST_FAIL();

        cpu.state().pc = 4;
        if (!cpu.Write32(4, md(3, 5, 8, 47, 1)) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[5] != 0x23456789ABCD0000ULL) SPX3_TEST_FAIL();

        cpu.state().gpr[6] = 0;
        cpu.state().pc = 8;
        if (!cpu.Write32(8, md(3, 6, 8, 8, 3)) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[6] != 0x00456789ABCDEF00ULL) SPX3_TEST_FAIL();
    }

    // PPC64 indexed signed-halfword loads sign-extend and update RA.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.memory()[0x40] = 0x80;
        cpu.memory()[0x41] = 0x01;
        cpu.memory()[0x42] = 0x80;
        cpu.memory()[0x43] = 0x01;
        cpu.state().gpr[8] = 0x40;
        const std::uint32_t lha = (31U << 26U) | (4U << 21U) |
                                  (8U << 16U) | (9U << 11U) | (343U << 1U);
        const std::uint32_t lhau = (31U << 26U) | (5U << 21U) |
                                   (8U << 16U) | (9U << 11U) | (375U << 1U);
        if (!cpu.Write32(0, lha) || !cpu.Write32(4, lhau) ||
            cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[4] != 0xFFFFFFFFFFFF8001ULL) SPX3_TEST_FAIL();
        cpu.state().gpr[9] = 2;
        cpu.state().pc = 4;
        if (cpu.Step() != spx3::ppu::StepResult::Executed ||
            cpu.state().gpr[5] != 0xFFFFFFFFFFFF8001ULL ||
            cpu.state().gpr[8] != 0x42ULL) SPX3_TEST_FAIL();
    }

    // SPU architectural state and bounded 256 KiB local store.
    {
        spx3::spu::State spu;
        if (spu.pc() != 0U || !spu.WriteLocalStore32(0x100, 0x12345678U))
            SPX3_TEST_FAIL();
        std::uint32_t word = 0;
        std::uint8_t raw[4]{};
        if (!spu.ReadLocalStore32(0x100, word) || word != 0x12345678U ||
            !spu.ReadLocalStore(0x100, raw, sizeof(raw)) ||
            raw[0] != 0x12U || raw[1] != 0x34U || raw[2] != 0x56U || raw[3] != 0x78U)
            SPX3_TEST_FAIL();
        if (spu.WriteLocalStore32(1, 0xFFFFFFFFU) ||
            spu.ReadLocalStore32(1, word) ||
            spu.WriteLocalStore(static_cast<std::uint32_t>(spx3::spu::kLocalStoreSize - 2),
                                raw, sizeof(raw)))
            SPX3_TEST_FAIL();
        spx3::spu::Register128 vectorIn{};
        vectorIn.bytes[0] = 0x10U;
        vectorIn.bytes[7] = 0x87U;
        vectorIn.bytes[15] = 0xFFU;
        spx3::spu::Register128 vectorOut{};
        if (!spu.WriteLocalStore128(0x200, vectorIn) ||
            !spu.ReadLocalStore128(0x200, vectorOut) ||
            vectorOut.bytes != vectorIn.bytes ||
            spu.ReadLocalStore128(static_cast<std::uint32_t>(spx3::spu::kLocalStoreSize - 8),
                                  vectorOut))
            SPX3_TEST_FAIL();
        spx3::spu::Register128 lhs{};
        spx3::spu::Register128 rhs{};
        lhs.bytes[0] = 0x00U; lhs.bytes[1] = 0x00U; lhs.bytes[2] = 0x00U; lhs.bytes[3] = 0x01U;
        rhs.bytes[0] = 0x00U; rhs.bytes[1] = 0x00U; rhs.bytes[2] = 0x00U; rhs.bytes[3] = 0x02U;
        lhs.bytes[12] = 0xFFU; lhs.bytes[13] = 0xFFU; lhs.bytes[14] = 0xFFU; lhs.bytes[15] = 0xFFU;
        rhs.bytes[12] = 0x00U; rhs.bytes[13] = 0x00U; rhs.bytes[14] = 0x00U; rhs.bytes[15] = 0x01U;
        spu.set_reg(1, lhs);
        spu.set_reg(2, rhs);
        spu.ExecuteAddWord(3, 1, 2);
        if (spu.reg(3).bytes[3] != 0x03U || spu.reg(3).bytes[15] != 0x00U)
            SPX3_TEST_FAIL();
        spu.ExecuteAnd(4, 1, 2);
        if (spu.reg(4).bytes[0] != 0x00U || spu.reg(4).bytes[3] != 0x00U)
            SPX3_TEST_FAIL();
        spu.ExecuteSubWord(5, 1, 2);
        if (spu.reg(5).bytes[3] != 0xFFU || spu.reg(5).bytes[15] != 0xFEU)
            SPX3_TEST_FAIL();
        spu.ExecuteOr(6, 1, 2);
        if (spu.reg(6).bytes[3] != 0x03U)
            SPX3_TEST_FAIL();
        spu.ExecuteXor(7, 1, 2);
        if (spu.reg(7).bytes[3] != 0x03U)
            SPX3_TEST_FAIL();
        // SPU word-lane comparisons: equality and signed greater-than.
        spx3::spu::Register128 cmpA{};
        spx3::spu::Register128 cmpB{};
        const std::uint32_t cmpWordsA[4] = {5U, 0xFFFFFFFFU, 7U, 0x7FFFFFFFU};
        const std::uint32_t cmpWordsB[4] = {5U, 1U, 8U, 0x80000000U};
        for (std::size_t lane = 0; lane < 4; ++lane) {
            const std::size_t off = lane * 4;
            for (unsigned byte = 0; byte < 4; ++byte) {
                cmpA.bytes[off + byte] = static_cast<std::uint8_t>(cmpWordsA[lane] >> (24U - byte * 8U));
                cmpB.bytes[off + byte] = static_cast<std::uint8_t>(cmpWordsB[lane] >> (24U - byte * 8U));
            }
        }
        spu.set_reg(10, cmpA);
        spu.set_reg(11, cmpB);
        spu.ExecuteCompareEqualWord(12, 10, 11);
        if (spu.reg(12).bytes[0] != 0xFFU || spu.reg(12).bytes[1] != 0xFFU ||
            spu.reg(12).bytes[2] != 0xFFU || spu.reg(12).bytes[3] != 0xFFU ||
            spu.reg(12).bytes[4] != 0U || spu.reg(12).bytes[8] != 0U)
            SPX3_TEST_FAIL();
        spu.ExecuteCompareGreaterSignedWord(13, 10, 11);
        if (spu.reg(13).bytes[0] != 0U || spu.reg(13).bytes[4] != 0U ||
            spu.reg(13).bytes[8] != 0U || spu.reg(13).bytes[12] != 0xFFU)
            SPX3_TEST_FAIL();
        spx3::spu::Register128 reg{};
        reg.bytes[0] = 0xA5U;
        reg.bytes[15] = 0x5AU;
        spu.set_reg(7, reg);
        if (spu.reg(7).bytes[0] != 0xA5U || spu.reg(7).bytes[15] != 0x5AU)
            SPX3_TEST_FAIL();
        spu.set_pc(0x1237U);
        if (spu.pc() != 0x1234U) SPX3_TEST_FAIL();
    }

    // SPU host-fed channels are bounded per channel and across all queues.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter spu(state);
        for (std::size_t i = 0; i < spx3::spu::Interpreter::kMaxQueuedWordsPerChannel; ++i) {
            if (!spu.TryPushChannel(3U, static_cast<std::uint32_t>(i)))
                SPX3_TEST_FAIL();
        }
        if (spu.TryPushChannel(3U, 0xFFFFFFFFU) ||
            spu.PendingChannelValues(3U) != spx3::spu::Interpreter::kMaxQueuedWordsPerChannel)
            SPX3_TEST_FAIL();
        for (std::uint32_t channel = 4U; channel < 7U; ++channel) {
            for (std::size_t i = 0; i < 1024U; ++i) {
                if (!spu.TryPushChannel(channel, static_cast<std::uint32_t>(i)))
                    SPX3_TEST_FAIL();
            }
        }
        if (spu.TryPushChannel(7U, 1U)) SPX3_TEST_FAIL();
    }

    // SPU channel FIFO wraps correctly after RDCH consumes and refills the ring.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state);
        constexpr std::uint32_t channel = 3U;
        constexpr std::uint32_t target = 1U;
        constexpr std::uint32_t rdch = (0x00DU << 21U) | (channel << 7U) | target;
        constexpr std::size_t firstBatch = 1024U;
        constexpr std::size_t consumed = 700U;
        constexpr std::size_t refill = 700U;
        for (std::size_t i = 0; i < firstBatch + refill; ++i) {
            if (!state.WriteLocalStore32(static_cast<std::uint32_t>(i * 4U), rdch))
                SPX3_TEST_FAIL();
        }
        for (std::size_t i = 0; i < firstBatch; ++i) {
            if (!cpu.TryPushChannel(channel, static_cast<std::uint32_t>(i)))
                SPX3_TEST_FAIL();
        }
        for (std::size_t i = 0; i < consumed; ++i) {
            if (cpu.Step() != spx3::spu::StepResult::Executed)
                SPX3_TEST_FAIL();
        }
        for (std::size_t i = 0; i < refill; ++i) {
            if (!cpu.TryPushChannel(channel, 10000U + static_cast<std::uint32_t>(i)))
                SPX3_TEST_FAIL();
        }
        if (cpu.PendingChannelValues(channel) != firstBatch)
            SPX3_TEST_FAIL();
        auto lane0 = [&state, target]() {
            const auto& value = state.reg(target);
            return (static_cast<std::uint32_t>(value.bytes[0]) << 24U) |
                   (static_cast<std::uint32_t>(value.bytes[1]) << 16U) |
                   (static_cast<std::uint32_t>(value.bytes[2]) << 8U) |
                   static_cast<std::uint32_t>(value.bytes[3]);
        };
        for (std::size_t i = consumed; i < firstBatch; ++i) {
            if (cpu.Step() != spx3::spu::StepResult::Executed ||
                lane0() != static_cast<std::uint32_t>(i))
                SPX3_TEST_FAIL();
        }
        for (std::size_t i = 0; i < refill; ++i) {
            if (cpu.Step() != spx3::spu::StepResult::Executed ||
                lane0() != 10000U + static_cast<std::uint32_t>(i))
                SPX3_TEST_FAIL();
        }
        if (cpu.PendingChannelValues(channel) != 0U)
            SPX3_TEST_FAIL();
    }

    // RDCH stalls without advancing PC, then resumes when the host supplies data.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state);
        constexpr std::uint32_t channel = 5U;
        constexpr std::uint32_t target = 7U;
        constexpr std::uint32_t rdch = (0x00DU << 21U) | (channel << 7U) | target;
        if (!state.WriteLocalStore32(0U, rdch) ||
            !state.WriteLocalStore32(4U, 0U))
            SPX3_TEST_FAIL();

        const auto blocked = cpu.Run(1U);
        if (blocked.reason != spx3::spu::RunStop::ChannelBlocked ||
            blocked.instructions != 0U || blocked.pc != 0U || state.pc() != 0U)
            SPX3_TEST_FAIL();

        if (!cpu.TryPushChannel(channel, 0xA1B2C3D4U))
            SPX3_TEST_FAIL();
        const auto resumed = cpu.Run(2U);
        const auto& value = state.reg(target);
        const std::uint32_t lane0 =
            (static_cast<std::uint32_t>(value.bytes[0]) << 24U) |
            (static_cast<std::uint32_t>(value.bytes[1]) << 16U) |
            (static_cast<std::uint32_t>(value.bytes[2]) << 8U) |
            static_cast<std::uint32_t>(value.bytes[3]);
        if (resumed.reason != spx3::spu::RunStop::Stopped ||
            resumed.instructions != 2U || resumed.pc != 4U ||
            lane0 != 0xA1B2C3D4U ||
            cpu.PendingChannelValues(channel) != 0U)
            SPX3_TEST_FAIL();
    }

    // RCHCNT reports the inbound FIFO depth and RDCH decrements it.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state);
        constexpr std::uint32_t channel = 6U;
        constexpr std::uint32_t countReg = 8U;
        constexpr std::uint32_t dataReg = 9U;
        constexpr std::uint32_t rchcnt = (0x00FU << 21U) | (channel << 7U) | countReg;
        constexpr std::uint32_t rdch = (0x00DU << 21U) | (channel << 7U) | dataReg;
        if (!state.WriteLocalStore32(0U, rchcnt) ||
            !state.WriteLocalStore32(4U, rdch) ||
            !state.WriteLocalStore32(8U, rchcnt) ||
            !state.WriteLocalStore32(12U, 0U))
            SPX3_TEST_FAIL();
        if (!cpu.TryPushChannel(channel, 0x11223344U) ||
            !cpu.TryPushChannel(channel, 0x55667788U))
            SPX3_TEST_FAIL();

        const auto result = cpu.Run(4U);
        const auto readLane0 = [&state](unsigned reg) {
            const auto& value = state.reg(reg);
            return (static_cast<std::uint32_t>(value.bytes[0]) << 24U) |
                   (static_cast<std::uint32_t>(value.bytes[1]) << 16U) |
                   (static_cast<std::uint32_t>(value.bytes[2]) << 8U) |
                   static_cast<std::uint32_t>(value.bytes[3]);
        };
        if (result.reason != spx3::spu::RunStop::Stopped ||
            result.instructions != 4U || result.pc != 12U ||
            readLane0(countReg) != 1U ||
            readLane0(dataReg) != 0x11223344U ||
            cpu.PendingChannelValues(channel) != 1U)
            SPX3_TEST_FAIL();
    }

    // MFC tag-status RCHCNT counts completed tags and RDCH returns their bit mask.
    {
        spx3::memory::AddressSpace guest;
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state, &guest);
        constexpr std::uint32_t tag = 3U;
        constexpr std::uint32_t tagMask = 1U << tag;
        constexpr std::uint32_t countReg = 12U;
        constexpr std::uint32_t statusReg = 13U;
        constexpr std::uint32_t channel = spx3::spu::Interpreter::kMfcTagStatus;
        constexpr std::uint32_t rchcnt = (0x00FU << 21U) | (channel << 7U) | countReg;
        constexpr std::uint32_t rdch = (0x00DU << 21U) | (channel << 7U) | statusReg;
        const bool configured =
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagId, tag) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagMask, tagMask) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagUpdate,
                             spx3::spu::Interpreter::kMfcTagUpdateAny) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcLsa, 0U) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcEal, 0x30000000U) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcSize, 16U) &&
            cpu.WriteChannel(spx3::spu::Interpreter::kMfcCommand,
                             spx3::spu::Interpreter::kMfcGet);
        const auto processed = configured ? cpu.ProcessDma(1U) : 0U;
        const bool instructionsWritten = state.WriteLocalStore32(0U, rchcnt) &&
            state.WriteLocalStore32(4U, rdch) && state.WriteLocalStore32(8U, 0U);
        if (!configured || processed != 1U || cpu.FailedDmaTags() != tagMask ||
            !instructionsWritten) {
            std::fprintf(stderr, "MFC setup configured=%u processed=%u failed=%08X pending=%zu instructions=%u\\n",
                         configured ? 1U : 0U, processed, cpu.FailedDmaTags(),
                         cpu.PendingDmaCommands(), instructionsWritten ? 1U : 0U);
            SPX3_TEST_FAIL();
        }
        const auto result = cpu.Run(3U);
        const auto readLane0 = [&state](unsigned reg) {
            const auto& value = state.reg(reg);
            return (static_cast<std::uint32_t>(value.bytes[0]) << 24U) |
                   (static_cast<std::uint32_t>(value.bytes[1]) << 16U) |
                   (static_cast<std::uint32_t>(value.bytes[2]) << 8U) |
                   static_cast<std::uint32_t>(value.bytes[3]);
        };
        if (result.reason != spx3::spu::RunStop::Stopped ||
            result.instructions != 3U || readLane0(countReg) != 1U ||
            readLane0(statusReg) != tagMask ||
            (cpu.CompletedDmaTags() & tagMask) != 0U)
            SPX3_TEST_FAIL();
    }

    // MFC TAG_UPDATE_ALL exposes status only after every selected tag completes.
    {
        spx3::memory::AddressSpace guest;
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state, &guest);
        constexpr std::uint32_t firstTag = 3U;
        constexpr std::uint32_t secondTag = 5U;
        constexpr std::uint32_t tagMask = (1U << firstTag) | (1U << secondTag);
        constexpr std::uint32_t countReg = 14U;
        constexpr std::uint32_t statusReg = 15U;
        constexpr std::uint32_t channel = spx3::spu::Interpreter::kMfcTagStatus;
        constexpr std::uint32_t rchcnt = (0x00FU << 21U) | (channel << 7U) | countReg;
        constexpr std::uint32_t rdch = (0x00DU << 21U) | (channel << 7U) | statusReg;
        const auto readLane0 = [&state](unsigned reg) {
            const auto& value = state.reg(reg);
            return (static_cast<std::uint32_t>(value.bytes[0]) << 24U) |
                   (static_cast<std::uint32_t>(value.bytes[1]) << 16U) |
                   (static_cast<std::uint32_t>(value.bytes[2]) << 8U) |
                   static_cast<std::uint32_t>(value.bytes[3]);
        };
        if (!cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagMask, tagMask) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagUpdate,
                              spx3::spu::Interpreter::kMfcTagUpdateAll) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagId, firstTag) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcLsa, 0U) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcEal, 0x30000000U) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcSize, 16U) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcCommand,
                              spx3::spu::Interpreter::kMfcGet) ||
            cpu.ProcessDma(1U) != 1U ||
            !state.WriteLocalStore32(0U, rchcnt) ||
            !state.WriteLocalStore32(4U, rdch) ||
            !state.WriteLocalStore32(8U, 0U))
            SPX3_TEST_FAIL();

        if (cpu.Step() != spx3::spu::StepResult::Executed ||
            readLane0(countReg) != 1U ||
            cpu.Step() != spx3::spu::StepResult::ChannelBlocked ||
            state.pc() != 4U)
            SPX3_TEST_FAIL();

        if (!cpu.WriteChannel(spx3::spu::Interpreter::kMfcTagId, secondTag) ||
            !cpu.WriteChannel(spx3::spu::Interpreter::kMfcCommand,
                              spx3::spu::Interpreter::kMfcGet) ||
            cpu.ProcessDma(1U) != 1U ||
            cpu.Step() != spx3::spu::StepResult::Executed ||
            state.pc() != 8U || readLane0(statusReg) != tagMask)
            SPX3_TEST_FAIL();

        if (cpu.Step() != spx3::spu::StepResult::Stopped ||
            cpu.CompletedDmaTags() != 0U)
            SPX3_TEST_FAIL();
    }

    // Runtime parks an SPU on an empty channel and resumes it after host input.
    {
        spx3::memory::AddressSpace guest;
        spx3::spu::Runtime runtime(guest);
        const auto id = runtime.CreateUnit("spu-channel-resume");
        constexpr std::uint32_t channel = 4U;
        constexpr std::uint32_t target = 10U;
        const std::uint32_t program[] = {
            (0x00DU << 21U) | (channel << 7U) | target,
            0x0000002AU
        };
        std::uint8_t bytes[8]{};
        for (unsigned i = 0; i < 2U; ++i) {
            bytes[i * 4U + 0U] = static_cast<std::uint8_t>(program[i] >> 24U);
            bytes[i * 4U + 1U] = static_cast<std::uint8_t>(program[i] >> 16U);
            bytes[i * 4U + 2U] = static_cast<std::uint8_t>(program[i] >> 8U);
            bytes[i * 4U + 3U] = static_cast<std::uint8_t>(program[i]);
        }
        if (id == 0U || !runtime.LoadProgram(id, 0U, bytes, sizeof(bytes), 0U))
            SPX3_TEST_FAIL();
        const auto blocked = runtime.Run(8U, 8U);
        const auto* blockedInfo = runtime.GetUnitInfo(id);
        if (blocked.instructions != 0U || blocked.unitsScheduled != 1U ||
            !blockedInfo || !blockedInfo->channelBlocked || blockedInfo->stopped)
            SPX3_TEST_FAIL();
        if (!runtime.PushInboundChannel(id, channel, 0xCAFEBABEU))
            SPX3_TEST_FAIL();
        const auto resumed = runtime.Run(8U, 8U);
        const auto* resumedInfo = runtime.GetUnitInfo(id);
        if (resumed.instructions != 2U || resumed.stoppedUnits != 1U ||
            !resumedInfo || resumedInfo->channelBlocked || !resumedInfo->stopped ||
            resumedInfo->stopCode != 0x2AU)
            SPX3_TEST_FAIL();
    }

    // Runtime rotates the first scheduled SPU between scheduler passes.
    {
        spx3::memory::AddressSpace guest;
        spx3::spu::Runtime runtime(guest);
        const auto first = runtime.CreateUnit("spu-fairness-a");
        const auto second = runtime.CreateUnit("spu-fairness-b");
        const std::uint32_t program[] = { 0x00200000U, 0x00000011U };
        std::uint8_t bytes[8]{};
        for (unsigned i = 0; i < 2U; ++i) {
            bytes[i * 4U + 0U] = static_cast<std::uint8_t>(program[i] >> 24U);
            bytes[i * 4U + 1U] = static_cast<std::uint8_t>(program[i] >> 16U);
            bytes[i * 4U + 2U] = static_cast<std::uint8_t>(program[i] >> 8U);
            bytes[i * 4U + 3U] = static_cast<std::uint8_t>(program[i]);
        }
        if (first == 0U || second == 0U ||
            !runtime.LoadProgram(first, 0U, bytes, sizeof(bytes), 0U) ||
            !runtime.LoadProgram(second, 0U, bytes, sizeof(bytes), 0U))
            SPX3_TEST_FAIL();
        const auto passA = runtime.Run(1U, 1U);
        const auto* firstAfterA = runtime.GetUnitInfo(first);
        const auto* secondAfterA = runtime.GetUnitInfo(second);
        if (passA.instructions != 1U || passA.unitsScheduled != 1U ||
            !firstAfterA || !secondAfterA ||
            firstAfterA->instructions != 1U || secondAfterA->instructions != 0U)
            SPX3_TEST_FAIL();
        const auto passB = runtime.Run(1U, 1U);
        const auto* firstAfterB = runtime.GetUnitInfo(first);
        const auto* secondAfterB = runtime.GetUnitInfo(second);
        if (passB.instructions != 1U || passB.unitsScheduled != 1U ||
            !firstAfterB || !secondAfterB ||
            firstAfterB->instructions != 1U || secondAfterB->instructions != 1U)
            SPX3_TEST_FAIL();
    }

    // Runtime SPU creation is capped at the six hardware execution units.
    {
        spx3::memory::AddressSpace guest;
        spx3::spu::Runtime runtime(guest);
        std::uint32_t ids[spx3::spu::kMaxRuntimeUnits]{};
        for (std::size_t i = 0; i < spx3::spu::kMaxRuntimeUnits; ++i) {
            ids[i] = runtime.CreateUnit("spu-test");
            if (ids[i] == 0U) SPX3_TEST_FAIL();
        }
        if (runtime.UnitCount() != spx3::spu::kMaxRuntimeUnits ||
            runtime.CreateUnit("overflow") != 0U)
            SPX3_TEST_FAIL();
        if (!runtime.DestroyUnit(ids[0]) || runtime.CreateUnit("replacement") == 0U ||
            runtime.UnitCount() != spx3::spu::kMaxRuntimeUnits)
            SPX3_TEST_FAIL();
    }

    // Snapshot/restore preserves pre-existing guest bytes across a failed
    // loader transaction, including when ranges share a committed page.
    {
        spx3::memory::AddressSpace guest;
        const std::uint8_t original[] = {0x12U, 0x34U, 0x56U, 0x78U};
        const std::uint8_t replacement[] = {0xAAU, 0xBBU, 0xCCU, 0xDDU};
        if (!guest.Write(0x1FFEU, original, sizeof(original))) SPX3_TEST_FAIL();
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges = {
            {0x1FFEU, 4U}, {0x1000U, 0x1000U}, {0x1FFEU, 4U}
        };
        std::vector<spx3::memory::AddressSpace::PageSnapshot> snapshots;
        if (!guest.SnapshotCommittedPages(ranges, snapshots) ||
            snapshots.size() != 1U) SPX3_TEST_FAIL();
        if (!guest.Write(0x1FFEU, replacement, sizeof(replacement))) SPX3_TEST_FAIL();
        guest.RestorePageSnapshots(snapshots);
        std::uint8_t observed[sizeof(original)]{};
        if (!guest.Read(0x1FFEU, observed, sizeof(observed)) ||
            !std::equal(std::begin(observed), std::end(observed), std::begin(original)) ||
            guest.CommittedPageCount() != 1U) SPX3_TEST_FAIL();
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> invalidRange = {
            {0x1000U, UINT64_MAX}
        };
        std::vector<spx3::memory::AddressSpace::PageSnapshot> rejectedSnapshots;
        if (guest.SnapshotCommittedPages(invalidRange, rejectedSnapshots) ||
            !rejectedSnapshots.empty()) SPX3_TEST_FAIL();
    }

    // SPU DMA fixed ring preserves FIFO capacity and wraps without heap allocation.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state);
        std::array<spx3::spu::Interpreter::DmaListElement,
                   spx3::spu::Interpreter::kMaxPendingDmaCommands> commands{};
        for (std::size_t i = 0; i < commands.size(); ++i) {
            commands[i] = {static_cast<std::uint32_t>(i * 16U),
                           static_cast<std::uint64_t>(i * 16U), 16U,
                           spx3::spu::Interpreter::kMfcGet};
        }
        if (!cpu.EnqueueDmaList(commands.data(), commands.size()) ||
            cpu.PendingDmaCommands() != commands.size()) SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(true);
        const spx3::spu::Interpreter::DmaListElement extra{0U, 0U, 16U,
            spx3::spu::Interpreter::kMfcGet};
        if (cpu.EnqueueDmaList(&extra, 1U)) SPX3_TEST_FAIL();
        if (cpu.ProcessDma(8U) != 8U || cpu.PendingDmaCommands() != 8U)
            SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(false);
        if (!cpu.EnqueueDmaList(commands.data(), 8U) ||
            cpu.PendingDmaCommands() != 16U) SPX3_TEST_FAIL();
        if (cpu.ProcessDma(16U) != 16U || cpu.PendingDmaCommands() != 0U ||
            (cpu.CompletedDmaTags() & 1U) == 0U ||
            (cpu.FailedDmaTags() & 1U) == 0U) SPX3_TEST_FAIL();
    }

    // SPU DMA backlog is reduced under host memory pressure and restored afterwards.
    {
        spx3::spu::State state;
        spx3::spu::Interpreter cpu(state);
        if (cpu.DmaQueueLimit() != spx3::spu::Interpreter::kMaxPendingDmaCommands)
            SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(true);
        if (!cpu.IsMemoryPressureActive() ||
            cpu.DmaQueueLimit() != spx3::spu::Interpreter::kPressurePendingDmaCommands)
            SPX3_TEST_FAIL();
        cpu.ApplyMemoryPressure(false);
        if (cpu.IsMemoryPressureActive() ||
            cpu.DmaQueueLimit() != spx3::spu::Interpreter::kMaxPendingDmaCommands)
            SPX3_TEST_FAIL();

        spx3::memory::AddressSpace guest;
        spx3::spu::Runtime runtime(guest);
        runtime.ApplyMemoryPressure(true);
        const auto id = runtime.CreateUnit("pressure-inherited");
        if (id == 0U || !runtime.IsMemoryPressureActive()) SPX3_TEST_FAIL();
        runtime.ApplyMemoryPressure(false);
        if (runtime.IsMemoryPressureActive()) SPX3_TEST_FAIL();
    }

    // The LV2 runtime forwards host pressure to its shared guest address space.
    {
        spx3::memory::AddressSpace guest;
        spx3::kernel::SyscallDispatcher services;
        spx3::kernel::ProcessIdentity process{};
        spx3::lv2::Runtime runtime(guest, services, process);
        runtime.ApplyMemoryPressure(true);
        if (!runtime.IsMemoryPressureActive() || !guest.IsMemoryPressureActive())
            SPX3_TEST_FAIL();
        runtime.ApplyMemoryPressure(false);
        if (runtime.IsMemoryPressureActive() || guest.IsMemoryPressureActive())
            SPX3_TEST_FAIL();
    }

    // End-to-end PPU -> LV2 syscall boundary: a guest entry executes SC,
    // dispatches sys_ppu_thread_exit, and is observed as an exited process.
    {
        spx3::memory::AddressSpace guest;
        std::uint32_t stackBase = 0;
        constexpr std::uint64_t stackSize = 1024U * 1024U;
        if (!guest.Allocate(stackSize, 0x10000U, stackBase)) SPX3_TEST_FAIL();
        constexpr std::uint64_t entry = 0x1000U;
        if (!guest.Write32(entry, 0x44000002U)) SPX3_TEST_FAIL(); // sc
        spx3::kernel::SyscallDispatcher services;
        spx3::kernel::ProcessIdentity process{};
        spx3::lv2::Runtime runtime(guest, services, process);
        spx3::ppu::State initial{};
        initial.pc = entry;
        initial.gpr[1] = static_cast<std::uint64_t>(stackBase) + stackSize - 16U;
        initial.gpr[3] = 0x12345678U;
        initial.gpr[11] = 41U; // sys_ppu_thread_exit
        if (!runtime.StartProcess(initial, stackBase, stackSize, "boot-smoke"))
            SPX3_TEST_FAIL();
        const auto run = runtime.Run(16U, 16U);
        const auto* mainThread = runtime.FindThread(1U);
        if (!run.processExited || run.faultedThreads != 0U ||
            run.instructions != 1U || !mainThread ||
            mainThread->status != spx3::lv2::ThreadStatus::Exited ||
            mainThread->returnValue != 0x12345678U)
            SPX3_TEST_FAIL();
        runtime.StopProcess();
        if (!guest.Free(stackBase)) SPX3_TEST_FAIL();
    }


    // End-to-end plain PPC64 ELF path: file -> PT_LOAD mapping -> PPU entry ->
    // LV2 thread-exit syscall. This validates the loader/runtime seam, not retail SELF.
    {
        namespace fs = std::filesystem;
        std::vector<std::uint8_t> elf(0x2000U + 4U, 0U);
        const auto put16be = [&elf](std::size_t p, std::uint16_t v) {
            elf[p] = static_cast<std::uint8_t>(v >> 8U);
            elf[p + 1U] = static_cast<std::uint8_t>(v);
        };
        const auto put32be = [&elf](std::size_t p, std::uint32_t v) {
            for (unsigned i = 0; i < 4U; ++i)
                elf[p + i] = static_cast<std::uint8_t>(v >> ((3U - i) * 8U));
        };
        const auto put64be = [&elf](std::size_t p, std::uint64_t v) {
            for (unsigned i = 0; i < 8U; ++i)
                elf[p + i] = static_cast<std::uint8_t>(v >> ((7U - i) * 8U));
        };
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2U; elf[5] = 2U; elf[6] = 1U;
        put16be(16U, 2U); put16be(18U, 21U); put32be(20U, 1U);
        put64be(24U, 0x1000U); put64be(32U, 64U);
        put16be(52U, 64U); put16be(54U, 56U); put16be(56U, 2U);
        // Executable text segment.
        put32be(64U, 1U); put32be(68U, 5U);
        put64be(72U, 0x1000U); put64be(80U, 0x1000U);
        put64be(96U, 12U); put64be(104U, 20U); put64be(112U, 0x1000U);
        // Separate writable data segment with a four-byte BSS tail.
        put32be(120U, 1U); put32be(124U, 6U);
        put64be(128U, 0x2000U); put64be(136U, 0x2000U);
        put64be(144U, 0x2000U); put64be(152U, 4U);
        put64be(160U, 8U); put64be(168U, 0x1000U);
        // addi r3,r0,0x1234 ; addi r11,r0,41 ; sc
        put32be(0x1000U, (14U << 26U) | (3U << 21U) | 0x1234U);
        put32be(0x1004U, (14U << 26U) | (11U << 21U) | 41U);
        put32be(0x1008U, 0x44000002U);
        elf[0x2000U]=0xDEU; elf[0x2001U]=0xADU;
        elf[0x2002U]=0xBEU; elf[0x2003U]=0xEFU;

        const fs::path gameRoot = fs::temp_directory_path() / "spx3-ppu-elf-game-folder-smoke";
        const fs::path gameDir = gameRoot / "PS3_GAME";
        const fs::path usrdir = gameDir / "USRDIR";
        std::error_code removeError;
        fs::remove_all(gameRoot, removeError);
        fs::create_directories(usrdir);
        {
            std::ofstream output(usrdir / "EBOOT.ELF", std::ios::binary | std::ios::trunc);
            if (!output || !output.write(reinterpret_cast<const char*>(elf.data()),
                                          static_cast<std::streamsize>(elf.size())))
                SPX3_TEST_FAIL();
        }
        const auto sfo = MakeFixture();
        {
            std::ofstream output(gameDir / "PARAM.SFO", std::ios::binary | std::ios::trunc);
            if (!output || !output.write(reinterpret_cast<const char*>(sfo.data()),
                                          static_cast<std::streamsize>(sfo.size())))
                SPX3_TEST_FAIL();
        }
        spx3::memory::AddressSpace guest;
        spx3::ppu::State initial{};
        const auto loaded = spx3::loader::LoadPs3GameExecutable(gameRoot, guest, initial);
        if (loaded.status != spx3::loader::GameLoadStatus::ReadyForPpu ||
            loaded.executable != usrdir / "EBOOT.ELF" ||
            loaded.metadata.title != "Sample PS3 Game" ||
            loaded.metadata.title_id != "BLUS12345" ||
            loaded.entry != 0x1000U || loaded.loadedBytes != 28U ||
            initial.pc != 0x1000U || initial.gpr[1] == 0U ||
            !guest.IsMapped(0x1000U, 20U, spx3::memory::Access::Read))
            SPX3_TEST_FAIL();
        // PT_LOAD p_memsz exceeds p_filesz: the loader must explicitly zero BSS.
        std::array<std::uint8_t, 8U> bss{};
        bss.fill(0xFFU);
        if (!guest.Read(0x100CU, bss.data(), bss.size()) ||
            !std::all_of(bss.begin(), bss.end(), [](std::uint8_t value) { return value == 0U; }))
            SPX3_TEST_FAIL();
        // The second PT_LOAD is independently mapped and its BSS tail is zeroed.
        std::array<std::uint8_t, 8U> dataSegment{};
        dataSegment.fill(0xFFU);
        const std::uint8_t expectedData[] = {0xDEU, 0xADU, 0xBEU, 0xEFU, 0U, 0U, 0U, 0U};
        if (!guest.Read(0x2000U, dataSegment.data(), dataSegment.size()) ||
            !std::equal(dataSegment.begin(), dataSegment.end(), std::begin(expectedData)))
            SPX3_TEST_FAIL();
        // Reject malformed entry points and PT_LOAD ranges before execution.
        const auto writeFixture = [&usrdir](const std::vector<std::uint8_t>& fixture) {
            std::ofstream output(usrdir / "EBOOT.ELF", std::ios::binary | std::ios::trunc);
            return output && output.write(reinterpret_cast<const char*>(fixture.data()),
                static_cast<std::streamsize>(fixture.size()));
        };
        {
            auto invalid = elf;
            const auto putInvalidEntry = [&invalid](std::size_t p, std::uint64_t v) {
                for (unsigned i = 0; i < 8U; ++i)
                    invalid[p + i] = static_cast<std::uint8_t>(v >> ((7U - i) * 8U));
            };
            putInvalidEntry(24U, 0x1001U);
            if (!writeFixture(invalid)) SPX3_TEST_FAIL();
            spx3::memory::AddressSpace rejectedGuest;
            spx3::ppu::State rejectedState{};
            const auto rejected = spx3::loader::LoadPs3GameExecutable(gameRoot, rejectedGuest, rejectedState);
            if (rejected.status != spx3::loader::GameLoadStatus::InvalidEntryPoint)
                SPX3_TEST_FAIL();
        }
        {
            auto nonExecutable = elf;
            nonExecutable[71U] = 4U; // PT_LOAD: readable, not executable.
            if (!writeFixture(nonExecutable)) SPX3_TEST_FAIL();
            spx3::memory::AddressSpace rejectedGuest;
            spx3::ppu::State rejectedState{};
            const auto rejected = spx3::loader::LoadPs3GameExecutable(gameRoot, rejectedGuest, rejectedState);
            if (rejected.status != spx3::loader::GameLoadStatus::InvalidEntryPoint)
                SPX3_TEST_FAIL();
        }
        {
            auto unmappedSegment = elf;
            const std::uint64_t unmappedAddress = 0x30000000ULL;
            for (unsigned i = 0; i < 8U; ++i)
                unmappedSegment[80U + i] = static_cast<std::uint8_t>(unmappedAddress >> ((7U - i) * 8U));
            if (!writeFixture(unmappedSegment)) SPX3_TEST_FAIL();
            spx3::memory::AddressSpace rejectedGuest;
            spx3::ppu::State rejectedState{};
            const auto rejected = spx3::loader::LoadPs3GameExecutable(gameRoot, rejectedGuest, rejectedState);
            if (rejected.status != spx3::loader::GameLoadStatus::AddressNotMapped)
                SPX3_TEST_FAIL();
        }
        {
            // If a later PT_LOAD reservation conflicts, earlier reservations
            // must be rolled back and no segment bytes may have been committed.
            auto overlappingSegments = elf;
            const std::uint64_t overlapAddress = 0x1000ULL;
            for (unsigned i = 0; i < 8U; ++i)
                overlappingSegments[136U + i] =
                    static_cast<std::uint8_t>(overlapAddress >> ((7U - i) * 8U));
            if (!writeFixture(overlappingSegments)) SPX3_TEST_FAIL();
            spx3::memory::AddressSpace rejectedGuest;
            spx3::ppu::State rejectedState{};
            const auto rejected = spx3::loader::LoadPs3GameExecutable(
                gameRoot, rejectedGuest, rejectedState);
            // The ELF parser rejects overlapping PT_LOAD ranges before the
            // address-space reservation phase, so no reservation or page may leak.
            if (rejected.status != spx3::loader::GameLoadStatus::InvalidElf ||
                rejectedGuest.CommittedBytes() != 0U ||
                !rejectedGuest.ReserveRange(0x1000U, 20U))
                SPX3_TEST_FAIL();
            if (!rejectedGuest.UnreserveRange(0x1000U)) SPX3_TEST_FAIL();
        }
        {
            // Two tiny PT_LOAD segments occupy distinct 4 KiB pages. A byte-sum
            // preflight would accept 28 bytes under a 4 KiB budget, then partially
            // commit the first page before failing on the second.
            if (!writeFixture(elf)) SPX3_TEST_FAIL();
            spx3::memory::AddressSpace constrainedGuest({
                {0x00000000ULL, 256ULL * 1024ULL * 1024ULL, true, true},
                {0xC0000000ULL, 256ULL * 1024ULL * 1024ULL, true, true},
                {0xE0000000ULL, 256ULL * 1024ULL, true, true}
            }, spx3::memory::AddressSpace::kPageSize);
            spx3::ppu::State constrainedState{};
            const auto rejected = spx3::loader::LoadPs3GameExecutable(
                gameRoot, constrainedGuest, constrainedState);
            if (rejected.status != spx3::loader::GameLoadStatus::MemoryLimit ||
                constrainedGuest.CommittedBytes() != 0U)
                SPX3_TEST_FAIL();
        }
        // Exhaust the LV2 allocation arena so PT_LOAD mapping succeeds but
        // PPU stack allocation fails. The loader must undo its own page commits
        // and release its segment reservations without touching prior memory.
        {
            spx3::memory::AddressSpace stackFailureGuest;
            // Pre-existing text-page data must survive a failed load transaction.
            const std::uint8_t marker = 0x6BU;
            if (!stackFailureGuest.Write(0x1000U, &marker, 1U))
                SPX3_TEST_FAIL();
            std::uint32_t arenaBlock = 0;
            if (!stackFailureGuest.Allocate(256ULL * 1024ULL * 1024ULL,
                    0x10000ULL, arenaBlock))
                SPX3_TEST_FAIL();
            spx3::ppu::State failedState{};
            const auto failed = spx3::loader::LoadPs3GameExecutable(
                gameRoot, stackFailureGuest, failedState);
            std::uint8_t restoredMarker = 0U;
            if (failed.status != spx3::loader::GameLoadStatus::MemoryLimit ||
                stackFailureGuest.CommittedBytes() != spx3::memory::AddressSpace::kPageSize ||
                !stackFailureGuest.Read(0x1000U, &restoredMarker, 1U) ||
                restoredMarker != marker ||
                !stackFailureGuest.ReserveRange(0x1000U, 20U) ||
                !stackFailureGuest.ReserveRange(0x2000U, 8U))
                SPX3_TEST_FAIL();
        }
        // End-to-end ISO9660 path: extract EBOOT.ELF, map PT_LOAD ranges,
        // initialize PPU context, then verify executable bytes and BSS.
        {
            constexpr std::size_t sector = spx3::kPs3IsoSectorSize;
            std::vector<unsigned char> disc(26U * sector, 0U);
            const std::size_t pvd = 16U * sector;
            disc[pvd] = 1U;
            std::memcpy(disc.data() + pvd + 1U, "CD001", 5U);
            disc[pvd + 6U] = 1U;
            disc[17U * sector] = 255U;
            std::memcpy(disc.data() + 17U * sector + 1U, "CD001", 5U);
            disc[17U * sector + 6U] = 1U;
            const auto putRecord = [&disc](std::size_t at, std::uint32_t lba,
                    std::uint32_t size, unsigned char flags, const std::string& name) {
                const std::size_t length = 33U + name.size() + (name.size() % 2U == 0U ? 1U : 0U);
                disc[at] = static_cast<unsigned char>(length);
                for (unsigned i = 0; i < 4U; ++i) {
                    disc[at + 2U + i] = static_cast<unsigned char>(lba >> (8U * i));
                    disc[at + 6U + i] = static_cast<unsigned char>(lba >> (8U * (3U - i)));
                    disc[at + 10U + i] = static_cast<unsigned char>(size >> (8U * i));
                    disc[at + 14U + i] = static_cast<unsigned char>(size >> (8U * (3U - i)));
                }
                disc[at + 25U] = flags;
                disc[at + 32U] = static_cast<unsigned char>(name.size());
                std::copy(name.begin(), name.end(), disc.begin() + at + 33U);
                return length;
            };
            putRecord(pvd + 156U, 18U, sector, 2U, std::string(1U, '\0'));
            std::size_t at = 18U * sector;
            at += putRecord(at, 18U, sector, 2U, std::string(1U, '\0'));
            at += putRecord(at, 18U, sector, 2U, std::string(1U, '\1'));
            at += putRecord(at, 19U, sector, 2U, "PS3_GAME");
            at = 19U * sector;
            at += putRecord(at, 19U, sector, 2U, std::string(1U, '\0'));
            at += putRecord(at, 18U, sector, 2U, std::string(1U, '\1'));
            at += putRecord(at, 20U, sector, 2U, "USRDIR");
            at = 20U * sector;
            at += putRecord(at, 20U, sector, 2U, std::string(1U, '\0'));
            at += putRecord(at, 19U, sector, 2U, std::string(1U, '\1'));
            putRecord(at, 21U, static_cast<std::uint32_t>(elf.size()), 0U, "EBOOT.ELF;1");
            std::copy(elf.begin(), elf.end(), disc.begin() + 21U * sector);

            const fs::path isoPath = fs::temp_directory_path() / "spx3-ps3-iso-loader-smoke.iso";
            {
                std::ofstream output(isoPath, std::ios::binary | std::ios::trunc);
                if (!output || !output.write(reinterpret_cast<const char*>(disc.data()),
                        static_cast<std::streamsize>(disc.size())))
                    SPX3_TEST_FAIL();
            }
            spx3::memory::AddressSpace isoGuest;
            spx3::ppu::State isoState{};
            const auto isoLoaded = spx3::loader::LoadPs3GameIso(isoPath, isoGuest, isoState);
            std::array<std::uint8_t, 8U> isoBss{};
            if (isoLoaded.status != spx3::loader::GameLoadStatus::ReadyForPpu ||
                isoLoaded.entry != 0x1000U || isoLoaded.loadedBytes != 28U ||
                isoState.pc != 0x1000U || isoState.gpr[1] == 0U ||
                !isoGuest.Read(0x100CU, isoBss.data(), isoBss.size()) ||
                !std::all_of(isoBss.begin(), isoBss.end(), [](std::uint8_t v) { return v == 0U; }))
                SPX3_TEST_FAIL();

            // Force initial-stack allocation to fail after ISO segments have
            // been written; existing guest bytes and reservations must roll back.
            spx3::memory::AddressSpace constrainedIsoGuest;
            const std::uint8_t isoMarker = 0xA7U;
            if (!constrainedIsoGuest.Write(0x1000U, &isoMarker, 1U))
                SPX3_TEST_FAIL();
            std::uint32_t isoArena = 0U;
            if (!constrainedIsoGuest.Allocate(256ULL * 1024ULL * 1024ULL,
                    0x10000ULL, isoArena))
                SPX3_TEST_FAIL();
            spx3::ppu::State failedIsoState{};
            const auto failedIso = spx3::loader::LoadPs3GameIso(
                isoPath, constrainedIsoGuest, failedIsoState);
            std::uint8_t restoredIsoMarker = 0U;
            if (failedIso.status != spx3::loader::GameLoadStatus::MemoryLimit ||
                constrainedIsoGuest.CommittedBytes() != spx3::memory::AddressSpace::kPageSize ||
                !constrainedIsoGuest.Read(0x1000U, &restoredIsoMarker, 1U) ||
                restoredIsoMarker != isoMarker ||
                !constrainedIsoGuest.ReserveRange(0x1000U, 20U) ||
                !constrainedIsoGuest.ReserveRange(0x2000U, 8U))
                SPX3_TEST_FAIL();
            // Truncated image must fail before changing guest memory.
            const fs::path truncatedIsoPath = fs::temp_directory_path() /
                "spx3-ps3-iso-truncated-smoke.iso";
            {
                std::ofstream output(truncatedIsoPath, std::ios::binary | std::ios::trunc);
                const auto truncatedBytes = static_cast<std::streamsize>(17U * sector);
                if (!output || !output.write(reinterpret_cast<const char*>(disc.data()), truncatedBytes))
                    SPX3_TEST_FAIL();
            }
            spx3::memory::AddressSpace truncatedGuest;
            spx3::ppu::State truncatedState{};
            const auto truncatedResult = spx3::loader::LoadPs3GameIso(
                truncatedIsoPath, truncatedGuest, truncatedState);
            if (truncatedResult.status != spx3::loader::GameLoadStatus::MissingExecutable ||
                truncatedGuest.CommittedBytes() != 0U)
                SPX3_TEST_FAIL();
            fs::remove(truncatedIsoPath, removeError);

            // A structurally valid ISO with a non-ELF EBOOT must be rejected
            // before guest pages or PPU state are committed.
            auto invalidElfDisc = disc;
            invalidElfDisc[21U * sector] = 0U;
            const fs::path invalidElfIsoPath = fs::temp_directory_path() /
                "spx3-ps3-iso-invalid-elf-smoke.iso";
            {
                std::ofstream output(invalidElfIsoPath, std::ios::binary | std::ios::trunc);
                if (!output || !output.write(reinterpret_cast<const char*>(invalidElfDisc.data()),
                        static_cast<std::streamsize>(invalidElfDisc.size())))
                    SPX3_TEST_FAIL();
            }
            spx3::memory::AddressSpace invalidElfGuest;
            spx3::ppu::State invalidElfState{};
            const auto invalidElfResult = spx3::loader::LoadPs3GameIso(
                invalidElfIsoPath, invalidElfGuest, invalidElfState);
            if (invalidElfResult.status != spx3::loader::GameLoadStatus::InvalidElf ||
                invalidElfGuest.CommittedBytes() != 0U)
                SPX3_TEST_FAIL();
            fs::remove(invalidElfIsoPath, removeError);
            fs::remove(isoPath, removeError);
        }

        fs::remove_all(gameRoot, removeError);

        spx3::kernel::SyscallDispatcher services;
        spx3::kernel::ProcessIdentity process{};
        spx3::lv2::Runtime runtime(guest, services, process);
        if (!runtime.StartProcess(initial, initial.gpr[1] & ~0xFFFFFULL,
                                  1024U * 1024U, "elf-entry-smoke"))
            SPX3_TEST_FAIL();
        const auto run = runtime.Run(16U, 16U);
        const auto* mainThread = runtime.FindThread(1U);
        if (!run.processExited || run.faultedThreads != 0U ||
            run.instructions != 3U || !mainThread ||
            mainThread->status != spx3::lv2::ThreadStatus::Exited ||
            mainThread->returnValue != 0x1234U)
            SPX3_TEST_FAIL();
        runtime.StopProcess();
    }


    {
        const auto tempRoot = std::filesystem::temp_directory_path() / "spx3-folder-layout-smoke";
        const auto usrdir = tempRoot / "PS3_GAME" / "USRDIR";
        const auto expected = tempRoot;
        if (spx3::loader::ResolvePs3GameRoot(tempRoot / "PS3_GAME") != expected ||
            spx3::loader::ResolvePs3GameRoot(tempRoot / "PS3_GAME" / "USRDIR") != expected ||
            spx3::loader::ResolvePs3GameRoot(usrdir / "EBOOT.BIN") != expected)
            SPX3_TEST_FAIL();
    }

    // Extracted-game discovery: root, PS3_GAME, USRDIR and direct EBOOT
    // selections must resolve to the same title metadata and executable.
    {
        namespace fs = std::filesystem;
        const fs::path tempRoot = fs::temp_directory_path() / "spx3-extracted-game-smoke";
        const fs::path game = tempRoot / "PS3_GAME";
        const fs::path usrdir = game / "USRDIR";
        std::error_code cleanupError;
        fs::remove_all(tempRoot, cleanupError);
        fs::create_directories(usrdir);
        const auto sfo = MakeFixture();
        {
            std::ofstream output(game / "PARAM.SFO", std::ios::binary | std::ios::trunc);
            if (!output || !output.write(reinterpret_cast<const char*>(sfo.data()),
                    static_cast<std::streamsize>(sfo.size())))
                SPX3_TEST_FAIL();
        }
        const std::uint8_t invalidExecutable[] = {0U, 1U, 2U, 3U};
        {
            std::ofstream output(usrdir / "EBOOT.ELF", std::ios::binary | std::ios::trunc);
            if (!output || !output.write(reinterpret_cast<const char*>(invalidExecutable),
                    sizeof(invalidExecutable)))
                SPX3_TEST_FAIL();
        }
        const fs::path selections[] = {tempRoot, game, usrdir, usrdir / "EBOOT.ELF"};
        for (const auto& selection : selections) {
            spx3::memory::AddressSpace guest;
            spx3::ppu::State state{};
            const auto loaded = spx3::loader::LoadPs3GameExecutable(selection, guest, state);
            if (loaded.status != spx3::loader::GameLoadStatus::InvalidElf ||
                loaded.executable != usrdir / "EBOOT.ELF" ||
                loaded.metadata.title != "Sample PS3 Game")
                SPX3_TEST_FAIL();
        }
        fs::remove_all(tempRoot, cleanupError);
    }
    return EXIT_SUCCESS;
}
