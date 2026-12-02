#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spx3 {
constexpr size_t kPs3IsoSectorSize = 2048;
constexpr size_t kPs3IsoProbeSectors = 257;

enum class Ps3IsoFilesystem { Unknown, Iso9660, Udf };

struct Ps3IsoInspection {
    Ps3IsoFilesystem filesystem = Ps3IsoFilesystem::Unknown;
    bool has_udf_anchor = false;
    bool has_volume_descriptor = false;
    uint64_t image_size = 0;
    std::string detail;
};

inline uint16_t ReadIsoLe16(const std::vector<unsigned char>& b, size_t p) {
    return static_cast<uint16_t>(b[p] | (static_cast<uint16_t>(b[p + 1]) << 8));
}

inline bool HasUdfAnchor(const std::vector<unsigned char>& b, size_t sector) {
    const size_t p = sector * kPs3IsoSectorSize;
    if (p > b.size() || b.size() - p < 16 || ReadIsoLe16(b, p) != 2) return false;
    unsigned int checksum = 0;
    for (size_t i = 0; i < 16; ++i) if (i != 4) checksum += b[p + i];
    return static_cast<unsigned char>(checksum & 0xff) == b[p + 4];
}

inline Ps3IsoInspection InspectPs3Iso(const std::vector<unsigned char>& probe, uint64_t imageSize) {
    Ps3IsoInspection result;
    result.image_size = imageSize;
    if (imageSize < 17ULL * kPs3IsoSectorSize ||
        probe.size() < 17ULL * kPs3IsoSectorSize) {
        result.detail = "Image is too small for a volume descriptor.";
        return result;
    }

    bool udfRecognition = false;
    bool iso9660 = false;
    const size_t sectors = probe.size() / kPs3IsoSectorSize;
    const size_t end = sectors < 32 ? sectors : 32;
    for (size_t sector = 16; sector < end; ++sector) {
        const size_t p = sector * kPs3IsoSectorSize;
        if (probe[p + 1] == 'C' && probe[p + 2] == 'D' &&
            probe[p + 3] == '0' && probe[p + 4] == '0' &&
            probe[p + 5] == '1' && probe[p + 6] == 1) {
            iso9660 = true;
            result.has_volume_descriptor = true;
        }
        if (probe[p + 1] == 'N' && probe[p + 2] == 'S' &&
            probe[p + 3] == 'R' && probe[p + 4] == '0' &&
            (probe[p + 5] == '2' || probe[p + 5] == '3')) {
            udfRecognition = true;
            result.has_volume_descriptor = true;
        }
    }

    result.has_udf_anchor = HasUdfAnchor(probe, 256);
    if (udfRecognition && result.has_udf_anchor) {
        result.filesystem = Ps3IsoFilesystem::Udf;
        result.detail = "UDF recognition sequence and anchor descriptor detected.";
    } else if (iso9660) {
        result.filesystem = Ps3IsoFilesystem::Iso9660;
        result.detail = "ISO 9660 descriptor detected; PS3 compatibility is not established.";
    } else if (udfRecognition) {
        result.detail = "UDF recognition sequence found, but its anchor descriptor is invalid or absent.";
    } else {
        result.detail = "No supported ISO 9660/UDF signature found in the probe area.";
    }
    return result;
}
}
