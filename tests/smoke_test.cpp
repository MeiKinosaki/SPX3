#include "param_sfo.h"
#include "ps3_iso.h"
#include "ps3_iso_metadata.h"
#include "memory_budget.h"
#include "ps3_address_space.h"
#include "ppu_interpreter.h"
#include <algorithm>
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
    // Low-memory policy boundaries and overflow-safe image dimension checks.
    if (!spx3::memory::IsWithinLimit(spx3::memory::kMaxIsoReadBytes, spx3::memory::kMaxIsoReadBytes)) return EXIT_FAILURE;
    if (spx3::memory::IsWithinLimit(spx3::memory::kMaxIsoReadBytes + 1, spx3::memory::kMaxIsoReadBytes)) return EXIT_FAILURE;
    if (!spx3::memory::IsSafeImageSize(4096, 4096) || spx3::memory::IsSafeImageSize(32768, 32768)) return EXIT_FAILURE;
    if (spx3::memory::ClampIoChunk(spx3::memory::kMaxIoChunkBytes * 2) != spx3::memory::kMaxIoChunkBytes) return EXIT_FAILURE;
    if (spx3::memory::IsMemoryWarningLevel(spx3::memory::kMemoryWarningBytes - 1)) return EXIT_FAILURE;
    if (!spx3::memory::IsMemoryWarningLevel(spx3::memory::kMemoryWarningBytes)) return EXIT_FAILURE;
    if (spx3::memory::CoverCacheLimitForWorkingSet(0) != spx3::memory::kMaxCachedCoverBitmaps) return EXIT_FAILURE;
    if (spx3::memory::CoverCacheLimitForWorkingSet(spx3::memory::kMemoryWarningBytes) != 32U) return EXIT_FAILURE;
    if (!spx3::memory::UpdateMemoryPressure(false, spx3::memory::kMemoryWarningBytes)) return EXIT_FAILURE;
    if (spx3::memory::UpdateMemoryPressure(true, spx3::memory::kMemoryWarningClearBytes)) return EXIT_FAILURE;
    if (!spx3::memory::UpdateMemoryPressure(true, spx3::memory::kMemoryWarningClearBytes + 1)) return EXIT_FAILURE;
    if (spx3::memory::UpdateMemoryPressure(false, spx3::memory::kMemoryWarningBytes - 1)) return EXIT_FAILURE;
    if (spx3::memory::kMaxCachedCoverBitmaps * spx3::memory::kCoverBitmapBytes > spx3::memory::kMaxCoverCacheBytes) return EXIT_FAILURE;
    spx3::memory::BudgetTracker budget(1024);
    if (!budget.TryAcquire(700) || budget.TryAcquire(400)) return EXIT_FAILURE;
    auto snapshot = budget.Snapshot();
    if (snapshot.tracked_bytes != 700 || snapshot.peak_tracked_bytes != 700 || !snapshot.budget_exceeded) return EXIT_FAILURE;
    budget.Release(300);
    snapshot = budget.Snapshot();
    if (snapshot.tracked_bytes != 400 || snapshot.peak_tracked_bytes != 700) return EXIT_FAILURE;

    const auto parsed = spx3::ParseParamSfo(MakeFixture());
    if (parsed.title != "Sample PS3 Game" || parsed.title_id != "BLUS12345") return EXIT_FAILURE;
    if (parsed.app_version != "01.02" || parsed.category != "DG") return EXIT_FAILURE;
    if (parsed.content_id != "UP0001-BLUS12345_00-SAMPLE000000000") return EXIT_FAILURE;
    if (!spx3::ParseParamSfo({}).title.empty()) return EXIT_FAILURE;
    auto truncated = MakeFixture();
    truncated.resize(30);
    const auto bad = spx3::ParseParamSfo(truncated);
    if (!bad.title.empty() || !bad.title_id.empty()) return EXIT_FAILURE;
    auto invalid_magic = MakeFixture();
    invalid_magic[1] = 0;
    if (!spx3::ParseParamSfo(invalid_magic).title.empty()) return EXIT_FAILURE;
    auto invalid_key_table = MakeFixture();
    Put32(invalid_key_table, 8, 0xFFFFFFFFU);
    if (!spx3::ParseParamSfo(invalid_key_table).title.empty()) return EXIT_FAILURE;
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
        !isoResult.has_volume_descriptor) return EXIT_FAILURE;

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
        !udfResult.has_udf_anchor) return EXIT_FAILURE;

    const auto tooSmall = spx3::InspectPs3Iso(isoProbe, 16 * spx3::kPs3IsoSectorSize);
    if (tooSmall.filesystem != spx3::Ps3IsoFilesystem::Unknown) return EXIT_FAILURE;
    udfProbe[anchor + 4] ^= 0xFF;
    const auto badAnchor = spx3::InspectPs3Iso(udfProbe, udfProbe.size());
    if (badAnchor.filesystem != spx3::Ps3IsoFilesystem::Unknown) return EXIT_FAILURE;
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
        return EXIT_FAILURE;
    auto brokenRead = spx3::FindPs3ParamSfoInIso(
        [](uint64_t, size_t, std::vector<unsigned char>&) { return false; }, disc.size(), sfoEntry);
    if (brokenRead) return EXIT_FAILURE;

    // Parse real PARAM.SFO fixture bytes reached through the ISO directory tree.
    const auto sfoFixture = MakeFixture();
    if (sfoFixture.size() > spx3::kPs3IsoSectorSize) return EXIT_FAILURE;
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
        return EXIT_FAILURE;
    }
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Economy, false) != 24U) return EXIT_FAILURE;
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Performance, false) != 128U) return EXIT_FAILURE;
    if (spx3::memory::CoverCountLimitForProfile(spx3::memory::MemoryProfile::Performance, true) != 32U) return EXIT_FAILURE;
    if (spx3::memory::IsoReadLimitForProfile(spx3::memory::MemoryProfile::Economy) != 4U * 1024U * 1024U) return EXIT_FAILURE;
    if (spx3::memory::IsoReadLimitForProfile(spx3::memory::MemoryProfile::Balanced) != 8U * 1024U * 1024U) return EXIT_FAILURE;

    // PPU interpreter smoke coverage: addi, add, store/load, branch and invalid opcode.
    {
        spx3::ppu::Interpreter cpu(256);
        auto put = [&cpu](std::uint64_t at, std::uint32_t instruction) {
            return cpu.Write32(at, instruction);
        };
        if (!put(0, (14U << 26) | (3U << 21) | 5U)) return EXIT_FAILURE; // addi r3,0,5
        if (!put(4, (14U << 26) | (4U << 21) | 7U)) return EXIT_FAILURE; // addi r4,0,7
        if (!put(8, (31U << 26) | (5U << 21) | (3U << 16) | (4U << 11) | (266U << 1))) return EXIT_FAILURE; // add r5,r3,r4
        if (!put(12, (36U << 26) | (5U << 21) | 64U)) return EXIT_FAILURE; // stw r5,64(0)
        if (!put(16, (32U << 26) | (6U << 21) | 64U)) return EXIT_FAILURE; // lwz r6,64(0)
        if (!put(20, 0x48000008U)) return EXIT_FAILURE; // b +8
        if (!put(24, 0xFFFFFFFFU)) return EXIT_FAILURE; // skipped illegal word
        if (!put(28, 0xFFFFFFFFU)) return EXIT_FAILURE;
        for (int n=0;n<6;++n) if (cpu.Step()!=spx3::ppu::StepResult::Executed) return EXIT_FAILURE;
        if (cpu.state().gpr[3]!=5 || cpu.state().gpr[4]!=7 || cpu.state().gpr[5]!=12 || cpu.state().gpr[6]!=12) return EXIT_FAILURE;
        if (cpu.state().pc!=28) return EXIT_FAILURE;
        if (cpu.Step()!=spx3::ppu::StepResult::InvalidInstruction) return EXIT_FAILURE;
        if (cpu.state().pc!=32) return EXIT_FAILURE;
    }

    // Conditional branch and compare instruction coverage.
    {
        spx3::ppu::Interpreter cpu(128);
        const std::uint32_t cmpwi = (11U << 26) | (3U << 16) | 5U;
        const std::uint32_t bcEq = (16U << 26) | (12U << 21) | (2U << 16) | 8U;
        if (!cpu.Write32(0, cmpwi) || !cpu.Write32(4, bcEq) ||
            !cpu.Write32(8, 0xFFFFFFFFU) || !cpu.Write32(12, 0xFFFFFFFFU)) return EXIT_FAILURE;
        cpu.state().gpr[3] = 5;
        if (cpu.Step() != spx3::ppu::StepResult::Executed) return EXIT_FAILURE;
        if (((cpu.state().cr >> 28) & 0xFU) != 0x2U) return EXIT_FAILURE;
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().pc != 12) return EXIT_FAILURE;
        if (cpu.Step() != spx3::ppu::StepResult::InvalidInstruction) return EXIT_FAILURE;
    }

    // 64-bit PowerPC load/store and byte/halfword access coverage.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().gpr[7] = 0x1122334455667788ULL;
        if (!cpu.Write32(0, (62U << 26) | (7U << 21) | 64U)) return EXIT_FAILURE; // std r7,64(0)
        if (!cpu.Write32(4, (58U << 26) | (8U << 21) | 64U)) return EXIT_FAILURE; // ld r8,64(0)
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.Step()!=spx3::ppu::StepResult::Executed) return EXIT_FAILURE;
        if (cpu.state().gpr[8] != 0x1122334455667788ULL) return EXIT_FAILURE;
        std::uint64_t loaded = 0;
        if (!cpu.Read64(64, loaded) || loaded != cpu.state().gpr[7]) return EXIT_FAILURE;
        if (cpu.Read64(124, loaded)) return EXIT_FAILURE;
    }

    // PPU special-register and rotate-mask tests.
    {
        spx3::ppu::Interpreter cpu(128);
        cpu.state().lr = 0x40;
        // mfspr r9,LR (SPR field encoding is split between bits 11..20)
        const std::uint32_t mflr = (31U << 26) | (9U << 21) | (8U << 16) | (339U << 1);
        if (!cpu.Write32(0, mflr)) return EXIT_FAILURE;
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().gpr[9]!=0x40) return EXIT_FAILURE;
        cpu.state().gpr[3] = 0x000000FFU;
        // rlwinm r4,r3,8,0,31
        const std::uint32_t rlwinm = (21U << 26) | (3U << 21) | (4U << 16) | (8U << 11) | (0U << 6) | (31U << 1);
        if (!cpu.Write32(4, rlwinm)) return EXIT_FAILURE;
        if (cpu.Step()!=spx3::ppu::StepResult::Executed || cpu.state().gpr[4]!=0xFF00U) return EXIT_FAILURE;
    }

    // PPU exception entry and data-address fault reporting.
    {
        spx3::ppu::Interpreter cpu(1024);
        cpu.state().pc = 0x1000;
        const auto result = cpu.Step();
        if (result != spx3::ppu::StepResult::Exception) return EXIT_FAILURE;
        if (cpu.state().pc != 0x300 || cpu.state().srr0 != 0x1000 || cpu.state().dar != 0x1000) return EXIT_FAILURE;
        cpu.state().srr0 = 0x20;
        if (!cpu.Write32(0x300, (19U << 26) | (50U << 1))) return EXIT_FAILURE;
        cpu.state().pc = 0x300;
        if (cpu.Step() != spx3::ppu::StepResult::Executed || cpu.state().pc != 0x20) return EXIT_FAILURE;
    }

    // Sparse PS3 address-space tests.
    {
        spx3::memory::AddressSpace guest;
        std::uint32_t word=0xFFFFFFFFU;
        if(!guest.Read32(0x1000,word)||word!=0){std::fprintf(stderr,"AS1 read zero\\n");return EXIT_FAILURE;}
        if(!guest.Write32(0x1000,0x12345678U)||!guest.Read32(0x1000,word)||word!=0x12345678U){std::fprintf(stderr,"AS2 word=%x\\n",word);return EXIT_FAILURE;}
        const std::uint8_t payload[4]={0xAA,0xBB,0xCC,0xDD};std::uint8_t restored[4]={};
        if(!guest.Write(0x1FFE,payload,4)||!guest.Read(0x1FFE,restored,4)){std::fprintf(stderr,"AS3 cross page\\n");return EXIT_FAILURE;}
        for(unsigned i=0;i<4;++i)if(payload[i]!=restored[i]){std::fprintf(stderr,"AS4 byte %u\\n",i);return EXIT_FAILURE;}
        if(guest.Read32(0x10000000ULL,word)){std::fprintf(stderr,"AS5 unmapped\\n");return EXIT_FAILURE;}
        if(guest.CommittedPageCount()!=2||guest.CommittedBytes()!=2*spx3::memory::AddressSpace::kPageSize){std::fprintf(stderr,"AS6 pages=%zu bytes=%zu\\n",guest.CommittedPageCount(),guest.CommittedBytes());return EXIT_FAILURE;}
        spx3::memory::AddressSpace protectedSpace({{0x1000,0x1000,true,false}});
        const std::uint8_t byte=1;
        if(protectedSpace.Write(0x1000,&byte,1)||!protectedSpace.Read(0x1000,&restored[0],1)){std::fprintf(stderr,"AS7 permissions\\n");return EXIT_FAILURE;}
        spx3::memory::AddressSpace capped({{0x1000,0x10000,true,true}},4096);
        if(!capped.Write(0x1000,&byte,1))return EXIT_FAILURE;
        if(capped.Write(0x2000,&byte,1))return EXIT_FAILURE;
        if(capped.CommittedBytes()!=4096||capped.MaximumCommittedBytes()!=4096)return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
