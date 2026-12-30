#pragma once
#include "ps3_iso.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace spx3 {

struct UdfFileEntry {
    std::uint32_t logicalBlock = 0;
    std::uint16_t partition = 0;
    std::uint64_t informationLength = 0;
    bool directory = false;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> extents;
};

class UdfVolume {
public:
    bool Open(const IsoReadAt& readAt, std::uint64_t imageSize) {
        readAt_ = readAt;
        imageSize_ = imageSize;
        if (!readAt_ || imageSize_ < 257ULL * kPs3IsoSectorSize) return false;
        std::vector<unsigned char> anchor;
        if (!ReadBlock(256, anchor) || !ValidTag(anchor, 2)) return false;
        const std::uint32_t mainLength = Le32(anchor, 16);
        const std::uint32_t mainLocation = Le32(anchor, 20);
        if (!mainLength || mainLength > 16U * 1024U * 1024U) return false;
        std::vector<unsigned char> sequence;
        if (!ReadRaw(static_cast<std::uint64_t>(mainLocation) * kPs3IsoSectorSize,
                     mainLength, sequence)) return false;

        std::uint32_t partitionStart = 0, partitionLength = 0;
        std::uint16_t partitionNumber = 0;
        std::uint32_t fsdBlock = 0;
        std::uint16_t fsdPartition = 0;
        std::uint16_t mappedPartition = 0;
        bool havePartition = false, haveLogical = false, haveFsd = false;
        for (std::size_t p = 0; p + 16 <= sequence.size();) {
            const std::uint32_t id = Le16(sequence, p);
            if (id == 8) break;
            if (id == 5 && p + 196 <= sequence.size() && ValidTagAt(sequence, p, 5)) {
                const std::uint16_t descriptorPartition = Le16(sequence, p + 22);
                const std::uint32_t descriptorStart = Le32(sequence, p + 188);
                const std::uint32_t descriptorLength = Le32(sequence, p + 192);
                if (!descriptorLength) return false;
                // A VDS may contain more than one Partition Descriptor, but
                // this implementation supports exactly one physical partition.
                // Reject conflicting duplicates instead of silently allowing
                // the last descriptor to redefine the mounted address range.
                if (havePartition &&
                    (partitionNumber != descriptorPartition ||
                     partitionStart != descriptorStart ||
                     partitionLength != descriptorLength)) return false;
                partitionNumber = descriptorPartition;
                partitionStart = descriptorStart;
                partitionLength = descriptorLength;
                havePartition = true;
            } else if (id == 6 && p + 446 <= sequence.size() &&
                       ValidTagAt(sequence, p, 6)) {
                const std::uint32_t blockSize = Le32(sequence, p + 212);
                const std::uint32_t mapLength = Le32(sequence, p + 264);
                const std::uint32_t mapCount = Le32(sequence, p + 268);
                if (blockSize != kPs3IsoSectorSize || mapLength > sequence.size() - p - 446 ||
                    mapCount == 0) return false;
                const std::uint32_t contentsLength = Le32(sequence, p + 248);
                const std::uint32_t contentsBlock = Le32(sequence, p + 252);
                const std::uint16_t contentsPartition = Le16(sequence, p + 256);
                if (contentsLength) {
                    // The LVD can precede the Partition Descriptor. Retain
                    // the FSD long_ad now and validate its partition after
                    // the complete descriptor sequence has been scanned.
                    if (haveFsd && (fsdBlock != contentsBlock ||
                                    fsdPartition != contentsPartition)) return false;
                    fsdBlock = contentsBlock;
                    fsdPartition = contentsPartition;
                    haveFsd = true;
                }
                const std::size_t maps = p + 440;
                std::size_t cursor = maps, end = maps + mapLength;
                for (std::uint32_t n = 0; n < mapCount && cursor + 2 <= end; ++n) {
                    const unsigned type = sequence[cursor];
                    const unsigned length = sequence[cursor + 1];
                    if (length < 2 || length > end - cursor) return false;
                    if (type == 1 && length == 6) {
                        const auto part = Le16(sequence, cursor + 4);
                        // This reader currently supports one physical
                        // partition. Keep the logical map separate until the
                        // whole descriptor sequence has been scanned: an LVD
                        // may precede its Partition Descriptor.
                        if (haveLogical && mappedPartition != part) return false;
                        mappedPartition = part;
                        haveLogical = true;
                    }
                    cursor += length;
                }
                if (cursor != end) return false;
            }
            p += kPs3IsoSectorSize;
        }
        if (!havePartition || !haveLogical || !haveFsd ||
            mappedPartition != partitionNumber || fsdPartition != partitionNumber)
            return false;
        // A partition descriptor is untrusted image data. Validate its
        // complete physical extent before any partition-relative reads.
        const std::uint64_t partitionEnd =
            static_cast<std::uint64_t>(partitionStart) + partitionLength;
        if (partitionEnd < partitionStart ||
            partitionEnd > imageSize_ / kPs3IsoSectorSize) return false;
        partitionStart_ = partitionStart;
        partitionLength_ = partitionLength;
        partitionNumber_ = partitionNumber;
        std::vector<unsigned char> fsd;
        if (!ReadPartitionBlock(fsdBlock, fsd) || !ValidTag(fsd, 256)) return false;
        if (fsd.size() < 416) return false;
        rootBlock_ = Le32(fsd, 404);
        rootPartition_ = Le16(fsd, 408);
        return rootPartition_ == partitionNumber_ && rootBlock_ < partitionLength_;
    }

    bool FindFile(const std::string& path, UdfFileEntry& result) const {
        if (!readAt_ || path.empty()) return false;
        UdfFileEntry current;
        if (!ReadFileEntry(rootBlock_, rootPartition_, current) ||
            !current.directory) return false;
        std::size_t pos = 0;
        while (pos < path.size()) {
            while (pos < path.size() && (path[pos] == '/' || path[pos] == '\\')) ++pos;
            if (pos == path.size()) break;
            const auto end = path.find_first_of("/\\", pos);
            const std::string wanted = path.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            if (!current.directory || wanted.empty()) return false;
            std::vector<unsigned char> directory;
            if (!ReadFile(current, directory, 64U * 1024U * 1024U)) return false;
            bool found = false;
            for (std::size_t p = 0; p < directory.size();) {
                // UDF directory streams may pad the remainder of a logical
                // block with zeroes before the next File Identifier Descriptor.
                if (directory[p] == 0U) {
                    const std::size_t nextBlock =
                        ((p / kPs3IsoSectorSize) + 1U) * kPs3IsoSectorSize;
                    const std::size_t paddingEnd =
                        std::min(nextBlock, directory.size());
                    if (!std::all_of(directory.begin() + p,
                            directory.begin() + paddingEnd,
                            [](unsigned char value) { return value == 0U; }))
                        return false;
                    if (nextBlock >= directory.size()) break;
                    p = nextBlock;
                    continue;
                }
                if (directory.size() - p < 38U ||
                    !ValidTagAt(directory, p, 257)) return false;
                const unsigned char characteristics = directory[p + 18];
                const unsigned nameLength = directory[p + 19];
                const unsigned implLength = Le16(directory, p + 36);
                const std::size_t namePos = p + 38 + implLength;
                if (namePos > directory.size() || nameLength > directory.size() - namePos) return false;
                const std::size_t rawLength = 38 + implLength + nameLength;
                const std::size_t recordLength = (rawLength + 3U) & ~std::size_t(3U);
                if (recordLength > directory.size() - p) return false;
                if (!(characteristics & 0x0C) && nameLength) {
                    std::string name;
                    if (!DecodeName(directory.data() + namePos, nameLength, name))
                        return false;
                    if (EqualName(name, wanted)) {
                        current.logicalBlock = Le32(directory, p + 24);
                        current.partition = Le16(directory, p + 28);
                        if (current.partition != partitionNumber_) return false;
                        found = ReadFileEntry(current.logicalBlock, current.partition, current);
                        break;
                    }
                }
                p += recordLength;
            }
            if (!found) return false;
            pos = end == std::string::npos ? path.size() : end + 1;
        }
        result = std::move(current);
        return true;
    }

    bool ReadFile(const UdfFileEntry& entry, std::vector<unsigned char>& output,
                  std::size_t maximumBytes = 256U * 1024U * 1024U) const {
        // Directory entries use the same recorded extents as regular files;
        // FindFile must be able to read their File Identifier Descriptor stream.
        if (entry.informationLength > maximumBytes) return false;
        output.clear();
        output.reserve(static_cast<std::size_t>(entry.informationLength));
        for (const auto& extent : entry.extents) {
            const auto offset = extent.first;
            const auto length = static_cast<std::size_t>(extent.second);
            if (length > maximumBytes - output.size()) return false;
            std::vector<unsigned char> part;
            if (!ReadRaw(offset, length, part)) return false;
            output.insert(output.end(), part.begin(), part.end());
        }
        if (output.size() < entry.informationLength) return false;
        output.resize(static_cast<std::size_t>(entry.informationLength));
        return true;
    }

private:
    static std::uint16_t Le16(const std::vector<unsigned char>& b, std::size_t p) {
        return static_cast<std::uint16_t>(b[p] | (std::uint16_t(b[p + 1]) << 8));
    }
    static std::uint32_t Le32(const std::vector<unsigned char>& b, std::size_t p) {
        return std::uint32_t(b[p]) | (std::uint32_t(b[p + 1]) << 8) |
            (std::uint32_t(b[p + 2]) << 16) | (std::uint32_t(b[p + 3]) << 24);
    }
    static std::uint64_t Le64(const std::vector<unsigned char>& b, std::size_t p) {
        return std::uint64_t(Le32(b, p)) | (std::uint64_t(Le32(b, p + 4)) << 32);
    }
    static std::uint16_t Crc16(const unsigned char* data, std::size_t length) {
        std::uint16_t crc = 0;
        for (std::size_t i = 0; i < length; ++i) {
            crc ^= static_cast<std::uint16_t>(data[i]) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc & 0x8000) ? static_cast<std::uint16_t>((crc << 1) ^ 0x1021) :
                                      static_cast<std::uint16_t>(crc << 1);
        }
        return crc;
    }
    static bool ValidTagAt(const std::vector<unsigned char>& b, std::size_t p, std::uint16_t id) {
        if (p > b.size() || b.size() - p < 16 || Le16(b, p) != id) return false;
        unsigned sum = 0;
        for (unsigned i = 0; i < 16; ++i) if (i != 4) sum += b[p + i];
        if (static_cast<unsigned char>(sum) != b[p + 4]) return false;
        const auto crcLength = Le16(b, p + 10);
        if (crcLength > b.size() - p - 16) return false;
        return Crc16(b.data() + p + 16, crcLength) == Le16(b, p + 8);
    }
    static bool ValidTag(const std::vector<unsigned char>& b, std::uint16_t id) {
        return ValidTagAt(b, 0, id);
    }
    bool ReadRaw(std::uint64_t offset, std::size_t length, std::vector<unsigned char>& out) const {
        return offset <= imageSize_ && length <= imageSize_ - offset &&
            readAt_ && readAt_(offset, length, out) && out.size() == length;
    }
    bool ReadBlock(std::uint64_t block, std::vector<unsigned char>& out) const {
        if (block > std::numeric_limits<std::uint64_t>::max() / kPs3IsoSectorSize) return false;
        return ReadRaw(block * kPs3IsoSectorSize, kPs3IsoSectorSize, out);
    }
    bool ReadPartitionBlock(std::uint32_t block, std::vector<unsigned char>& out) const {
        if (block >= partitionLength_) return false;
        const std::uint64_t absolute = static_cast<std::uint64_t>(partitionStart_) + block;
        return ReadBlock(absolute, out);
    }
    bool ReadFileEntry(std::uint32_t block, std::uint16_t partition, UdfFileEntry& out) const {
        if (partition != partitionNumber_) return false;
        std::vector<unsigned char> fe;
        if (!ReadPartitionBlock(block, fe)) return false;
        const auto tag = Le16(fe, 0);
        if ((tag != 261 && tag != 266) || !ValidTag(fe, tag)) return false;
        const bool extendedEntry = tag == 266;
        // ECMA-167 Extended File Entry has a 216-byte fixed portion:
        // lengthOfExtendedAttributes at byte 208, lengthOfAllocationDescriptors
        // at byte 212, followed by the allocation descriptors at byte 216.
        // A standard File Entry uses 176/168/172 respectively.
        const std::size_t fixedSize = extendedEntry ? 216U : 176U;
        if (fe.size() < fixedSize) return false;
        const auto flags = Le16(fe, 34);
        const unsigned allocationType = flags & 7U;
        const std::uint64_t infoLength = Le64(fe, 56);
        const std::uint32_t extAttrLength = Le32(fe, extendedEntry ? 208 : 168);
        const std::uint32_t allocLength = Le32(fe, extendedEntry ? 212 : 172);
        const std::size_t allocPos = fixedSize + static_cast<std::size_t>(extAttrLength);
        if (allocPos > fe.size() || allocLength > fe.size() - allocPos) return false;
        UdfFileEntry entry;
        entry.logicalBlock = block;
        entry.partition = partition;
        entry.informationLength = infoLength;
        entry.directory = fe[27] == 4;
        const unsigned char* p = fe.data() + allocPos;
        std::size_t remain = allocLength;
        std::uint64_t total = 0;
        while (remain) {
            std::uint32_t length = 0;
            std::uint32_t extentLocation = 0;
            std::uint64_t absolute = 0;
            std::size_t descriptorSize = 0;
            if (allocationType == 0 && remain >= 8) {
                length = std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
                    (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
                extentLocation = std::uint32_t(p[4]) | (std::uint32_t(p[5]) << 8) |
                    (std::uint32_t(p[6]) << 16) | (std::uint32_t(p[7]) << 24);
                absolute = (static_cast<std::uint64_t>(partitionStart_) + extentLocation) * kPs3IsoSectorSize;
                descriptorSize = 8;
            } else if (allocationType == 1 && remain >= 16) {
                length = std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
                    (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
                extentLocation = std::uint32_t(p[4]) | (std::uint32_t(p[5]) << 8) |
                    (std::uint32_t(p[6]) << 16) | (std::uint32_t(p[7]) << 24);
                const auto part = static_cast<std::uint16_t>(p[8] | (std::uint16_t(p[9]) << 8));
                if (part != partitionNumber_) return false;
                absolute = (static_cast<std::uint64_t>(partitionStart_) + extentLocation) * kPs3IsoSectorSize;
                descriptorSize = 16;
            } else return false;
            const std::uint32_t byteLength = length & 0x3fffffffU;
            if (!byteLength) break;
            const std::uint64_t extentBlocks =
                (static_cast<std::uint64_t>(byteLength) + kPs3IsoSectorSize - 1U) /
                kPs3IsoSectorSize;
            if (extentLocation >= partitionLength_ ||
                extentBlocks > static_cast<std::uint64_t>(partitionLength_ - extentLocation) ||
                absolute > imageSize_ || byteLength > imageSize_ - absolute ||
                total > std::numeric_limits<std::uint64_t>::max() - byteLength) return false;
            // Only recorded extents contain readable file bytes. Reject
            // unrecorded/allocated-but-uninitialized extent types rather
            // than interpreting them as offsets into the image.
            if ((length >> 30U) != 0U) return false;
            entry.extents.emplace_back(absolute, byteLength);
            total += byteLength;
            p += descriptorSize;
            remain -= descriptorSize;
        }
        if (total < infoLength) return false;
        out = std::move(entry);
        return true;
    }
    static void AppendUtf8(std::uint32_t codepoint, std::string& output) {
        if (codepoint <= 0x7FU) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FFU) {
            output.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        } else if (codepoint <= 0xFFFFU) {
            output.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        } else {
            output.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        }
    }
    static bool DecodeName(const unsigned char* data, std::size_t length,
                           std::string& output) {
        output.clear();
        if (!data || length < 2U) return false;
        const unsigned compression = data[0];
        if (compression == 8U) {
            output.reserve((length - 1U) * 2U);
            for (std::size_t i = 1U; i < length; ++i) {
                if (data[i] == 0U) return false;
                AppendUtf8(data[i], output);
            }
        } else if (compression == 16U) {
            const std::size_t payloadLength = length - 1U;
            if ((payloadLength & 1U) != 0U) return false;
            output.reserve(payloadLength * 2U);
            for (std::size_t i = 1U; i < length; i += 2U) {
                std::uint32_t codepoint =
                    (static_cast<std::uint32_t>(data[i]) << 8U) | data[i + 1U];
                if (codepoint == 0U) return false;
                if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
                    if (i + 3U >= length) return false;
                    const std::uint32_t low =
                        (static_cast<std::uint32_t>(data[i + 2U]) << 8U) | data[i + 3U];
                    if (low < 0xDC00U || low > 0xDFFFU) return false;
                    codepoint = 0x10000U + ((codepoint - 0xD800U) << 10U) +
                                (low - 0xDC00U);
                    i += 2U;
                } else if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
                    return false;
                }
                AppendUtf8(codepoint, output);
            }
        } else {
            return false;
        }
        return !output.empty();
    }
    static bool EqualName(const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            unsigned char x = static_cast<unsigned char>(a[i]);
            unsigned char y = static_cast<unsigned char>(b[i]);
            if (x >= 'a' && x <= 'z') x = static_cast<unsigned char>(x - 32);
            if (y >= 'a' && y <= 'z') y = static_cast<unsigned char>(y - 32);
            if (x != y) return false;
        }
        return true;
    }

    IsoReadAt readAt_;
    std::uint64_t imageSize_ = 0;
    std::uint32_t partitionStart_ = 0, partitionLength_ = 0;
    std::uint16_t partitionNumber_ = 0;
    std::uint32_t rootBlock_ = 0;
    std::uint16_t rootPartition_ = 0;
};

} // namespace spx3
