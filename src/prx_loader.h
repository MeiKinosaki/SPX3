#pragma once
#include "ps3_address_space.h"
#include "elf_loader.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace spx3::loader {

enum class PrxLoadStatus {
    Loaded, IoError, InvalidElf, UnsupportedRelocation, UnresolvedImport,
    AddressSpaceExhausted, MemoryCommitLimit, InvalidRelocation
};

struct PrxExportRecord {
    std::string name;
    std::uint64_t address = 0;
    std::uint8_t binding = 0;
};

struct PrxModule {
    std::filesystem::path path;
    std::uint64_t allocationBase = 0;
    std::uint64_t allocationSize = 0;
    std::uint64_t loadBias = 0;
    std::uint64_t entry = 0;
    std::string name;
    std::vector<struct PrxExportRecord> exports;
    bool loaded = false;
};

struct PrxLoadResult {
    PrxLoadStatus status = PrxLoadStatus::InvalidElf;
    PrxModule module;
    std::string detail;
};

using PrxSymbolResolver = std::function<bool(const std::string&, std::uint64_t&)>;

namespace prx_detail {
struct Section {
    std::uint32_t type = 0;
    std::uint64_t offset = 0, size = 0, address = 0, entrySize = 0;
    std::uint32_t link = 0, info = 0;
};
struct Symbol {
    std::uint32_t name = 0;
    std::uint16_t section = 0;
    std::uint64_t value = 0;
};
inline bool Range(std::uint64_t offset, std::uint64_t length, std::size_t total) noexcept {
    return offset <= total && length <= static_cast<std::uint64_t>(total) - offset;
}
inline bool ReadString(const std::vector<std::uint8_t>& bytes, const Section& strings,
                       std::uint32_t offset, std::string& value) {
    if (offset >= strings.size || !Range(strings.offset, strings.size, bytes.size())) return false;
    const auto begin = static_cast<std::size_t>(strings.offset + offset);
    const auto end = static_cast<std::size_t>(strings.offset + strings.size);
    auto cursor = begin;
    while (cursor < end && bytes[cursor] != 0) ++cursor;
    if (cursor == end) return false;
    value.assign(reinterpret_cast<const char*>(bytes.data() + begin), cursor - begin);
    return true;
}
inline bool ReadSymbol(const std::vector<std::uint8_t>& bytes, const Section& table,
                       std::uint32_t index, Symbol& symbol) {
    const std::uint64_t stride = table.entrySize ? table.entrySize : 24;
    if (stride < 24 || index > (std::numeric_limits<std::uint64_t>::max() / stride)) return false;
    const auto offset = static_cast<std::uint64_t>(index) * stride;
    if (offset > table.size || 24 > table.size - offset ||
        !Range(table.offset + offset, 24, bytes.size())) return false;
    const auto* p = bytes.data() + static_cast<std::size_t>(table.offset + offset);
    symbol.name = Be32(p);
    symbol.section = Be16(p + 6);
    symbol.value = Be64(p + 8);
    return true;
}
inline std::size_t RelocationWidth(std::uint32_t type) noexcept {
    switch (type) {
    case 0: return 0;
    case 3: case 4: case 5: case 6:
    case 39: case 40: case 41: case 42:
    case 56: case 57: return 2;
    case 1: case 10: case 26: return 4;
    case 20: case 21: case 22: case 38: case 44: return 8;
    default: return 0;
    }
}
inline bool ApplyRelocation(memory::AddressSpace& memory, std::uint64_t place,
                            std::uint32_t type, std::uint64_t symbol,
                            std::int64_t addend, std::uint64_t bias) noexcept {
    const std::uint64_t value = symbol + static_cast<std::uint64_t>(addend);
    switch (type) {
    case 0: return true; // R_PPC64_NONE
    case 1: // R_PPC64_ADDR32
        return value <= UINT32_MAX && memory.Write32(place, static_cast<std::uint32_t>(value));
    case 3: // R_PPC64_ADDR16
        return value <= UINT16_MAX && memory.Write16(place, static_cast<std::uint16_t>(value));
    case 4: // R_PPC64_ADDR16_LO
        return memory.Write16(place, static_cast<std::uint16_t>(value));
    case 5: // R_PPC64_ADDR16_HI
        return memory.Write16(place, static_cast<std::uint16_t>(value >> 16));
    case 6: // R_PPC64_ADDR16_HA
        return memory.Write16(place, static_cast<std::uint16_t>((value + 0x8000ULL) >> 16));
    case 39: // R_PPC64_ADDR16_HIGHER
        return memory.Write16(place, static_cast<std::uint16_t>(value >> 32));
    case 40: // R_PPC64_ADDR16_HIGHERA
        return memory.Write16(place, static_cast<std::uint16_t>((value + 0x80000000ULL) >> 32));
    case 41: // R_PPC64_ADDR16_HIGHEST
        return memory.Write16(place, static_cast<std::uint16_t>(value >> 48));
    case 42: // R_PPC64_ADDR16_HIGHESTA
        return memory.Write16(place, static_cast<std::uint16_t>((value + 0x800080008000ULL) >> 48));
    case 56: case 57: { // DS-form address relocations; preserve the low XO bits
        std::uint16_t instruction = 0;
        if (!memory.Read16(place, instruction)) return false;
        instruction = static_cast<std::uint16_t>((instruction & 0x0003U) |
            (static_cast<std::uint16_t>(value) & 0xFFFCU));
        return memory.Write16(place, instruction);
    }
    case 10: { // R_PPC64_REL24
        std::uint32_t instruction = 0;
        if (!memory.Read32(place, instruction)) return false;
        const std::int64_t displacement =
            static_cast<std::int64_t>(value) - static_cast<std::int64_t>(place);
        if ((displacement & 3) || displacement < -0x02000000LL ||
            displacement > 0x01FFFFFCLL) return false;
        instruction = (instruction & 0xFC000003U) |
            (static_cast<std::uint32_t>(displacement) & 0x03FFFFFCU);
        return memory.Write32(place, instruction);
    }
    case 20: // R_PPC64_GLOB_DAT
    case 21: // R_PPC64_JMP_SLOT
        return memory.Write64(place, symbol);
    case 22: // R_PPC64_RELATIVE
        return memory.Write64(place, bias + static_cast<std::uint64_t>(addend));
    case 26: // R_PPC64_REL32
        return memory.Write32(place, static_cast<std::uint32_t>(value - place));
    case 38: // R_PPC64_ADDR64
        return memory.Write64(place, value);
    case 44: // R_PPC64_REL64
        return memory.Write64(place, value - place);
    default: return false;
    }
}
} // namespace prx_detail

// Loads an unencrypted PPC64 ET_DYN/PRX image into the LV2 user allocation
// arena. Imports are resolved only through the caller-provided guest symbol
// resolver; encrypted SELF/PRX containers and unknown relocation types fail closed.
inline PrxLoadResult LoadPpuPrx(const std::filesystem::path& path,
                                memory::AddressSpace& addressSpace,
                                PrxModule& output,
                                const PrxSymbolResolver& resolveImport = {}) {
    PrxLoadResult result;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        result.status = PrxLoadStatus::IoError;
        result.detail = "PRX file could not be opened.";
        return result;
    }
    const auto end = file.tellg();
    if (end <= 0 || static_cast<std::uint64_t>(end) > 256ULL * 1024ULL * 1024ULL) {
        result.status = PrxLoadStatus::IoError;
        result.detail = "PRX file is empty or exceeds the 256 MiB module limit.";
        return result;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file && file.gcount() != static_cast<std::streamsize>(bytes.size())) {
        result.status = PrxLoadStatus::IoError;
        result.detail = "PRX file read was incomplete.";
        return result;
    }
    const auto elfType = bytes.size() >= 18 ? Be16(bytes.data() + 16) : 0;
    constexpr std::uint16_t kElfTypeDyn = 3;
    constexpr std::uint16_t kElfTypeScePpuRelExec = 0xFFA4;
    if (bytes.size() < 64 || bytes[0] != 0x7f || bytes[1] != 'E' ||
        bytes[2] != 'L' || bytes[3] != 'F' || bytes[4] != 2 ||
        bytes[5] != 2 ||
        (elfType != kElfTypeDyn && elfType != kElfTypeScePpuRelExec) ||
        Be16(bytes.data() + 18) != 21 || Be32(bytes.data() + 20) != 1) {
        result.status = PrxLoadStatus::InvalidElf;
        result.detail = "Module is not an unencrypted big-endian PPC64 ET_DYN or SCE PPU relocatable ELF.";
        return result;
    }
    const auto phoff = Be64(bytes.data() + 32);
    const auto shoff = Be64(bytes.data() + 40);
    const auto phentsize = Be16(bytes.data() + 54);
    const auto phnum = Be16(bytes.data() + 56);
    const auto shentsize = Be16(bytes.data() + 58);
    const auto shnum = Be16(bytes.data() + 60);
    if (phentsize < 56 || !phnum ||
        !prx_detail::Range(phoff, static_cast<std::uint64_t>(phentsize) * phnum, bytes.size()) ||
        (shnum && (shentsize < 64 || !prx_detail::Range(
            shoff, static_cast<std::uint64_t>(shentsize) * shnum, bytes.size())))) {
        result.status = PrxLoadStatus::InvalidElf;
        result.detail = "PRX program or section header table is malformed.";
        return result;
    }
    Elf64Image image;
    image.entry = Be64(bytes.data() + 24);
    std::uint64_t minimum = UINT64_MAX, maximum = 0;
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const auto* p = bytes.data() + static_cast<std::size_t>(phoff +
            static_cast<std::uint64_t>(i) * phentsize);
        if (Be32(p) != 1) continue;
        Elf64Segment segment;
        segment.flags = Be32(p + 4);
        segment.fileOffset = Be64(p + 8);
        segment.virtualAddress = Be64(p + 16);
        segment.fileSize = Be64(p + 32);
        segment.memorySize = Be64(p + 40);
        segment.alignment = Be64(p + 48);
        if (!segment.memorySize || segment.fileSize > segment.memorySize ||
            !prx_detail::Range(segment.fileOffset, segment.fileSize, bytes.size()) ||
            segment.virtualAddress > UINT64_MAX - segment.memorySize ||
            (segment.alignment > 1 && ((segment.alignment & (segment.alignment - 1)) ||
             segment.virtualAddress % segment.alignment != segment.fileOffset % segment.alignment))) {
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX PT_LOAD segment has invalid bounds or alignment.";
            return result;
        }
        const auto segmentEnd = segment.virtualAddress + segment.memorySize;
        for (const auto& previous : image.loadSegments) {
            const auto previousEnd = previous.virtualAddress + previous.memorySize;
            if (segment.virtualAddress < previousEnd && previous.virtualAddress < segmentEnd) {
                result.status = PrxLoadStatus::InvalidElf;
                result.detail = "PRX PT_LOAD segments overlap.";
                return result;
            }
        }
        minimum = std::min(minimum, segment.virtualAddress);
        maximum = std::max(maximum, segmentEnd);
        image.loadSegments.push_back(segment);
    }
    if (image.loadSegments.empty() || maximum <= minimum) {
        result.status = PrxLoadStatus::InvalidElf;
        result.detail = "PRX contains no loadable segments.";
        return result;
    }
    const std::uint64_t pageMinimum = minimum & ~0xFFFFULL;
    const std::uint64_t span = maximum - pageMinimum;
    if (span > UINT32_MAX) {
        result.status = PrxLoadStatus::AddressSpaceExhausted;
        result.detail = "PRX virtual span exceeds the guest allocator limit.";
        return result;
    }
    std::uint32_t allocationBase = 0;
    if (!addressSpace.Allocate(span, 0x10000ULL, allocationBase)) {
        result.status = PrxLoadStatus::AddressSpaceExhausted;
        result.detail = "No contiguous LV2 guest range is available for this PRX.";
        return result;
    }
    if (pageMinimum > allocationBase) {
        addressSpace.Free(allocationBase);
        result.status = PrxLoadStatus::AddressSpaceExhausted;
        result.detail = "PRX preferred virtual base cannot be represented in the LV2 allocation arena.";
        return result;
    }
    const std::uint64_t bias = static_cast<std::uint64_t>(allocationBase) - pageMinimum;
    constexpr std::uint64_t kInvalidSegmentBase = UINT64_MAX;
    std::vector<std::uint64_t> programSegmentBases(phnum, kInvalidSegmentBase);
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const auto* p = bytes.data() + static_cast<std::size_t>(
            phoff + static_cast<std::uint64_t>(i) * phentsize);
        if (Be32(p) != 1) continue;
        const auto virtualAddress = Be64(p + 16);
        if (virtualAddress > UINT64_MAX - bias) {
            addressSpace.Free(allocationBase);
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX load segment base overflows after relocation.";
            return result;
        }
        programSegmentBases[i] = virtualAddress + bias;
    }
    if (maximum > UINT64_MAX - bias) {
        addressSpace.Free(allocationBase);
        result.status = PrxLoadStatus::AddressSpaceExhausted;
        result.detail = "PRX relocated segment addresses overflow the guest address space.";
        return result;
    }
    const std::uint64_t moduleEnd = static_cast<std::uint64_t>(allocationBase) + span;
    const auto rollback = [&addressSpace, allocationBase]() { addressSpace.Free(allocationBase); };
    const std::vector<std::uint8_t> zeros(64U * 1024U, 0);
    for (const auto& segment : image.loadSegments) {
        const auto destination = segment.virtualAddress + bias;
        if (!addressSpace.IsMapped(destination, static_cast<std::size_t>(segment.memorySize),
                                   memory::Access::Write) ||
            (segment.fileSize && !addressSpace.Write(destination,
                bytes.data() + static_cast<std::size_t>(segment.fileOffset),
                static_cast<std::size_t>(segment.fileSize)))) {
            rollback();
            result.status = PrxLoadStatus::MemoryCommitLimit;
            result.detail = "PRX PT_LOAD data could not be committed to guest memory.";
            return result;
        }
        std::uint64_t cleared = segment.fileSize;
        while (cleared < segment.memorySize) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(
                zeros.size(), segment.memorySize - cleared));
            if (!addressSpace.Write(destination + cleared, zeros.data(), count)) {
                rollback();
                result.status = PrxLoadStatus::MemoryCommitLimit;
                result.detail = "PRX BSS could not be committed to guest memory.";
                return result;
            }
            cleared += count;
        }
    }
    std::vector<prx_detail::Section> sections(shnum);
    for (std::uint16_t i = 0; i < shnum; ++i) {
        const auto* p = bytes.data() + static_cast<std::size_t>(shoff +
            static_cast<std::uint64_t>(i) * shentsize);
        auto& section = sections[i];
        section.type = Be32(p + 4);
        section.address = Be64(p + 16);
        section.offset = Be64(p + 24);
        section.size = Be64(p + 32);
        section.link = Be32(p + 40);
        section.info = Be32(p + 44);
        section.entrySize = Be64(p + 56);
        if (section.type != 8 && !prx_detail::Range(section.offset, section.size, bytes.size())) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX section data lies outside the file.";
            return result;
        }
    }
    PrxModule module;
    module.path = path;
    module.allocationBase = allocationBase;
    module.allocationSize = span;
    module.loadBias = bias;
    module.entry = image.entry + bias;
    module.name = path.filename().u8string();
    module.loaded = true;

    // Publish defined global/weak symbols from dynamic and regular symbol tables.
    for (const auto& symbolTable : sections) {
        if (symbolTable.type != 2 && symbolTable.type != 11) continue;
        if (symbolTable.link >= sections.size() || sections[symbolTable.link].type != 3 ||
            symbolTable.entrySize < 24 || symbolTable.size % symbolTable.entrySize) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX export symbol table is malformed.";
            return result;
        }
        const auto& strings = sections[symbolTable.link];
        if (!prx_detail::Range(strings.offset, strings.size, bytes.size())) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX export string table is outside the file.";
            return result;
        }
        const auto count = symbolTable.size / symbolTable.entrySize;
        for (std::uint64_t index = 0; index < count; ++index) {
            prx_detail::Symbol symbol;
            if (!prx_detail::ReadSymbol(bytes, symbolTable, static_cast<std::uint32_t>(index), symbol)) {
                rollback();
                result.status = PrxLoadStatus::InvalidElf;
                result.detail = "PRX export symbol entry is malformed.";
                return result;
            }
            const auto* raw = bytes.data() + static_cast<std::size_t>(
                symbolTable.offset + index * symbolTable.entrySize);
            const std::uint8_t binding = static_cast<std::uint8_t>(raw[4] >> 4);
            const std::uint8_t type = static_cast<std::uint8_t>(raw[4] & 0x0f);
            const std::uint8_t visibility = static_cast<std::uint8_t>(raw[5] & 0x03);
            // Only default/protected, externally meaningful symbols are
            // published. STT_NOTYPE, STT_OBJECT and STT_FUNC are supported;
            // hidden/internal and TLS/section/file/IFUNC symbols are not
            // valid candidates for this name-based module export table.
            if ((binding != 1 && binding != 2) ||
                (type != 0 && type != 1 && type != 2) ||
                (visibility != 0 && visibility != 3) ||
                symbol.section == 0 || symbol.name == 0)
                continue;
            std::string name;
            if (!prx_detail::ReadString(bytes, strings, symbol.name, name) || name.empty()) continue;
            std::uint64_t address = symbol.value;
            if (symbol.section != 0xFFF1U) {
                if (symbol.value > UINT64_MAX - bias) {
                    rollback();
                    result.status = PrxLoadStatus::InvalidRelocation;
                    result.detail = "PRX exported symbol address overflows after relocation.";
                    return result;
                }
                address += bias;
                if (address < allocationBase || address >= moduleEnd) continue;
            }
            module.exports.push_back({std::move(name), address, binding});
        }
    }

    for (const auto& relocationSection : sections) {
        if (relocationSection.type != 4) continue; // SHT_RELA
        if (relocationSection.entrySize < 24 || relocationSection.size % relocationSection.entrySize ||
            relocationSection.link >= sections.size()) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX RELA section has invalid entry size or symbol-table link.";
            return result;
        }
        const auto& symbols = sections[relocationSection.link];
        if (symbols.type != 2 && symbols.type != 11) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX relocation references an unsupported symbol table.";
            return result;
        }
        if (symbols.link >= sections.size() || sections[symbols.link].type != 3) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX symbol table has no valid string table.";
            return result;
        }
        const auto& strings = sections[symbols.link];
        if (!prx_detail::Range(strings.offset, strings.size, bytes.size())) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PRX symbol strings exceed the file.";
            return result;
        }
        for (std::uint64_t offset = 0; offset < relocationSection.size;
             offset += relocationSection.entrySize) {
            const auto* r = bytes.data() + static_cast<std::size_t>(relocationSection.offset + offset);
            const auto targetOffset = Be64(r);
            const auto info = Be64(r + 8);
            const auto addend = static_cast<std::int64_t>(Be64(r + 16));
            const auto symbolIndex = static_cast<std::uint32_t>(info >> 32);
            const auto type = static_cast<std::uint32_t>(info);
            if (type == 0) continue; // R_PPC64_NONE has no target write.
            if (targetOffset > UINT64_MAX - bias) {
                rollback();
                result.status = PrxLoadStatus::InvalidRelocation;
                result.detail = "PRX relocation target overflows the guest address.";
                return result;
            }
            const auto place = targetOffset + bias;
            const auto relocationWidth = prx_detail::RelocationWidth(type);
            if (!relocationWidth || place < allocationBase ||
                place > moduleEnd || relocationWidth > moduleEnd - place ||
                !addressSpace.IsMapped(place, relocationWidth, memory::Access::Write)) {
                rollback();
                result.status = PrxLoadStatus::InvalidRelocation;
                result.detail = "PRX relocation target is unsupported or outside its allocated module.";
                return result;
            }
            std::uint64_t symbolValue = 0;
            if (type != 0 && type != 22 && symbolIndex != 0) {
                prx_detail::Symbol symbol;
                if (!prx_detail::ReadSymbol(bytes, symbols, symbolIndex, symbol)) {
                    rollback();
                    result.status = PrxLoadStatus::InvalidElf;
                    result.detail = "PRX relocation symbol index is invalid.";
                    return result;
                }
                if (symbol.section == 0) {
                    const auto symbolStride = symbols.entrySize ? symbols.entrySize : 24;
                    if (symbolIndex > UINT64_MAX / symbolStride) {
                        rollback();
                        result.status = PrxLoadStatus::InvalidElf;
                        result.detail = "PRX undefined symbol index overflows its symbol table.";
                        return result;
                    }
                    const auto symbolOffset = static_cast<std::uint64_t>(symbolIndex) * symbolStride;
                    if (symbolOffset > symbols.size || 24 > symbols.size - symbolOffset ||
                        !prx_detail::Range(symbols.offset + symbolOffset, 24, bytes.size())) {
                        rollback();
                        result.status = PrxLoadStatus::InvalidElf;
                        result.detail = "PRX undefined symbol entry exceeds its symbol table.";
                        return result;
                    }
                    const auto* rawSymbol = bytes.data() + static_cast<std::size_t>(
                        symbols.offset + symbolOffset);
                    const auto binding = static_cast<std::uint8_t>(rawSymbol[4] >> 4);
                    std::string symbolName;
                    const bool hasName = prx_detail::ReadString(
                        bytes, strings, symbol.name, symbolName);
                    const bool resolved = hasName && !symbolName.empty() &&
                        resolveImport && resolveImport(symbolName, symbolValue);
                    // ELF weak undefined references are permitted to remain
                    // unresolved and evaluate to zero; strong references fail.
                    if (!resolved && binding != 2) {
                        rollback();
                        result.status = hasName ? PrxLoadStatus::UnresolvedImport :
                            PrxLoadStatus::InvalidElf;
                        result.detail = hasName
                            ? "PRX contains an unresolved strong external import."
                            : "PRX undefined symbol name is outside its string table.";
                        return result;
                    }
                } else if (symbol.section == 0xFFF1U) {
                    symbolValue = symbol.value;
                } else {
                    if (symbol.value > UINT64_MAX - bias) {
                        rollback();
                        result.status = PrxLoadStatus::InvalidRelocation;
                        result.detail = "PRX symbol address overflows the guest address.";
                        return result;
                    }
                    symbolValue = symbol.value + bias;
                }
            }
            if (!prx_detail::ApplyRelocation(addressSpace, place, type,
                    symbolValue, addend, bias)) {
                rollback();
                result.status = PrxLoadStatus::UnsupportedRelocation;
                result.detail = "PRX uses an unsupported relocation type or an out-of-range branch.";
                return result;
            }
        }
    }
    // PS3 PPURELA relocations may be carried by a program header or by
    // an SHT_SCE_PPURELA section. Both use 24-byte PPC64 Rela records.
    constexpr std::uint32_t kPtScePpuRela = 0x700000A4;
    constexpr std::uint32_t kShtScePpuRela = 0x700000A4;
    constexpr std::uint64_t kPpuRelaEntrySize = 24;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ppuRelaRanges;
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const auto* p = bytes.data() + static_cast<std::size_t>(
            phoff + static_cast<std::uint64_t>(i) * phentsize);
        if (Be32(p) != kPtScePpuRela) continue;
        ppuRelaRanges.emplace_back(Be64(p + 8), Be64(p + 32));
    }
    for (const auto& section : sections) {
        if (section.type == kShtScePpuRela)
            ppuRelaRanges.emplace_back(section.offset, section.size);
    }
    std::sort(ppuRelaRanges.begin(), ppuRelaRanges.end());
    ppuRelaRanges.erase(std::unique(ppuRelaRanges.begin(), ppuRelaRanges.end()),
                        ppuRelaRanges.end());
    for (const auto& range : ppuRelaRanges) {
        const auto fileOffset = range.first;
        const auto fileSize = range.second;
        if (fileSize % kPpuRelaEntrySize ||
            !prx_detail::Range(fileOffset, fileSize, bytes.size())) {
            rollback();
            result.status = PrxLoadStatus::InvalidElf;
            result.detail = "PS3 PPURELA relocation range has invalid bounds or entry size.";
            return result;
        }
        for (std::uint64_t offset = 0; offset < fileSize; offset += kPpuRelaEntrySize) {
            const auto* r = bytes.data() + static_cast<std::size_t>(fileOffset + offset);
            const auto targetOffset = Be64(r);
            const auto sourceIndex = static_cast<std::uint32_t>(r[10]);
            const auto targetIndex = static_cast<std::uint32_t>(r[11]);
            const auto type = Be32(r + 12);
            const auto addend = static_cast<std::int64_t>(Be64(r + 16));
            if (type == 0) continue;
            if ((sourceIndex != 0xFFU &&
                 (sourceIndex >= programSegmentBases.size() ||
                  programSegmentBases[sourceIndex] == kInvalidSegmentBase)) ||
                targetIndex >= programSegmentBases.size() ||
                programSegmentBases[targetIndex] == kInvalidSegmentBase) {
                rollback();
                result.status = PrxLoadStatus::InvalidRelocation;
                result.detail = "PS3 PPURELA references an invalid value or target segment.";
                return result;
            }
            // PS3 uses 0xFF to indicate an absolute value base of zero.
            const auto sourceBase = sourceIndex == 0xFFU
                ? 0ULL : programSegmentBases[sourceIndex];
            const auto targetBase = programSegmentBases[targetIndex];
            if (targetOffset > UINT64_MAX - targetBase) {
                rollback();
                result.status = PrxLoadStatus::InvalidRelocation;
                result.detail = "PS3 PPURELA target address overflows.";
                return result;
            }
            const auto place = targetBase + targetOffset;
            const auto relocationWidth = prx_detail::RelocationWidth(type);
            if (!relocationWidth || place < allocationBase ||
                place > moduleEnd || relocationWidth > moduleEnd - place ||
                !addressSpace.IsMapped(place, relocationWidth, memory::Access::Write)) {
                rollback();
                result.status = PrxLoadStatus::InvalidRelocation;
                result.detail = "PS3 PPURELA target is unsupported or outside its module.";
                return result;
            }
            if (!prx_detail::ApplyRelocation(addressSpace, place, type,
                    sourceBase, addend, sourceBase)) {
                rollback();
                result.status = PrxLoadStatus::UnsupportedRelocation;
                result.detail = "PS3 PPURELA uses an unsupported relocation or out-of-range branch.";
                return result;
            }
        }
    }
    output = module;
    result.module = std::move(module);
    result.status = PrxLoadStatus::Loaded;
    result.detail = "Unencrypted big-endian PPC64 ET_DYN/SCE-PPU-relocatable image mapped and supported SHT_RELA relocations applied. Imports still use the generic ELF name resolver; PS3 PRX NID tables and SELF authentication are not included.";
    return result;
}

inline bool UnloadPpuPrx(memory::AddressSpace& addressSpace, PrxModule& module) noexcept {
    if (!module.loaded || !addressSpace.Free(module.allocationBase)) return false;
    module.loaded = false;
    module.entry = 0;
    module.allocationBase = 0;
    module.allocationSize = 0;
    module.loadBias = 0;
    return true;
}

} // namespace spx3::loader
