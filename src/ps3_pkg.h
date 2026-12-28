#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace spx3::pkg {

enum class Status { ReadyForMetadata, NotPkg, TruncatedHeader, InvalidHeader, InvalidRanges };

struct Header {
    Status status = Status::InvalidHeader;
    std::uint8_t revision = 0;
    std::uint8_t package_type = 0;
    std::uint16_t package_info = 0;
    std::uint32_t header_size = 0;
    std::uint64_t package_size = 0;
    std::uint32_t item_count = 0;
    std::uint64_t total_size = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t data_size = 0;
    std::string content_id;
    std::string detail;
    bool payload_decryption_required = true;
};

inline std::uint16_t Be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((std::uint16_t(p[0]) << 8U) | p[1]);
}
inline std::uint32_t Be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t(p[0]) << 24U) | (std::uint32_t(p[1]) << 16U) |
           (std::uint32_t(p[2]) << 8U) | p[3];
}
inline std::uint64_t Be64(const std::uint8_t* p) noexcept {
    return (std::uint64_t(Be32(p)) << 32U) | Be32(p + 4U);
}

// Reads the fixed PS3 PKG header only. It deliberately does not expose encrypted
// payload bytes as files: retail package authentication/decryption and install
// records must be implemented before a package can be installed or booted.
inline Header Inspect(const std::vector<std::uint8_t>& bytes,
                      std::uint64_t actualFileSize = 0) {
    Header h;
    if (bytes.size() < 4U || bytes[0] != 0x7fU || bytes[1] != 'P' ||
        bytes[2] != 'K' || bytes[3] != 'G') {
        h.status = Status::NotPkg;
        h.detail = "PS3 PKG magic not found.";
        return h;
    }
    constexpr std::size_t kFixedHeaderSize = 0xc0U;
    if (bytes.size() < kFixedHeaderSize) {
        h.status = Status::TruncatedHeader;
        h.detail = "PKG fixed header is truncated.";
        return h;
    }
    h.revision = bytes[4];
    h.package_type = bytes[5];
    h.package_info = Be16(bytes.data() + 6U);
    h.header_size = Be32(bytes.data() + 8U);
    h.package_size = Be64(bytes.data() + 12U);
    h.item_count = Be32(bytes.data() + 20U);
    h.total_size = Be64(bytes.data() + 24U);
    h.data_offset = Be64(bytes.data() + 32U);
    h.data_size = Be64(bytes.data() + 40U);
    for (std::size_t i = 0; i < 48U; ++i) {
        const char c = static_cast<char>(bytes[48U + i]);
        if (c == '\0') break;
        if (static_cast<unsigned char>(c) < 0x20U ||
            static_cast<unsigned char>(c) > 0x7eU) {
            h.status = Status::InvalidHeader;
            h.detail = "PKG content ID contains non-printable bytes.";
            return h;
        }
        h.content_id.push_back(c);
    }
    if (h.revision == 0U || h.header_size < kFixedHeaderSize ||
        h.header_size > h.package_size || h.package_size == 0U ||
        h.total_size > h.package_size || h.item_count > 1000000U ||
        h.data_offset > h.package_size || h.data_size > h.package_size - h.data_offset) {
        h.status = Status::InvalidRanges;
        h.detail = "PKG header contains invalid sizes, counts, or payload ranges.";
        return h;
    }
    if (actualFileSize == 0U) actualFileSize = bytes.size();
    if (h.package_size != actualFileSize) {
        h.status = Status::InvalidRanges;
        h.detail = "PKG declared package size does not match the actual file size.";
        return h;
    }
    if (h.content_id.empty()) {
        h.status = Status::InvalidHeader;
        h.detail = "PKG content ID is empty.";
        return h;
    }
    h.status = Status::ReadyForMetadata;
    h.detail = "PKG fixed header and content ID validated. Payload extraction, retail decryption, signature checks, and installation are not implemented.";
    return h;
}

inline Header InspectFile(const std::filesystem::path& path) {
    Header failed;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        failed.status = Status::InvalidHeader;
        failed.detail = "Could not open PKG file.";
        return failed;
    }
    const auto end = file.tellg();
    if (end < 0) {
        failed.status = Status::InvalidHeader;
        failed.detail = "Could not determine PKG file size.";
        return failed;
    }
    const auto size = static_cast<std::uint64_t>(end);
    std::vector<std::uint8_t> header(0xc0U, 0);
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    header.resize(static_cast<std::size_t>(file.gcount()));
    return Inspect(header, size);
}

} // namespace spx3::pkg
