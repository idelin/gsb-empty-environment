// vdi_audit.cpp - Implementation of the Oracle VDI v1.1 static intake checker.
// C++17, standard library only.

#include "vdi_audit/vdi_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <queue>
#include <string>
#include <vector>

namespace vdi_audit {

const char* const kVdiFileInfoMagic =
    "<<< Oracle VM VirtualBox Disk Image >>>\n";

namespace {

// ---------------------------------------------------------------------------
// Small decoding / arithmetic helpers
// ---------------------------------------------------------------------------

std::uint32_t rdU32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t rdU64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

bool mulOverflow(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a != 0 && b > UINT64_MAX / a) {
        return true;
    }
    result = a * b;
    return false;
}

bool addOverflow(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a > UINT64_MAX - b) {
        return true;
    }
    result = a + b;
    return false;
}

std::string hex32(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

std::string decimal(std::uint64_t value) {
    return std::to_string(value);
}

// Half-open interval overlap: [aStart, aEnd) vs [bStart, bEnd).
bool intervalsOverlap(std::uint64_t aStart, std::uint64_t aEnd,
                      std::uint64_t bStart, std::uint64_t bEnd) {
    return aStart < bEnd && bStart < aEnd;
}

void addFinding(VdiImageReport& report, Severity severity, Code code,
                std::string message, std::uint64_t offset = 0,
                std::uint32_t logicalBlock = UINT32_MAX,
                std::uint32_t physicalBlock = UINT32_MAX) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.codeId = codeName(code);
    finding.message = std::move(message);
    finding.offset = offset;
    finding.logicalBlock = logicalBlock;
    finding.physicalBlock = physicalBlock;
    report.findings.push_back(std::move(finding));
}

void addChainFinding(ChainReport& chain, Severity severity, Code code,
                     std::string message, std::string uuid = std::string()) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.codeId = codeName(code);
    finding.message = std::move(message);
    finding.uuid = std::move(uuid);
    chain.findings.push_back(std::move(finding));
}

Verdict verdictFromFindings(const std::vector<Finding>& findings) {
    bool hasWarning = false;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::kError) {
            return Verdict::kReject;
        }
        if (finding.severity == Severity::kWarning) {
            hasWarning = true;
        }
    }
    return hasWarning ? Verdict::kWarn : Verdict::kAccept;
}

std::string extractFixedString(const std::uint8_t* data, std::size_t capacity) {
    std::size_t length = 0;
    while (length < capacity && data[length] != '\0') {
        ++length;
    }
    return std::string(reinterpret_cast<const char*>(data), length);
}

// Raw image data gathered from either a file or an in-memory buffer.
struct RawImage {
    std::string source;
    std::uint64_t fileSize = 0;
    const std::uint8_t* header = nullptr; // points at 512 bytes when non-null
    std::vector<std::uint8_t> batRaw;     // exactly batBytes when batComplete
    bool batComplete = false;
};

VdiImageReport validateRawImage(const RawImage& raw, const Options& options) {
    VdiImageReport report;
    report.path = raw.source;
    report.fileSize = raw.fileSize;

    if (raw.header == nullptr) {
        addFinding(report, Severity::kError, Code::kFileTooSmall,
                   "image is " + decimal(raw.fileSize) +
                       " bytes; VDI v1.1 header requires at least " +
                       decimal(kVdiHeaderSize) + " bytes");
        report.verdict = Verdict::kReject;
        return report;
    }

    report.headerPresent = true;
    const std::uint8_t* h = raw.header;
    VdiHeader& header = report.header;

    header.fileInfo = extractFixedString(h + kOffFileInfo, kVdiFileInfoSize);
    header.comment = extractFixedString(h + kOffComment, kVdiCommentSize);
    header.signature = rdU32(h + kOffSignature);
    header.version = rdU32(h + kOffVersion);
    header.headerSize = rdU32(h + kOffHeaderSize);
    header.imageType = rdU32(h + kOffImageType);
    header.imageFlags = rdU32(h + kOffImageFlags);
    header.offBlocks = rdU32(h + kOffBlocksOffset);
    header.offData = rdU32(h + kOffDataOffset);
    header.cylinders = rdU32(h + kOffCylinders);
    header.heads = rdU32(h + kOffHeads);
    header.sectorsPerTrack = rdU32(h + kOffSectors);
    header.diskSize = rdU64(h + kOffDiskSize);
    header.blockSize = rdU32(h + kOffBlockSize);
    header.blocksInHdd = rdU32(h + kOffBlocksInHdd);
    header.blocksAllocated = rdU32(h + kOffBlocksAllocated);
    std::memcpy(header.createUuid.bytes.data(), h + kOffUuidCreate, 16);
    std::memcpy(header.modifierUuid.bytes.data(), h + kOffUuidModifier, 16);
    std::memcpy(header.linkUuid.bytes.data(), h + kOffUuidLink, 16);
    std::memcpy(header.parentUuid.bytes.data(), h + kOffUuidParent, 16);

    // ---- 1. Header magic / version / structural fields --------------------
    if (std::memcmp(h + kOffFileInfo, kVdiFileInfoMagic,
                    std::strlen(kVdiFileInfoMagic)) != 0) {
        addFinding(report, Severity::kError, Code::kBadFileInfoMagic,
                   "szFileInfo does not match the Oracle VDI magic prefix "
                   "\"<<< Oracle VM VirtualBox Disk Image >>>\\n\"");
    }

    if (header.signature != kVdiSignatureMagic) {
        addFinding(report, Severity::kError, Code::kBadSignature,
                   "u32Signature is " + hex32(header.signature) +
                       ", expected " + hex32(kVdiSignatureMagic));
    }

    if (header.version != kVdiVersion11) {
        std::uint32_t major = header.version >> 16;
        std::uint32_t minor = header.version & 0xFFFFu;
        addFinding(report, Severity::kError, Code::kUnsupportedVersion,
                   "u32Version is " + hex32(header.version) +
                       " (major=" + decimal(major) + ", minor=" + decimal(minor) +
                       "); only VDI v1.1 (" + hex32(kVdiVersion11) +
                       ") is accepted");
    }

    if (header.headerSize != kVdiHeaderSize) {
        addFinding(report, Severity::kError, Code::kBadHeaderSize,
                   "u32HeaderSize is " + decimal(header.headerSize) +
                       ", expected " + decimal(kVdiHeaderSize));
    }

    switch (static_cast<ImageType>(header.imageType)) {
        case ImageType::kNormal:
        case ImageType::kStatic:
        case ImageType::kDifferencing:
        case ImageType::kCustom:
            break;
        default:
            addFinding(report, Severity::kWarning, Code::kUnknownImageType,
                       "u32ImageType " + decimal(header.imageType) +
                           " is not a known VDI image type (1=normal/dynamic, "
                           "2=static, 3=differencing, 4=custom)");
            break;
    }

    // ---- 2. Disk geometry with overflow-safe arithmetic -----------------
    bool geometryNonZero = header.blockSize != 0 && header.blocksInHdd != 0 &&
                          header.diskSize != 0;
    if (!geometryNonZero) {
        addFinding(report, Severity::kError, Code::kGeometryZeroField,
                   "geometry field is zero: blockSize=" +
                       decimal(header.blockSize) +
                       ", blocksInHdd=" + decimal(header.blocksInHdd) +
                       ", diskSize=" + decimal(header.diskSize));
    }

    std::uint64_t logicalCapacity = 0;
    bool productOverflow = false;
    if (geometryNonZero) {
        productOverflow = mulOverflow(static_cast<std::uint64_t>(header.blocksInHdd),
                                     static_cast<std::uint64_t>(header.blockSize),
                                     logicalCapacity);
        if (productOverflow) {
            addFinding(report, Severity::kError, Code::kGeometryProductOverflow,
                       "blocksInHdd * blockSize overflows uint64");
        }
    }

    if (header.blocksAllocated > header.blocksInHdd) {
        addFinding(report, Severity::kError, Code::kAllocatedCountInvalid,
                   "blocksAllocated (" + decimal(header.blocksAllocated) +
                       ") exceeds blocksInHdd (" + decimal(header.blocksInHdd) +
                       ")");
    }

    if (header.blockSize != 0) {
        bool isPowerOfTwo = (header.blockSize & (header.blockSize - 1u)) == 0;
        if (!isPowerOfTwo || (header.blockSize % 512u) != 0) {
            addFinding(report, Severity::kWarning, Code::kGeometryBlockSizeOdd,
                       "blockSize " + decimal(header.blockSize) +
                           " is not a power-of-two multiple of 512; VDI blocks "
                           "are normally sector-aligned (default 1048576)");
        }
    }

    // The VDI invariant is: ceil(diskSize / blockSize) == blocksInHdd.
    // Wide arithmetic defeats the classic 32-bit product wrap that would make
    // a hostile header appear to describe a tiny disk.
    if (geometryNonZero && !productOverflow) {
        std::uint64_t blockSize64 = header.blockSize;
        std::uint64_t rounded = 0;
        bool ceilOverflow = addOverflow(header.diskSize, blockSize64 - 1u, rounded);
        std::uint64_t expectedBlocks =
            ceilOverflow ? UINT64_MAX : rounded / blockSize64;

        if (header.blocksInHdd != expectedBlocks) {
            std::uint32_t wrapped32 =
                static_cast<std::uint32_t>(logicalCapacity & 0xFFFFFFFFu);
            addFinding(report, Severity::kError, Code::kGeometryDiskConflict,
                       "geometry conflict: blocksInHdd(" +
                           decimal(header.blocksInHdd) + ") * blockSize(" +
                           decimal(header.blockSize) + ") = " +
                           decimal(logicalCapacity) + " (uint32 wrap would be " +
                           hex32(wrapped32) + "), but diskSize=" +
                           decimal(header.diskSize) + " requires " +
                           decimal(expectedBlocks) + " blocks");
        }
    }

    if (options.checkChsGeometry && header.cylinders != 0 && header.heads != 0 &&
        header.sectorsPerTrack != 0) {
        std::uint64_t chsBytes = 0;
        bool chsOverflow =
            mulOverflow(header.cylinders, header.heads, chsBytes) ||
            mulOverflow(chsBytes, header.sectorsPerTrack, chsBytes) ||
            mulOverflow(chsBytes, 512ull, chsBytes);
        if (!chsOverflow && chsBytes != header.diskSize) {
            addFinding(report, Severity::kWarning, Code::kGeometryChsMismatch,
                       "CHS geometry " + decimal(header.cylinders) + "/" +
                           decimal(header.heads) + "/" +
                           decimal(header.sectorsPerTrack) + " covers " +
                           decimal(chsBytes) +
                           " bytes, which disagrees with diskSize " +
                           decimal(header.diskSize) +
                           " (legacy CHS is informational for large disks)");
        }
    }

    // ---- 3. Block Allocation Map -----------------------------------------
    std::uint64_t batBytes =
        static_cast<std::uint64_t>(header.blocksInHdd) * sizeof(std::uint32_t);

    if (header.blocksInHdd > options.maxBatEntries) {
        addFinding(report, Severity::kError, Code::kBatTooLarge,
                   "blocksInHdd=" + decimal(header.blocksInHdd) +
                       " exceeds the safety cap maxBatEntries=" +
                       decimal(options.maxBatEntries) +
                       " (BAT would require " + decimal(batBytes) +
                       " bytes); refusing to allocate",
                   header.offBlocks);
    } else if (raw.batComplete && raw.batRaw.size() == batBytes) {
        report.bat.resize(header.blocksInHdd);
        for (std::uint32_t i = 0; i < header.blocksInHdd; ++i) {
            report.bat[i] = rdU32(raw.batRaw.data() +
                                  static_cast<std::size_t>(i) * 4u);
        }
        report.batLoaded = true;
    } else if (header.blocksInHdd <= options.maxBatEntries) {
        addFinding(report, Severity::kError, Code::kHeaderReadFailed,
                   "failed to read the full Block Allocation Map at offset " +
                       decimal(header.offBlocks) + " (" + decimal(batBytes) +
                       " bytes expected)",
                   header.offBlocks);
    }

    std::uint32_t allocatedEntries = 0;
    std::uint32_t maxPhysical = 0;
    bool hasPhysical = false;
    std::vector<std::uint64_t> aliasKeys;

    if (report.batLoaded) {
        aliasKeys.reserve(report.bat.size());
        for (std::uint32_t logical = 0; logical < report.bat.size(); ++logical) {
            std::uint32_t physical = report.bat[logical];
            if (physical == kVdiBatFree) {
                continue; // unallocated: a differencing image inherits parent data
            }
            ++allocatedEntries;

            if (physical >= header.blocksAllocated) {
                addFinding(report, Severity::kError, Code::kBatEntryOutOfBounds,
                           "BAT logical block " + decimal(logical) +
                           " maps to physical block " + decimal(physical) +
                           ", which is outside the declared allocated range "
                           "[0, " + decimal(header.blocksAllocated) + ")",
                           static_cast<std::uint64_t>(header.offBlocks) +
                               static_cast<std::uint64_t>(logical) * 4u,
                           logical, physical);
            }

            if (header.blockSize != 0) {
                std::uint64_t blockEnd =
                    static_cast<std::uint64_t>(header.offData) +
                    (static_cast<std::uint64_t>(physical) + 1ull) *
                        header.blockSize;
                if (blockEnd > raw.fileSize) {
                    addFinding(report, Severity::kError,
                               Code::kBatEntryOutOfBounds,
                               "BAT logical block " + decimal(logical) +
                                   " -> physical " + decimal(physical) +
                                   " references data ending at offset " +
                                   decimal(blockEnd) + ", beyond EOF (" +
                                   decimal(raw.fileSize) + ")",
                               static_cast<std::uint64_t>(header.offBlocks) +
                                   static_cast<std::uint64_t>(logical) * 4u,
                               logical, physical);
                }
            }

            if (!hasPhysical || physical > maxPhysical) {
                maxPhysical = physical;
                hasPhysical = true;
            }
            aliasKeys.push_back((static_cast<std::uint64_t>(physical) << 32) |
                                static_cast<std::uint64_t>(logical));
        }

        if (allocatedEntries != header.blocksAllocated) {
            addFinding(report, Severity::kWarning, Code::kAllocatedCountMismatch,
                       "header blocksAllocated=" + decimal(header.blocksAllocated) +
                           " but the BAT contains " + decimal(allocatedEntries) +
                           " non-free entries");
        }

        // Alias detection: sort (physical, logical) packed keys and report
        // every physical block referenced by >= 2 logical blocks.
        std::sort(aliasKeys.begin(), aliasKeys.end());
        for (std::size_t i = 0; i < aliasKeys.size();) {
            std::size_t j = i + 1;
            std::uint32_t physical =
                static_cast<std::uint32_t>(aliasKeys[i] >> 32);
            while (j < aliasKeys.size() &&
                   static_cast<std::uint32_t>(aliasKeys[j] >> 32) == physical) {
                ++j;
            }
            if (j - i >= 2) {
                std::string logicals;
                std::size_t shown = 0;
                for (std::size_t k = i; k < j && shown < 16; ++k, ++shown) {
                    if (shown != 0) {
                        logicals += ", ";
                    }
                    logicals += decimal(
                        static_cast<std::uint32_t>(aliasKeys[k] & 0xFFFFFFFFu));
                }
                if (j - i > 16) {
                    logicals += ", ... (" + decimal(j - i) + " total)";
                }
                std::uint32_t firstLogical =
                    static_cast<std::uint32_t>(aliasKeys[i] & 0xFFFFFFFFu);
                addFinding(report, Severity::kWarning, Code::kBatAlias,
                           "BAT alias: physical block " + decimal(physical) +
                               " is mapped by " + decimal(j - i) +
                               " logical blocks [" + logicals +
                               "]; divergent reads/writes can corrupt the image",
                           static_cast<std::uint64_t>(header.offBlocks) +
                               static_cast<std::uint64_t>(firstLogical) * 4u,
                           firstLogical, physical);
            }
            i = j;
        }
    }

    // ---- 4. Region overlap / bounds --------------------------------------
    std::uint64_t headerRegionEnd = header.headerSize;
    if (headerRegionEnd < kVdiHeaderSize) {
        headerRegionEnd = kVdiHeaderSize;
    }

    std::uint64_t batStart = header.offBlocks;
    std::uint64_t batEnd = 0;
    bool batEndOverflow = addOverflow(batStart, batBytes, batEnd);
    if (batEndOverflow) {
        batEnd = UINT64_MAX;
    }

    std::uint64_t declaredDataBytes =
        static_cast<std::uint64_t>(header.blocksAllocated) * header.blockSize;
    std::uint64_t referencedDataBytes = declaredDataBytes;
    if (hasPhysical && header.blockSize != 0) {
        std::uint64_t fromBat =
            (static_cast<std::uint64_t>(maxPhysical) + 1ull) * header.blockSize;
        referencedDataBytes = std::max(declaredDataBytes, fromBat);
    }

    std::uint64_t dataStart = header.offData;
    std::uint64_t dataEnd = 0;
    bool dataEndOverflow = addOverflow(dataStart, referencedDataBytes, dataEnd);
    if (dataEndOverflow) {
        dataEnd = UINT64_MAX;
    }

    if (intervalsOverlap(0, headerRegionEnd, batStart, batEnd)) {
        addFinding(report, Severity::kError, Code::kRegionHeaderBatOverlap,
                   "BAT region [" + decimal(batStart) + ", " + decimal(batEnd) +
                       ") overlaps the header region [0, " +
                       decimal(headerRegionEnd) + ")");
    }

    if (intervalsOverlap(0, headerRegionEnd, dataStart, dataEnd)) {
        addFinding(report, Severity::kError, Code::kRegionHeaderDataOverlap,
                   "data region [" + decimal(dataStart) + ", " + decimal(dataEnd) +
                       ") overlaps the header region [0, " +
                       decimal(headerRegionEnd) + ")");
    }

    if (intervalsOverlap(batStart, batEnd, dataStart, dataEnd)) {
        addFinding(report, Severity::kError, Code::kRegionBatDataOverlap,
                   "offsetBlocks region [" + decimal(batStart) + ", " +
                       decimal(batEnd) + ") (BAT, " + decimal(batBytes) +
                       " bytes) overlaps offsetData region [" + decimal(dataStart) +
                       ", " + decimal(dataEnd) + ") (data, " +
                       decimal(referencedDataBytes) + " bytes)");
    }

    if (!batEndOverflow && batEnd > raw.fileSize) {
        addFinding(report, Severity::kError, Code::kRegionBatTruncated,
                   "BAT region ends at " + decimal(batEnd) + " but file size is " +
                       decimal(raw.fileSize));
    }

    if (!dataEndOverflow && dataEnd > raw.fileSize) {
        addFinding(report, Severity::kError, Code::kRegionDataTruncated,
                   "data region ends at " + decimal(dataEnd) + " but file size is " +
                       decimal(raw.fileSize));
    }

    report.verdict = verdictFromFindings(report.findings);
    return report;
}

} // namespace

// ---------------------------------------------------------------------------
// Uuid
// ---------------------------------------------------------------------------

bool Uuid::isNull() const {
    for (std::uint8_t byte : bytes) {
        if (byte != 0) {
            return false;
        }
    }
    return true;
}

std::string Uuid::toString() const {
    std::uint32_t data1 = static_cast<std::uint32_t>(bytes[0]) |
                          (static_cast<std::uint32_t>(bytes[1]) << 8) |
                          (static_cast<std::uint32_t>(bytes[2]) << 16) |
                          (static_cast<std::uint32_t>(bytes[3]) << 24);
    std::uint16_t data2 = static_cast<std::uint16_t>(bytes[4]) |
                          static_cast<std::uint16_t>(
                              static_cast<std::uint16_t>(bytes[5]) << 8);
    std::uint16_t data3 = static_cast<std::uint16_t>(bytes[6]) |
                          static_cast<std::uint16_t>(
                              static_cast<std::uint16_t>(bytes[7]) << 8);
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer),
                  "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  static_cast<unsigned>(data1), static_cast<unsigned>(data2),
                  static_cast<unsigned>(data3), bytes[8], bytes[9], bytes[10],
                  bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buffer);
}

Uuid makeUuidFromSeed(std::uint64_t seed) {
    Uuid uuid;
    std::uint64_t z = seed + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z = z ^ (z >> 31);
    std::uint64_t w = seed ^ 0xD1B54A32D192ED03ull;
    w = (w ^ (w >> 30)) * 0xBF58476D1CE4E5B9ull;
    w = (w ^ (w >> 27)) * 0x94D049BB133111EBull;
    w = w ^ (w >> 31);
    for (int i = 0; i < 8; ++i) {
        uuid.bytes[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((z >> (8 * i)) & 0xFFu);
        uuid.bytes[static_cast<std::size_t>(i + 8)] =
            static_cast<std::uint8_t>((w >> (8 * i)) & 0xFFu);
    }
    return uuid;
}

// ---------------------------------------------------------------------------
// Finding / verdict helpers
// ---------------------------------------------------------------------------

const char* toString(Severity severity) {
    switch (severity) {
        case Severity::kInfo:    return "INFO";
        case Severity::kWarning: return "WARNING";
        case Severity::kError:   return "ERROR";
    }
    return "UNKNOWN";
}

const char* toString(Verdict verdict) {
    switch (verdict) {
        case Verdict::kAccept: return "ACCEPT";
        case Verdict::kWarn:   return "WARN";
        case Verdict::kReject: return "REJECT";
    }
    return "UNKNOWN";
}

const char* codeName(Code code) {
    switch (code) {
        case Code::kOk:                       return "VDI_OK";
        case Code::kFileUnreadable:           return "VDI_FILE_UNREADABLE";
        case Code::kFileTooSmall:             return "VDI_FILE_TOO_SMALL";
        case Code::kHeaderReadFailed:         return "VDI_HEADER_READ_FAILED";
        case Code::kBadFileInfoMagic:         return "VDI_BAD_FILE_INFO_MAGIC";
        case Code::kBadSignature:             return "VDI_BAD_SIGNATURE";
        case Code::kUnsupportedVersion:       return "VDI_UNSUPPORTED_VERSION";
        case Code::kBadHeaderSize:           return "VDI_BAD_HEADER_SIZE";
        case Code::kUnknownImageType:         return "VDI_UNKNOWN_IMAGE_TYPE";
        case Code::kGeometryZeroField:       return "VDI_GEOM_ZERO_FIELD";
        case Code::kGeometryProductOverflow: return "VDI_GEOM_PRODUCT_OVERFLOW";
        case Code::kGeometryDiskConflict:     return "VDI_GEOM_DISK_CONFLICT";
        case Code::kGeometryBlockSizeOdd:     return "VDI_GEOM_BLOCK_SIZE_ODD";
        case Code::kGeometryChsMismatch:      return "VDI_GEOM_CHS_MISMATCH";
        case Code::kAllocatedCountInvalid:    return "VDI_ALLOCATED_COUNT_INVALID";
        case Code::kAllocatedCountMismatch:   return "VDI_ALLOCATED_COUNT_MISMATCH";
        case Code::kBatTooLarge:              return "VDI_BAT_TOO_LARGE";
        case Code::kRegionHeaderBatOverlap:  return "VDI_REGION_HEADER_BAT_OVERLAP";
        case Code::kRegionHeaderDataOverlap:  return "VDI_REGION_HEADER_DATA_OVERLAP";
        case Code::kRegionBatDataOverlap:    return "VDI_REGION_BAT_DATA_OVERLAP";
        case Code::kRegionBatTruncated:      return "VDI_REGION_BAT_TRUNCATED";
        case Code::kRegionDataTruncated:      return "VDI_REGION_DATA_TRUNCATED";
        case Code::kBatEntryOutOfBounds:      return "VDI_BAT_ENTRY_OUT_OF_BOUNDS";
        case Code::kBatAlias:                 return "VDI_BAT_ALIAS";
        case Code::kChainNullCreateUuid:     return "VDI_CHAIN_NULL_CREATE_UUID";
        case Code::kChainDuplicateUuid:       return "VDI_CHAIN_DUPLICATE_UUID";
        case Code::kChainReferenceMissing:   return "VDI_CHAIN_REFERENCE_MISSING";
        case Code::kChainCycle:               return "VDI_CHAIN_CYCLE";
        case Code::kChainDepthExceeded:      return "VDI_CHAIN_DEPTH_EXCEEDED";
        case Code::kChainImageNotLoaded:      return "VDI_CHAIN_IMAGE_NOT_LOADED";
    }
    return "VDI_UNKNOWN_CODE";
}

bool VdiImageReport::hasCode(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

const Finding* VdiImageReport::findFirst(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::size_t VdiImageReport::countSeverity(Severity severity) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

bool ChainReport::hasCode(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t ChainReport::countSeverity(Severity severity) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

Verdict combineVerdicts(Verdict a, Verdict b) {
    if (a == Verdict::kReject || b == Verdict::kReject) {
        return Verdict::kReject;
    }
    if (a == Verdict::kWarn || b == Verdict::kWarn) {
        return Verdict::kWarn;
    }
    return Verdict::kAccept;
}

Verdict effectiveVerdict(const VdiImageReport& report, const Options& options) {
    if (options.strictWarningsAsErrors &&
        report.countSeverity(Severity::kWarning) > 0) {
        return Verdict::kReject;
    }
    return report.verdict;
}

Verdict effectiveVerdict(const ChainReport& chain, const Options& options) {
    if (options.strictWarningsAsErrors &&
        chain.countSeverity(Severity::kWarning) > 0) {
        return Verdict::kReject;
    }
    return chain.verdict;
}

// ---------------------------------------------------------------------------
// File / buffer entry points
// ---------------------------------------------------------------------------

VdiImageReport auditFile(const std::string& path, const Options& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        VdiImageReport report;
        report.path = path;
        report.verdict = Verdict::kReject;
        addFinding(report, Severity::kError, Code::kFileUnreadable,
                   "cannot open image file: " + path);
        return report;
    }

    file.seekg(0, std::ios::end);
    std::streamoff sizePosition = file.tellg();
    if (sizePosition < 0) {
        VdiImageReport report;
        report.path = path;
        report.verdict = Verdict::kReject;
        addFinding(report, Severity::kError, Code::kFileUnreadable,
                   "cannot determine size of image file: " + path);
        return report;
    }
    std::uint64_t fileSize = static_cast<std::uint64_t>(sizePosition);
    file.seekg(0, std::ios::beg);

    RawImage raw;
    raw.source = path;
    raw.fileSize = fileSize;

    std::array<std::uint8_t, kVdiHeaderSize> header{};
    if (fileSize < kVdiHeaderSize) {
        return validateRawImage(raw, options);
    }

    file.read(reinterpret_cast<char*>(header.data()),
              static_cast<std::streamsize>(kVdiHeaderSize));
    if (!file) {
        VdiImageReport report;
        report.path = path;
        report.fileSize = fileSize;
        report.verdict = Verdict::kReject;
        addFinding(report, Severity::kError, Code::kHeaderReadFailed,
                   "short read while loading the 512-byte VDI header");
        return report;
    }
    raw.header = header.data();

    std::uint32_t offBlocks = rdU32(header.data() + kOffBlocksOffset);
    std::uint32_t blocksInHdd = rdU32(header.data() + kOffBlocksInHdd);
    std::uint64_t batBytes =
        static_cast<std::uint64_t>(blocksInHdd) * sizeof(std::uint32_t);

    if (blocksInHdd <= options.maxBatEntries &&
        static_cast<std::uint64_t>(offBlocks) <= fileSize &&
        batBytes <= fileSize - static_cast<std::uint64_t>(offBlocks)) {
        raw.batRaw.resize(static_cast<std::size_t>(batBytes));
        file.seekg(static_cast<std::streamoff>(offBlocks), std::ios::beg);
        file.read(reinterpret_cast<char*>(raw.batRaw.data()),
                  static_cast<std::streamsize>(batBytes));
        raw.batComplete =
            file.gcount() == static_cast<std::streamsize>(batBytes);
        if (!raw.batComplete) {
            raw.batRaw.clear();
        }
    }

    return validateRawImage(raw, options);
}

VdiImageReport auditBytes(const std::vector<std::uint8_t>& data,
                          const std::string& sourceName,
                          const Options& options) {
    RawImage raw;
    raw.source = sourceName;
    raw.fileSize = data.size();

    if (data.size() < kVdiHeaderSize) {
        return validateRawImage(raw, options);
    }

    raw.header = data.data();
    std::uint32_t offBlocks = rdU32(data.data() + kOffBlocksOffset);
    std::uint32_t blocksInHdd = rdU32(data.data() + kOffBlocksInHdd);
    std::uint64_t batBytes =
        static_cast<std::uint64_t>(blocksInHdd) * sizeof(std::uint32_t);

    if (blocksInHdd <= options.maxBatEntries &&
        static_cast<std::uint64_t>(offBlocks) <= data.size() &&
        batBytes <= data.size() - static_cast<std::uint64_t>(offBlocks)) {
        raw.batRaw.assign(data.begin() + static_cast<std::size_t>(offBlocks),
                         data.begin() +
                             static_cast<std::size_t>(offBlocks + batBytes));
        raw.batComplete = raw.batRaw.size() == batBytes;
    }

    return validateRawImage(raw, options);
}

// ---------------------------------------------------------------------------
// Snapshot dependency graph (uuidParent + uuidLink)
// ---------------------------------------------------------------------------

namespace {

struct GraphNode {
    std::size_t reportIndex = 0;
    Uuid id;
    std::string path;
    std::vector<int> deps; // indices of referenced nodes (child -> dependency)
};

std::string nodeLabel(const GraphNode& node) {
    std::string label = node.path;
    if (label.empty()) {
        label = "<memory>";
    }
    label += " [" + node.id.toString() + "]";
    return label;
}

} // namespace

ChainReport auditChain(const std::vector<VdiImageReport>& images,
                      const Options& options) {
    ChainReport chain;
    chain.nodeCount = images.size();

    std::vector<GraphNode> nodes;
    nodes.reserve(images.size());
    std::map<Uuid, int> idToNode;

    for (std::size_t i = 0; i < images.size(); ++i) {
        const VdiImageReport& report = images[i];
        if (!report.headerPresent) {
            addChainFinding(chain, Severity::kError, Code::kChainImageNotLoaded,
                            "chain member could not be parsed: " + report.path);
            continue;
        }

        const Uuid& createId = report.header.createUuid;
        if (createId.isNull()) {
            addChainFinding(chain, Severity::kError, Code::kChainNullCreateUuid,
                            "image " + report.path +
                                " has an all-zero uuidCreate; cannot place it in "
                                "the snapshot graph");
        } else if (idToNode.find(createId) != idToNode.end()) {
            addChainFinding(chain, Severity::kError,
                            Code::kChainDuplicateUuid,
                            "uuidCreate " + createId.toString() +
                                " is shared by " + report.path +
                                " and another chain member; snapshot UUIDs must "
                                "be unique",
                            createId.toString());
        } else {
            idToNode.emplace(createId, static_cast<int>(nodes.size()));
        }

        GraphNode node;
        node.reportIndex = i;
        node.id = createId;
        node.path = report.path;
        nodes.push_back(std::move(node));
    }

    auto addReference = [&](int nodeIndex, const Uuid& reference,
                           const char* fieldName) {
        if (reference.isNull()) {
            return; // base image / no link
        }
        auto it = idToNode.find(reference);
        if (it == idToNode.end()) {
            addChainFinding(
                chain, Severity::kError, Code::kChainReferenceMissing,
                "image " + nodes[nodeIndex].path + " references " + fieldName +
                    "=" + reference.toString() +
                    " but no chain member carries that uuidCreate; the "
                    "differencing chain is incomplete",
                reference.toString());
            return;
        }
        int target = it->second;
        std::vector<int>& deps = nodes[nodeIndex].deps;
        if (std::find(deps.begin(), deps.end(), target) == deps.end()) {
            deps.push_back(target);
        }
    };

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const VdiImageReport& report = images[nodes[i].reportIndex];
        addReference(static_cast<int>(i), report.header.parentUuid,
                     "uuidParent");
        addReference(static_cast<int>(i), report.header.linkUuid, "uuidLink");
    }

    // ---- Cycle detection via iterative DFS with an explicit current path ----
    std::vector<int> color(nodes.size(), 0); // 0=white, 1=gray, 2=black
    std::vector<int> dfsPath;

    for (std::size_t start = 0; start < nodes.size(); ++start) {
        if (color[start] != 0) {
            continue;
        }
        std::vector<std::pair<int, std::size_t>> stack;
        color[start] = 1;
        dfsPath.push_back(static_cast<int>(start));
        stack.emplace_back(static_cast<int>(start), 0);

        while (!stack.empty()) {
            int u = stack.back().first;
            std::size_t& nextEdge = stack.back().second;
            if (nextEdge < nodes[u].deps.size()) {
                int v = nodes[u].deps[nextEdge++];
                if (color[v] == 0) {
                    color[v] = 1;
                    dfsPath.push_back(v);
                    stack.emplace_back(v, 0);
                } else if (color[v] == 1) {
                    auto cycleStart =
                        std::find(dfsPath.begin(), dfsPath.end(), v);
                    std::string description;
                    for (auto it = cycleStart; it != dfsPath.end(); ++it) {
                        if (!description.empty()) {
                            description += " -> ";
                        }
                        description += nodeLabel(nodes[*it]);
                    }
                    description += " -> " + nodeLabel(nodes[v]);
                    chain.cycles.push_back(description);
                    addChainFinding(chain, Severity::kError, Code::kChainCycle,
                                    "circular snapshot dependency detected: " +
                                        description,
                                    nodes[v].id.toString());
                }
            } else {
                color[u] = 2;
                dfsPath.pop_back();
                stack.pop_back();
            }
        }
    }

    // ---- Longest chain depth via Kahn topological processing --------------
    std::vector<int> remaining(nodes.size(), 0);
    std::vector<std::vector<int>> predecessors(nodes.size());
    std::vector<int> depth(nodes.size(), 1);
    std::vector<int> depthNext(nodes.size(), -1);
    std::queue<int> ready;

    for (std::size_t u = 0; u < nodes.size(); ++u) {
        remaining[u] = static_cast<int>(nodes[u].deps.size());
        for (int v : nodes[u].deps) {
            predecessors[v].push_back(static_cast<int>(u));
        }
        if (remaining[u] == 0) {
            ready.push(static_cast<int>(u));
        }
    }

    std::uint32_t maxDepth = 0;
    int deepestNode = -1;
    while (!ready.empty()) {
        int v = ready.front();
        ready.pop();
        if (static_cast<std::uint32_t>(depth[v]) > maxDepth) {
            maxDepth = static_cast<std::uint32_t>(depth[v]);
            deepestNode = v;
        }
        for (int u : predecessors[v]) {
            if (depth[v] + 1 > depth[u]) {
                depth[u] = depth[v] + 1;
                depthNext[u] = v;
            }
            if (--remaining[u] == 0) {
                ready.push(u);
            }
        }
    }
    chain.maxDepth = maxDepth;

    if (maxDepth > options.maxChainDepth && deepestNode >= 0) {
        std::string chainDescription;
        int current = deepestNode;
        while (current >= 0) {
            if (!chainDescription.empty()) {
                chainDescription += " -> ";
            }
            chainDescription += nodeLabel(nodes[current]);
            current = depthNext[current];
        }
        addChainFinding(
            chain, Severity::kError, Code::kChainDepthExceeded,
            "snapshot dependency chain depth " + decimal(maxDepth) +
                " exceeds policy limit maxChainDepth=" +
                decimal(options.maxChainDepth) + " (longest chain: " +
                chainDescription + ")");
    }

    chain.verdict = verdictFromFindings(chain.findings);
    return chain;
}

AuditResult auditPaths(const std::vector<std::string>& paths,
                      const Options& options) {
    AuditResult result;
    result.images.reserve(paths.size());
    for (const std::string& path : paths) {
        result.images.push_back(auditFile(path, options));
    }
    result.chain = auditChain(result.images, options);

    result.verdict = Verdict::kAccept;
    for (const VdiImageReport& image : result.images) {
        result.verdict =
            combineVerdicts(result.verdict, effectiveVerdict(image, options));
    }
    result.verdict =
        combineVerdicts(result.verdict, effectiveVerdict(result.chain, options));
    return result;
}

// ---------------------------------------------------------------------------
// Plain-text rendering
// ---------------------------------------------------------------------------

std::string formatReportText(const VdiImageReport& report) {
    std::string out;
    out += "Image: " + report.path + "\n";
    if (report.headerPresent) {
        const VdiHeader& h = report.header;
        out += "  type=" + std::to_string(h.imageType) +
               " version=" + hex32(h.version) +
               " offBlocks=" + std::to_string(h.offBlocks) +
               " offData=" + std::to_string(h.offData) +
               " blockSize=" + std::to_string(h.blockSize) +
               " blocksInHdd=" + std::to_string(h.blocksInHdd) +
               " blocksAllocated=" + std::to_string(h.blocksAllocated) + "\n";
        out += "  create=" + h.createUuid.toString() +
               " parent=" + h.parentUuid.toString() +
               " link=" + h.linkUuid.toString() + "\n";
    }
    for (const Finding& finding : report.findings) {
        out += "  [" + std::string(toString(finding.severity)) + "] " +
               finding.codeId + ": " + finding.message + "\n";
    }
    out += "  verdict=" + std::string(toString(report.verdict)) + "\n";
    return out;
}

std::string formatChainText(const ChainReport& chain) {
    std::string out;
    out += "Chain: nodes=" + std::to_string(chain.nodeCount) +
           " maxDepth=" + std::to_string(chain.maxDepth) + "\n";
    for (const std::string& cycle : chain.cycles) {
        out += "  cycle: " + cycle + "\n";
    }
    for (const Finding& finding : chain.findings) {
        out += "  [" + std::string(toString(finding.severity)) + "] " +
               finding.codeId + ": " + finding.message + "\n";
    }
    out += "  chainVerdict=" + std::string(toString(chain.verdict)) + "\n";
    return out;
}

} // namespace vdi_audit
