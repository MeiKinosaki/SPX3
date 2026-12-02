#include "param_sfo.h"
#include "ps3_iso.h"
#include <cstdlib>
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
    return EXIT_SUCCESS;
}
