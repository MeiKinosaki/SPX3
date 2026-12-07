#pragma once
#include "elf_loader.h"
#include "spu_runtime.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace spx3::loader {

struct SpuElfSegment {
    std::uint64_t fileOffset = 0;
    std::uint64_t virtualAddress = 0;
    std::uint64_t fileSize = 0;
    std::uint64_t memorySize = 0;
    std::uint64_t alignment = 0;
    std::uint32_t flags = 0;
};
struct SpuElfImage {
    std::uint64_t entry = 0;
    std::vector<SpuElfSegment> loadSegments;
};

// Parses the public ELF32 big-endian SPU executable format (EM_SPU).
// SELF decryption, PRX relocation and protected firmware loading are separate.
inline bool ParseSpuElf32(const std::vector<std::uint8_t>& bytes, SpuElfImage& out) {
    if (bytes.size() < 52U || bytes[0] != 0x7FU || bytes[1] != 'E' ||
        bytes[2] != 'L' || bytes[3] != 'F' || bytes[4] != 1U ||
        bytes[5] != 2U || bytes[6] != 1U) return false;
    if (Be16(bytes.data() + 16) != 2U || Be16(bytes.data() + 18) != 23U ||
        Be32(bytes.data() + 20) != 1U) return false;

    const std::uint32_t entry = Be32(bytes.data() + 24);
    const std::uint32_t phoff = Be32(bytes.data() + 28);
    const std::uint16_t ehsize = Be16(bytes.data() + 40);
    const std::uint16_t phentsize = Be16(bytes.data() + 42);
    const std::uint16_t phnum = Be16(bytes.data() + 44);
    if (ehsize < 52U || phentsize < 32U || phnum == 0U || phoff > bytes.size())
        return false;
    if (std::uint64_t(phnum) >
        (std::numeric_limits<std::uint64_t>::max() - phoff) / phentsize) return false;
    const std::uint64_t tableEnd = std::uint64_t(phoff) + std::uint64_t(phnum) * phentsize;
    if (tableEnd > bytes.size()) return false;

    SpuElfImage parsed;
    parsed.entry = entry;
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const auto* p = bytes.data() + phoff + std::uint64_t(i) * phentsize;
        if (Be32(p) != 1U) continue; // PT_LOAD
        SpuElfSegment seg;
        seg.fileOffset = Be32(p + 4);
        seg.virtualAddress = Be32(p + 8);
        seg.fileSize = Be32(p + 16);
        seg.memorySize = Be32(p + 20);
        seg.flags = Be32(p + 24);
        seg.alignment = Be32(p + 28);
        if (seg.fileSize > seg.memorySize || seg.fileOffset > bytes.size() ||
            seg.fileSize > bytes.size() - seg.fileOffset ||
            seg.virtualAddress > std::numeric_limits<std::uint32_t>::max() ||
            seg.memorySize > spu::kLocalStoreSize ||
            seg.virtualAddress > spu::kLocalStoreSize - seg.memorySize) return false;
        if (seg.alignment > 1U &&
            ((seg.alignment & (seg.alignment - 1U)) != 0U ||
             seg.virtualAddress % seg.alignment != seg.fileOffset % seg.alignment))
            return false;
        if (seg.memorySize == 0U) continue;
        const auto end = seg.virtualAddress + seg.memorySize;
        for (const auto& prior : parsed.loadSegments) {
            const auto priorEnd = prior.virtualAddress + prior.memorySize;
            if (seg.virtualAddress < priorEnd && prior.virtualAddress < end) return false;
        }
        parsed.loadSegments.push_back(seg);
    }
    if (parsed.loadSegments.empty() || entry >= spu::kLocalStoreSize || (entry & 3U))
        return false;
    bool entryMapped = false;
    for (const auto& seg : parsed.loadSegments)
        if (entry >= seg.virtualAddress && entry < seg.virtualAddress + seg.memorySize)
            entryMapped = true;
    if (!entryMapped) return false;
    out = static_cast<SpuElfImage&&>(parsed);
    return true;
}

struct SpuLoadResult {
    bool success = false;
    std::uint32_t unitId = 0;
    std::uint32_t entry = 0;
    std::size_t segmentsLoaded = 0;
    std::size_t memoryBytes = 0;
    std::string error;
};

// Loads a non-encrypted, already-relocated SPU ELF into a dedicated SPU local
// store. It intentionally does not pretend to load SELF or PRX containers.
inline SpuLoadResult LoadSpuElf(spu::Runtime& runtime, const std::vector<std::uint8_t>& bytes,
                               const std::string& name) {
    SpuLoadResult result;
    SpuElfImage image;
    if (!ParseSpuElf32(bytes, image)) {
        result.error = "Invalid, unsupported, or out-of-local-store SPU ELF32 image";
        return result;
    }
    const auto id = runtime.CreateUnit(name, static_cast<std::uint32_t>(image.entry));
    if (!id) {
        result.error = "Could not create SPU execution unit";
        return result;
    }

    // Build a clean local-store image first. All PT_LOAD segments and BSS are
    // staged before the unit becomes runnable, so partial loads never execute.
    std::vector<std::uint8_t> localStore(spu::kLocalStoreSize, 0);
    for (const auto& segment : image.loadSegments) {
        if (segment.fileSize)
            std::copy_n(bytes.data() + static_cast<std::size_t>(segment.fileOffset),
                        static_cast<std::size_t>(segment.fileSize),
                        localStore.data() + static_cast<std::size_t>(segment.virtualAddress));
        result.memoryBytes += static_cast<std::size_t>(segment.memorySize);
    }
    if (!runtime.LoadProgram(id, localStore, static_cast<std::uint32_t>(image.entry))) {
        runtime.DestroyUnit(id);
        result.error = "Failed to commit SPU local-store image";
        return result;
    }
    result.success = true;
    result.unitId = id;
    result.entry = static_cast<std::uint32_t>(image.entry);
    result.segmentsLoaded = image.loadSegments.size();
    return result;
}

} // namespace spx3::loader
