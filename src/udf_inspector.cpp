#include "udf_inspector/udf_inspector.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <utility>

namespace udfinspect {

const char* udfFindingCodeName(UdfFindingCode code) {
    switch (code) {
    case UdfFindingCode::None: return "NONE";
    case UdfFindingCode::ImageTruncated: return "IMAGE_TRUNCATED";
    case UdfFindingCode::ImageTooLarge: return "IMAGE_TOO_LARGE";
    case UdfFindingCode::ReadFailed: return "READ_FAILED";
    case UdfFindingCode::TagTruncated: return "TAG_TRUNCATED";
    case UdfFindingCode::TagChecksumMismatch: return "TAG_CHECKSUM_MISMATCH";
    case UdfFindingCode::TagCrcMismatch: return "TAG_CRC_MISMATCH";
    case UdfFindingCode::TagCrcLengthOutOfSector: return "TAG_CRC_LENGTH_OUT_OF_SECTOR";
    case UdfFindingCode::TagLocationMismatch: return "TAG_LOCATION_MISMATCH";
    case UdfFindingCode::DescriptorLengthInvalid: return "DESCRIPTOR_LENGTH_INVALID";
    case UdfFindingCode::AnchorNotFound: return "ANCHOR_NOT_FOUND";
    case UdfFindingCode::AnchorInvalid: return "ANCHOR_INVALID";
    case UdfFindingCode::AnchorPointerOutOfBounds: return "ANCHOR_POINTER_OUT_OF_BOUNDS";
    case UdfFindingCode::VdsRangeOutOfBounds: return "VDS_RANGE_OUT_OF_BOUNDS";
    case UdfFindingCode::RequiredDescriptorMissing: return "REQUIRED_DESCRIPTOR_MISSING";
    case UdfFindingCode::LogicalBlockSizeInvalid: return "LOGICAL_BLOCK_SIZE_INVALID";
    case UdfFindingCode::PartitionRangeOutOfBounds: return "PARTITION_RANGE_OUT_OF_BOUNDS";
    case UdfFindingCode::PartitionOverlap: return "PARTITION_OVERLAP";
    case UdfFindingCode::PartitionMapMalformed: return "PARTITION_MAP_MALFORMED";
    case UdfFindingCode::PartitionMapMissingPartition: return "PARTITION_MAP_MISSING_PARTITION";
    case UdfFindingCode::SparingTableInvalid: return "SPARING_TABLE_INVALID";
    case UdfFindingCode::SparingEntryOutOfBounds: return "SPARING_ENTRY_OUT_OF_BOUNDS";
    case UdfFindingCode::SparingCycle: return "SPARING_CYCLE";
    case UdfFindingCode::IcbTagInvalid: return "ICB_TAG_INVALID";
    case UdfFindingCode::IcbStrategyUnsupported: return "ICB_STRATEGY_UNSUPPORTED";
    case UdfFindingCode::AllocationDescriptorLength: return "ALLOCATION_DESCRIPTOR_LENGTH";
    case UdfFindingCode::AllocationDescriptorBounds: return "ALLOCATION_DESCRIPTOR_BOUNDS";
    case UdfFindingCode::AdChainCycle: return "AD_CHAIN_CYCLE";
    case UdfFindingCode::AdChainDepth: return "AD_CHAIN_DEPTH";
    case UdfFindingCode::AllocationLengthExceeded: return "ALLOCATION_LENGTH_EXCEEDED";
    case UdfFindingCode::PhysicalBlockOverlap: return "PHYSICAL_BLOCK_OVERLAP";
    case UdfFindingCode::FidBounds: return "FID_BOUNDS";
    case UdfFindingCode::FidEncodingInvalid: return "FID_ENCODING_INVALID";
    case UdfFindingCode::FidPathTraversal: return "FID_PATH_TRAVERSAL";
    case UdfFindingCode::DirectoryCycle: return "DIRECTORY_CYCLE";
    case UdfFindingCode::EaHeaderBounds: return "EA_HEADER_BOUNDS";
    case UdfFindingCode::EaLocationOrder: return "EA_LOCATION_ORDER";
    case UdfFindingCode::EaRecordLength: return "EA_RECORD_LENGTH";
    case UdfFindingCode::EaOverflow: return "EA_OVERFLOW";
    }
    return "UNKNOWN";
}

const char* udfSeverityName(UdfSeverity severity) {
    switch (severity) {
    case UdfSeverity::Info: return "INFO";
    case UdfSeverity::Warning: return "WARNING";
    case UdfSeverity::High: return "HIGH";
    case UdfSeverity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

bool UdfReport::hasCode(UdfFindingCode code) const {
    for (const UdfFinding& finding : findings) {
        if (finding.code == code) return true;
    }
    return false;
}

std::size_t UdfReport::countSeverity(UdfSeverity severity) const {
    std::size_t count = 0;
    for (const UdfFinding& finding : findings) {
        if (finding.severity == severity) ++count;
    }
    return count;
}

bool UdfReport::accepted() const {
    return countSeverity(UdfSeverity::High) == 0 &&
           countSeverity(UdfSeverity::Critical) == 0;
}

std::string UdfReport::toText() const {
    std::ostringstream out;
    out << "UDF inspection " << (validUdf ? "structure recognized" : "structure not fully recognized")
        << ", block size=" << logicalBlockSize
        << ", blocks=" << logicalBlockCount
        << ", findings=" << findings.size() << '\n';
    for (const UdfFinding& finding : findings) {
        out << '[' << udfSeverityName(finding.severity) << ']'
            << ' ' << finding.codeName << ": " << finding.message;
        if (finding.block != 0xFFFFFFFFFFFFFFFFULL) {
            out << " (block=" << finding.block;
            if (finding.offset != 0xFFFFFFFFFFFFFFFFULL) out << ", offset=" << finding.offset;
            out << ')';
        } else if (finding.offset != 0xFFFFFFFFFFFFFFFFULL) {
            out << " (offset=" << finding.offset << ')';
        }
        out << '\n';
    }
    return out.str();
}

namespace {

constexpr std::uint16_t TAG_PVD = 1;
constexpr std::uint16_t TAG_ANCHOR = 2;
constexpr std::uint16_t TAG_PARTITION = 5;
constexpr std::uint16_t TAG_LOGICAL_VOLUME = 6;
constexpr std::uint16_t TAG_TERMINATOR = 8;
constexpr std::uint16_t TAG_FILE_SET = 256;
constexpr std::uint16_t TAG_FID = 257;
constexpr std::uint16_t TAG_ALLOC_EXTENT = 258;
constexpr std::uint16_t TAG_FILE_ENTRY = 261;
constexpr std::uint16_t TAG_EA_HEADER = 262;
constexpr std::uint16_t TAG_EXTENDED_FILE_ENTRY = 266;

struct ImageView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    bool available(std::uint64_t offset, std::uint64_t length) const {
        return offset <= size && length <= static_cast<std::uint64_t>(size) - offset;
    }

    std::uint8_t u8(std::uint64_t offset) const { return data[offset]; }

    std::uint16_t u16(std::uint64_t offset) const {
        return static_cast<std::uint16_t>(data[offset] |
                                          (static_cast<std::uint16_t>(data[offset + 1]) << 8));
    }

    std::uint32_t u32(std::uint64_t offset) const {
        return static_cast<std::uint32_t>(data[offset]) |
               (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(data[offset + 3]) << 24);
    }

    std::uint64_t u64(std::uint64_t offset) const {
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(data[offset + i]) << (8 * i);
        }
        return value;
    }
};

struct TagInfo {
    std::uint16_t id = 0;
    std::uint16_t version = 0;
    std::uint8_t checksum = 0;
    std::uint16_t serial = 0;
    std::uint16_t crc = 0;
    std::uint16_t crcLength = 0;
    std::uint32_t location = 0;
    std::uint64_t offset = 0;
    std::uint64_t block = 0;
};

struct PartitionInfo {
    std::uint16_t number = 0;
    std::uint32_t start = 0;
    std::uint32_t length = 0;
    std::uint64_t descriptorOffset = 0;
};

struct FileExtent {
    std::uint64_t startByte = 0;
    std::uint64_t endByte = 0;
    std::uint32_t blockStart = 0;
    std::uint32_t ownerBlock = 0;
};

struct ClaimedRange {
    std::uint64_t startByte = 0;
    std::uint64_t endByte = 0;
    std::uint32_t blockStart = 0;
    std::uint32_t ownerBlock = 0;
};

struct FileInfo {
    std::uint32_t block = 0;
    std::uint64_t offset = 0;
    std::uint16_t tagId = 0;
    std::uint8_t fileType = 0;
    std::uint8_t adType = 0;
    std::uint16_t defaultPartition = 0;
    std::uint64_t informationLength = 0;
    std::uint32_t extendedAttributeLength = 0;
    std::uint32_t allocationDescriptorLength = 0;
    std::uint64_t allocationDescriptorStart = 0;
    std::uint64_t allocatedBytes = 0;
    bool isDirectory = false;
    bool isSymlink = false;
    bool isRegular = false;
    std::vector<FileExtent> extents;
};

struct LogicalVolumeRef {
    std::uint64_t offset = 0;
    std::uint32_t mapTableLength = 0;
    std::uint32_t partitionMapCount = 0;
};

struct DirectoryEdge {
    std::uint32_t fromBlock = 0;
    std::uint32_t toBlock = 0;
    std::uint64_t fidOffset = 0;
    std::string name;
    bool directoryTarget = false;
};

struct AnchorCandidate {
    std::uint32_t blockSize = 0;
    std::uint64_t block = 0;
    std::uint64_t offset = 0;
    int score = 0;
    bool checksumOk = false;
};

bool isValidLogicalBlockSize(std::uint32_t value) {
    return value >= 512 && value <= 4096 && (value & (value - 1)) == 0;
}

void appendUtf8CodePoint(std::string& output, std::uint32_t codePoint) {
    if (codePoint < 0x80) {
        output.push_back(static_cast<char>(codePoint));
    } else if (codePoint < 0x800) {
        output.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint < 0x10000) {
        output.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        output.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        output.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

std::string decodeCs0(const std::uint8_t* data, std::size_t length, bool& ok) {
    ok = false;
    if (length == 0) return {};

    if (data[0] == 0x08) {
        std::string result;
        result.reserve(length);
        for (std::size_t i = 1; i < length; ++i) {
            appendUtf8CodePoint(result, data[i]);
        }
        ok = true;
        return result;
    }

    if (data[0] == 0x10) {
        if ((length - 1) % 2 != 0) return {};
        std::string result;
        for (std::size_t i = 1; i + 1 < length; i += 2) {
            std::uint16_t unit = static_cast<std::uint16_t>((data[i] << 8) | data[i + 1]);
            std::uint32_t codePoint = unit;
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                if (i + 3 >= length) return {};
                std::uint16_t low = static_cast<std::uint16_t>((data[i + 2] << 8) | data[i + 3]);
                if (low < 0xDC00 || low > 0xDFFF) return {};
                codePoint = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                return {};
            }
            appendUtf8CodePoint(result, codePoint);
        }
        ok = true;
        return result;
    }

    return {};
}

class InspectionEngine {
public:
    InspectionEngine(const UdfPolicy& policy, const ImageView& image, UdfReport& report)
        : policy_(policy), image_(image), report_(report) {
        report_.policy = policy_;
    }

    UdfReport run() {
        report_.imageSize = image_.size;
        if (policy_.maxImageBytes != 0 && image_.size > policy_.maxImageBytes) {
            addFinding(UdfFindingCode::ImageTooLarge, UdfSeverity::High,
                        "image exceeds configured maximum size", 0, image_.size);
        }
        if (image_.size < 16) {
            addFinding(UdfFindingCode::ImageTruncated, UdfSeverity::Critical,
                       "image is too small to contain a descriptor tag");
            report_.inspectionComplete = true;
            return report_;
        }

        std::uint32_t anchorSize = 0;
        std::uint64_t anchorBlock = 0;
        std::uint64_t anchorOffset = 0;
        if (!findAnchor(anchorSize, anchorBlock, anchorOffset)) {
            report_.inspectionComplete = true;
            return report_;
        }

        blockSize_ = anchorSize;
        blockCount_ = image_.size / blockSize_;
        report_.anchorBlock = static_cast<std::uint32_t>(anchorBlock);
        report_.logicalBlockSize = blockSize_;
        report_.logicalBlockCount = blockCount_;
        report_.metadata["anchor_block"] = std::to_string(anchorBlock);

        TagInfo anchorTag;
        readTag(anchorOffset, anchorBlock, blockSize_, anchorTag);

        std::uint64_t mainLocation = 0;
        std::uint32_t mainLength = 0;
        std::uint64_t reserveLocation = 0;
        std::uint32_t reserveLength = 0;
        if (image_.available(anchorOffset, 32)) {
            mainLength = image_.u32(anchorOffset + 16);
            mainLocation = image_.u32(anchorOffset + 20);
            reserveLength = image_.u32(anchorOffset + 24);
            reserveLocation = image_.u32(anchorOffset + 28);
            report_.metadata["main_vds_block"] = std::to_string(mainLocation);
            report_.metadata["reserve_vds_block"] = std::to_string(reserveLocation);
        } else {
            addFinding(UdfFindingCode::AnchorInvalid, UdfSeverity::Critical,
                        "AVDP extent pointers are truncated", anchorBlock, anchorOffset);
        }

        parseVdsExtent(mainLocation, mainLength, "main");
        parseVdsExtent(reserveLocation, reserveLength, "reserve");
        validatePartitions();
        processLogicalVolumes();
        scanBlockDescriptors();
        parseDirectories();

        if (primaryCount_ == 0) {
            addFinding(UdfFindingCode::RequiredDescriptorMissing, UdfSeverity::Critical,
                       "Primary Volume Descriptor (Tag 1) is absent from the VDS");
        }
        if (partitionCount_ == 0) {
            addFinding(UdfFindingCode::RequiredDescriptorMissing, UdfSeverity::Critical,
                       "Partition Descriptor (Tag 5) is absent from the VDS");
        }
        if (logicalVolumeCount_ == 0) {
            addFinding(UdfFindingCode::RequiredDescriptorMissing, UdfSeverity::Critical,
                       "Logical Volume Descriptor (Tag 6) is absent from the VDS");
        }

        report_.validUdf = primaryCount_ > 0 && partitionCount_ > 0 && logicalVolumeCount_ > 0;
        report_.inspectionComplete = true;
        return report_;
    }

private:
    const UdfPolicy& policy_;
    const ImageView& image_;
    UdfReport& report_;
    std::set<std::string> emittedKeys_;

    std::uint32_t blockSize_ = 512;
    std::uint64_t blockCount_ = 0;
    int primaryCount_ = 0;
    int partitionCount_ = 0;
    int logicalVolumeCount_ = 0;

    std::map<std::uint16_t, PartitionInfo> partitions_;
    std::vector<ClaimedRange> claimedRanges_;
    std::map<std::uint32_t, FileInfo> files_;
    std::vector<LogicalVolumeRef> logicalVolumes_;

    void addFinding(UdfFindingCode code, UdfSeverity severity, const std::string& message,
                    std::uint64_t block = 0xFFFFFFFFFFFFFFFFULL,
                    std::uint64_t offset = 0xFFFFFFFFFFFFFFFFULL) {
        UdfFinding finding;
        finding.severity = severity;
        finding.code = code;
        finding.codeName = udfFindingCodeName(code);
        finding.message = message;
        finding.block = block;
        finding.offset = offset;

        std::ostringstream key;
        key << finding.codeName << '\0' << block << '\0' << offset << '\0' << message;
        if (emittedKeys_.insert(key.str()).second) {
            report_.findings.push_back(std::move(finding));
        }
    }

    static TagInfo parseTagRaw(const ImageView& image, std::uint64_t offset) {
        TagInfo tag;
        tag.offset = offset;
        tag.id = image.u16(offset);
        tag.version = image.u16(offset + 2);
        tag.checksum = image.u8(offset + 4);
        tag.serial = image.u16(offset + 6);
        tag.crc = image.u16(offset + 8);
        tag.crcLength = image.u16(offset + 10);
        tag.location = image.u32(offset + 12);
        return tag;
    }

    bool readTag(std::uint64_t offset, std::uint64_t expectedBlock,
                 std::uint32_t sectorSize, TagInfo& tag) {
        if (!image_.available(offset, 16)) {
            addFinding(UdfFindingCode::TagTruncated, UdfSeverity::Critical,
                       "descriptor tag is truncated", expectedBlock, offset);
            return false;
        }
        tag = parseTagRaw(image_, offset);
        tag.block = expectedBlock;

        std::uint8_t expectedChecksum = UdfInspector::descriptorTagChecksum(image_.data + offset);
        if (tag.checksum != expectedChecksum) {
            addFinding(UdfFindingCode::TagChecksumMismatch, UdfSeverity::Critical,
                       "TagChecksum does not match ECMA-167 3/7.2 sum", expectedBlock, offset);
        }

        std::uint64_t crcEnd = offset + 16 + static_cast<std::uint64_t>(tag.crcLength);
        if (!image_.available(offset + 16, tag.crcLength)) {
            addFinding(UdfFindingCode::TagTruncated, UdfSeverity::Critical,
                        "DescriptorCRC range exceeds image", expectedBlock, offset + 16);
        } else {
            if (sectorSize != 0) {
                std::uint64_t sectorEnd = ((offset / sectorSize) + 1) * sectorSize;
                if (crcEnd > sectorEnd) {
                    addFinding(UdfFindingCode::TagCrcLengthOutOfSector, UdfSeverity::High,
                               "DescriptorCRCLength crosses the containing sector",
                               expectedBlock, offset + 10);
                }
            }
            std::uint16_t actualCrc = UdfInspector::crc16Ccitt(
                image_.data + offset + 16, tag.crcLength);
            if (actualCrc != tag.crc) {
                addFinding(UdfFindingCode::TagCrcMismatch, UdfSeverity::Critical,
                           "DescriptorCRC-16/0x1021 verification failed",
                           expectedBlock, offset + 8);
            }
        }

        if (tag.location != expectedBlock) {
            addFinding(UdfFindingCode::TagLocationMismatch, UdfSeverity::Critical,
                       "TagLocation does not equal the current logical block",
                       expectedBlock, offset + 12);
        }
        return true;
    }

    bool probeAnchorCandidate(std::uint32_t blockSize, std::uint64_t block,
                              AnchorCandidate& candidate) {
        std::uint64_t offset = block * blockSize;
        if (!image_.available(offset, 16) || image_.u16(offset) != TAG_ANCHOR) return false;

        TagInfo tag = parseTagRaw(image_, offset);
        std::uint8_t expectedChecksum = UdfInspector::descriptorTagChecksum(image_.data + offset);
        bool checksumOk = tag.checksum == expectedChecksum;
        bool locationOk = tag.location == block;
        std::uint64_t sectorEnd = ((offset / blockSize) + 1) * blockSize;
        bool rangeOk = image_.available(offset + 16, tag.crcLength) &&
                       offset + 16 + tag.crcLength <= sectorEnd;
        bool crcOk = rangeOk &&
                     UdfInspector::crc16Ccitt(image_.data + offset + 16, tag.crcLength) == tag.crc;

        candidate.blockSize = blockSize;
        candidate.block = block;
        candidate.offset = offset;
        candidate.checksumOk = checksumOk;
        candidate.score = (checksumOk ? 4 : 0) + (locationOk ? 2 : 0) + (crcOk ? 1 : 0);
        return true;
    }

    bool findAnchor(std::uint32_t& selectedBlockSize, std::uint64_t& selectedBlock,
                    std::uint64_t& selectedOffset) {
        std::vector<AnchorCandidate> candidates;
        const std::uint32_t sizes[] = {512, 1024, 2048, 4096};
        for (std::uint32_t size : sizes) {
            std::uint64_t count = image_.size / size;
            if (count < 257) continue;
            std::set<std::uint64_t> blocks = {256, count - 1, count - 256};
            for (std::uint64_t block : blocks) {
                AnchorCandidate candidate;
                if (probeAnchorCandidate(size, block, candidate)) {
                    candidates.push_back(candidate);
                }
            }
        }

        if (candidates.empty()) {
            addFinding(UdfFindingCode::AnchorNotFound, UdfSeverity::Critical,
                       "no Anchor Volume Descriptor Pointer found at sectors 256, N-256, or N-1");
            return false;
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const AnchorCandidate& left, const AnchorCandidate& right) {
                      if (left.score != right.score) return left.score > right.score;
                      if (left.checksumOk != right.checksumOk) return left.checksumOk > right.checksumOk;
                      if (left.blockSize != right.blockSize) return left.blockSize < right.blockSize;
                      return left.block < right.block;
                  });

        const AnchorCandidate& best = candidates.front();
        selectedBlockSize = best.blockSize;
        selectedBlock = best.block;
        selectedOffset = best.offset;

        std::set<std::uint64_t> validatedOffsets;
        for (const AnchorCandidate& candidate : candidates) {
            if (validatedOffsets.insert(candidate.offset).second) {
                TagInfo tag;
                readTag(candidate.offset, candidate.block, candidate.blockSize, tag);
            }
        }
        return true;
    }

    void parseVdsExtent(std::uint64_t location, std::uint32_t length, const char* role) {
        if (location >= blockCount_ || length == 0 ||
            !image_.available(location * blockSize_, length)) {
            addFinding(UdfFindingCode::VdsRangeOutOfBounds, UdfSeverity::Critical,
                        std::string(role) + " VDS extent is empty or outside the image",
                        static_cast<std::uint32_t>(location));
            return;
        }

        std::uint64_t sectors = (static_cast<std::uint64_t>(length) + blockSize_ - 1) / blockSize_;
        for (std::uint64_t index = 0; index < sectors; ++index) {
            std::uint64_t block = location + index;
            std::uint64_t offset = block * blockSize_;
            if (!image_.available(offset, 16)) break;

            TagInfo tag;
            if (!readTag(offset, block, blockSize_, tag)) continue;
            switch (tag.id) {
            case TAG_PVD:
                ++primaryCount_;
                parsePrimaryVolumeDescriptor(offset);
                break;
            case TAG_PARTITION:
                ++partitionCount_;
                parsePartitionDescriptor(offset);
                break;
            case TAG_LOGICAL_VOLUME:
                ++logicalVolumeCount_;
                logicalVolumes_.push_back({offset, image_.u32(offset + 264),
                                            image_.u32(offset + 268)});
                break;
            case TAG_TERMINATOR:
                break;
            default:
                break;
            }
        }
    }

    void parsePrimaryVolumeDescriptor(std::uint64_t offset) {
        if (!image_.available(offset + 24, 32)) return;
        bool ok = false;
        std::string label = decodeCs0(image_.data + offset + 24, 32, ok);
        if (ok) {
            auto nul = label.find('\0');
            if (nul != std::string::npos) label.resize(nul);
            if (!label.empty()) report_.metadata["primary_volume_identifier"] = label;
        }
    }

    void parsePartitionDescriptor(std::uint64_t offset) {
        if (!image_.available(offset + 196, 4)) return;
        PartitionInfo partition;
        partition.number = image_.u16(offset + 22);
        partition.start = image_.u32(offset + 188);
        partition.length = image_.u32(offset + 192);
        partition.descriptorOffset = offset;

        auto existing = partitions_.find(partition.number);
        if (existing == partitions_.end()) {
            partitions_.emplace(partition.number, partition);
        } else if (existing->second.start != partition.start ||
                   existing->second.length != partition.length) {
            addFinding(UdfFindingCode::PartitionMapMalformed, UdfSeverity::High,
                       "duplicate Partition Descriptor for the same number has conflicting ranges",
                       partition.start, offset + 188);
        }
    }

    void validatePartitions() {
        for (const auto& entry : partitions_) {
            const PartitionInfo& partition = entry.second;
            std::uint64_t end = static_cast<std::uint64_t>(partition.start) + partition.length;
            if (partition.length == 0 || partition.start >= blockCount_ || end > blockCount_) {
                addFinding(UdfFindingCode::PartitionRangeOutOfBounds, UdfSeverity::Critical,
                            "partition " + std::to_string(partition.number) +
                                " range [" + std::to_string(partition.start) + ", " +
                                std::to_string(end) + ") is outside the image",
                            partition.start);
            }
        }

        for (auto left = partitions_.begin(); left != partitions_.end(); ++left) {
            for (auto right = std::next(left); right != partitions_.end(); ++right) {
                std::uint64_t leftEnd = static_cast<std::uint64_t>(left->second.start) +
                                        left->second.length;
                std::uint64_t rightEnd = static_cast<std::uint64_t>(right->second.start) +
                                         right->second.length;
                std::uint64_t overlapStart = std::max(left->second.start, right->second.start);
                std::uint64_t overlapEnd = std::min(leftEnd, rightEnd);
                if (overlapStart < overlapEnd) {
                    addFinding(UdfFindingCode::PartitionOverlap, UdfSeverity::Critical,
                                "partitions " + std::to_string(left->first) + " and " +
                                    std::to_string(right->first) +
                                    " overlap at logical blocks [" +
                                    std::to_string(overlapStart) + ", " +
                                    std::to_string(overlapEnd) + ")",
                                overlapStart);
                }
            }
        }
    }

    void processLogicalVolumes() {
        for (const LogicalVolumeRef& volume : logicalVolumes_) {
            std::uint32_t logicalBlockSize = image_.u32(volume.offset + 212);
            if (!isValidLogicalBlockSize(logicalBlockSize)) {
                addFinding(UdfFindingCode::LogicalBlockSizeInvalid, UdfSeverity::Critical,
                           "LogicalBlockSize must be a power of two in [512, 4096]",
                           volume.offset / blockSize_, volume.offset + 212);
            } else {
                report_.logicalBlockSize = logicalBlockSize;
                if (logicalBlockSize != blockSize_) {
                    addFinding(UdfFindingCode::LogicalBlockSizeInvalid, UdfSeverity::High,
                               "LVD LogicalBlockSize disagrees with the anchor/context block size",
                               volume.offset / blockSize_, volume.offset + 212);
                }
            }

            std::uint64_t mapStart = volume.offset + 440;
            if (volume.mapTableLength < 2 ||
                !image_.available(mapStart, volume.mapTableLength)) {
                addFinding(UdfFindingCode::PartitionMapMalformed, UdfSeverity::Critical,
                           "partition map table is truncated or has an invalid length",
                           volume.offset / blockSize_, volume.offset + 264);
                continue;
            }
            if (440ULL + volume.mapTableLength > blockSize_) {
                addFinding(UdfFindingCode::DescriptorLengthInvalid, UdfSeverity::High,
                           "partition map table extends beyond one logical block",
                           volume.offset / blockSize_, volume.offset + 264);
            }

            std::uint32_t position = 0;
            std::uint32_t mapsSeen = 0;
            while (position + 2 <= volume.mapTableLength) {
                std::uint64_t mapOffset = mapStart + position;
                std::uint8_t mapType = image_.u8(mapOffset);
                std::uint8_t mapLength = image_.u8(mapOffset + 1);
                if (mapLength < 2 || position + mapLength > volume.mapTableLength) {
                    addFinding(UdfFindingCode::PartitionMapMalformed, UdfSeverity::Critical,
                               "partition map length is zero or exceeds the map table",
                               volume.offset / blockSize_, mapOffset);
                    break;
                }

                if (mapType == 1) {
                    processTypeOnePartitionMap(mapOffset, mapLength);
                } else if (mapType == 2) {
                    processTypeTwoPartitionMap(mapOffset, mapLength);
                } else {
                    addFinding(UdfFindingCode::PartitionMapMalformed, UdfSeverity::High,
                               "unknown partition map type " + std::to_string(mapType),
                               volume.offset / blockSize_, mapOffset);
                }

                position += mapLength;
                ++mapsSeen;
                if (volume.partitionMapCount != 0 && mapsSeen >= volume.partitionMapCount) break;
            }
        }
    }

    void processTypeOnePartitionMap(std::uint64_t mapOffset, std::uint8_t mapLength) {
        if (mapLength < 4) return;
        std::uint16_t partitionNumber = image_.u16(mapOffset + 2);
        if (partitions_.find(partitionNumber) == partitions_.end()) {
            addFinding(UdfFindingCode::PartitionMapMissingPartition, UdfSeverity::Critical,
                       "Type 1 partition map references missing Partition Descriptor " +
                           std::to_string(partitionNumber),
                       mapOffset / blockSize_, mapOffset + 2);
        }
    }

    void processTypeTwoPartitionMap(std::uint64_t mapOffset, std::uint8_t mapLength) {
        if (mapLength < 40) {
            addFinding(UdfFindingCode::PartitionMapMalformed, UdfSeverity::High,
                       "Type 2 partition map is too short for partition number",
                       mapOffset / blockSize_, mapOffset);
            return;
        }

        std::string identifier;
        if (mapLength >= 36) {
            identifier.assign(reinterpret_cast<const char*>(image_.data + mapOffset + 4),
                              mapLength - 4);
        }
        std::uint16_t partitionNumber = image_.u16(mapOffset + 38);
        if (partitions_.find(partitionNumber) == partitions_.end()) {
            addFinding(UdfFindingCode::PartitionMapMissingPartition, UdfSeverity::Critical,
                       "Type 2 partition map references missing Partition Descriptor " +
                           std::to_string(partitionNumber),
                       mapOffset / blockSize_, mapOffset + 38);
        }

        if (identifier.find("UDF Sparable") == std::string::npos || mapLength < 64) return;

        std::uint8_t tableCount = image_.u8(mapOffset + 42);
        std::uint32_t tableSize = image_.u32(mapOffset + 44);
        if (tableCount > 4 || tableSize == 0) {
            addFinding(UdfFindingCode::SparingTableInvalid, UdfSeverity::High,
                       "Sparable Partition Map has invalid table count or size",
                       mapOffset / blockSize_, mapOffset + 42);
        }
        for (std::uint32_t index = 0; index < 4; ++index) {
            std::uint32_t tableBlock = image_.u32(mapOffset + 48 + index * 4);
            if (tableBlock == 0) continue;
            if (tableBlock >= blockCount_) {
                addFinding(UdfFindingCode::SparingEntryOutOfBounds, UdfSeverity::Critical,
                           "Sparing Table location is outside the image",
                           tableBlock, mapOffset + 48 + index * 4);
                continue;
            }
            parseSparingTable(tableBlock, partitionNumber);
        }
    }

    void parseSparingTable(std::uint32_t tableBlock, std::uint16_t partitionNumber) {
        std::uint64_t offset = static_cast<std::uint64_t>(tableBlock) * blockSize_;
        TagInfo tag;
        readTag(offset, tableBlock, blockSize_, tag);
        if (!image_.available(offset + 56, 8)) {
            addFinding(UdfFindingCode::SparingTableInvalid, UdfSeverity::Critical,
                       "Sparing Table header is truncated", tableBlock, offset);
            return;
        }

        std::uint16_t entryBytes = image_.u16(offset + 48);
        if (entryBytes % 8 != 0) {
            addFinding(UdfFindingCode::SparingTableInvalid, UdfSeverity::High,
                       "Sparing reallocation table length is not a multiple of eight",
                       tableBlock, offset + 48);
        }
        if (!image_.available(offset + 56, entryBytes)) {
            addFinding(UdfFindingCode::SparingTableInvalid, UdfSeverity::Critical,
                       "Sparing entries exceed the image", tableBlock, offset + 56);
            return;
        }

        PartitionInfo* partition = nullptr;
        auto partitionIt = partitions_.find(partitionNumber);
        if (partitionIt != partitions_.end()) partition = &partitionIt->second;

        std::map<std::uint64_t, std::uint64_t> remap;
        std::uint32_t entryCount = entryBytes / 8;
        for (std::uint32_t index = 0; index < entryCount; ++index) {
            std::uint64_t entryOffset = offset + 56 + index * 8;
            std::uint32_t original = image_.u32(entryOffset);
            std::uint32_t mapped = image_.u32(entryOffset + 4);

            if (partition != nullptr && original >= partition->length) {
                addFinding(UdfFindingCode::SparingEntryOutOfBounds, UdfSeverity::High,
                           "sparing original block is outside its partition",
                           tableBlock, entryOffset);
            }
            if (mapped >= blockCount_) {
                addFinding(UdfFindingCode::SparingEntryOutOfBounds, UdfSeverity::Critical,
                           "sparing mapped block is outside the image",
                           mapped, entryOffset + 4);
            }
            std::uint64_t sourceAbsolute = partition != nullptr
                ? static_cast<std::uint64_t>(partition->start) + original
                : original;
            remap[sourceAbsolute] = mapped;
        }

        std::set<std::uint64_t> visited;
        for (const auto& entry : remap) {
            std::uint64_t current = entry.first;
            std::set<std::uint64_t> path;
            std::uint32_t steps = 0;
            while (true) {
                auto nextIt = remap.find(current);
                if (nextIt == remap.end()) break;
                if (path.count(current)) {
                    addFinding(UdfFindingCode::SparingCycle, UdfSeverity::Critical,
                               "Sparing remap entries form a cycle at block " +
                                   std::to_string(current),
                               tableBlock, offset + 56);
                    break;
                }
                path.insert(current);
                current = nextIt->second;
                if (++steps > policy_.maxAdChainDepth) {
                    addFinding(UdfFindingCode::SparingCycle, UdfSeverity::Critical,
                               "Sparing remap chain exceeds the configured depth",
                               tableBlock, offset + 56);
                    break;
                }
            }
            (void)visited;
        }
    }

    void scanBlockDescriptors() {
        for (std::uint64_t block = 0; block < blockCount_; ++block) {
            std::uint64_t offset = block * blockSize_;
            std::uint16_t tagId = image_.u16(offset);
            if (tagId == TAG_FILE_ENTRY || tagId == TAG_EXTENDED_FILE_ENTRY) {
                processFileEntry(static_cast<std::uint32_t>(block), offset, tagId);
            } else if (tagId == TAG_EA_HEADER) {
                TagInfo tag;
                if (readTag(offset, block, blockSize_, tag)) {
                    parseEaHeader(offset, 16ULL + tag.crcLength,
                                  static_cast<std::uint32_t>(block));
                }
            } else if (tagId == TAG_ALLOC_EXTENT || tagId == TAG_FID ||
                       tagId == TAG_FILE_SET || tagId == TAG_PVD ||
                       tagId == TAG_ANCHOR || tagId == TAG_PARTITION ||
                       tagId == TAG_LOGICAL_VOLUME || tagId == TAG_TERMINATOR) {
                TagInfo tag;
                readTag(offset, block, blockSize_, tag);
            }
        }
    }

    std::uint16_t defaultPartitionForBlock(std::uint32_t block) const {
        for (const auto& entry : partitions_) {
            const PartitionInfo& partition = entry.second;
            if (block >= partition.start && block < partition.start + partition.length) {
                return entry.first;
            }
        }
        if (!partitions_.empty()) return partitions_.begin()->first;
        return 0;
    }

    PartitionInfo* resolvePartition(std::uint16_t requested, std::uint16_t fallback) {
        auto requestedIt = partitions_.find(requested);
        if (requestedIt != partitions_.end()) return &requestedIt->second;
        auto fallbackIt = partitions_.find(fallback);
        if (fallbackIt != partitions_.end()) return &fallbackIt->second;
        return nullptr;
    }

    void processFileEntry(std::uint32_t block, std::uint64_t offset, std::uint16_t tagId) {
        TagInfo tag;
        readTag(offset, block, blockSize_, tag);

        FileInfo file;
        file.block = block;
        file.offset = offset;
        file.tagId = tagId;
        file.fileType = image_.u8(offset + 27);
        std::uint16_t icbFlags = image_.u16(offset + 34);
        file.adType = static_cast<std::uint8_t>(icbFlags & 0x0007U);
        file.defaultPartition = defaultPartitionForBlock(block);
        file.informationLength = image_.u64(offset + 56);
        file.isDirectory = file.fileType == 4 || file.fileType == 3;
        file.isSymlink = file.fileType == 12 || file.fileType == 13;
        file.isRegular = file.fileType == 5 || file.fileType == 0;

        std::uint16_t strategyType = image_.u16(offset + 20);
        if (strategyType != 4 && strategyType != 4096) {
            addFinding(UdfFindingCode::IcbStrategyUnsupported, UdfSeverity::High,
                       "ICB Strategy Type " + std::to_string(strategyType) +
                           " is outside the supported UDF strategy-4 family",
                       block, offset + 20);
        }
        if (file.adType > 3) {
            addFinding(UdfFindingCode::IcbTagInvalid, UdfSeverity::Critical,
                       "ICB Flags allocation-descriptor type is invalid", block, offset + 34);
        }
        if (file.informationLength > policy_.maxInformationLength) {
            addFinding(UdfFindingCode::AllocationLengthExceeded, UdfSeverity::High,
                       "InformationLength exceeds the configured safety limit",
                       block, offset + 56);
        }

        std::uint32_t lengthFieldOffset = tagId == TAG_EXTENDED_FILE_ENTRY ? 208 : 168;
        std::uint32_t variableOffset = tagId == TAG_EXTENDED_FILE_ENTRY ? 216 : 176;
        file.extendedAttributeLength = image_.u32(offset + lengthFieldOffset);
        file.allocationDescriptorLength = image_.u32(offset + lengthFieldOffset + 4);
        file.allocationDescriptorStart = offset + variableOffset + file.extendedAttributeLength;

        std::uint64_t variableEnd = static_cast<std::uint64_t>(variableOffset) +
                                    file.extendedAttributeLength +
                                    file.allocationDescriptorLength;
        if (variableEnd > blockSize_ || !image_.available(offset, variableEnd)) {
            addFinding(UdfFindingCode::AllocationDescriptorLength, UdfSeverity::Critical,
                       "Extended Attribute and Allocation Descriptor area exceeds the File Entry block",
                       block, offset + lengthFieldOffset);
        }

        std::uint64_t eaStart = offset + variableOffset;
        if (file.extendedAttributeLength != 0) {
            if (image_.u16(eaStart) == TAG_EA_HEADER) {
                parseEaHeader(eaStart, file.extendedAttributeLength, block);
            } else {
                addFinding(UdfFindingCode::EaHeaderBounds, UdfSeverity::High,
                           "inline Extended Attribute area does not begin with Tag 262",
                           block, eaStart);
            }
        }

        if (file.adType <= 2) {
            std::uint32_t adSize = allocationDescriptorSize(file.adType);
            if (file.allocationDescriptorLength % adSize != 0) {
                addFinding(UdfFindingCode::AllocationDescriptorLength, UdfSeverity::Critical,
                           "Allocation Descriptor length is not a multiple of the AD size",
                           block, offset + lengthFieldOffset + 4);
            }
            bool adRangeAvailable = image_.available(file.allocationDescriptorStart,
                                                      file.allocationDescriptorLength);
            if (!adRangeAvailable) {
                addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                           "Allocation Descriptor array exceeds the image",
                           block, file.allocationDescriptorStart);
            }
            std::set<std::uint32_t> visitedAed;
            if (adRangeAvailable) {
                parseAllocationBuffer(file, file.allocationDescriptorStart,
                                     file.allocationDescriptorLength, file.adType,
                                     file.defaultPartition, visitedAed, 0);
            }
        }

        if (policy_.strictAllocationLength && file.allocatedBytes > file.informationLength) {
            addFinding(UdfFindingCode::AllocationLengthExceeded, UdfSeverity::Critical,
                       "sum of allocation extent lengths (" +
                           std::to_string(file.allocatedBytes) +
                           ") exceeds InformationLength (" +
                           std::to_string(file.informationLength) + ")",
                       block, offset + 56);
        }

        files_.emplace(block, std::move(file));
    }

    static std::uint32_t allocationDescriptorSize(std::uint8_t adType) {
        if (adType == 0) return 8;
        if (adType == 1) return 16;
        return 20;
    }

    void parseAllocationBuffer(FileInfo& file, std::uint64_t base, std::uint32_t length,
                               std::uint8_t adType, std::uint16_t defaultPartition,
                               std::set<std::uint32_t>& visitedAed, std::uint32_t depth) {
        const std::uint32_t adSize = allocationDescriptorSize(adType);
        std::uint32_t position = 0;

        while (position + adSize <= length) {
            std::uint64_t adOffset = base + position;
            std::uint32_t rawLengthType = image_.u32(adOffset);
            std::uint32_t extentType = rawLengthType >> 30;
            std::uint64_t extentLength = rawLengthType & 0x3FFFFFFFULL;

            std::uint32_t logicalBlock = 0;
            std::uint16_t partitionReference = defaultPartition;
            if (adType == 2) {
                logicalBlock = image_.u32(adOffset + 12);
                partitionReference = image_.u16(adOffset + 16);
            } else {
                logicalBlock = image_.u32(adOffset + 4);
                if (adType == 1) partitionReference = image_.u16(adOffset + 8);
            }

            if (extentType == 3) {
                std::uint16_t targetPartition = adType == 0 ? defaultPartition : partitionReference;
                PartitionInfo* partition = resolvePartition(targetPartition, defaultPartition);
                std::uint64_t aedBlock64 = partition != nullptr
                    ? static_cast<std::uint64_t>(partition->start) + logicalBlock
                    : logicalBlock;
                if (aedBlock64 > 0xFFFFFFFFULL) {
                    addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                                "Allocation Extent Descriptor block overflows", file.block, adOffset);
                    return;
                }
                std::uint32_t aedBlock = static_cast<std::uint32_t>(aedBlock64);

                if (visitedAed.count(aedBlock) != 0) {
                    addFinding(UdfFindingCode::AdChainCycle, UdfSeverity::Critical,
                               "Allocation Extent Descriptor chain revisits block " +
                                   std::to_string(aedBlock),
                               file.block, aedBlock * blockSize_);
                    return;
                }
                if (depth + 1 > policy_.maxAdChainDepth) {
                    addFinding(UdfFindingCode::AdChainDepth, UdfSeverity::Critical,
                               "Allocation Extent Descriptor chain exceeds depth " +
                                   std::to_string(policy_.maxAdChainDepth),
                               file.block, aedBlock * blockSize_);
                    return;
                }

                visitedAed.insert(aedBlock);
                std::uint64_t aedOffset = static_cast<std::uint64_t>(aedBlock) * blockSize_;
                TagInfo aedTag;
                readTag(aedOffset, aedBlock, blockSize_, aedTag);
                if (aedTag.id != TAG_ALLOC_EXTENT) {
                    addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                               "continuation AD does not point to Tag 258 Allocation Extent Descriptor",
                               aedBlock, aedOffset);
                }
                if (!image_.available(aedOffset + 20, 4)) {
                    addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                               "Allocation Extent Descriptor length field is truncated",
                               aedBlock, aedOffset + 20);
                    return;
                }
                std::uint32_t aedAdLength = image_.u32(aedOffset + 20);
                if (!image_.available(aedOffset + 24, aedAdLength)) {
                    addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                               "Allocation Descriptors in Allocation Extent Descriptor are out of bounds",
                               aedBlock, aedOffset + 24);
                    return;
                }
                parseAllocationBuffer(file, aedOffset + 24, aedAdLength, adType,
                                      defaultPartition, visitedAed, depth + 1);
                return;
            }

            processDataExtent(file, extentLength, logicalBlock,
                              adType == 0 ? defaultPartition : partitionReference);
            position += adSize;
        }

        if (position != length) {
            addFinding(UdfFindingCode::AllocationDescriptorLength, UdfSeverity::Critical,
                       "trailing bytes in Allocation Descriptor array are shorter than one AD",
                       file.block, base + position);
        }
    }

    void processDataExtent(FileInfo& file, std::uint64_t extentLength,
                           std::uint32_t logicalBlock, std::uint16_t partitionNumber) {
        if (extentLength == 0) return;
        PartitionInfo* partition = resolvePartition(partitionNumber, file.defaultPartition);
        if (partition == nullptr) {
            addFinding(UdfFindingCode::PartitionMapMissingPartition, UdfSeverity::Critical,
                       "allocation extent references unknown partition " +
                           std::to_string(partitionNumber),
                       file.block);
            return;
        }

        std::uint64_t partitionStartBlock = static_cast<std::uint64_t>(partition->start);
        std::uint64_t partitionEndBlock = partitionStartBlock + partition->length;
        std::uint64_t partitionStartByte = partitionStartBlock * blockSize_;
        std::uint64_t partitionEndByte = partitionEndBlock * blockSize_;
        std::uint64_t startByte = partitionStartByte +
                                  static_cast<std::uint64_t>(logicalBlock) * blockSize_;
        std::uint64_t endByte = startByte + extentLength;

        if (endByte < startByte || endByte > partitionEndByte ||
            endByte > image_.size || startByte >= image_.size) {
            addFinding(UdfFindingCode::AllocationDescriptorBounds, UdfSeverity::Critical,
                       "allocation extent [" + std::to_string(startByte) + ", " +
                           std::to_string(endByte) + ") is outside partition " +
                           std::to_string(partition->number),
                       file.block, startByte);
            return;
        }

        for (const ClaimedRange& range : claimedRanges_) {
            if (startByte < range.endByte && range.startByte < endByte) {
                addFinding(UdfFindingCode::PhysicalBlockOverlap, UdfSeverity::Critical,
                           "file entry " + std::to_string(file.block) +
                               " overlaps physical allocation owned by file entry " +
                               std::to_string(range.ownerBlock) +
                               " at byte range [" + std::to_string(std::max(startByte, range.startByte)) +
                               ", " + std::to_string(std::min(endByte, range.endByte)) + ")",
                           file.block, startByte);
                break;
            }
        }

        FileExtent extent;
        extent.startByte = startByte;
        extent.endByte = endByte;
        extent.blockStart = partition->start + logicalBlock;
        extent.ownerBlock = file.block;
        file.extents.push_back(extent);
        file.allocatedBytes += extentLength;
        claimedRanges_.push_back({startByte, endByte, extent.blockStart, file.block});
    }

    void parseDirectories() {
        std::vector<DirectoryEdge> edges;
        for (auto& entry : files_) {
            FileInfo& directory = entry.second;
            if (!directory.isDirectory) continue;
            for (const FileExtent& extent : directory.extents) {
                parseFidExtent(directory, extent, edges);
            }
        }
        detectDirectoryCycles(edges);
    }

    void parseFidExtent(const FileInfo& directory, const FileExtent& extent,
                        std::vector<DirectoryEdge>& edges) {
        std::uint64_t position = 0;
        std::uint64_t extentLength = extent.endByte - extent.startByte;

        while (position + 16 <= extentLength) {
            std::uint64_t fidOffset = extent.startByte + position;
            if (image_.u16(fidOffset) != TAG_FID) break;

            std::uint64_t containingBlock = fidOffset / blockSize_;
            TagInfo fidTag;
            readTag(fidOffset, containingBlock, blockSize_, fidTag);

            if (!image_.available(fidOffset, 28)) {
                addFinding(UdfFindingCode::FidBounds, UdfSeverity::Critical,
                           "File Identifier Descriptor header is truncated",
                           directory.block, fidOffset);
                break;
            }

            std::uint8_t nameLength = image_.u8(fidOffset + 19);
            std::uint16_t implementationUseLength = image_.u16(fidOffset + 26);
            std::uint64_t nameStart = 28ULL + implementationUseLength;
            std::uint64_t nameEnd = nameStart + nameLength;
            std::uint64_t recordLength = (nameEnd + 3ULL) & ~3ULL;

            if (recordLength == 0 || recordLength > extentLength - position ||
                !image_.available(fidOffset, recordLength)) {
                addFinding(UdfFindingCode::FidBounds, UdfSeverity::Critical,
                           "FID ImplementationUse/Name lengths or 4-byte alignment padding exceed its directory extent",
                           directory.block, fidOffset + 26);
                break;
            }

            bool encodingOk = false;
            std::string name = decodeCs0(image_.data + fidOffset + nameStart,
                                         nameLength, encodingOk);
            if (!encodingOk) {
                addFinding(UdfFindingCode::FidEncodingInvalid, UdfSeverity::High,
                           "FID uses an unsupported or malformed OSTA CS0 compression",
                           directory.block, fidOffset + 28);
            } else if (name.find('\0') != std::string::npos ||
                       name.find('/') != std::string::npos ||
                       name.find("..") != std::string::npos) {
                addFinding(UdfFindingCode::FidPathTraversal, UdfSeverity::Critical,
                           "CS0 filename contains NUL, '/', or a '..' traversal component: " + name,
                           directory.block, fidOffset + nameStart);
            }

            std::uint8_t characteristics = image_.u8(fidOffset + 18);
            std::uint32_t icbBlock = image_.u32(fidOffset + 20);
            std::uint16_t icbPartition = image_.u16(fidOffset + 24);
            PartitionInfo* partition = resolvePartition(icbPartition, directory.defaultPartition);
            std::uint32_t targetBlock = partition != nullptr
                ? partition->start + icbBlock
                : icbBlock;

            bool targetDirectory = (characteristics & 0x02U) != 0;
            auto targetIt = files_.find(targetBlock);
            if (targetIt != files_.end() && targetIt->second.isDirectory) {
                targetDirectory = true;
            }

            DirectoryEdge edge;
            edge.fromBlock = directory.block;
            edge.toBlock = targetBlock;
            edge.fidOffset = fidOffset;
            edge.name = name;
            edge.directoryTarget = targetDirectory;
            edges.push_back(edge);

            position += recordLength;
        }
    }

    void detectDirectoryCycles(const std::vector<DirectoryEdge>& edges) {
        std::map<std::uint32_t, std::vector<std::uint32_t>> adjacency;
        for (const DirectoryEdge& edge : edges) {
            if (edge.directoryTarget) adjacency[edge.fromBlock].push_back(edge.toBlock);
        }

        std::map<std::uint32_t, int> state;
        std::function<bool(std::uint32_t, std::uint32_t)> visit =
            [&](std::uint32_t node, std::uint32_t depth) -> bool {
                int& nodeState = state[node];
                if (nodeState == 1) {
                    addFinding(UdfFindingCode::DirectoryCycle, UdfSeverity::Critical,
                               "directory hierarchy contains a cycle at File Entry block " +
                                   std::to_string(node),
                               node);
                    return true;
                }
                if (nodeState == 2) return false;
                nodeState = 1;

                if (depth > policy_.maxDirectoryDepth) {
                    addFinding(UdfFindingCode::DirectoryCycle, UdfSeverity::Critical,
                               "directory nesting exceeds the configured maximum depth", node);
                    return true;
                }

                auto children = adjacency.find(node);
                if (children != adjacency.end()) {
                    for (std::uint32_t child : children->second) {
                        if (visit(child, depth + 1)) return true;
                    }
                }
                nodeState = 2;
                return false;
            };

        for (const auto& entry : adjacency) {
            if (visit(entry.first, 0)) break;
        }
    }

    void parseEaHeader(std::uint64_t headerOffset, std::uint32_t extendedAttributeLength,
                       std::uint32_t ownerBlock) {
        if (extendedAttributeLength < 24 ||
            !image_.available(headerOffset, extendedAttributeLength)) {
            addFinding(UdfFindingCode::EaHeaderBounds, UdfSeverity::Critical,
                       "Extended Attribute Header Descriptor area is truncated",
                       ownerBlock, headerOffset);
            return;
        }

        TagInfo headerTag;
        readTag(headerOffset, ownerBlock, blockSize_, headerTag);

        std::uint32_t implementationLocation = image_.u32(headerOffset + 16);
        std::uint32_t applicationLocation = image_.u32(headerOffset + 20);
        bool locationsValid =
            implementationLocation >= 24 &&
            implementationLocation <= extendedAttributeLength &&
            applicationLocation >= implementationLocation &&
            applicationLocation <= extendedAttributeLength;

        if (!locationsValid) {
            addFinding(UdfFindingCode::EaLocationOrder, UdfSeverity::Critical,
                       "EA Implementation/Application locations are not monotonic or are out of bounds "
                       "(impl=" + std::to_string(implementationLocation) +
                           ", app=" + std::to_string(applicationLocation) +
                           ", length=" + std::to_string(extendedAttributeLength) + ")",
                       ownerBlock, headerOffset + 16);
            return;
        }

        parseEaRecordRange(headerOffset, extendedAttributeLength,
                           implementationLocation, applicationLocation, ownerBlock);
        parseEaRecordRange(headerOffset, extendedAttributeLength,
                           applicationLocation, extendedAttributeLength, ownerBlock);
    }

    void parseEaRecordRange(std::uint64_t base, std::uint32_t totalLength,
                           std::uint32_t start, std::uint32_t end, std::uint32_t ownerBlock) {
        std::uint32_t position = start;
        std::uint32_t recordCount = 0;

        while (position + 12 <= end) {
            std::uint64_t recordOffset = base + position;
            std::uint32_t attributeLength = image_.u32(recordOffset + 8);
            if (attributeLength == 0) {
                addFinding(UdfFindingCode::EaRecordLength, UdfSeverity::Critical,
                           "Extended Attribute record has zero length",
                           ownerBlock, recordOffset + 8);
                return;
            }
            if (attributeLength < 12 || static_cast<std::uint64_t>(position) + attributeLength > end) {
                addFinding(UdfFindingCode::EaOverflow, UdfSeverity::Critical,
                           "Extended Attribute record length " +
                               std::to_string(attributeLength) +
                               " overflows LengthOfExtendedAttributes",
                           ownerBlock, recordOffset + 8);
                return;
            }
            ++recordCount;
            if (recordCount > policy_.maxEaRecords) {
                addFinding(UdfFindingCode::EaRecordLength, UdfSeverity::High,
                           "Extended Attribute record count exceeds configured limit",
                           ownerBlock, recordOffset);
                return;
            }
            position += attributeLength;
        }
        (void)totalLength;
    }
};

} // namespace

UdfInspector::UdfInspector() : policy_(UdfPolicy{}) {}

UdfInspector::UdfInspector(UdfPolicy policy) : policy_(std::move(policy)) {}

UdfReport UdfInspector::inspect(const std::vector<std::uint8_t>& image) const {
    return inspect(image.data(), image.size());
}

UdfReport UdfInspector::inspect(const std::uint8_t* data, std::size_t size) const {
    UdfReport report;
    report.policy = policy_;
    if (data == nullptr || size == 0) {
        report.inspectionComplete = true;
        report.findings.push_back({UdfSeverity::Critical, UdfFindingCode::ImageTruncated,
                                    udfFindingCodeName(UdfFindingCode::ImageTruncated),
                                    "empty or null UDF image", 0, 0, {}});
        return report;
    }
    ImageView view{data, size};
    InspectionEngine engine(policy_, view, report);
    return engine.run();
}

UdfReport UdfInspector::inspectFile(const std::string& path) const {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        UdfReport report;
        report.policy = policy_;
        report.inspectionComplete = true;
        report.findings.push_back({UdfSeverity::Critical, UdfFindingCode::ReadFailed,
                                    udfFindingCodeName(UdfFindingCode::ReadFailed),
                                    "unable to open image: " + path, 0, 0, {}});
        return report;
    }

    file.seekg(0, std::ios::end);
    std::streamoff length = file.tellg();
    if (length < 0) {
        UdfReport report;
        report.policy = policy_;
        report.inspectionComplete = true;
        report.findings.push_back({UdfSeverity::Critical, UdfFindingCode::ReadFailed,
                                    udfFindingCodeName(UdfFindingCode::ReadFailed),
                                    "unable to determine image size: " + path, 0, 0, {}});
        return report;
    }

    std::vector<std::uint8_t> image(static_cast<std::size_t>(length));
    file.seekg(0, std::ios::beg);
    if (length > 0) {
        file.read(reinterpret_cast<char*>(image.data()), length);
        if (!file) {
            UdfReport report;
            report.policy = policy_;
            report.inspectionComplete = true;
            report.findings.push_back({UdfSeverity::Critical, UdfFindingCode::ReadFailed,
                                        udfFindingCodeName(UdfFindingCode::ReadFailed),
                                        "short read while loading image: " + path, 0, 0, {}});
            return report;
        }
    }
    return inspect(image);
}

std::uint16_t UdfInspector::crc16Ccitt(const std::uint8_t* data, std::size_t length,
                                        std::uint16_t initial) {
    std::uint16_t crc = initial;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= static_cast<std::uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000U) != 0) {
                crc = static_cast<std::uint16_t>((crc << 1) ^ 0x1021U);
            } else {
                crc = static_cast<std::uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

std::uint8_t UdfInspector::descriptorTagChecksum(const std::uint8_t tag[16]) {
    unsigned int sum = 0;
    for (std::size_t i = 0; i < 16; ++i) {
        if (i != 4) sum += tag[i];
    }
    return static_cast<std::uint8_t>(sum & 0xFFU);
}

} // namespace udfinspect
