#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace spx3::loader {
struct Elf64Segment {
    std::uint64_t fileOffset=0, virtualAddress=0, fileSize=0, memorySize=0, alignment=0;
    std::uint32_t flags=0;
};
struct Elf64Image {
    std::uint64_t entry=0;
    std::vector<Elf64Segment> loadSegments;
};
inline std::uint16_t Be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((std::uint16_t(p[0])<<8U)|p[1]);
}
inline std::uint32_t Be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t(p[0])<<24U)|(std::uint32_t(p[1])<<16U)|(std::uint32_t(p[2])<<8U)|p[3];
}
inline std::uint64_t Be64(const std::uint8_t* p) noexcept {
    return (std::uint64_t(Be32(p))<<32U)|Be32(p+4);
}
// Parses the public ELF64 big-endian PPC64 container structure. It does not
// decrypt SELF, relocate segments, map memory, or execute the entry point.
inline bool ParsePpuElf64(const std::vector<std::uint8_t>& bytes, Elf64Image& out) {
    if (bytes.size()<64 || bytes[0]!=0x7FU || bytes[1]!='E' || bytes[2]!='L' || bytes[3]!='F' ||
        bytes[4]!=2U || bytes[5]!=2U || bytes[6]!=1U) return false;
    if (Be16(bytes.data()+16)!=2U || Be16(bytes.data()+18)!=21U || Be32(bytes.data()+20)!=1U) return false;
    const std::uint64_t entry=Be64(bytes.data()+24);
    const std::uint64_t phoff=Be64(bytes.data()+32);
    const std::uint16_t ehsize=Be16(bytes.data()+52);
    const std::uint16_t phentsize=Be16(bytes.data()+54);
    const std::uint16_t phnum=Be16(bytes.data()+56);
    if(ehsize<64U || phentsize<56U || phnum==0U || phoff>bytes.size()) return false;
    if(static_cast<std::uint64_t>(phnum)>(std::numeric_limits<std::uint64_t>::max()-phoff)/phentsize) return false;
    const std::uint64_t tableEnd=phoff+static_cast<std::uint64_t>(phnum)*phentsize;
    if(tableEnd>bytes.size()) return false;
    Elf64Image parsed; parsed.entry=entry;
    for(std::uint16_t i=0;i<phnum;++i) {
        const auto* p=bytes.data()+static_cast<std::size_t>(phoff+static_cast<std::uint64_t>(i)*phentsize);
        if(Be32(p)!=1U) continue;
        Elf64Segment seg;
        seg.flags=Be32(p+4); seg.fileOffset=Be64(p+8); seg.virtualAddress=Be64(p+16);
        seg.fileSize=Be64(p+32); seg.memorySize=Be64(p+40); seg.alignment=Be64(p+48);
        if (seg.fileSize > seg.memorySize || seg.fileOffset > bytes.size() ||
            seg.fileSize > bytes.size() - seg.fileOffset ||
            seg.virtualAddress > std::numeric_limits<std::uint64_t>::max() - seg.memorySize)
            return false;
        // ELF p_align must be 0/1 or a power of two, and PT_LOAD file/virtual
        // offsets must be congruent at that alignment.
        if (seg.alignment > 1U) {
            if ((seg.alignment & (seg.alignment - 1U)) != 0U ||
                (seg.virtualAddress % seg.alignment) != (seg.fileOffset % seg.alignment))
                return false;
        }
        if (seg.memorySize == 0U) continue;
        const auto newEnd = seg.virtualAddress + seg.memorySize;
        for (const auto& prior : parsed.loadSegments) {
            const auto priorEnd = prior.virtualAddress + prior.memorySize;
            if (seg.virtualAddress < priorEnd && prior.virtualAddress < newEnd)
                return false;
        }
        parsed.loadSegments.push_back(seg);
    }
    if (parsed.loadSegments.empty()) return false;
    out=static_cast<Elf64Image&&>(parsed);
    return true;
}
} // namespace spx3::loader
