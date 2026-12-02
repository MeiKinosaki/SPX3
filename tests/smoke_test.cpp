#include "param_sfo.h"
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
    const std::string keys = std::string("TITLE\0TITLE_ID\0", 15);
    const std::string title = std::string("Sample PS3 Game\0", 16);
    const std::string serial = std::string("BLUS12345\0", 10);
    const size_t key_table = 52;
    const size_t data_table = key_table + keys.size();
    std::vector<unsigned char> b(data_table + title.size() + serial.size(), 0);
    Put32(b, 0, 0x46535000U);
    Put32(b, 8, static_cast<uint32_t>(key_table));
    Put32(b, 12, static_cast<uint32_t>(data_table));
    Put32(b, 16, 2);
    Put16(b, 20, 0); Put32(b, 24, static_cast<uint32_t>(title.size()));
    Put32(b, 28, static_cast<uint32_t>(title.size())); Put32(b, 32, 0);
    Put16(b, 36, 6); Put32(b, 40, static_cast<uint32_t>(serial.size()));
    Put32(b, 44, static_cast<uint32_t>(serial.size())); Put32(b, 48, static_cast<uint32_t>(title.size()));
    for (size_t i = 0; i < keys.size(); ++i) b[key_table + i] = static_cast<unsigned char>(keys[i]);
    for (size_t i = 0; i < title.size(); ++i) b[data_table + i] = static_cast<unsigned char>(title[i]);
    for (size_t i = 0; i < serial.size(); ++i) b[data_table + title.size() + i] = static_cast<unsigned char>(serial[i]);
    return b;
}
}
int main() {
    const auto parsed = spx3::ParseParamSfo(MakeFixture());
    if (parsed.title != "Sample PS3 Game" || parsed.title_id != "BLUS12345") return EXIT_FAILURE;
    if (!spx3::ParseParamSfo({}).title.empty()) return EXIT_FAILURE;
    auto truncated = MakeFixture();
    truncated.resize(30);
    const auto bad = spx3::ParseParamSfo(truncated);
    if (!bad.title.empty() || !bad.title_id.empty()) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
