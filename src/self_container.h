#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace spx3::loader {
enum class SelfParseStatus {
    Ready,
    NotSelf,
    InvalidHeader,
    RetailEncrypted,
    UnsupportedCompression,
    UnsupportedSegmentEncryption,
    InvalidElfLayout
};

struct SelfParseResult {
    SelfParseStatus status = SelfParseStatus::InvalidHeader;
    std::vector<std::uint8_t> elf;
    std::uint64_t entry = 0;
    std::size_t loadedBytes = 0;
    const char* detail = "Invalid SELF container.";
};

inline std::uint16_t SelfBe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((std::uint16_t(p[0]) << 8U) | p[1]);
}
inline std::uint32_t SelfBe32(const std::uint8_t* p) noexcept {
    return (std::uint32_t(p[0]) << 24U) | (std::uint32_t(p[1]) << 16U) |
           (std::uint32_t(p[2]) << 8U) | p[3];
}
inline std::uint64_t SelfBe64(const std::uint8_t* p) noexcept {
    return (std::uint64_t(SelfBe32(p)) << 32U) | SelfBe32(p + 4);
}
inline void SelfPutBe16(std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t v) {
    out[at] = static_cast<std::uint8_t>(v >> 8U);
    out[at + 1] = static_cast<std::uint8_t>(v);
}
inline void SelfPutBe64(std::vector<std::uint8_t>& out, std::size_t at, std::uint64_t v) {
    for (unsigned i = 0; i < 8; ++i)
        out[at + i] = static_cast<std::uint8_t>(v >> ((7U - i) * 8U));
}

// Reconstructs an ELF only from unencrypted debug/fSELF containers.
// Retail SELF requires platform keys, metadata authentication and decryption;
// this routine deliberately never guesses keys or treats ciphertext as code.
inline SelfParseResult ReconstructDebugSelfElf(const std::vector<std::uint8_t>& bytes,
                                                std::size_t outputLimit = 256U * 1024U * 1024U) {
    SelfParseResult result;
    if (bytes.size() < 112U || bytes[0] != 'S' || bytes[1] != 'C' ||
        bytes[2] != 'E' || bytes[3] != 0) {
        result.status = SelfParseStatus::NotSelf;
        result.detail = "SCE/SELF magic not found.";
        return result;
    }

    const std::uint16_t flags = SelfBe16(bytes.data() + 8);
    const std::uint64_t headerSize = SelfBe64(bytes.data() + 16);
    const std::uint64_t fileSize = SelfBe64(bytes.data() + 24);
    if (headerSize < 112U || headerSize > bytes.size() ||
        fileSize > bytes.size() || fileSize < headerSize) {
        result.status = SelfParseStatus::InvalidHeader;
        result.detail = "SELF header/file size fields are out of bounds.";
        return result;
    }
    if ((flags & 0x8000U) == 0) {
        result.status = SelfParseStatus::RetailEncrypted;
        result.detail = "Retail SELF detected; authenticated metadata/key-based decryption is not implemented.";
        return result;
    }

    const std::uint8_t* ext = bytes.data() + 32U;
    const std::uint64_t elfHeaderOffset = SelfBe64(ext + 16U);
    const std::uint64_t programHeaderOffset = SelfBe64(ext + 24U);
    const std::uint64_t segmentTableOffset = SelfBe64(ext + 40U);

    const auto rangeFits = [&](std::uint64_t off, std::uint64_t len) {
        return off <= fileSize && len <= fileSize - off;
    };
    if (!rangeFits(elfHeaderOffset, 64U) ||
        !rangeFits(programHeaderOffset, 56U) ||
        !rangeFits(segmentTableOffset, 32U)) {
        result.status = SelfParseStatus::InvalidElfLayout;
        result.detail = "SELF embedded ELF/program/segment header offsets are invalid.";
        return result;
    }

    const std::uint8_t* eh = bytes.data() + static_cast<std::size_t>(elfHeaderOffset);
    if (eh[0] != 0x7f || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F' ||
        eh[4] != 2U || eh[5] != 2U || eh[6] != 1U ||
        SelfBe16(eh + 16U) != 2U || SelfBe16(eh + 18U) != 21U ||
        SelfBe32(eh + 20U) != 1U) {
        result.status = SelfParseStatus::InvalidElfLayout;
        result.detail = "Embedded executable is not a big-endian PPC64 ET_EXEC ELF.";
        return result;
    }

    const std::uint64_t entry = SelfBe64(eh + 24U);
    const std::uint16_t ehsize = SelfBe16(eh + 52U);
    const std::uint16_t phentsize = SelfBe16(eh + 54U);
    const std::uint16_t phnum = SelfBe16(eh + 56U);
    const std::uint64_t elfPhoff = SelfBe64(eh + 32U);
    if (ehsize < 64U || phentsize < 56U || phnum == 0U ||
        phnum > 4096U ||
        static_cast<std::uint64_t>(phnum) >
            (std::numeric_limits<std::uint64_t>::max() - programHeaderOffset) / phentsize ||
        !rangeFits(programHeaderOffset, static_cast<std::uint64_t>(phnum) * phentsize)) {
        result.status = SelfParseStatus::InvalidElfLayout;
        result.detail = "Embedded ELF program-header table is invalid.";
        return result;
    }

    // Rebuild the ELF header and PHDR table at their ELF-declared offsets.
    if (elfPhoff > outputLimit ||
        static_cast<std::uint64_t>(phnum) * phentsize > outputLimit - elfPhoff ||
        elfPhoff + static_cast<std::uint64_t>(phnum) * phentsize < ehsize) {
        result.status = SelfParseStatus::InvalidElfLayout;
        result.detail = "Reconstructed ELF header table exceeds the output budget.";
        return result;
    }
    std::size_t outputSize = static_cast<std::size_t>(
        std::max<std::uint64_t>(ehsize, elfPhoff + static_cast<std::uint64_t>(phnum) * phentsize));
    result.elf.assign(outputSize, 0);
    std::copy(eh, eh + ehsize, result.elf.begin());
    SelfPutBe64(result.elf, 40U, 0U); // Section table is not required by the current loader.
    SelfPutBe16(result.elf, 60U, 0U);
    SelfPutBe16(result.elf, 62U, 0U);
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const std::uint64_t phAt = programHeaderOffset + static_cast<std::uint64_t>(i) * phentsize;
        const std::uint8_t* ph = bytes.data() + static_cast<std::size_t>(phAt);
        const std::size_t dst = static_cast<std::size_t>(elfPhoff + static_cast<std::uint64_t>(i) * phentsize);
        if (dst > outputLimit || phentsize > outputLimit - dst) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "Reconstructed program-header table exceeds the output budget.";
            result.elf.clear();
            return result;
        }
        if (result.elf.size() < dst + phentsize) result.elf.resize(dst + phentsize, 0);
        std::copy(ph, ph + phentsize, result.elf.begin() + static_cast<std::ptrdiff_t>(dst));
    }

    for (std::uint16_t i = 0; i < phnum; ++i) {
        const std::uint64_t phAt = programHeaderOffset + static_cast<std::uint64_t>(i) * phentsize;
        const std::uint8_t* ph = bytes.data() + static_cast<std::size_t>(phAt);
        if (SelfBe32(ph) != 1U) continue; // PT_LOAD only
        const std::uint64_t fileOffset = SelfBe64(ph + 8U);
        const std::uint64_t fileBytes = SelfBe64(ph + 32U);
        const std::uint64_t memoryBytes = SelfBe64(ph + 40U);
        const std::uint64_t extDelta = static_cast<std::uint64_t>(i) * 32U;
        if (segmentTableOffset > std::numeric_limits<std::uint64_t>::max() - extDelta) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "SELF segment-extension table offset overflows.";
            result.elf.clear();
            return result;
        }
        const std::uint64_t extAt = segmentTableOffset + extDelta;
        if (!rangeFits(extAt, 32U) || fileBytes > memoryBytes ||
            fileOffset > outputLimit || fileBytes > outputLimit - fileOffset) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "SELF PT_LOAD or segment-extension range is invalid.";
            result.elf.clear();
            return result;
        }
        const std::uint8_t* segment = bytes.data() + static_cast<std::size_t>(extAt);
        const std::uint64_t dataOffset = SelfBe64(segment);
        const std::uint64_t dataSize = SelfBe64(segment + 8U);
        const std::uint32_t compression = SelfBe32(segment + 16U);
        // A PT_LOAD with no file bytes is a legitimate zero-fill segment.
        // If the ELF declares file bytes, however, silently skipping a missing
        // SELF payload would produce a truncated ELF that looks successfully loaded.
        if (fileBytes == 0U) {
            if (dataSize != 0U) {
                result.status = SelfParseStatus::InvalidElfLayout;
                result.detail = "SELF provides payload bytes for an empty PT_LOAD segment.";
                result.elf.clear();
                return result;
            }
            continue;
        }
        if (dataSize == 0U || dataOffset < headerSize) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "SELF PT_LOAD payload is missing or overlaps the SELF header.";
            result.elf.clear();
            return result;
        }
        // Debug/fSELF has no metadata encryption layer. The extension's
        // encryption status is not a retail key/decryption instruction here.
        if (compression != 1U) {
            result.status = SelfParseStatus::UnsupportedCompression;
            result.detail = "Debug SELF contains a compressed segment; zlib reconstruction is not integrated yet.";
            result.elf.clear();
            return result;
        }
        if (dataSize != fileBytes || !rangeFits(dataOffset, dataSize)) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "SELF segment data is truncated or outside the file.";
            result.elf.clear();
            return result;
        }
        const std::uint64_t end = fileOffset + dataSize;
        if (end > outputLimit) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "Reconstructed PT_LOAD data exceeds the output budget.";
            result.elf.clear();
            return result;
        }
        if (result.elf.size() < end) result.elf.resize(static_cast<std::size_t>(end), 0);
        std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(dataOffset),
                  bytes.begin() + static_cast<std::ptrdiff_t>(dataOffset + dataSize),
                  result.elf.begin() + static_cast<std::ptrdiff_t>(fileOffset));
        if (dataSize > std::numeric_limits<std::size_t>::max() - result.loadedBytes) {
            result.status = SelfParseStatus::InvalidElfLayout;
            result.detail = "SELF PT_LOAD byte count overflow.";
            result.elf.clear();
            return result;
        }
        result.loadedBytes += static_cast<std::size_t>(dataSize);
    }

    result.entry = entry;
    result.status = SelfParseStatus::Ready;
    result.detail = "Unencrypted, uncompressed debug SELF reconstructed to a PPC64 ELF; retail SELF is not supported.";
    return result;
}
} // namespace spx3::loader
