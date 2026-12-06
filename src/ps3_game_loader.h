#pragma once
#include "elf_loader.h"
#include "param_sfo.h"
#include "ps3_address_space.h"
#include "self_container.h"
#include "ppu_interpreter.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace spx3::loader {
enum class GameLoadStatus {
    ReadyForPpu, MissingExecutable, IoError, UnsupportedEncryptedSelf,
    InvalidElf, AddressNotMapped, InvalidEntryPoint, MemoryLimit
};
struct GameLoadResult {
    GameLoadStatus status = GameLoadStatus::IoError;
    std::filesystem::path executable;
    ParamSfoMetadata metadata;
    std::uint64_t entry = 0;
    std::size_t loadedBytes = 0;
    std::string detail;
};
inline bool ReadExecutableFile(const std::filesystem::path& path,
                               std::vector<std::uint8_t>& bytes,
                               std::size_t limit = 256U * 1024U * 1024U) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const auto end = file.tellg();
    if (end <= 0 || static_cast<std::uint64_t>(end) > limit) return false;
    bytes.resize(static_cast<std::size_t>(end));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return file.good() || file.gcount() == static_cast<std::streamsize>(bytes.size());
}
inline GameLoadResult LoadPs3GameExecutable(const std::filesystem::path& selectedPath,
                                             memory::AddressSpace& addressSpace,
                                             ppu::State& cpuState) {
    GameLoadResult result;
    std::error_code ec;
    std::filesystem::path root = selectedPath;
    if (std::filesystem::is_regular_file(root, ec)) root = root.parent_path();
    if (root.filename() == "PS3_GAME") root = root.parent_path();
    const auto sfo = root / "PS3_GAME" / "PARAM.SFO";
    std::vector<unsigned char> sfoBytes;
    if (std::filesystem::is_regular_file(sfo, ec)) {
        std::ifstream in(sfo, std::ios::binary | std::ios::ate);
        const auto n = in ? in.tellg() : std::streampos(-1);
        if (n > 0 && static_cast<std::uint64_t>(n) <= 4U * 1024U * 1024U) {
            sfoBytes.resize(static_cast<std::size_t>(n));
            in.seekg(0); in.read(reinterpret_cast<char*>(sfoBytes.data()), n);
            if (in || in.gcount() == n) result.metadata = ParseParamSfo(sfoBytes);
        }
    }
    if (std::filesystem::is_regular_file(selectedPath, ec)) result.executable = selectedPath;
    else {
        const auto bin = root / "PS3_GAME" / "USRDIR" / "EBOOT.BIN";
        const auto elf = root / "PS3_GAME" / "USRDIR" / "EBOOT.ELF";
        if (std::filesystem::is_regular_file(bin, ec)) result.executable = bin;
        else if (std::filesystem::is_regular_file(elf, ec)) result.executable = elf;
    }
    if (result.executable.empty()) {
        result.status = GameLoadStatus::MissingExecutable;
        result.detail = "PS3_GAME/USRDIR/EBOOT.BIN or EBOOT.ELF was not found.";
        return result;
    }
    std::vector<std::uint8_t> bytes;
    if (!ReadExecutableFile(result.executable, bytes)) {
        result.status = GameLoadStatus::IoError;
        result.detail = "Executable could not be read or exceeds the 256 MiB loader limit.";
        return result;
    }
    if (bytes.size() >= 4 && bytes[0] == 0x53 && bytes[1] == 0x43 &&
        bytes[2] == 0x45 && bytes[3] == 0x00) {
        auto self = ReconstructDebugSelfElf(bytes);
        if (self.status != SelfParseStatus::Ready) {
            result.status = GameLoadStatus::UnsupportedEncryptedSelf;
            result.detail = self.detail;
            return result;
        }
        bytes = std::move(self.elf);
    }
    Elf64Image image;
    if (!ParsePpuElf64(bytes, image)) {
        result.status = GameLoadStatus::InvalidElf;
        result.detail = "File is not a supported big-endian PPC64 ET_EXEC ELF. SELF decryption is not attempted.";
        return result;
    }
    bool executableEntry = false;
    std::size_t total = 0;
    for (const auto& segment : image.loadSegments) {
        if (segment.memorySize > std::numeric_limits<std::size_t>::max() - total) {
            result.status = GameLoadStatus::MemoryLimit; result.detail = "Segment size overflow."; return result;
        }
        total += static_cast<std::size_t>(segment.memorySize);
        if (segment.flags & 1U) {
            if (image.entry >= segment.virtualAddress &&
                image.entry - segment.virtualAddress < segment.memorySize) executableEntry = true;
        }
        if (!addressSpace.IsMapped(segment.virtualAddress,
                static_cast<std::size_t>(segment.memorySize), memory::Access::Write)) {
            result.status = GameLoadStatus::AddressNotMapped;
            result.detail = "ELF PT_LOAD segment lies outside the currently mapped guest address regions.";
            return result;
        }
    }
    if (!executableEntry || (image.entry & 3U)) {
        result.status = GameLoadStatus::InvalidEntryPoint;
        result.detail = "ELF entry point is not aligned or is not inside an executable PT_LOAD segment.";
        return result;
    }
    if (total > addressSpace.MaximumCommittedBytes() -
            std::min(addressSpace.CommittedBytes(), addressSpace.MaximumCommittedBytes())) {
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "PT_LOAD memory requirement exceeds the remaining guest-memory commit budget.";
        return result;
    }
    // Reserve every PT_LOAD virtual range before writing bytes. The LV2 allocator
    // must never hand a game allocation over its executable or data segments.
    std::vector<std::uint64_t> reservedSegments;
    reservedSegments.reserve(image.loadSegments.size());
    for (const auto& segment : image.loadSegments) {
        if (!addressSpace.ReserveRange(segment.virtualAddress, segment.memorySize)) {
            for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
            result.status = GameLoadStatus::AddressNotMapped;
            result.detail = "ELF PT_LOAD range overlaps an existing reservation or cannot be reserved.";
            return result;
        }
        reservedSegments.push_back(segment.virtualAddress);
    }
    // Populate PT_LOAD file data and explicitly zero each BSS tail. Chunking avoids
    // allocating a second buffer proportional to the largest segment on low-memory PCs.
    const std::vector<std::uint8_t> zeroes(64U * 1024U, 0);
    for (const auto& segment : image.loadSegments) {
        if (segment.fileSize && !addressSpace.Write(segment.virtualAddress,
                bytes.data() + static_cast<std::size_t>(segment.fileOffset),
                static_cast<std::size_t>(segment.fileSize))) {
            for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
            result.status = GameLoadStatus::MemoryLimit;
            result.detail = "Guest memory commit limit prevented loading a PT_LOAD segment.";
            return result;
        }
        std::uint64_t cleared = segment.fileSize;
        while (cleared < segment.memorySize) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(
                zeroes.size(), segment.memorySize - cleared));
            if (!addressSpace.Write(segment.virtualAddress + cleared, zeroes.data(), count)) {
                for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
                result.status = GameLoadStatus::MemoryLimit;
                result.detail = "Guest memory commit limit prevented zero-filling a PT_LOAD BSS range.";
                return result;
            }
            cleared += count;
        }
    }
    cpuState = ppu::State{};
    cpuState.pc = image.entry;
    result.entry = image.entry;
    result.loadedBytes = total;
    result.status = GameLoadStatus::ReadyForPpu;
    result.detail = "Plain PPC64 ELF segments mapped; PPU entry point initialized. This is not a game boot: SELF, relocations, firmware, syscalls, SPU and RSX are still required.";
    return result;
}
} // namespace spx3::loader
