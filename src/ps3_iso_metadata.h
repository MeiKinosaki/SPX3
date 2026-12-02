#pragma once
#include "param_sfo.h"
#include "ps3_iso.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace spx3 {
inline bool ReadPs3ParamSfoMetadataFromIso(const IsoReadAt& readAt, uint64_t imageSize,
                                          ParamSfoMetadata& metadata) {
    IsoFileEntry entry;
    if (!FindPs3ParamSfoInIso(readAt, imageSize, entry) || entry.size == 0 ||
        entry.size > 4U * 1024U * 1024U) return false;
    std::vector<unsigned char> bytes;
    const uint64_t offset = static_cast<uint64_t>(entry.extent_lba) * kPs3IsoSectorSize;
    if (!readAt(offset, entry.size, bytes) || bytes.size() != entry.size) return false;
    metadata = ParseParamSfo(bytes);
    return !metadata.title.empty() || !metadata.title_id.empty();
}
} // namespace spx3
