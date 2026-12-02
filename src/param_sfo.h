#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace spx3 {
struct ParamSfoMetadata {
    std::string title;
    std::string title_id;
    std::string app_version;
    std::string content_id;
    std::string category;
};

inline bool ReadU16(const std::vector<unsigned char>& bytes, size_t offset, uint16_t& value) {
    if (offset > bytes.size() || bytes.size() - offset < 2) return false;
    value = static_cast<uint16_t>(bytes[offset] | (static_cast<uint16_t>(bytes[offset + 1]) << 8));
    return true;
}
inline bool ReadU32(const std::vector<unsigned char>& bytes, size_t offset, uint32_t& value) {
    if (offset > bytes.size() || bytes.size() - offset < 4) return false;
    value = static_cast<uint32_t>(bytes[offset]) |
            (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
            (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
            (static_cast<uint32_t>(bytes[offset + 3]) << 24);
    return true;
}
inline ParamSfoMetadata ParseParamSfo(const std::vector<unsigned char>& bytes) {
    ParamSfoMetadata result;
    uint32_t magic = 0, key_table = 0, data_table = 0, count = 0;
    if (!ReadU32(bytes, 0, magic) || magic != 0x46535000U ||
        !ReadU32(bytes, 8, key_table) || !ReadU32(bytes, 12, data_table) ||
        !ReadU32(bytes, 16, count) || count > 4096) return result;
    if (key_table >= bytes.size() || data_table >= bytes.size()) return result;
    if (count > (bytes.size() - 20) / 16) return result;

    for (uint32_t i = 0; i < count; ++i) {
        const size_t entry = 20 + static_cast<size_t>(i) * 16;
        uint16_t key_offset = 0;
        uint32_t data_length = 0, data_offset = 0;
        if (!ReadU16(bytes, entry, key_offset) ||
            !ReadU32(bytes, entry + 4, data_length) ||
            !ReadU32(bytes, entry + 12, data_offset)) break;
        const size_t key_pos = static_cast<size_t>(key_table) + key_offset;
        const size_t value_pos = static_cast<size_t>(data_table) + data_offset;
        if (key_pos >= bytes.size() || value_pos > bytes.size() ||
            data_length > bytes.size() - value_pos) continue;

        size_t key_end = key_pos;
        while (key_end < bytes.size() && bytes[key_end] != 0) ++key_end;
        if (key_end == bytes.size()) continue;
        const std::string key(bytes.begin() + key_pos, bytes.begin() + key_end);
        size_t value_end = value_pos;
        const size_t value_limit = value_pos + data_length;
        while (value_end < value_limit && bytes[value_end] != 0) ++value_end;
        const std::string value(bytes.begin() + value_pos, bytes.begin() + value_end);
        if (key == "TITLE") result.title = value;
        else if (key == "TITLE_ID") result.title_id = value;
        else if (key == "APP_VER") result.app_version = value;
        else if (key == "CONTENT_ID") result.content_id = value;
        else if (key == "CATEGORY") result.category = value;
    }
    return result;
}
} // namespace spx3
