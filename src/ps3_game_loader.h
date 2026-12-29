#pragma once
#include "elf_loader.h"
#include "param_sfo.h"
#include "ps3_address_space.h"
#include "self_container.h"
#include "ps3_pkg.h"
#include "ps3_iso.h"
#include "ps3_udf.h"
#include "ppu_interpreter.h"
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace spx3::loader {
enum class GameLoadStatus {
    ReadyForPpu, MissingExecutable, IoError, UnsupportedEncryptedSelf, UnsupportedPackage,
    InvalidElf, AddressNotMapped, InvalidEntryPoint, MemoryLimit
};
struct GameLoadResult {
    GameLoadStatus status = GameLoadStatus::IoError;
    std::filesystem::path executable;
    ParamSfoMetadata metadata;
    std::string content_id;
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

inline bool InitializePpuProcessContext(memory::AddressSpace& addressSpace,
                                        ppu::State& state,
                                        const std::filesystem::path& executable,
                                        std::uint64_t entry) {
    constexpr std::uint64_t stackSize = 1024ULL * 1024ULL;
    std::uint32_t stackBase32 = 0;
    if (!addressSpace.Allocate(stackSize, stackSize, stackBase32)) return false;
    const std::uint64_t stackBase = stackBase32;
    const std::uint64_t stackTop = stackBase + stackSize;
    const std::string argument = executable.filename().u8string();
    if (argument.empty() || argument.size() > 4096) {
        addressSpace.Free(stackBase);
        return false;
    }
    const std::uint64_t argumentAddress = stackTop - 4096;
    const std::uint64_t stackPointer = (argumentAddress - 64ULL) & ~15ULL;
    const auto write64 = [&addressSpace](std::uint64_t address, std::uint64_t value) {
        const std::uint8_t bytes[8] = {
            static_cast<std::uint8_t>(value >> 56), static_cast<std::uint8_t>(value >> 48),
            static_cast<std::uint8_t>(value >> 40), static_cast<std::uint8_t>(value >> 32),
            static_cast<std::uint8_t>(value >> 24), static_cast<std::uint8_t>(value >> 16),
            static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)
        };
        return addressSpace.Write(address, bytes, sizeof(bytes));
    };
    std::vector<std::uint8_t> argumentBytes(argument.begin(), argument.end());
    argumentBytes.push_back(0);
    if (!addressSpace.Write(argumentAddress, argumentBytes.data(), argumentBytes.size()) ||
        !write64(stackPointer, 0) ||
        !write64(stackPointer + 8, argumentAddress) ||
        !write64(stackPointer + 16, 0) ||
        !write64(stackPointer + 24, 0) ||
        !write64(stackPointer + 32, 0) ||
        !write64(stackPointer + 40, 0)) {
        addressSpace.Free(stackBase);
        return false;
    }
    state = ppu::State{};
    state.pc = entry;
    state.gpr[1] = stackPointer;
    state.gpr[3] = 1;
    state.gpr[4] = stackPointer + 8;
    state.gpr[5] = stackPointer + 24;
    state.lr = 0;
    return true;
}
inline std::filesystem::path ResolvePs3GameRoot(std::filesystem::path selectedPath) {
    std::error_code ec;
    const auto isComponent = [](const std::filesystem::path& path, const wchar_t* expected) {
        std::wstring value = path.filename().wstring();
        for (wchar_t& ch : value) ch = static_cast<wchar_t>(std::towupper(ch));
        return value == expected;
    };
    if (std::filesystem::is_regular_file(selectedPath, ec) ||
        isComponent(selectedPath, L"EBOOT.BIN") ||
        isComponent(selectedPath, L"EBOOT.ELF"))
        selectedPath = selectedPath.parent_path();
    if (isComponent(selectedPath, L"USRDIR"))
        selectedPath = selectedPath.parent_path();
    if (isComponent(selectedPath, L"PS3_GAME"))
        selectedPath = selectedPath.parent_path();
    return selectedPath;
}

inline GameLoadResult LoadPs3GameExecutable(const std::filesystem::path& selectedPath,
                                             memory::AddressSpace& addressSpace,
                                             ppu::State& cpuState) {
    GameLoadResult result;
    if (std::filesystem::is_regular_file(selectedPath)) {
        const auto package = pkg::InspectFile(selectedPath);
        if (package.status != pkg::Status::NotPkg) {
            result.status = GameLoadStatus::UnsupportedPackage;
            result.content_id = package.content_id;
            result.detail = package.status == pkg::Status::ReadyForMetadata
                ? package.detail
                : "PKG rejected: " + package.detail;
            return result;
        }
    }
    std::error_code ec;
    const std::filesystem::path root = ResolvePs3GameRoot(selectedPath);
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
    std::vector<std::pair<std::uint64_t, std::uint64_t>> loadRanges;
    loadRanges.reserve(image.loadSegments.size());
    for (const auto& segment : image.loadSegments)
        loadRanges.emplace_back(segment.virtualAddress, segment.memorySize);
    if (!addressSpace.CanCommitRanges(loadRanges)) {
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
    std::vector<memory::AddressSpace::PageSnapshot> pageSnapshots;
    if (!addressSpace.SnapshotCommittedPages(loadRanges, pageSnapshots)) {
        for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to snapshot pre-existing guest pages for a safe load transaction.";
        return result;
    }
    std::vector<std::uint64_t> committedPages;
    if (!addressSpace.CommitRanges(loadRanges, committedPages)) {
        addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
        for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to commit all ELF PT_LOAD pages atomically.";
        return result;
    }
    // Populate PT_LOAD file data and explicitly zero each BSS tail. Chunking avoids
    // allocating a second buffer proportional to the largest segment on low-memory PCs.
    const std::vector<std::uint8_t> zeroes(64U * 1024U, 0);
    for (const auto& segment : image.loadSegments) {
        if (segment.fileSize && !addressSpace.Write(segment.virtualAddress,
                bytes.data() + static_cast<std::size_t>(segment.fileOffset),
                static_cast<std::size_t>(segment.fileSize))) {
            addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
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
                addressSpace.RestorePageSnapshots(pageSnapshots);
                addressSpace.RollbackCommittedPages(committedPages);
                for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
                result.status = GameLoadStatus::MemoryLimit;
                result.detail = "Guest memory commit limit prevented zero-filling a PT_LOAD BSS range.";
                return result;
            }
            cleared += count;
        }
    }
    if (!InitializePpuProcessContext(addressSpace, cpuState, result.executable, image.entry)) {
        // Roll back only pages created by this load if stack construction fails.
        addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
        for (const auto base : reservedSegments) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to allocate and construct the PPU process initial stack.";
        return result;
    }
    result.entry = image.entry;
    result.loadedBytes = total;
    result.status = GameLoadStatus::ReadyForPpu;
    result.detail = "Plain PPC64 ELF segments mapped; PPU entry point initialized. This is not a game boot: SELF, relocations, firmware, syscalls, SPU and RSX are still required.";
    return result;
}

inline GameLoadResult LoadPs3GameIso(const std::filesystem::path& isoPath,
                                     memory::AddressSpace& addressSpace,
                                     ppu::State& cpuState) {
    GameLoadResult result;
    result.executable = isoPath;
    std::ifstream image(isoPath, std::ios::binary | std::ios::ate);
    if (!image) {
        result.status = GameLoadStatus::IoError;
        result.detail = "Could not open PS3 ISO image.";
        return result;
    }
    const auto end = image.tellg();
    if (end < 0) {
        result.status = GameLoadStatus::IoError;
        result.detail = "Could not determine PS3 ISO image size.";
        return result;
    }
    const std::uint64_t imageSize = static_cast<std::uint64_t>(end);
    const IsoReadAt readAt = [&isoPath, imageSize](std::uint64_t offset, std::size_t length,
                                                   std::vector<unsigned char>& out) {
        if (offset > imageSize || length > imageSize - offset ||
            offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
            return false;
        std::ifstream in(isoPath, std::ios::binary);
        if (!in) return false;
        in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!in) return false;
        out.resize(length);
        if (length) in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length));
        return in.good() || in.gcount() == static_cast<std::streamsize>(length);
    };
    IsoFileEntry executable, sfo;
    std::vector<unsigned char> bytes;
    bool extracted = false;
    bool usedUdf = false;
    if (FindPs3IsoExecutable(readAt, imageSize, executable, &sfo)) {
        std::vector<unsigned char> sfoBytes;
        if (ReadIsoFileEntry(readAt, imageSize, sfo, sfoBytes, 4U * 1024U * 1024U))
            result.metadata = ParseParamSfo(sfoBytes);
        extracted = ReadIsoFileEntry(readAt, imageSize, executable, bytes);
    } else {
        UdfVolume udf;
        if (udf.Open(readAt, imageSize)) {
            UdfFileEntry udfExecutable, udfSfo;
            if (udf.FindFile("PS3_GAME/PARAM.SFO", udfSfo)) {
                std::vector<unsigned char> sfoBytes;
                if (udf.ReadFile(udfSfo, sfoBytes, 4U * 1024U * 1024U))
                    result.metadata = ParseParamSfo(sfoBytes);
            }
            // Prefer the usual PS3 EBOOT.BIN name, but do not let a
            // present yet unreadable BIN entry hide a usable plain ELF.
            if (udf.FindFile("PS3_GAME/USRDIR/EBOOT.BIN", udfExecutable))
                extracted = udf.ReadFile(udfExecutable, bytes);
            if (!extracted &&
                udf.FindFile("PS3_GAME/USRDIR/EBOOT.ELF", udfExecutable))
                extracted = udf.ReadFile(udfExecutable, bytes);
            usedUdf = extracted;
        }
    }
    if (!extracted) {
        result.status = GameLoadStatus::MissingExecutable;
        result.detail = "Could not extract PS3_GAME/USRDIR/EBOOT.BIN or EBOOT.ELF using ISO9660 or UDF.";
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
    Elf64Image elf;
    if (!ParsePpuElf64(bytes, elf)) {
        result.status = GameLoadStatus::InvalidElf;
        result.detail = "ISO executable is not a supported plain PPC64 ELF; commercial SELF decryption is unavailable.";
        return result;
    }
    bool executableEntry = false;
    std::size_t total = 0;
    for (const auto& segment : elf.loadSegments) {
        if (segment.memorySize > std::numeric_limits<std::size_t>::max() - total) {
            result.status = GameLoadStatus::MemoryLimit; result.detail = "ELF segment size overflow."; return result;
        }
        total += static_cast<std::size_t>(segment.memorySize);
        if ((segment.flags & 1U) && elf.entry >= segment.virtualAddress &&
            elf.entry - segment.virtualAddress < segment.memorySize) executableEntry = true;
        if (!addressSpace.IsMapped(segment.virtualAddress, static_cast<std::size_t>(segment.memorySize),
                                   memory::Access::Write)) {
            result.status = GameLoadStatus::AddressNotMapped;
            result.detail = "ISO executable PT_LOAD segment is outside mapped guest memory.";
            return result;
        }
    }
    if (!executableEntry || (elf.entry & 3U)) {
        result.status = GameLoadStatus::InvalidEntryPoint;
        result.detail = "ELF entry point is invalid or not executable.";
        return result;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> loadRanges;
    loadRanges.reserve(elf.loadSegments.size());
    for (const auto& segment : elf.loadSegments)
        loadRanges.emplace_back(segment.virtualAddress, segment.memorySize);
    if (!addressSpace.CanCommitRanges(loadRanges)) {
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "ELF exceeds the remaining guest-memory budget.";
        return result;
    }
    std::vector<std::uint64_t> reservations;
    for (const auto& segment : elf.loadSegments) {
        if (!addressSpace.ReserveRange(segment.virtualAddress, segment.memorySize)) {
            for (auto base : reservations) addressSpace.UnreserveRange(base);
            result.status = GameLoadStatus::AddressNotMapped;
            result.detail = "Could not reserve ISO executable PT_LOAD ranges.";
            return result;
        }
        reservations.push_back(segment.virtualAddress);
    }
    std::vector<memory::AddressSpace::PageSnapshot> pageSnapshots;
    if (!addressSpace.SnapshotCommittedPages(loadRanges, pageSnapshots)) {
        for (const auto base : reservations) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to snapshot pre-existing guest pages for a safe ISO load transaction.";
        return result;
    }
    std::vector<std::uint64_t> committedPages;
    if (!addressSpace.CommitRanges(loadRanges, committedPages)) {
        addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
        for (auto base : reservations) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to commit all ISO PT_LOAD pages atomically.";
        return result;
    }
    const std::vector<std::uint8_t> zeroes(64U * 1024U, 0);
    for (const auto& segment : elf.loadSegments) {
        if (segment.fileSize && !addressSpace.Write(segment.virtualAddress,
            bytes.data() + static_cast<std::size_t>(segment.fileOffset),
            static_cast<std::size_t>(segment.fileSize))) {
            addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
            for (auto base : reservations) addressSpace.UnreserveRange(base);
            result.status = GameLoadStatus::MemoryLimit;
            result.detail = "Guest memory limit while mapping ISO executable.";
            return result;
        }
        std::uint64_t cleared = segment.fileSize;
        while (cleared < segment.memorySize) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(
                zeroes.size(), segment.memorySize - cleared));
            if (!addressSpace.Write(segment.virtualAddress + cleared, zeroes.data(), count)) {
                addressSpace.RestorePageSnapshots(pageSnapshots);
                addressSpace.RollbackCommittedPages(committedPages);
                for (auto base : reservations) addressSpace.UnreserveRange(base);
                result.status = GameLoadStatus::MemoryLimit;
                result.detail = "Guest memory limit while clearing ISO executable BSS.";
                return result;
            }
            cleared += count;
        }
    }
    if (!InitializePpuProcessContext(addressSpace, cpuState, result.executable, elf.entry)) {
        // Keep ISO loading transactional when PPU stack construction fails.
        addressSpace.RestorePageSnapshots(pageSnapshots);
        addressSpace.RollbackCommittedPages(committedPages);
        for (auto base : reservations) addressSpace.UnreserveRange(base);
        result.status = GameLoadStatus::MemoryLimit;
        result.detail = "Unable to allocate and construct the PPU process initial stack.";
        return result;
    }
    result.entry = elf.entry;
    result.loadedBytes = total;
    result.status = GameLoadStatus::ReadyForPpu;
    result.detail = usedUdf
        ? "Executable extracted from UDF and mapped into guest memory. Commercial SELF, relocations, firmware, LV2, SPU and RSX remain incomplete."
        : "Executable extracted from ISO9660 and mapped into guest memory. Commercial SELF, relocations, firmware, LV2, SPU and RSX remain incomplete.";
    return result;
}

} // namespace spx3::loader