#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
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
struct IsoFileEntry {
    uint32_t extent_lba = 0;
    uint32_t size = 0;
    bool directory = false;
};
using IsoReadAt = std::function<bool(uint64_t, size_t, std::vector<unsigned char>&)>;

inline uint16_t ReadIsoLe16(const std::vector<unsigned char>& b, size_t p) {
    return static_cast<uint16_t>(b[p] | (static_cast<uint16_t>(b[p + 1]) << 8));
}
inline uint32_t ReadIsoLe32(const std::vector<unsigned char>& b, size_t p) {
    return static_cast<uint32_t>(b[p]) |
        (static_cast<uint32_t>(b[p + 1]) << 8) |
        (static_cast<uint32_t>(b[p + 2]) << 16) |
        (static_cast<uint32_t>(b[p + 3]) << 24);
}
inline uint32_t ReadIsoBe32(const std::vector<unsigned char>& b, size_t p) {
    return (static_cast<uint32_t>(b[p]) << 24) |
        (static_cast<uint32_t>(b[p + 1]) << 16) |
        (static_cast<uint32_t>(b[p + 2]) << 8) |
        static_cast<uint32_t>(b[p + 3]);
}
inline bool ReadIsoBoth32(const std::vector<unsigned char>& b, size_t p, uint32_t& value) {
    if (p > b.size() || b.size() - p < 8) return false;
    const uint32_t little = ReadIsoLe32(b, p);
    const uint32_t big = ReadIsoBe32(b, p + 4);
    if (little != big) return false;
    value = little;
    return true;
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
    if (imageSize < 17ULL * kPs3IsoSectorSize || probe.size() < 17ULL * kPs3IsoSectorSize) {
        result.detail = "Image is too small for a volume descriptor.";
        return result;
    }
    bool udfRecognition = false, iso9660 = false;
    const size_t sectors = probe.size() / kPs3IsoSectorSize;
    const size_t end = sectors < 32 ? sectors : 32;
    for (size_t sector = 16; sector < end; ++sector) {
        const size_t p = sector * kPs3IsoSectorSize;
        if (probe[p + 1] == 'C' && probe[p + 2] == 'D' && probe[p + 3] == '0' &&
            probe[p + 4] == '0' && probe[p + 5] == '1' && probe[p + 6] == 1) {
            iso9660 = true; result.has_volume_descriptor = true;
        }
        if (probe[p + 1] == 'N' && probe[p + 2] == 'S' && probe[p + 3] == 'R' &&
            probe[p + 4] == '0' && (probe[p + 5] == '2' || probe[p + 5] == '3')) {
            udfRecognition = true; result.has_volume_descriptor = true;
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
    } else result.detail = "No supported ISO 9660/UDF signature found in the probe area.";
    return result;
}

inline bool IsoNameEquals(const std::vector<unsigned char>& record, size_t namePos,
                          size_t nameLength, const char* wanted) {
    std::string name;
    name.reserve(nameLength);
    for (size_t i = 0; i < nameLength; ++i) {
        unsigned char c = record[namePos + i];
        if (c == ';') break;
        if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
        name.push_back(static_cast<char>(c));
    }
    return name == wanted;
}
inline bool FindIsoDirectoryEntry(const IsoReadAt& readAt, uint64_t imageSize,
                                  const IsoFileEntry& directory, const char* wanted,
                                  IsoFileEntry& found) {
    if (!directory.directory || directory.size == 0 || directory.size > 64U * 1024U * 1024U) return false;
    const uint64_t offset = static_cast<uint64_t>(directory.extent_lba) * kPs3IsoSectorSize;
    if (offset > imageSize || directory.size > imageSize - offset) return false;
    std::vector<unsigned char> data;
    if (!readAt(offset, directory.size, data) || data.size() != directory.size) return false;
    size_t p = 0;
    size_t records = 0;
    while (p < data.size() && ++records <= 100000) {
        const unsigned int length = data[p];
        if (length == 0) {
            p = ((p / kPs3IsoSectorSize) + 1) * kPs3IsoSectorSize;
            continue;
        }
        if (length < 34 || length > data.size() - p) return false;
        const size_t nameLength = data[p + 32];
        if (nameLength > length - 33) return false;
        if (nameLength != 1 && IsoNameEquals(data, p + 33, nameLength, wanted)) {
            if (!ReadIsoBoth32(data, p + 2, found.extent_lba) ||
                !ReadIsoBoth32(data, p + 10, found.size)) return false;
            found.directory = (data[p + 25] & 0x02) != 0;
            const uint64_t fileOffset = static_cast<uint64_t>(found.extent_lba) * kPs3IsoSectorSize;
            if (fileOffset > imageSize || found.size > imageSize - fileOffset) return false;
            return true;
        }
        p += length;
    }
    return false;
}
inline bool FindPs3ParamSfoInIso(const IsoReadAt& readAt, uint64_t imageSize, IsoFileEntry& result) {
    if (!readAt || imageSize < 17ULL * kPs3IsoSectorSize) return false;
    std::vector<unsigned char> pvd;
    if (!readAt(16ULL * kPs3IsoSectorSize, kPs3IsoSectorSize, pvd) ||
        pvd.size() != kPs3IsoSectorSize || pvd[0] != 1 ||
        pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' ||
        pvd[4] != '0' || pvd[5] != '1') return false;
    const size_t rootPos = 156;
    const size_t rootLength = pvd[rootPos];
    if (rootLength < 34 || rootPos + rootLength > pvd.size()) return false;
    IsoFileEntry root;
    if (!ReadIsoBoth32(pvd, rootPos + 2, root.extent_lba) ||
        !ReadIsoBoth32(pvd, rootPos + 10, root.size)) return false;
    root.directory = (pvd[rootPos + 25] & 0x02) != 0;
    IsoFileEntry ps3Game;
    if (!FindIsoDirectoryEntry(readAt, imageSize, root, "PS3_GAME", ps3Game) || !ps3Game.directory) return false;
    return FindIsoDirectoryEntry(readAt, imageSize, ps3Game, "PARAM.SFO", result) && !result.directory;
}
inline bool FindPs3IsoExecutable(const IsoReadAt& readAt, uint64_t imageSize,
                                 IsoFileEntry& executable, IsoFileEntry* paramSfo = nullptr) {
    if (!readAt || imageSize < 17ULL * kPs3IsoSectorSize) return false;
    std::vector<unsigned char> pvd;
    if (!readAt(16ULL * kPs3IsoSectorSize, kPs3IsoSectorSize, pvd) ||
        pvd.size() != kPs3IsoSectorSize || pvd[0] != 1 ||
        pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' ||
        pvd[4] != '0' || pvd[5] != '1') return false;
    const size_t rootPos = 156;
    if (pvd[rootPos] < 34 || rootPos + pvd[rootPos] > pvd.size()) return false;
    IsoFileEntry root;
    if (!ReadIsoBoth32(pvd, rootPos + 2, root.extent_lba) ||
        !ReadIsoBoth32(pvd, rootPos + 10, root.size)) return false;
    root.directory = (pvd[rootPos + 25] & 0x02) != 0;
    IsoFileEntry game, usrdir;
    if (!FindIsoDirectoryEntry(readAt, imageSize, root, "PS3_GAME", game) || !game.directory)
        return false;
    if (paramSfo && (!FindIsoDirectoryEntry(readAt, imageSize, game, "PARAM.SFO", *paramSfo) ||
                     paramSfo->directory)) return false;
    if (!FindIsoDirectoryEntry(readAt, imageSize, game, "USRDIR", usrdir) || !usrdir.directory)
        return false;
    if (FindIsoDirectoryEntry(readAt, imageSize, usrdir, "EBOOT.BIN", executable) &&
        !executable.directory) return true;
    return FindIsoDirectoryEntry(readAt, imageSize, usrdir, "EBOOT.ELF", executable) &&
        !executable.directory;
}
inline bool ReadIsoFileEntry(const IsoReadAt& readAt, uint64_t imageSize,
                             const IsoFileEntry& entry, std::vector<unsigned char>& bytes,
                             size_t maximumBytes = 256U * 1024U * 1024U) {
    if (!readAt || entry.directory || entry.size > maximumBytes) return false;
    const uint64_t offset = static_cast<uint64_t>(entry.extent_lba) * kPs3IsoSectorSize;
    if (offset > imageSize || entry.size > imageSize - offset) return false;
    return readAt(offset, entry.size, bytes) && bytes.size() == entry.size;
}

}
