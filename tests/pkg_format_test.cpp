#include "ps3_pkg.h"
#include "game_format.h"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {
void Put16(std::vector<std::uint8_t>& b, std::size_t p, std::uint16_t v) {
    b[p] = static_cast<std::uint8_t>(v >> 8U);
    b[p + 1] = static_cast<std::uint8_t>(v);
}
void Put32(std::vector<std::uint8_t>& b, std::size_t p, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) b[p + i] = static_cast<std::uint8_t>(v >> ((3U - i) * 8U));
}
void Put64(std::vector<std::uint8_t>& b, std::size_t p, std::uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) b[p + i] = static_cast<std::uint8_t>(v >> ((7U - i) * 8U));
}
}
int main() {
    std::vector<std::uint8_t> bytes(0x100U, 0);
    bytes[0] = 0x7f; bytes[1] = 'P'; bytes[2] = 'K'; bytes[3] = 'G';
    bytes[4] = 1; bytes[5] = 0;
    Put16(bytes, 6, 0);
    Put32(bytes, 8, 0xc0);
    Put64(bytes, 12, bytes.size());
    Put32(bytes, 20, 0);
    Put64(bytes, 24, 0x40);
    Put64(bytes, 32, 0xc0);
    Put64(bytes, 40, 0x40);
    const char id[] = "UP0001-BLUS12345_00-SAMPLE000000000";
    for (std::size_t i = 0; i + 1 < sizeof(id); ++i) bytes[48 + i] = static_cast<std::uint8_t>(id[i]);
    Put64(bytes, 24, 0x200); // Expanded content may exceed the container size.\n    const auto parsed = spx3::pkg::Inspect(bytes);
    if (parsed.status != spx3::pkg::Status::ReadyForMetadata ||
        parsed.content_id != id || parsed.package_size != bytes.size() ||
        !parsed.payload_decryption_required) return 1;
    auto truncated = bytes; truncated.resize(0x40);
    if (spx3::pkg::Inspect(truncated).status != spx3::pkg::Status::TruncatedHeader) return 2;
    auto badRange = bytes; Put64(badRange, 32, 0xf0);
    if (spx3::pkg::Inspect(badRange).status != spx3::pkg::Status::InvalidRanges) return 3;
    auto wrongSize = bytes;
    if (spx3::pkg::Inspect(wrongSize, bytes.size() + 1).status != spx3::pkg::Status::InvalidRanges) return 4;
    if (spx3::pkg::Inspect({1,2,3,4}).status != spx3::pkg::Status::NotPkg) return 5;
    if (spx3::ClassifyGameFile(L"disc.iso") != spx3::GameFileFormat::Iso) return 6;
    if (spx3::ClassifyGameFile(L"boot.self") != spx3::GameFileFormat::Self) return 7;
    if (spx3::ClassifyGameFile(L"boot.elf") != spx3::GameFileFormat::Elf) return 8;
    if (spx3::ClassifyGamePath(L"F:\\Games\\Title\\PS3_GAME") != spx3::GameFileFormat::Folder) return 9;
    if (spx3::ClassifyGameFile(L"update.pkg") != spx3::GameFileFormat::Pkg) return 10;
    const auto temp = std::filesystem::temp_directory_path() / "spx3_pkg_header_test.pkg";
    {
        std::ofstream out(temp, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out) return 11;
    }
    const auto fromDisk = spx3::pkg::InspectFile(temp);
    std::error_code ec;
    std::filesystem::remove(temp, ec);
    if (fromDisk.status != spx3::pkg::Status::ReadyForMetadata ||
        fromDisk.content_id != parsed.content_id) return 12;
    std::puts("PS3 package and format-dispatch tests passed.");
    return 0;
}
