#include "vhdx_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <limits>
#include <string>
#include <vector>

namespace vhdx_audit::detail {

namespace {

std::string hex64(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

// Minimal UTF-16LE -> UTF-8 conversion for Parent Locator strings.
std::string utf16LeToUtf8(const std::uint8_t* data, std::size_t byteLength) {
    std::string result;
    result.reserve(byteLength);
    for (std::size_t i = 0; i + 1 < byteLength; i += 2) {
        std::uint32_t codeUnit =
            static_cast<std::uint32_t>(data[i]) |
            (static_cast<std::uint32_t>(data[i + 1]) << 8);
        std::uint32_t codepoint = codeUnit;
        if (codeUnit >= 0xD800 && codeUnit <= 0xDBFF && i + 3 < byteLength) {
            const std::uint32_t low =
                static_cast<std::uint32_t>(data[i + 2]) |
                (static_cast<std::uint32_t>(data[i + 3]) << 8);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                codepoint = 0x10000 + ((codeUnit - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
        }
        if (codepoint < 0x80) {
            result.push_back(static_cast<char>(codepoint));
        } else if (codepoint < 0x800) {
            result.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else if (codepoint < 0x10000) {
            result.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else {
            result.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
    }
    return result;
}

// Recognizes host-side path references that must never be accepted from an
// external image: Windows drive paths, UNC/extended paths and POSIX paths.
bool looksLikeHostPath(const std::string& value) {
    if (value.size() >= 3) {
        const unsigned char first = static_cast<unsigned char>(value[0]);
        if (std::isalpha(first) && value[1] == ':' &&
            (value[2] == '\\' || value[2] == '/')) {
            return true;  // C:\... or C:/...
        }
    }
    if (value.size() >= 2 && value[0] == '\\' && value[1] == '\\') return true;
    if (value.size() >= 2 && value[0] == '/' && value[1] == '/') return true;
    if (!value.empty() && value[0] == '/') return true;
    return false;
}

const MetadataItemView* findMetadataItem(const MetadataInfo& metadata,
                                         const Guid& id) {
    for (const MetadataItemView& item : metadata.items) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

void scanMetadataItemOverlaps(const Image& image, std::uint64_t regionBase,
                             AuditReport& report) {
    struct Interval {
        std::uint32_t offset;
        std::uint32_t length;
        Guid id;
    };
    std::vector<Interval> intervals;
    for (const MetadataItemView& item : report.metadata.items) {
        if (item.length == 0) continue;
        intervals.push_back({item.regionRelativeOffset, item.length, item.id});
    }
    std::sort(intervals.begin(), intervals.end(),
              [](const Interval& a, const Interval& b) {
                  if (a.offset != b.offset) return a.offset < b.offset;
                  return a.length < b.length;
              });
    for (std::size_t i = 0; i < intervals.size(); ++i) {
        const std::uint64_t endA =
            static_cast<std::uint64_t>(intervals[i].offset) + intervals[i].length;
        for (std::size_t j = i + 1; j < intervals.size(); ++j) {
            const std::uint64_t startB = intervals[j].offset;
            if (startB >= endA) break;
            addFinding(report, Code::MetadataItemOverlap, Severity::Error,
                       "metadata items overlap in the Metadata region: " +
                           intervals[i].id.toString() + " and " +
                           intervals[j].id.toString(),
                       regionBase + startB, "metadata table");
        }
    }
    (void)image;
}

void auditParentLocator(const Image& image, std::uint64_t regionBase,
                        const MetadataItemView& item, AuditReport& report) {
    MetadataInfo& metadata = report.metadata;
    metadata.hasParentLocator = true;

    const std::uint64_t itemBase = regionBase + item.regionRelativeOffset;
    if (item.length < kPlHeaderSize) {
        addFinding(report, Code::ParentLocatorMissing, Severity::Error,
                   "Parent Locator item is shorter than its 20-byte header",
                   itemBase, "metadata:ParentLocator");
        return;
    }

    const std::uint16_t keyValueCount =
        image.u16(itemBase + kPlKeyValueCount).value_or(0);
    for (std::uint16_t i = 0; i < keyValueCount; ++i) {
        const std::uint64_t recordOffset =
            itemBase + kPlHeaderSize +
            static_cast<std::uint64_t>(i) * kPlEntrySize;
        if (!image.hasRange(recordOffset, kPlEntrySize)) break;

        const std::uint32_t keyOffset =
            image.u32(recordOffset + kPleKeyOffset).value_or(0);
        const std::uint32_t valueOffset =
            image.u32(recordOffset + kPleValueOffset).value_or(0);
        const std::uint16_t keyLengthBytes =
            image.u16(recordOffset + kPleKeyLength).value_or(0);
        const std::uint16_t valueLengthBytes =
            image.u16(recordOffset + kPleValueLength).value_or(0);

        const std::uint64_t keyEnd =
            static_cast<std::uint64_t>(keyOffset) + keyLengthBytes;
        const std::uint64_t valueEnd =
            static_cast<std::uint64_t>(valueOffset) + valueLengthBytes;
        if (keyEnd > item.length || valueEnd > item.length) {
            addFinding(report, Code::MetadataItemOutOfRegion, Severity::Error,
                       "Parent Locator key/value extent escapes the item",
                       itemBase, "metadata:ParentLocator");
            continue;
        }

        const std::uint8_t* keyPtr =
            image.at(itemBase + keyOffset, keyLengthBytes);
        const std::uint8_t* valuePtr =
            image.at(itemBase + valueOffset, valueLengthBytes);
        const std::string key =
            keyPtr != nullptr ? utf16LeToUtf8(keyPtr, keyLengthBytes) : std::string();
        const std::string value =
            valuePtr != nullptr ? utf16LeToUtf8(valuePtr, valueLengthBytes) : std::string();

        if (!value.empty()) metadata.parentPaths.push_back(value);
        if (looksLikeHostPath(value) || looksLikeHostPath(key)) {
            addFinding(report, Code::ParentHostPathLeak, Severity::Error,
                       "external Parent Locator references a host path "
                       "(key=\"" + key + "\", value=\"" + value +
                       "\"); host-path leakage / external dependency blocked",
                       itemBase + valueOffset, "metadata:ParentLocator");
        }
    }
}

void auditMetadataRegion(const Image& image, AuditReport& report,
                         const RegionEntryView& region) {
    MetadataInfo& metadata = report.metadata;
    const std::uint64_t base = region.fileOffset;
    const std::uint32_t regionLength = region.length;
    const std::string target = "metadataRegion@" + hex64(base);

    if (!image.hasRange(base, kMetadataTableHeaderSize)) {
        addFinding(report, Code::MetadataMagicBad, Severity::Critical,
                   "Metadata region is too small for the 32-byte table header",
                   base, target);
        return;
    }
    const std::uint8_t* signature = image.at(base + kMtSig, 8);
    if (signature == nullptr || std::memcmp(signature, "metadata", 8) != 0) {
        addFinding(report, Code::MetadataMagicBad, Severity::Critical,
                   "Metadata table signature must be \"metadata\"", base, target);
        return;
    }
    metadata.tableMagicOk = true;

    metadata.entryCount = image.u16(base + kMtEntryCount).value_or(0);
    if (metadata.entryCount > kMaxMetadataEntries) {
        addFinding(report, Code::MetadataEntryCountTooLarge, Severity::Error,
                   "Metadata EntryCount " +
                       std::to_string(metadata.entryCount) +
                       " exceeds " + std::to_string(kMaxMetadataEntries),
                   base + kMtEntryCount, target);
    }

    const std::uint32_t parseCount =
        std::min<std::uint32_t>(metadata.entryCount, kMaxMetadataEntries);
    for (std::uint32_t i = 0; i < parseCount; ++i) {
        const std::uint64_t entryOffset =
            base + kMetadataTableHeaderSize +
            static_cast<std::uint64_t>(i) * kMetadataEntrySize;
        if (!image.hasRange(entryOffset, kMetadataEntrySize)) break;

        MetadataItemView item;
        item.id = image.guidAt(entryOffset + kMeItemId);
        item.regionRelativeOffset =
            image.u32(entryOffset + kMeOffset).value_or(0);
        item.length = image.u32(entryOffset + kMeLength).value_or(0);
        item.flags = image.u32(entryOffset + kMeFlags).value_or(0);
        metadata.items.push_back(item);

        if (item.length == 0 && item.regionRelativeOffset == 0) continue;

        if (item.regionRelativeOffset < kMetadataItemMinOffset) {
            addFinding(report, Code::MetadataItemOffsetInvalid, Severity::Error,
                       "metadata item " + item.id.toString() +
                           " Offset " + std::to_string(item.regionRelativeOffset) +
                           " is below the required 64 KiB relative offset",
                       base + item.regionRelativeOffset, target);
        }
        const std::uint64_t itemEnd =
            static_cast<std::uint64_t>(item.regionRelativeOffset) + item.length;
        if (itemEnd > regionLength) {
            addFinding(report, Code::MetadataItemOutOfRegion, Severity::Error,
                       "metadata item " + item.id.toString() +
                           " extent escapes the Metadata region",
                       base + item.regionRelativeOffset, target);
        } else if (!image.hasRange(base + item.regionRelativeOffset, item.length)) {
            addFinding(report, Code::MetadataItemOutOfRegion, Severity::Error,
                       "metadata item " + item.id.toString() +
                           " data is not fully readable in the image",
                       base + item.regionRelativeOffset, target);
        }
    }

    scanMetadataItemOverlaps(image, base, report);

    // File Parameters (current spec GUID, plus the legacy alias).
    const MetadataItemView* fileParams = findMetadataItem(metadata, guidFileParameters());
    if (fileParams == nullptr) {
        fileParams = findMetadataItem(metadata, guidFileParametersLegacy());
    }
    if (fileParams == nullptr) {
        addFinding(report, Code::MetadataRequiredItemMissing, Severity::Error,
                   "required File Parameters metadata item " +
                       guidFileParameters().toString() + " not found",
                   base, target);
    } else {
        metadata.hasFileParameters = true;
        if (fileParams->length < 8) {
            addFinding(report, Code::FileParametersBlockSizeInvalid, Severity::Error,
                       "File Parameters item must contain at least BlockSize u32 "
                       "and Flags u32",
                       base + fileParams->regionRelativeOffset, target);
        } else {
            const std::uint64_t fpBase = base + fileParams->regionRelativeOffset;
            metadata.blockSize = image.u32(fpBase + kFpBlockSize).value_or(0);
            metadata.fileParametersFlags =
                image.u32(fpBase + kFpFlags).value_or(0);
            metadata.leaveBlocksAllocated =
                (metadata.fileParametersFlags & kFpFlagLeaveBlocksAllocated) != 0;
            metadata.hasParent =
                (metadata.fileParametersFlags & kFpFlagHasParent) != 0;

            const std::uint32_t blockSize = metadata.blockSize;
            const bool powerOfTwo =
                blockSize != 0 && (blockSize & (blockSize - 1)) == 0;
            if (!powerOfTwo || blockSize < kBlockSizeMin ||
                blockSize > kBlockSizeMax) {
                addFinding(report, Code::FileParametersBlockSizeInvalid,
                           Severity::Error,
                           "BlockSize " + std::to_string(blockSize) +
                               " is not a power of two in [1 MiB, 256 MiB]",
                           fpBase + kFpBlockSize, target);
            }
            if (report.options.strict &&
                (metadata.fileParametersFlags & ~kFpFlagsKnownMask) != 0) {
                addFinding(report, Code::FileParametersFlagsReservedSet,
                           Severity::Error,
                           "File Parameters Flags 0x" +
                               [](std::uint32_t v) {
                                   char b[16];
                                   std::snprintf(b, sizeof(b), "%08x", v);
                                   return std::string(b);
                               }(metadata.fileParametersFlags) +
                               " sets reserved bits (only bits 0-1 are defined)",
                           fpBase + kFpFlags, target);
            }
            if (metadata.hasParent) {
                addFinding(report, Code::HasParentExternalDifferencing,
                           Severity::Critical,
                           "File Parameters HasParent=1: this is an external "
                           "differencing VHDX; admission policy blocks it "
                           "because the host parent path is outside the sandbox",
                           fpBase + kFpFlags, target);
            }
        }
    }

    const MetadataItemView* virtualDiskSize =
        findMetadataItem(metadata, guidVirtualDiskSize());
    if (virtualDiskSize == nullptr) {
        addFinding(report, Code::MetadataRequiredItemMissing, Severity::Error,
                   "required Virtual Disk Size metadata item " +
                       guidVirtualDiskSize().toString() + " not found",
                   base, target);
    } else if (virtualDiskSize->length >= 8) {
        metadata.hasVirtualDiskSize = true;
        metadata.virtualDiskSize =
            image.u64(base + virtualDiskSize->regionRelativeOffset).value_or(0);
    }

    const MetadataItemView* logicalSector =
        findMetadataItem(metadata, guidLogicalSectorSize());
    if (logicalSector == nullptr) {
        addFinding(report, Code::MetadataRequiredItemMissing, Severity::Error,
                   "required Logical Sector Size metadata item " +
                       guidLogicalSectorSize().toString() + " not found",
                   base, target);
    } else if (logicalSector->length >= 4) {
        metadata.hasLogicalSectorSize = true;
        metadata.logicalSectorSize =
            image.u32(base + logicalSector->regionRelativeOffset).value_or(0);
        if (metadata.logicalSectorSize != 512 &&
            metadata.logicalSectorSize != 4096) {
            addFinding(report, Code::LogicalSectorSizeInvalid, Severity::Error,
                       "Logical Sector Size must be 512 or 4096, got " +
                           std::to_string(metadata.logicalSectorSize),
                       base + logicalSector->regionRelativeOffset, target);
        }
    }

    const MetadataItemView* physicalSector =
        findMetadataItem(metadata, guidPhysicalSectorSize());
    if (physicalSector == nullptr) {
        addFinding(report, Code::MetadataRequiredItemMissing, Severity::Error,
                   "required Physical Sector Size metadata item " +
                       guidPhysicalSectorSize().toString() + " not found",
                   base, target);
    } else if (physicalSector->length >= 4) {
        metadata.hasPhysicalSectorSize = true;
        metadata.physicalSectorSize =
            image.u32(base + physicalSector->regionRelativeOffset).value_or(0);
        if (metadata.physicalSectorSize != 512 &&
            metadata.physicalSectorSize != 4096) {
            addFinding(report, Code::PhysicalSectorSizeInvalid, Severity::Error,
                       "Physical Sector Size must be 512 or 4096, got " +
                           std::to_string(metadata.physicalSectorSize),
                       base + physicalSector->regionRelativeOffset, target);
        }
    }

    if (metadata.hasVirtualDiskSize) {
        if (metadata.virtualDiskSize == 0) {
            addFinding(report, Code::DiskSizeNotSectorAligned, Severity::Error,
                       "Virtual Disk Size is zero", base, target);
        } else if (metadata.hasLogicalSectorSize &&
                   (metadata.logicalSectorSize == 512 ||
                    metadata.logicalSectorSize == 4096) &&
                   metadata.virtualDiskSize % metadata.logicalSectorSize != 0) {
            addFinding(report, Code::DiskSizeNotSectorAligned, Severity::Error,
                       "Virtual Disk Size " +
                           std::to_string(metadata.virtualDiskSize) +
                           " is not an integer multiple of Logical Sector "
                           "Size " + std::to_string(metadata.logicalSectorSize),
                       base + virtualDiskSize->regionRelativeOffset, target);
        }
        if (metadata.virtualDiskSize > report.options.maxVirtualDiskBytes) {
            addFinding(report, Code::DiskSizeQuotaExceeded, Severity::Error,
                       "Virtual Disk Size " +
                           std::to_string(metadata.virtualDiskSize) +
                           " exceeds admission quota " +
                           std::to_string(report.options.maxVirtualDiskBytes),
                       base + virtualDiskSize->regionRelativeOffset, target);
        }
    }

    const MetadataItemView* parentLocator =
        findMetadataItem(metadata, guidParentLocator());
    if (parentLocator != nullptr) {
        auditParentLocator(image, base, *parentLocator, report);
    }
    if (metadata.hasParent && parentLocator == nullptr) {
        addFinding(report, Code::ParentLocatorMissing, Severity::Error,
                   "HasParent=1 requires a Parent Locator metadata item " +
                       guidParentLocator().toString(),
                   base, target);
    }
}

void auditBatRegion(const Image& image, AuditReport& report,
                    const RegionEntryView& region) {
    BatInfo& bat = report.bat;
    bat.regionOffset = region.fileOffset;
    bat.regionLength = region.length;
    bat.entryCount = static_cast<std::size_t>(region.length / 8);

    const MetadataInfo& metadata = report.metadata;
    const std::uint32_t blockSize = metadata.blockSize;
    const std::uint32_t logicalSectorSize = metadata.logicalSectorSize;
    const bool blockSizeValid =
        metadata.hasFileParameters && blockSize != 0 &&
        (blockSize & (blockSize - 1)) == 0 && blockSize >= kBlockSizeMin &&
        blockSize <= kBlockSizeMax;
    const bool sectorSizeValid =
        metadata.hasLogicalSectorSize &&
        (logicalSectorSize == 512 || logicalSectorSize == 4096);
    const bool geometryUsable = blockSizeValid && sectorSizeValid;

    if (geometryUsable) {
        bat.chunkRatio =
            (kChunkRatioNumerator * static_cast<std::uint64_t>(logicalSectorSize)) /
            static_cast<std::uint64_t>(blockSize);
        bat.stride = bat.chunkRatio + 1;

        if (metadata.hasVirtualDiskSize && metadata.virtualDiskSize > 0) {
            const std::uint64_t payloadBlocks =
                (metadata.virtualDiskSize + static_cast<std::uint64_t>(blockSize) - 1) /
                static_cast<std::uint64_t>(blockSize);
            const std::uint64_t chunks =
                (payloadBlocks + bat.chunkRatio - 1) / bat.chunkRatio;
            const std::uint64_t requiredEntries = chunks * bat.stride;
            if (requiredEntries > bat.entryCount) {
                addFinding(report, Code::BatTruncatedForGeometry, Severity::Error,
                           "BAT region holds " +
                               std::to_string(bat.entryCount) +
                               " entries but the disk geometry requires at least " +
                               std::to_string(requiredEntries),
                           region.fileOffset, "BAT");
            }
        }
    }

    std::map<std::uint64_t, std::size_t> firstOffsetOwner;

    for (std::size_t index = 0; index < bat.entryCount; ++index) {
        const std::uint64_t entryOffset =
            region.fileOffset + static_cast<std::uint64_t>(index) * 8;
        const std::uint64_t raw = image.u64(entryOffset).value_or(0);

        BatEntryView entry;
        entry.index = index;
        entry.state = static_cast<std::uint8_t>(raw & kBatStateMask);
        entry.reservedBits =
            static_cast<std::uint32_t>((raw & kBatReservedMask) >> 3);
        entry.fileOffsetMB = (raw >> kBatFileOffsetShift) & kBatFileOffsetMbMask;
        entry.isSectorBitmap =
            geometryUsable && (index % bat.stride == bat.chunkRatio);

        if (report.options.strict && entry.reservedBits != 0) {
            addFinding(report, Code::BatReservedBitsSet, Severity::Error,
                       "BAT entry[" + std::to_string(index) +
                           "] sets reserved bits (bits 3..19 must be zero)",
                       entryOffset, "BAT");
        }

        const bool knownState =
            entry.state == kBatStateNotPresent ||
            entry.state == kBatStateUndefined ||
            entry.state == kBatStateZero ||
            entry.state == kBatStateUnmapped ||
            entry.state == kBatStateFullyPresent ||
            entry.state == kBatStatePartiallyPresent;
        if (!knownState) {
            addFinding(report, Code::BatInvalidState, Severity::Error,
                       "BAT entry[" + std::to_string(index) +
                           "] has invalid State " +
                           std::to_string(entry.state) +
                           " (legal payload states: 0,1,2,3,6,7)",
                       entryOffset, "BAT");
        }

        const bool mapped = entry.state == kBatStateFullyPresent ||
                            entry.state == kBatStatePartiallyPresent;
        entry.mapped = mapped;
        if (!mapped) continue;

        entry.physicalOffset = entry.fileOffsetMB << kBatFileOffsetShift;
        entry.extentLength = entry.isSectorBitmap
                                 ? kSectorBitmapBlockBytes
                                 : static_cast<std::uint64_t>(blockSize);

        const auto owner = firstOffsetOwner.emplace(entry.fileOffsetMB, index);
        if (!owner.second) {
            ++bat.duplicateOffsetGroups;
            addFinding(report, Code::BatAliasDuplicateOffset, Severity::Critical,
                       "Block Aliasing: BAT entry[" + std::to_string(index) +
                           "] and BAT entry[" +
                           std::to_string(owner.first->second) +
                           "] both map to FileOffsetMB=" +
                           std::to_string(entry.fileOffsetMB) + " (" +
                           hex64(entry.physicalOffset) + "); multiple logical "
                           "blocks share one physical extent",
                       entryOffset, "BAT");
        }

        if (entry.fileOffsetMB == 0) {
            addFinding(report, Code::BatOverlapsProtectedStructure,
                       Severity::Error,
                       "BAT entry[" + std::to_string(index) +
                           "] maps a block to FileOffsetMB=0 (inside the "
                           "header section)",
                       entryOffset, "BAT");
        }

        const bool overflow =
            entry.physicalOffset >
            (std::numeric_limits<std::uint64_t>::max)() - entry.extentLength;
        if (overflow) {
            addFinding(report, Code::BatOffsetOutOfBounds, Severity::Critical,
                       "BAT entry[" + std::to_string(index) +
                           "] FileOffsetMB=" +
                           std::to_string(entry.fileOffsetMB) +
                           " produces an overflowing physical extent",
                       entryOffset, "BAT");
            continue;
        }

        const std::uint64_t extentEnd = entry.physicalOffset + entry.extentLength;
        if (extentEnd > image.size()) {
            addFinding(report, Code::BatOffsetOutOfBounds, Severity::Error,
                       "BAT entry[" + std::to_string(index) +
                           "] " + (entry.isSectorBitmap ? "sector bitmap" : "payload") +
                           " extent [" + hex64(entry.physicalOffset) + ", " +
                           hex64(extentEnd) + ") (FileOffsetMB=" +
                           std::to_string(entry.fileOffsetMB) +
                           ", length=" + std::to_string(entry.extentLength) +
                           ") lies beyond end of file " +
                           std::to_string(image.size()),
                       entryOffset, "BAT");
        }

        if (intervalsOverlap(entry.physicalOffset, entry.extentLength, 0,
                             kHeaderSectionSize)) {
            addFinding(report, Code::BatOverlapsProtectedStructure, Severity::Error,
                       "BAT entry[" + std::to_string(index) +
                           "] physical extent intrudes into the first 1 MiB "
                           "header section",
                       entry.physicalOffset, "BAT");
        }

        for (const RegionEntryView& protectedRegion : report.regions) {
            if (intervalsOverlap(entry.physicalOffset, entry.extentLength,
                                 protectedRegion.fileOffset,
                                 protectedRegion.length)) {
                addFinding(report, Code::BatOverlapsProtectedStructure,
                           Severity::Error,
                           "BAT entry[" + std::to_string(index) +
                               "] physical extent overlaps region " +
                               protectedRegion.guid.toString() + " [" +
                               hex64(protectedRegion.fileOffset) + ", " +
                               hex64(protectedRegion.fileOffset +
                                     protectedRegion.length) + ")",
                           entry.physicalOffset, "BAT");
            }
        }

        if (report.activeHeader >= 0 &&
            static_cast<std::size_t>(report.activeHeader) < report.headers.size()) {
            const HeaderView& activeHeader =
                report.headers[static_cast<std::size_t>(report.activeHeader)];
            if (intervalsOverlap(entry.physicalOffset, entry.extentLength,
                                 activeHeader.logOffset, activeHeader.logLength)) {
                addFinding(report, Code::BatOverlapsProtectedStructure,
                           Severity::Error,
                           "BAT entry[" + std::to_string(index) +
                               "] physical extent overlaps the log region",
                           entry.physicalOffset, "BAT");
            }
        }

        if (entry.isSectorBitmap && entry.state == kBatStateFullyPresent &&
            !metadata.hasParent) {
            addFinding(report, Code::BatBitmapPresentOnNonDifferencing,
                       Severity::Error,
                       "sector bitmap slot[" + std::to_string(index) +
                           "] is SB_BLOCK_PRESENT but the disk has no "
                           "HasParent differencing marker",
                       entryOffset, "BAT");
        }

        bat.mappedEntries.push_back(entry);
    }

    // Physical interval conflict sweep over every mapped extent. Because all
    // extents are 1 MiB-grid aligned with lengths that are multiples of 1 MiB
    // (payload BlockSize or the fixed 1 MiB bitmap), this catches aliasing even
    // when two blocks use different FileOffsetMB values with spanning lengths.
    std::vector<BatEntryView> sorted = bat.mappedEntries;
    std::sort(sorted.begin(), sorted.end(), [](const BatEntryView& a,
                                               const BatEntryView& b) {
        if (a.physicalOffset != b.physicalOffset) {
            return a.physicalOffset < b.physicalOffset;
        }
        return a.extentLength < b.extentLength;
    });
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const BatEntryView& first = sorted[i];
        const std::uint64_t firstEnd = first.physicalOffset + first.extentLength;
        for (std::size_t j = i + 1; j < sorted.size(); ++j) {
            const BatEntryView& second = sorted[j];
            if (second.physicalOffset >= firstEnd) break;
            if (!intervalsOverlap(first.physicalOffset, first.extentLength,
                                  second.physicalOffset, second.extentLength)) {
                continue;
            }
            ++bat.overlapPairs;
            addFinding(report, Code::BatPhysicalOverlap, Severity::Critical,
                       "physical block interval conflict: BAT entry[" +
                           std::to_string(first.index) + "] (" +
                           (first.isSectorBitmap ? "bitmap" : "payload") + " " +
                           hex64(first.physicalOffset) + " len " +
                           std::to_string(first.extentLength) + ") overlaps "
                           "BAT entry[" + std::to_string(second.index) + "] (" +
                           (second.isSectorBitmap ? "bitmap" : "payload") + " " +
                           hex64(second.physicalOffset) + " len " +
                           std::to_string(second.extentLength) + ")",
                       second.physicalOffset, "BAT interval scan");
        }
    }
}

}  // namespace

void auditMetadataAndBat(const Image& image, AuditReport& report) {
    const RegionEntryView* metadataRegion = nullptr;
    const RegionEntryView* batRegion = nullptr;
    for (const RegionEntryView& region : report.regions) {
        if (region.guid == guidMetadataRegion()) metadataRegion = &region;
        if (region.guid == guidBatRegion()) batRegion = &region;
    }

    if (metadataRegion != nullptr) {
        auditMetadataRegion(image, report, *metadataRegion);
    }
    if (batRegion != nullptr) {
        auditBatRegion(image, report, *batRegion);
    }
}

}  // namespace vhdx_audit::detail
