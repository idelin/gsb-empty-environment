#include "cfb/CfbInspector.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cfb {

namespace {

constexpr std::array<uint8_t, 8> kCfbSignature = {
    0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

constexpr uint32_t kMaxRegSect = 0xFFFFFFFAu;
constexpr uint32_t kDifSect = 0xFFFFFFFCu;
constexpr uint32_t kFatSect = 0xFFFFFFFDu;
constexpr uint32_t kEndOfChain = 0xFFFFFFFEu;
constexpr uint32_t kFreeSect = 0xFFFFFFFFu;

constexpr size_t kHeaderSize = 512;
constexpr size_t kDirEntrySize = 128;
constexpr size_t kNameFieldSize = 64;
constexpr uint32_t kHeaderDifatEntries = 109;
constexpr uint32_t kExpectedMiniShift = 6;
constexpr uint32_t kMiniSectorSize = 64;
constexpr uint64_t kMiniCutoff = 4096;

constexpr size_t kOffMinorVersion = 0x18;
constexpr size_t kOffMajorVersion = 0x1A;
constexpr size_t kOffByteOrder = 0x1C;
constexpr size_t kOffSectorShift = 0x1E;
constexpr size_t kOffMiniSectorShift = 0x20;
constexpr size_t kOffReserved = 0x22;
constexpr size_t kOffNumDirectorySectors = 0x28;
constexpr size_t kOffNumFatSectors = 0x2C;
constexpr size_t kOffFirstDirectorySector = 0x30;
constexpr size_t kOffTransactionSignature = 0x34;
constexpr size_t kOffMiniCutoff = 0x38;
constexpr size_t kOffFirstMiniFatSector = 0x3C;
constexpr size_t kOffNumMiniFatSectors = 0x40;
constexpr size_t kOffFirstDifatSector = 0x44;
constexpr size_t kOffNumDifatSectors = 0x48;
constexpr size_t kOffDifatArray = 0x4C;

constexpr size_t kDeName = 0x00;
constexpr size_t kDeNameLength = 0x40;
constexpr size_t kDeObjectType = 0x42;
constexpr size_t kDeColor = 0x43;
constexpr size_t kDeLeftSibling = 0x44;
constexpr size_t kDeRightSibling = 0x48;
constexpr size_t kDeChild = 0x4C;
constexpr size_t kDeStartSector = 0x74;
constexpr size_t kDeStreamSize = 0x78;

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t readLe64(const uint8_t* p) {
    return static_cast<uint64_t>(readLe32(p)) |
           (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}

std::string toHex32(uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
    return std::string(buffer);
}

std::string markerName(uint32_t value) {
    switch (value) {
        case kFreeSect: return "FREESECT";
        case kEndOfChain: return "ENDOFCHAIN";
        case kFatSect: return "FATSECT";
        case kDifSect: return "DIFSECT";
        case 0xFFFFFFFBu: return "RESERVED";
        default: return "RESERVED_SECTOR_VALUE";
    }
}

std::string asciiLower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

void appendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string utf16LeToUtf8(const uint8_t* p, size_t codeUnits) {
    std::string out;
    for (size_t i = 0; i < codeUnits; ) {
        uint16_t unit = readLe16(p + 2 * i);
        if (unit >= 0xD800u && unit <= 0xDBFFu && i + 1 < codeUnits) {
            uint16_t low = readLe16(p + 2 * (i + 1));
            if (low >= 0xDC00u && low <= 0xDFFFu) {
                uint32_t cp = 0x10000u +
                              (static_cast<uint32_t>(unit - 0xD800u) << 10) +
                              static_cast<uint32_t>(low - 0xDC00u);
                appendUtf8CodePoint(out, cp);
                i += 2;
                continue;
            }
        }
        if (unit >= 0xD800u && unit <= 0xDFFFu) {
            appendUtf8CodePoint(out, 0xFFFDu);
        } else {
            appendUtf8CodePoint(out, static_cast<uint32_t>(unit));
        }
        ++i;
    }
    return out;
}

CfbSeverity defaultSeverity(CfbDefect defect) {
    switch (defect) {
        case CfbDefect::HeaderReservedNonZero:
            return CfbSeverity::Warning;
        case CfbDefect::InputEmpty:
        case CfbDefect::HeaderTooShort:
        case CfbDefect::BadSignature:
        case CfbDefect::BadByteOrder:
        case CfbDefect::UnsupportedMajorVersion:
        case CfbDefect::VersionShiftMismatch:
        case CfbDefect::UnsupportedSectorShift:
        case CfbDefect::MiniSectorShiftInvalid:
        case CfbDefect::MiniCutoffInvalid:
        case CfbDefect::DirectorySectorsV3NonZero:
        case CfbDefect::HeaderFieldOverflow:
        case CfbDefect::DifatIllegalReference:
        case CfbDefect::DifatSectorOutOfRange:
        case CfbDefect::DifatChainCycle:
        case CfbDefect::DifatChainSelfReference:
        case CfbDefect::DifatSectorLocationInvalid:
        case CfbDefect::DifatEntryDuplicate:
        case CfbDefect::FatTableEntryMissing:
        case CfbDefect::FatEntryReservedValue:
        case CfbDefect::FatChainCycle:
        case CfbDefect::FatChainSelfReference:
        case CfbDefect::FatChainSectorOutOfRange:
        case CfbDefect::FatChainBadTerminator:
        case CfbDefect::FatChainTooShort:
        case CfbDefect::SectorOwnershipConflict:
        case CfbDefect::DirectoryChainOutOfRange:
        case CfbDefect::DirectoryChainCycle:
        case CfbDefect::RootEntryMissing:
        case CfbDefect::RootEntryInvalid:
        case CfbDefect::DirectoryEntryTypeInvalid:
        case CfbDefect::DirectoryNameLengthInvalid:
        case CfbDefect::DirectoryNameNotTerminated:
        case CfbDefect::DirectoryNameIllegalChar:
        case CfbDefect::TreePointerOutOfRange:
        case CfbDefect::TreeCycle:
        case CfbDefect::TreeDuplicateName:
        case CfbDefect::OrphanDirectoryEntry:
        case CfbDefect::MiniFatMissing:
        case CfbDefect::MiniFatSectorOutOfRange:
        case CfbDefect::MiniFatChainCycle:
        case CfbDefect::MiniFatReservedValue:
        case CfbDefect::MiniChainTooShort:
        case CfbDefect::MiniStreamBoundaryOverflow:
        case CfbDefect::MiniStreamChainTooShort:
        case CfbDefect::StreamRoutingMismatch:
        case CfbDefect::StreamSizeHigh32NonZeroV3:
        case CfbDefect::InputUnreadable:
        case CfbDefect::InternalError:
        case CfbDefect::None:
            return CfbSeverity::Error;
    }
    return CfbSeverity::Error;
}

const char* defectCode(CfbDefect defect) {
    switch (defect) {
        case CfbDefect::None: return "CFB-OK";
        case CfbDefect::InputEmpty: return "CFB-INPUT-EMPTY";
        case CfbDefect::HeaderTooShort: return "CFB-HDR-SHORT";
        case CfbDefect::BadSignature: return "CFB-HDR-SIGNATURE";
        case CfbDefect::BadByteOrder: return "CFB-HDR-BYTEORDER";
        case CfbDefect::UnsupportedMajorVersion: return "CFB-HDR-VERSION";
        case CfbDefect::VersionShiftMismatch: return "CFB-HDR-SHIFT-MIX";
        case CfbDefect::UnsupportedSectorShift: return "CFB-HDR-SHIFT";
        case CfbDefect::MiniSectorShiftInvalid: return "CFB-HDR-MINISHIFT";
        case CfbDefect::MiniCutoffInvalid: return "CFB-HDR-CUTOFF";
        case CfbDefect::DirectorySectorsV3NonZero: return "CFB-HDR-DIRSECTORS-V3";
        case CfbDefect::HeaderReservedNonZero: return "CFB-HDR-RESERVED";
        case CfbDefect::HeaderFieldOverflow: return "CFB-HDR-OVERFLOW";
        case CfbDefect::DifatIllegalReference: return "CFB-DIFAT-RESERVED";
        case CfbDefect::DifatSectorOutOfRange: return "CFB-DIFAT-OOR";
        case CfbDefect::DifatChainCycle: return "CFB-DIFAT-CYCLE";
        case CfbDefect::DifatChainSelfReference: return "CFB-DIFAT-SELF";
        case CfbDefect::DifatSectorLocationInvalid: return "CFB-DIFAT-FATLOC";
        case CfbDefect::DifatEntryDuplicate: return "CFB-DIFAT-DUP";
        case CfbDefect::FatTableEntryMissing: return "CFB-FAT-NOSEGMENT";
        case CfbDefect::FatEntryReservedValue: return "CFB-FAT-RESERVED";
        case CfbDefect::FatChainCycle: return "CFB-FAT-CYCLE";
        case CfbDefect::FatChainSelfReference: return "CFB-FAT-SELF";
        case CfbDefect::FatChainSectorOutOfRange: return "CFB-FAT-OOR";
        case CfbDefect::FatChainBadTerminator: return "CFB-FAT-TERMINATOR";
        case CfbDefect::FatChainTooShort: return "CFB-FAT-CHAIN-SHORT";
        case CfbDefect::SectorOwnershipConflict: return "CFB-SECTOR-OVERLAP";
        case CfbDefect::DirectoryChainOutOfRange: return "CFB-DIR-CHAIN-OOR";
        case CfbDefect::DirectoryChainCycle: return "CFB-DIR-CHAIN-CYCLE";
        case CfbDefect::RootEntryMissing: return "CFB-ROOT-MISSING";
        case CfbDefect::RootEntryInvalid: return "CFB-ROOT-INVALID";
        case CfbDefect::DirectoryEntryTypeInvalid: return "CFB-DIR-TYPE";
        case CfbDefect::DirectoryNameLengthInvalid: return "CFB-DIR-NAMELEN";
        case CfbDefect::DirectoryNameNotTerminated: return "CFB-DIR-NUL";
        case CfbDefect::DirectoryNameIllegalChar: return "CFB-DIR-NAME-CHAR";
        case CfbDefect::TreePointerOutOfRange: return "CFB-TREE-PTR-OOR";
        case CfbDefect::TreeCycle: return "CFB-TREE-CYCLE";
        case CfbDefect::TreeDuplicateName: return "CFB-TREE-DUPNAME";
        case CfbDefect::OrphanDirectoryEntry: return "CFB-DIR-ORPHAN";
        case CfbDefect::MiniFatMissing: return "CFB-MINIFAT-MISSING";
        case CfbDefect::MiniFatSectorOutOfRange: return "CFB-MINIFAT-OOR";
        case CfbDefect::MiniFatChainCycle: return "CFB-MINIFAT-CYCLE";
        case CfbDefect::MiniFatReservedValue: return "CFB-MINIFAT-RESERVED";
        case CfbDefect::MiniChainTooShort: return "CFB-MINI-CHAIN-SHORT";
        case CfbDefect::MiniStreamBoundaryOverflow: return "CFB-MINI-BOUNDARY";
        case CfbDefect::MiniStreamChainTooShort: return "CFB-MINISTREAM-SHORT";
        case CfbDefect::StreamRoutingMismatch: return "CFB-ROUTING-MISMATCH";
        case CfbDefect::StreamSizeHigh32NonZeroV3: return "CFB-V3-SIZE-HIGH32";
        case CfbDefect::InputUnreadable: return "CFB-INPUT-UNREADABLE";
        case CfbDefect::InternalError: return "CFB-INTERNAL";
    }
    return "CFB-UNKNOWN";
}

const char* defectName(CfbDefect defect) {
    switch (defect) {
        case CfbDefect::None: return "None";
        case CfbDefect::InputEmpty: return "InputEmpty";
        case CfbDefect::HeaderTooShort: return "HeaderTooShort";
        case CfbDefect::BadSignature: return "BadSignature";
        case CfbDefect::BadByteOrder: return "BadByteOrder";
        case CfbDefect::UnsupportedMajorVersion: return "UnsupportedMajorVersion";
        case CfbDefect::VersionShiftMismatch: return "VersionShiftMismatch";
        case CfbDefect::UnsupportedSectorShift: return "UnsupportedSectorShift";
        case CfbDefect::MiniSectorShiftInvalid: return "MiniSectorShiftInvalid";
        case CfbDefect::MiniCutoffInvalid: return "MiniCutoffInvalid";
        case CfbDefect::DirectorySectorsV3NonZero: return "DirectorySectorsV3NonZero";
        case CfbDefect::HeaderReservedNonZero: return "HeaderReservedNonZero";
        case CfbDefect::HeaderFieldOverflow: return "HeaderFieldOverflow";
        case CfbDefect::DifatIllegalReference: return "DifatIllegalReference";
        case CfbDefect::DifatSectorOutOfRange: return "DifatSectorOutOfRange";
        case CfbDefect::DifatChainCycle: return "DifatChainCycle";
        case CfbDefect::DifatChainSelfReference: return "DifatChainSelfReference";
        case CfbDefect::DifatSectorLocationInvalid: return "DifatSectorLocationInvalid";
        case CfbDefect::DifatEntryDuplicate: return "DifatEntryDuplicate";
        case CfbDefect::FatTableEntryMissing: return "FatTableEntryMissing";
        case CfbDefect::FatEntryReservedValue: return "FatEntryReservedValue";
        case CfbDefect::FatChainCycle: return "FatChainCycle";
        case CfbDefect::FatChainSelfReference: return "FatChainSelfReference";
        case CfbDefect::FatChainSectorOutOfRange: return "FatChainSectorOutOfRange";
        case CfbDefect::FatChainBadTerminator: return "FatChainBadTerminator";
        case CfbDefect::FatChainTooShort: return "FatChainTooShort";
        case CfbDefect::SectorOwnershipConflict: return "SectorOwnershipConflict";
        case CfbDefect::DirectoryChainOutOfRange: return "DirectoryChainOutOfRange";
        case CfbDefect::DirectoryChainCycle: return "DirectoryChainCycle";
        case CfbDefect::RootEntryMissing: return "RootEntryMissing";
        case CfbDefect::RootEntryInvalid: return "RootEntryInvalid";
        case CfbDefect::DirectoryEntryTypeInvalid: return "DirectoryEntryTypeInvalid";
        case CfbDefect::DirectoryNameLengthInvalid: return "DirectoryNameLengthInvalid";
        case CfbDefect::DirectoryNameNotTerminated: return "DirectoryNameNotTerminated";
        case CfbDefect::DirectoryNameIllegalChar: return "DirectoryNameIllegalChar";
        case CfbDefect::TreePointerOutOfRange: return "TreePointerOutOfRange";
        case CfbDefect::TreeCycle: return "TreeCycle";
        case CfbDefect::TreeDuplicateName: return "TreeDuplicateName";
        case CfbDefect::OrphanDirectoryEntry: return "OrphanDirectoryEntry";
        case CfbDefect::MiniFatMissing: return "MiniFatMissing";
        case CfbDefect::MiniFatSectorOutOfRange: return "MiniFatSectorOutOfRange";
        case CfbDefect::MiniFatChainCycle: return "MiniFatChainCycle";
        case CfbDefect::MiniFatReservedValue: return "MiniFatReservedValue";
        case CfbDefect::MiniChainTooShort: return "MiniChainTooShort";
        case CfbDefect::MiniStreamBoundaryOverflow: return "MiniStreamBoundaryOverflow";
        case CfbDefect::MiniStreamChainTooShort: return "MiniStreamChainTooShort";
        case CfbDefect::StreamRoutingMismatch: return "StreamRoutingMismatch";
        case CfbDefect::StreamSizeHigh32NonZeroV3: return "StreamSizeHigh32NonZeroV3";
        case CfbDefect::InputUnreadable: return "InputUnreadable";
        case CfbDefect::InternalError: return "InternalError";
    }
    return "UnknownDefect";
}

const char* severityName(CfbSeverity severity) {
    switch (severity) {
        case CfbSeverity::Info: return "INFO";
        case CfbSeverity::Warning: return "WARN";
        case CfbSeverity::Error: return "ERROR";
    }
    return "?";
}

struct OwnerInfo {
    enum Kind : uint8_t {
        Unowned = 0,
        Difat,
        Fat,
        Directory,
        MiniFat,
        MiniStream,
        Stream
    };
    Kind kind = Unowned;
    int32_t entryIndex = -1;
    std::string label;
};

struct ChainWalkResult {
    std::vector<uint32_t> sectors;
    enum class End {
        ReachedEnd,
        FreeTerminator,
        ReservedLink,
        OutOfRange,
        Cycle,
        TableMissing
    } end = End::ReachedEnd;
    uint32_t culprit = kNoSector;
};

struct ChainContext {
    CfbDefect cycleDefect = CfbDefect::FatChainCycle;
    CfbDefect rangeDefect = CfbDefect::FatChainSectorOutOfRange;
    CfbDefect reservedDefect = CfbDefect::FatEntryReservedValue;
    OwnerInfo::Kind owner = OwnerInfo::Stream;
    int32_t entryIndex = -1;
    std::string path;
    std::string what;
};

struct RawDirectorySlot {
    std::array<uint8_t, kDirEntrySize> bytes{};
};

class Engine {
public:
    const uint8_t* data = nullptr;
    size_t size = 0;
    CfbReport report;

    uint32_t sectorShift = 0;
    uint32_t sectorSize = 0;
    uint32_t fatEntriesPerSector = 0;
    uint32_t dirEntriesPerSector = 0;
    uint64_t addressableSectorCount = 0;
    bool miniGeometryValid = false;

    std::vector<OwnerInfo> owners;
    std::vector<uint32_t> difatSlots;
    std::unordered_map<uint32_t, std::vector<uint32_t>> fatSegmentCache;
    std::vector<uint32_t> miniFat;
    std::vector<RawDirectorySlot> directorySlots;
    std::vector<CfbEntryInfo> entries;
    std::vector<uint8_t> miniStreamContainer;
    uint64_t rootMiniStreamSize = 0;

    void addFinding(CfbDefect defect, CfbSeverity severity, std::string message,
                    uint32_t sector = kNoSector, int32_t entryIndex = -1,
                    std::string path = std::string(),
                    std::string relatedPath = std::string(),
                    uint64_t value = 0) {
        CfbFinding finding;
        finding.defect = defect;
        finding.severity = severity;
        finding.code = defectCode(defect);
        finding.message = std::move(message);
        finding.sector = sector;
        finding.entryIndex = entryIndex;
        finding.path = std::move(path);
        finding.relatedPath = std::move(relatedPath);
        finding.value = value;
        report.findings.push_back(std::move(finding));
    }

    void addError(CfbDefect defect, std::string message,
                  uint32_t sector = kNoSector, int32_t entryIndex = -1,
                  std::string path = std::string(),
                  std::string relatedPath = std::string(),
                  uint64_t value = 0) {
        addFinding(defect, defaultSeverity(defect), std::move(message), sector,
                   entryIndex, std::move(path), std::move(relatedPath), value);
    }

    bool sectorInBounds(uint32_t sid) const {
        if (sid >= kMaxRegSect) {
            return false;
        }
        uint64_t start = (static_cast<uint64_t>(sid) + 1u) *
                          static_cast<uint64_t>(sectorSize);
        if (start > size) {
            return false;
        }
        return static_cast<uint64_t>(sectorSize) <=
               static_cast<uint64_t>(size) - start;
    }

    const uint8_t* sectorPointer(uint32_t sid) const {
        if (!sectorInBounds(sid)) {
            return nullptr;
        }
        uint64_t offset = (static_cast<uint64_t>(sid) + 1u) *
                           static_cast<uint64_t>(sectorSize);
        return data + static_cast<size_t>(offset);
    }

    bool claimSector(uint32_t sid, OwnerInfo::Kind kind, int32_t entryIndex,
                     const std::string& label) {
        if (sid == kNoSector || static_cast<uint64_t>(sid) >= addressableSectorCount) {
            return false;
        }
        OwnerInfo& owner = owners[static_cast<size_t>(sid)];
        if (owner.kind == OwnerInfo::Unowned) {
            owner.kind = kind;
            owner.entryIndex = entryIndex;
            owner.label = label;
            return true;
        }
        if (owner.kind == kind && owner.entryIndex == entryIndex &&
            owner.label == label) {
            return true;
        }
        addError(CfbDefect::SectorOwnershipConflict,
                 "physical sector #" + std::to_string(sid) +
                     " is simultaneously attributed to '" + owner.label +
                     "' and '" + label +
                     "'; distinct structures/streams share the sector "
                     "(overlap / dual-view)",
                 sid, entryIndex, label, owner.label, static_cast<uint64_t>(sid));
        return false;
    }

    const std::vector<uint32_t>* fatSegment(uint32_t physicalSid) {
        auto cached = fatSegmentCache.find(physicalSid);
        if (cached != fatSegmentCache.end()) {
            return &cached->second;
        }
        const uint8_t* sector = sectorPointer(physicalSid);
        if (sector == nullptr) {
            return nullptr;
        }
        std::vector<uint32_t> segment(fatEntriesPerSector);
        for (uint32_t i = 0; i < fatEntriesPerSector; ++i) {
            segment[i] = readLe32(sector + 4u * i);
        }
        auto inserted = fatSegmentCache.emplace(physicalSid, std::move(segment));
        return &inserted.first->second;
    }

    bool readFatEntry(uint32_t sid, uint32_t& value) {
        uint64_t segmentIndex = static_cast<uint64_t>(sid) / fatEntriesPerSector;
        uint32_t within = static_cast<uint32_t>(
            static_cast<uint64_t>(sid) % fatEntriesPerSector);
        if (segmentIndex >= difatSlots.size()) {
            addError(CfbDefect::FatTableEntryMissing,
                     "FAT entry for sector #" + std::to_string(sid) +
                         " requires FAT segment DIFAT[" +
                         std::to_string(segmentIndex) + "] but only " +
                         std::to_string(difatSlots.size()) +
                         " DIFAT slots are present",
                     sid);
            return false;
        }
        uint32_t physicalFatSector = difatSlots[static_cast<size_t>(segmentIndex)];
        if (physicalFatSector == kFreeSect) {
            addError(CfbDefect::FatTableEntryMissing,
                     "DIFAT[" + std::to_string(segmentIndex) +
                         "] is FREESECT; FAT segment covering sector #" +
                         std::to_string(sid) + " does not exist",
                     sid);
            return false;
        }
        if (physicalFatSector >= kMaxRegSect) {
            addError(CfbDefect::DifatIllegalReference,
                     "DIFAT[" + std::to_string(segmentIndex) +
                         "] contains reserved value " + toHex32(physicalFatSector) +
                         " (" + markerName(physicalFatSector) + ")",
                     physicalFatSector);
            return false;
        }
        if (!sectorInBounds(physicalFatSector)) {
            return false;
        }
        const std::vector<uint32_t>* segment = fatSegment(physicalFatSector);
        if (segment == nullptr) {
            return false;
        }
        value = (*segment)[within];
        return true;
    }

    ChainWalkResult walkMainChain(uint32_t start, const ChainContext& ctx) {
        ChainWalkResult result;
        std::unordered_set<uint32_t> seen;
        uint32_t current = start;
        while (true) {
            if (current == kEndOfChain) {
                result.end = ChainWalkResult::End::ReachedEnd;
                return result;
            }
            if (current == kFreeSect) {
                result.end = ChainWalkResult::End::FreeTerminator;
                result.culprit = current;
                addError(CfbDefect::FatChainBadTerminator,
                         ctx.what + " terminates at FREESECT instead of "
                                     "ENDOFCHAIN (broken chain link)",
                         kNoSector, ctx.entryIndex, ctx.path);
                return result;
            }
            if (current >= kMaxRegSect) {
                result.end = ChainWalkResult::End::ReservedLink;
                result.culprit = current;
                addError(ctx.reservedDefect,
                         ctx.what + " links through reserved sector value " +
                             toHex32(current) + " (" + markerName(current) +
                             "); structural markers cannot be chain targets",
                         current, ctx.entryIndex, ctx.path);
                return result;
            }
            if (!sectorInBounds(current)) {
                result.end = ChainWalkResult::End::OutOfRange;
                result.culprit = current;
                addError(ctx.rangeDefect,
                         ctx.what + " references sector #" + std::to_string(current) +
                             " which lies outside the " + std::to_string(size) +
                             "-byte input buffer",
                         current, ctx.entryIndex, ctx.path, std::string(),
                         static_cast<uint64_t>(current));
                return result;
            }
            if (!seen.insert(current).second) {
                result.end = ChainWalkResult::End::Cycle;
                result.culprit = current;
                if (current == start) {
                    addError(CfbDefect::FatChainSelfReference,
                             ctx.what + " start sector #" + std::to_string(current) +
                                 " points directly back to itself (self-loop)",
                             current, ctx.entryIndex, ctx.path);
                } else {
                    addError(ctx.cycleDefect,
                             ctx.what + " contains a cycle revisiting sector #" +
                                 std::to_string(current) +
                                 "; chain traversal would never terminate",
                             current, ctx.entryIndex, ctx.path);
                }
                return result;
            }
            result.sectors.push_back(current);
            claimSector(current, ctx.owner, ctx.entryIndex,
                        ctx.path.empty() ? ctx.what : ctx.path);
            uint32_t next = 0;
            if (!readFatEntry(current, next)) {
                result.end = ChainWalkResult::End::TableMissing;
                result.culprit = current;
                return result;
            }
            current = next;
        }
    }

    void acceptDifatSlot(uint32_t value, uint32_t slotIndex) {
        difatSlots.push_back(value);
        if (value == kFreeSect) {
            return;
        }
        if (value >= kMaxRegSect) {
            addError(CfbDefect::DifatIllegalReference,
                     "DIFAT[" + std::to_string(slotIndex) +
                         "] holds illegal reserved reference " + toHex32(value) +
                         " (" + markerName(value) +
                         "); only regular FAT sector numbers or FREESECT are allowed",
                     value, -1, "DIFAT[" + std::to_string(slotIndex) + "]");
            return;
        }
        if (!sectorInBounds(value)) {
            addError(CfbDefect::DifatSectorOutOfRange,
                     "DIFAT[" + std::to_string(slotIndex) +
                         "] references FAT sector #" + std::to_string(value) +
                         " outside the " + std::to_string(size) + "-byte buffer",
                     value, -1, "DIFAT[" + std::to_string(slotIndex) + "]",
                     std::string(), static_cast<uint64_t>(value));
            return;
        }
        claimSector(value, OwnerInfo::Fat, -1,
                     "FAT segment DIFAT[" + std::to_string(slotIndex) +
                         "] (physical sector #" + std::to_string(value) + ")");
    }

    void parseHeader() {
        report.header.bufferSize = size;
        if (size == 0) {
            addError(CfbDefect::InputEmpty, "input buffer is empty; no CFB header");
            return;
        }
        if (size < kHeaderSize) {
            addError(CfbDefect::HeaderTooShort,
                     "CFB header is 512 bytes but input only contains " +
                         std::to_string(size) + " bytes");
            if (size >= kCfbSignature.size() &&
                std::memcmp(data, kCfbSignature.data(), kCfbSignature.size()) != 0) {
                addError(CfbDefect::BadSignature,
                         "signature mismatch in truncated header");
            }
            return;
        }

        if (std::memcmp(data, kCfbSignature.data(), kCfbSignature.size()) != 0) {
            report.header.signatureOk = false;
            addError(CfbDefect::BadSignature,
                     "missing CFB magic D0 CF 11 E0 A1 B1 1A E1 at offset 0");
        } else {
            report.header.signatureOk = true;
        }

        report.header.minorVersion = readLe16(data + kOffMinorVersion);
        report.header.majorVersion = readLe16(data + kOffMajorVersion);
        report.header.byteOrder = readLe16(data + kOffByteOrder);
        report.header.sectorShift = readLe16(data + kOffSectorShift);
        uint16_t miniShift = readLe16(data + kOffMiniSectorShift);
        report.header.miniSectorShift = miniShift;
        report.header.numDirectorySectors = readLe32(data + kOffNumDirectorySectors);
        report.header.numFatSectors = readLe32(data + kOffNumFatSectors);
        report.header.firstDirectorySector = readLe32(data + kOffFirstDirectorySector);
        report.header.transactionSignature = readLe32(data + kOffTransactionSignature);
        report.header.miniStreamCutoffSize = readLe32(data + kOffMiniCutoff);
        report.header.firstMiniFatSector = readLe32(data + kOffFirstMiniFatSector);
        report.header.numMiniFatSectors = readLe32(data + kOffNumMiniFatSectors);
        report.header.firstDifatSector = readLe32(data + kOffFirstDifatSector);
        report.header.numDifatSectors = readLe32(data + kOffNumDifatSectors);

        if (report.header.byteOrder != 0xFFFEu) {
            report.header.byteOrderOk = false;
            addError(CfbDefect::BadByteOrder,
                     "ByteOrder marker is " + toHex32(report.header.byteOrder) +
                         ", expected 0xFFFE (little-endian CFB)");
        } else {
            report.header.byteOrderOk = true;
        }

        uint16_t major = report.header.majorVersion;
        uint16_t shift = report.header.sectorShift;
        bool v3Combo = (major == 3 && shift == 9);
        bool v4Combo = (major == 4 && shift == 12);
        if (major != 3 && major != 4) {
            addError(CfbDefect::UnsupportedMajorVersion,
                     "MajorVersion=" + std::to_string(major) +
                         " is not 3 (v3/512B sectors) or 4 (v4/4096B sectors)");
        }
        if (shift != 9 && shift != 12) {
            addError(CfbDefect::UnsupportedSectorShift,
                     "SectorShift=" + std::to_string(shift) +
                         " is unsupported; expected 9 (512-byte sectors) or 12 "
                         "(4096-byte sectors)");
        } else if (!v3Combo && !v4Combo) {
            addError(CfbDefect::VersionShiftMismatch,
                     "version/sector-shift combination is forbidden: MajorVersion=" +
                         std::to_string(major) + " with SectorShift=" +
                         std::to_string(shift) +
                         " (valid pairs are (3,9) and (4,12)); mixed geometry "
                         "breaks every sector offset");
        }

        if (miniShift != kExpectedMiniShift) {
            miniGeometryValid = false;
            addError(CfbDefect::MiniSectorShiftInvalid,
                     "MiniSectorShift=" + std::to_string(miniShift) +
                         ", expected 6 (64-byte mini sectors)");
        } else {
            miniGeometryValid = true;
            report.header.miniSectorSize = kMiniSectorSize;
        }

        if (report.header.miniStreamCutoffSize != kMiniCutoff) {
            addError(CfbDefect::MiniCutoffInvalid,
                     "MiniStreamCutoffSize=" +
                         std::to_string(report.header.miniStreamCutoffSize) +
                         ", expected 4096");
        }

        if (major == 3 && report.header.numDirectorySectors != 0) {
            addError(CfbDefect::DirectorySectorsV3NonZero,
                     "Number of Directory Sectors is " +
                         std::to_string(report.header.numDirectorySectors) +
                         " but MUST be 0 for MajorVersion 3");
        }

        for (size_t i = 0; i < 6; ++i) {
            if (data[kOffReserved + i] != 0) {
                addError(CfbDefect::HeaderReservedNonZero,
                         "reserved header bytes at offset 0x" +
                             toHex32(static_cast<uint32_t>(kOffReserved + i)) +
                             " are non-zero");
                break;
            }
        }

        if (shift == 9 || shift == 12) {
            sectorShift = shift;
            sectorSize = static_cast<uint32_t>(1u << shift);
            fatEntriesPerSector = sectorSize / 4;
            dirEntriesPerSector = sectorSize / kDirEntrySize;
            uint64_t blocks = static_cast<uint64_t>(size) / sectorSize;
            addressableSectorCount = (blocks >= 1) ? blocks - 1 : 0;
            report.header.sectorSize = sectorSize;
            report.header.addressableSectorCount = addressableSectorCount;
            owners.assign(static_cast<size_t>(addressableSectorCount), OwnerInfo{});
            report.headerParsed = true;
        }
    }

    void parseDifatChain() {
        for (uint32_t i = 0; i < kHeaderDifatEntries; ++i) {
            uint32_t value = readLe32(data + kOffDifatArray + 4u * i);
            acceptDifatSlot(value, i);
        }

        uint32_t current = report.header.firstDifatSector;
        std::unordered_set<uint32_t> seen;
        uint32_t chainSectors = 0;
        uint32_t nextSlotIndex = kHeaderDifatEntries;
        while (current != kEndOfChain && current != kFreeSect) {
            if (current >= kMaxRegSect) {
                addError(CfbDefect::DifatIllegalReference,
                         "header FirstDIFATSectorLocation is reserved value " +
                             toHex32(current) + " (" + markerName(current) + ")",
                         current);
                break;
            }
            if (!sectorInBounds(current)) {
                addError(CfbDefect::DifatSectorOutOfRange,
                         "FirstDIFATSectorLocation references DIFAT sector #" +
                             std::to_string(current) + " outside the buffer",
                         current);
                break;
            }
            if (!seen.insert(current).second) {
                addError(CfbDefect::DifatChainCycle,
                         "DIFAT sector chain cycles at sector #" +
                             std::to_string(current) +
                             "; DIFAT traversal would loop forever",
                         current);
                break;
            }
            claimSector(current, OwnerInfo::Difat, -1,
                        "DIFAT chain sector #" + std::to_string(current));
            const uint8_t* sector = sectorPointer(current);
            uint32_t slotsPerSector = fatEntriesPerSector;
            for (uint32_t j = 0; j + 1 < slotsPerSector; ++j) {
                uint32_t value = readLe32(sector + 4u * j);
                acceptDifatSlot(value, nextSlotIndex++);
            }
            uint32_t next = readLe32(sector + 4u * (slotsPerSector - 1));
            if (next == current) {
                addError(CfbDefect::DifatChainSelfReference,
                         "DIFAT sector #" + std::to_string(current) +
                             " stores its own sector number in the Next DIFAT "
                             "Sector Location field",
                         current);
            }
            current = next;
            ++chainSectors;
            if (static_cast<uint64_t>(chainSectors) > addressableSectorCount + 1) {
                addError(CfbDefect::DifatChainCycle,
                         "DIFAT chain exceeds the number of buffer sectors");
                break;
            }
        }
    }

    bool slotUsable(int slot) const {
        if (slot < 0 || static_cast<size_t>(slot) >= entries.size()) {
            return false;
        }
        uint8_t type = entries[static_cast<size_t>(slot)].objectType;
        return type == 1 || type == 2 || type == 5;
    }

    void parseDirectoryEntries() {
        uint32_t firstDirectory = report.header.firstDirectorySector;
        if (firstDirectory == kEndOfChain || firstDirectory == kFreeSect ||
            firstDirectory == kNoSector) {
            addError(CfbDefect::RootEntryMissing,
                     "header FirstDirectorySectorLocation is " +
                         markerName(firstDirectory) +
                         "; no directory sector chain exists");
            return;
        }

        ChainContext ctx;
        ctx.cycleDefect = CfbDefect::DirectoryChainCycle;
        ctx.rangeDefect = CfbDefect::DirectoryChainOutOfRange;
        ctx.reservedDefect = CfbDefect::FatEntryReservedValue;
        ctx.owner = OwnerInfo::Directory;
        ctx.path = "Directory";
        ctx.what = "Directory sector chain (FirstDirectorySectorLocation)";
        ChainWalkResult chain = walkMainChain(firstDirectory, ctx);

        for (uint32_t sid : chain.sectors) {
            const uint8_t* sector = sectorPointer(sid);
            for (uint32_t j = 0; j < dirEntriesPerSector; ++j) {
                RawDirectorySlot slot;
                std::memcpy(slot.bytes.data(), sector + j * kDirEntrySize,
                            kDirEntrySize);
                directorySlots.push_back(slot);
            }
        }

        entries.resize(directorySlots.size());
        for (size_t i = 0; i < directorySlots.size(); ++i) {
            parseDirectoryEntry(static_cast<int>(i), directorySlots[i].bytes.data());
        }

        if (entries.empty()) {
            addError(CfbDefect::RootEntryMissing,
                     "directory chain yielded no 128-byte directory entries");
            return;
        }

        CfbEntryInfo& root = entries[0];
        if (root.objectType == 0) {
            addError(CfbDefect::RootEntryMissing,
                     "directory entry #0 is unallocated (Object Type 0); the "
                     "first directory entry must be Root Storage",
                     0, 0);
        } else if (root.objectType != 5 || root.name != "Root Storage") {
            addError(CfbDefect::RootEntryInvalid,
                     "directory entry #0 must be Root Storage (Object Type 5, "
                     "UTF-16 name 'Root Storage'); found type=" +
                         std::to_string(root.objectType) + " name='" + root.name +
                         "'",
                     0, 0, root.name);
        } else {
            root.isRoot = true;
            root.path = "/";
        }
    }

    void parseDirectoryEntry(int index, const uint8_t* e) {
        CfbEntryInfo& info = entries[static_cast<size_t>(index)];
        info.index = index;
        info.objectType = e[kDeObjectType];
        info.colorFlag = e[kDeColor];
        info.leftSiblingId = readLe32(e + kDeLeftSibling);
        info.rightSiblingId = readLe32(e + kDeRightSibling);
        info.childId = readLe32(e + kDeChild);
        info.startSector = readLe32(e + kDeStartSector);
        info.size = readLe64(e + kDeStreamSize);

        // Object Type 0 marks an unused/empty directory slot; its name field
        // is not a real entry and must not produce name-length findings.
        if (info.objectType == 0) {
            return;
        }

        uint16_t nameLength = readLe16(e + kDeNameLength);
        if (nameLength == 0 || nameLength > kNameFieldSize || (nameLength & 1u) != 0) {
            info.nameValid = false;
            info.name = utf16LeToUtf8(e + kDeName, kNameFieldSize / 2);
            addError(CfbDefect::DirectoryNameLengthInvalid,
                     "directory entry #" + std::to_string(index) +
                         " has invalid NameLength=" + std::to_string(nameLength) +
                         " (must be even, 2..64 bytes including NUL terminator)",
                     kNoSector, index);
        } else {
            uint16_t terminator = readLe16(e + kDeName + nameLength - 2);
            if (terminator != 0) {
                info.nameValid = false;
                addError(CfbDefect::DirectoryNameNotTerminated,
                         "directory entry #" + std::to_string(index) +
                             " NameLength=" + std::to_string(nameLength) +
                             " but the final UTF-16 code unit is not NUL",
                         kNoSector, index);
            }
            size_t codeUnits = static_cast<size_t>(nameLength / 2 - 1);
            info.name = utf16LeToUtf8(e + kDeName, codeUnits);
        }

        for (unsigned char ch : info.name) {
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '!') {
                addError(CfbDefect::DirectoryNameIllegalChar,
                         "directory entry #" + std::to_string(index) +
                             " name '" + info.name +
                             "' contains forbidden character '" +
                             std::string(1, static_cast<char>(ch)) + "'",
                         kNoSector, index, info.name);
            }
        }

        if (info.objectType != 0 && info.objectType != 1 &&
            info.objectType != 2 && info.objectType != 5) {
            addError(CfbDefect::DirectoryEntryTypeInvalid,
                     "directory entry #" + std::to_string(index) +
                         " '" + info.name + "' has illegal Object Type " +
                         std::to_string(info.objectType) +
                         " (expected 0/1/2/5)",
                     kNoSector, index, info.name);
        }
    }

    static const char* treeEdgeName(int stage) {
        if (stage == 0) return "ChildID";
        if (stage == 1) return "LeftSiblingID";
        return "RightSiblingID";
    }

    void buildTreeAndPaths() {
        int count = static_cast<int>(entries.size());
        std::vector<int> color(count, 0);
        // Containment parent (storage whose ChildID tree contains a node).
        // Sibling Left/Right edges stay inside the same container and must
        // not extend the path hierarchy.
        std::vector<int> containParent(count, -1);

        struct Frame {
            int id;
            int stage;
        };

        if (count > 0 && entries[0].objectType == 5) {
            color[0] = 1;
            entries[0].reachable = true;
            std::vector<Frame> stack;
            stack.push_back({0, 0});
            while (!stack.empty()) {
                size_t top = stack.size() - 1;
                int id = stack[top].id;
                int stage = stack[top].stage;
                uint32_t pointer = kNoSector;
                if (stage == 0) {
                    stack[top].stage = 1;
                    if (entries[id].objectType == 1 || entries[id].objectType == 5) {
                        pointer = entries[id].childId;
                    }
                } else if (stage == 1) {
                    stack[top].stage = 2;
                    pointer = entries[id].leftSiblingId;
                } else if (stage == 2) {
                    stack[top].stage = 3;
                    pointer = entries[id].rightSiblingId;
                } else {
                    color[id] = 2;
                    stack.pop_back();
                    continue;
                }

                if (pointer == kNoSector || pointer == kFreeSect) {
                    continue;
                }
                if (pointer >= static_cast<uint32_t>(count) ||
                    !slotUsable(static_cast<int>(pointer))) {
                    addError(CfbDefect::TreePointerOutOfRange,
                             "entry #" + std::to_string(id) + " ('" +
                                 entries[id].name + "') " + treeEdgeName(stage) +
                                 " points to directory entry id " +
                                 std::to_string(pointer) +
                                 " which is out of range or unused",
                             kNoSector, id, entries[id].path, std::string(),
                             static_cast<uint64_t>(pointer));
                    continue;
                }
                int target = static_cast<int>(pointer);
                if (color[target] == 1) {
                    addError(CfbDefect::TreeCycle,
                             "red-black sibling tree cycle: entry #" +
                                 std::to_string(id) + " ('" + entries[id].name +
                                 "') " + treeEdgeName(stage) + " -> entry #" +
                                 std::to_string(target) + " ('" +
                                 entries[target].name +
                                 "'); traversal would revisit a live node",
                             kNoSector, id, entries[id].path);
                    continue;
                }
                if (color[target] == 0) {
                    color[target] = 1;
                    entries[target].reachable = true;
                    if (stage == 0) {
                        containParent[target] = id;
                    } else {
                        containParent[target] =
                            (containParent[id] >= 0) ? containParent[id] : 0;
                    }
                    stack.push_back({target, 0});
                }
            }
        }

        for (int i = 0; i < count; ++i) {
            if (!entries[i].reachable) {
                continue;
            }
            if (i == 0) {
                entries[i].path = "/";
                continue;
            }
            std::vector<int> chain;
            int cur = i;
            int guard = 0;
            while (cur != -1 && guard++ <= count + 1) {
                chain.push_back(cur);
                if (cur == 0 || containParent[cur] == -1) {
                    break;
                }
                cur = containParent[cur];
            }
            std::reverse(chain.begin(), chain.end());
            std::string path;
            for (int node : chain) {
                if (node == 0) {
                    continue;
                }
                path.push_back('/');
                path += entries[node].name;
            }
            if (path.empty()) {
                path = "/" + entries[i].name;
            }
            entries[i].path = path;
        }

        for (int i = 0; i < count; ++i) {
            uint8_t type = entries[i].objectType;
            if ((type == 1 || type == 2 || type == 5) && !entries[i].reachable) {
                entries[i].path = "/" + entries[i].name;
                addError(CfbDefect::OrphanDirectoryEntry,
                         "directory entry #" + std::to_string(i) + " '" +
                             entries[i].name + "' (Object Type " +
                             std::to_string(type) +
                             ") is present in the directory array but unreachable "
                             "from the Root Storage red-black sibling tree; hidden "
                             "orphan stream/storage (possible malicious payload or "
                             "dual-parser view)",
                         kNoSector, i, entries[i].path);
            }
        }
    }

    void checkDuplicateSiblingNames() {
        int count = static_cast<int>(entries.size());
        for (int parent = 0; parent < count; ++parent) {
            uint8_t parentType = entries[parent].objectType;
            if (parentType != 1 && parentType != 5) {
                continue;
            }
            uint32_t start = entries[parent].childId;
            if (start == kNoSector || start == kFreeSect) {
                continue;
            }
            std::vector<uint32_t> work{start};
            std::unordered_set<int> seen;
            std::vector<int> siblings;
            while (!work.empty()) {
                uint32_t pointer = work.back();
                work.pop_back();
                if (pointer == kNoSector || pointer == kFreeSect ||
                    pointer >= static_cast<uint32_t>(count) ||
                    !slotUsable(static_cast<int>(pointer))) {
                    continue;
                }
                int id = static_cast<int>(pointer);
                if (!seen.insert(id).second) {
                    continue;
                }
                siblings.push_back(id);
                work.push_back(entries[id].leftSiblingId);
                work.push_back(entries[id].rightSiblingId);
            }
            std::unordered_map<std::string, int> firstByKey;
            for (int id : siblings) {
                std::string key = asciiLower(entries[id].name);
                auto inserted = firstByKey.emplace(key, id);
                if (!inserted.second) {
                    int first = inserted.first->second;
                    addError(CfbDefect::TreeDuplicateName,
                             "sibling name collision (case-insensitive) under '" +
                                 entries[parent].path + "': entry #" +
                                 std::to_string(first) + " '" +
                                 entries[first].name + "' and entry #" +
                                 std::to_string(id) + " '" + entries[id].name +
                                 "' denote the same child",
                             kNoSector, id, entries[id].path,
                             entries[first].path);
                }
            }
        }
    }

    void loadMiniFat() {
        uint32_t start = report.header.firstMiniFatSector;
        if (start == kEndOfChain || start == kFreeSect || start == kNoSector) {
            return;
        }
        ChainContext ctx;
        ctx.cycleDefect = CfbDefect::FatChainCycle;
        ctx.rangeDefect = CfbDefect::FatChainSectorOutOfRange;
        ctx.reservedDefect = CfbDefect::FatEntryReservedValue;
        ctx.owner = OwnerInfo::MiniFat;
        ctx.path = "MiniFAT";
        ctx.what = "MiniFAT sector chain (FirstMiniFATSectorLocation)";
        ChainWalkResult chain = walkMainChain(start, ctx);
        for (uint32_t sid : chain.sectors) {
            const uint8_t* sector = sectorPointer(sid);
            for (uint32_t i = 0; i < fatEntriesPerSector; ++i) {
                miniFat.push_back(readLe32(sector + 4u * i));
            }
        }
    }

    void loadMiniStreamContainer() {
        if (entries.empty()) {
            return;
        }
        CfbEntryInfo& root = entries[0];
        rootMiniStreamSize = root.size;
        if (root.size == 0 &&
            (root.startSector == kEndOfChain || root.startSector == kFreeSect ||
             root.startSector == kNoSector)) {
            return;
        }
        ChainContext ctx;
        ctx.cycleDefect = CfbDefect::FatChainCycle;
        ctx.rangeDefect = CfbDefect::FatChainSectorOutOfRange;
        ctx.reservedDefect = CfbDefect::FatEntryReservedValue;
        ctx.owner = OwnerInfo::MiniStream;
        ctx.entryIndex = 0;
        ctx.path = "/Root Storage/MiniStream";
        ctx.what = "Root MiniStream container chain (Root StartSector)";
        ChainWalkResult chain = walkMainChain(root.startSector, ctx);
        for (uint32_t sid : chain.sectors) {
            const uint8_t* sector = sectorPointer(sid);
            miniStreamContainer.insert(miniStreamContainer.end(), sector,
                                       sector + sectorSize);
        }
        uint64_t chainBytes = static_cast<uint64_t>(chain.sectors.size()) * sectorSize;
        if (chainBytes < root.size) {
            addError(CfbDefect::MiniStreamChainTooShort,
                     "Root Storage declares MiniStream size " +
                         std::to_string(root.size) +
                         " but its main FAT chain provides only " +
                         std::to_string(chainBytes) + " bytes",
                         chain.sectors.empty() ? root.startSector : chain.sectors.back(),
                         0, root.path, std::string(), root.size);
        }
    }

    void extractMainStream(CfbEntryInfo& entry, const ChainWalkResult& chain) {
        entry.data.clear();
        for (uint32_t sid : chain.sectors) {
            const uint8_t* sector = sectorPointer(sid);
            if (sector == nullptr) {
                break;
            }
            entry.data.insert(entry.data.end(), sector, sector + sectorSize);
        }
        if (entry.data.size() > entry.size) {
            entry.data.resize(static_cast<size_t>(entry.size));
        }
        entry.dataComplete = (chain.end == ChainWalkResult::End::ReachedEnd &&
                              static_cast<uint64_t>(entry.data.size()) == entry.size);
    }

    void analyzeMainStream(CfbEntryInfo& entry) {
        if (entry.size == 0 &&
            (entry.startSector == kEndOfChain || entry.startSector == kFreeSect ||
             entry.startSector == kNoSector)) {
            entry.dataComplete = true;
            return;
        }
        ChainContext ctx;
        ctx.cycleDefect = CfbDefect::FatChainCycle;
        ctx.rangeDefect = CfbDefect::FatChainSectorOutOfRange;
        ctx.reservedDefect = CfbDefect::FatEntryReservedValue;
        ctx.owner = OwnerInfo::Stream;
        ctx.entryIndex = entry.index;
        ctx.path = entry.path;
        ctx.what = "main FAT chain of stream '" + entry.path + "'";
        ChainWalkResult chain = walkMainChain(entry.startSector, ctx);
        uint64_t chainBytes =
            static_cast<uint64_t>(chain.sectors.size()) * sectorSize;
        if (chainBytes < entry.size) {
            addError(CfbDefect::FatChainTooShort,
                     "stream '" + entry.path + "' (entry #" +
                         std::to_string(entry.index) + ") declares StreamSize=" +
                         std::to_string(entry.size) + " but its FAT chain covers " +
                         std::to_string(chainBytes) + " bytes in " +
                         std::to_string(chain.sectors.size()) + " sector(s); "
                         "chain ended with " +
                         [&] {
                             switch (chain.end) {
                                 case ChainWalkResult::End::ReachedEnd: return "ENDOFCHAIN";
                                 case ChainWalkResult::End::FreeTerminator: return "FREESECT";
                                 case ChainWalkResult::End::ReservedLink: return "reserved marker";
                                 case ChainWalkResult::End::OutOfRange: return "out-of-range sector";
                                 case ChainWalkResult::End::Cycle: return "cycle";
                                 case ChainWalkResult::End::TableMissing: return "missing FAT segment";
                             }
                             return "unknown";
                         }(),
                     chain.sectors.empty() ? entry.startSector : chain.sectors.back(),
                     entry.index, entry.path, std::string(), entry.size);
        }
        extractMainStream(entry, chain);
    }

    void analyzeMiniStream(CfbEntryInfo& entry) {
        if (miniFat.empty()) {
            addError(CfbDefect::MiniFatMissing,
                     "stream '" + entry.path + "' (entry #" +
                         std::to_string(entry.index) + ") has size " +
                         std::to_string(entry.size) +
                         " < 4096 and must be allocated through MiniFAT, but no "
                         "MiniFAT entries were decoded from the header chain",
                     kNoSector, entry.index, entry.path);
            entry.dataComplete = false;
            return;
        }

        std::vector<uint32_t> miniChain;
        std::unordered_set<uint32_t> seen;
        uint32_t current = entry.startSector;
        bool aborted = false;
        while (true) {
            if (current == kEndOfChain) {
                break;
            }
            if (current == kFreeSect) {
                addError(CfbDefect::MiniFatSectorOutOfRange,
                         "mini chain of stream '" + entry.path +
                             "' links through FREESECT before ENDOFCHAIN",
                         kNoSector, entry.index, entry.path);
                aborted = true;
                break;
            }
            if (current >= kMaxRegSect) {
                addError(CfbDefect::MiniFatReservedValue,
                         "mini chain of stream '" + entry.path +
                             "' references reserved value " + toHex32(current) +
                             " (" + markerName(current) + ")",
                         current, entry.index, entry.path);
                aborted = true;
                break;
            }
            if (current >= miniFat.size()) {
                addError(CfbDefect::MiniFatSectorOutOfRange,
                         "mini sector id #" + std::to_string(current) +
                             " of stream '" + entry.path + "' (entry #" +
                             std::to_string(entry.index) +
                             ") is beyond the decoded MiniFAT table (" +
                             std::to_string(miniFat.size()) +
                             " entries); MiniFAT out-of-bounds reference",
                         current, entry.index, entry.path, std::string(),
                         static_cast<uint64_t>(miniFat.size()));
                aborted = true;
                break;
            }
            uint64_t sectorEnd = static_cast<uint64_t>(current) * kMiniSectorSize +
                                  kMiniSectorSize;
            if (sectorEnd > rootMiniStreamSize) {
                addError(CfbDefect::MiniStreamBoundaryOverflow,
                         "mini sector #" + std::to_string(current) +
                             " spans bytes [" +
                             std::to_string(static_cast<uint64_t>(current) *
                                            kMiniSectorSize) + ", " +
                             std::to_string(sectorEnd) +
                             ") outside the Root Storage MiniStream boundary "
                             "RootStreamSize=" +
                             std::to_string(rootMiniStreamSize) +
                             "; stream '" + entry.path + "' (entry #" +
                             std::to_string(entry.index) + ") escapes the mini stream",
                         current, entry.index, entry.path,
                         "/Root Storage/MiniStream", rootMiniStreamSize);
            }
            if (!seen.insert(current).second) {
                addError(CfbDefect::MiniFatChainCycle,
                         "MiniFAT chain of stream '" + entry.path +
                             "' cycles at mini sector #" + std::to_string(current) +
                             "; mini traversal would loop forever",
                         current, entry.index, entry.path);
                aborted = true;
                break;
            }
            miniChain.push_back(current);
            current = miniFat[current];
        }

        uint64_t miniBytes = static_cast<uint64_t>(miniChain.size()) * kMiniSectorSize;
        if (miniBytes < entry.size) {
            addError(CfbDefect::MiniChainTooShort,
                     "stream '" + entry.path + "' (entry #" +
                         std::to_string(entry.index) + ") declares size " +
                         std::to_string(entry.size) + " but its MiniFAT chain "
                         "covers only " + std::to_string(miniBytes) + " bytes",
                         miniChain.empty() ? entry.startSector : miniChain.back(),
                         entry.index, entry.path, std::string(), entry.size);
        }

        entry.data.clear();
        for (uint32_t miniSid : miniChain) {
            size_t offset = static_cast<size_t>(miniSid) * kMiniSectorSize;
            if (offset + kMiniSectorSize <= miniStreamContainer.size()) {
                entry.data.insert(entry.data.end(),
                                  miniStreamContainer.begin() + offset,
                                  miniStreamContainer.begin() + offset +
                                      kMiniSectorSize);
            } else if (offset < miniStreamContainer.size()) {
                entry.data.insert(entry.data.end(),
                                  miniStreamContainer.begin() + offset,
                                  miniStreamContainer.end());
            }
        }
        if (entry.data.size() > entry.size) {
            entry.data.resize(static_cast<size_t>(entry.size));
        }
        entry.dataComplete = !aborted && miniBytes >= entry.size &&
                             static_cast<uint64_t>(entry.data.size()) == entry.size;
    }

    void analyzeStreams() {
        for (CfbEntryInfo& entry : entries) {
            if (entry.objectType != 2) {
                continue;
            }
            const uint8_t* raw = directorySlots[static_cast<size_t>(entry.index)].bytes.data();
            if (report.header.majorVersion == 3) {
                uint32_t high32 = readLe32(raw + kDeStreamSize + 4);
                if (high32 != 0) {
                    addError(CfbDefect::StreamSizeHigh32NonZeroV3,
                             "v3 directory entry #" + std::to_string(entry.index) +
                                 " '" + entry.path +
                                 "' has non-zero StreamSize high 32 bits (0x" +
                                 toHex32(high32) +
                                 "); full 64-bit size " +
                                 std::to_string(entry.size) +
                                 " is used for routing and length checks so a "
                                 "32-bit truncation bypass cannot hide payload",
                             kNoSector, entry.index, entry.path, std::string(),
                             entry.size);
                }
            }

            if (entry.size < kMiniCutoff && miniGeometryValid) {
                analyzeMiniStream(entry);
            } else {
                analyzeMainStream(entry);
            }
        }
    }

    void run() {
        parseHeader();
        if (sectorSize == 0) {
            return;
        }
        parseDifatChain();
        parseDirectoryEntries();
        buildTreeAndPaths();
        checkDuplicateSiblingNames();
        loadMiniFat();
        loadMiniStreamContainer();
        analyzeStreams();

        for (CfbEntryInfo& entry : entries) {
            if (entry.objectType != 0) {
                report.entries.push_back(std::move(entry));
            }
        }
    }
};

} // namespace

bool CfbReport::clean() const {
    return !hasErrors();
}

bool CfbReport::hasErrors() const {
    for (const CfbFinding& finding : findings) {
        if (finding.severity == CfbSeverity::Error) {
            return true;
        }
    }
    return false;
}

size_t CfbReport::errorCount() const {
    size_t count = 0;
    for (const CfbFinding& finding : findings) {
        if (finding.severity == CfbSeverity::Error) {
            ++count;
        }
    }
    return count;
}

size_t CfbReport::countDefect(CfbDefect defect) const {
    size_t count = 0;
    for (const CfbFinding& finding : findings) {
        if (finding.defect == defect) {
            ++count;
        }
    }
    return count;
}

bool CfbReport::hasDefect(CfbDefect defect) const {
    return countDefect(defect) > 0;
}

std::vector<const CfbFinding*> CfbReport::findingsOf(CfbDefect defect) const {
    std::vector<const CfbFinding*> result;
    for (const CfbFinding& finding : findings) {
        if (finding.defect == defect) {
            result.push_back(&finding);
        }
    }
    return result;
}

const CfbEntryInfo* CfbReport::entryAt(int index) const {
    for (const CfbEntryInfo& entry : entries) {
        if (entry.index == index) {
            return &entry;
        }
    }
    return nullptr;
}

const CfbEntryInfo* CfbReport::entryByPath(const std::string& path) const {
    for (const CfbEntryInfo& entry : entries) {
        if (entry.path == path) {
            return &entry;
        }
    }
    return nullptr;
}

std::string CfbReport::formatText() const {
    std::ostringstream out;
    size_t errors = 0;
    size_t warnings = 0;
    size_t infos = 0;
    for (const CfbFinding& finding : findings) {
        if (finding.severity == CfbSeverity::Error) ++errors;
        else if (finding.severity == CfbSeverity::Warning) ++warnings;
        else ++infos;
    }
    out << "CFB Structural Inspection Report\n";
    out << "==================================\n";
    out << "Buffer: " << header.bufferSize << " bytes; MajorVersion="
        << header.majorVersion << " SectorShift=" << header.sectorShift
        << " (" << header.sectorSize << "B sectors); MiniShift="
        << header.miniSectorShift << " (" << header.miniSectorSize
        << "B mini sectors); cutoff=" << header.miniStreamCutoffSize << "\n";
    out << "Header: signature=" << (header.signatureOk ? "OK" : "BAD")
        << " byteOrder=" << (header.byteOrderOk ? "OK" : "BAD")
        << "; dirSectors=" << header.numDirectorySectors
        << " fatSectors=" << header.numFatSectors
        << " firstDir=" << header.firstDirectorySector
        << " firstMiniFat=" << header.firstMiniFatSector
        << " miniFatSectors=" << header.numMiniFatSectors
        << " firstDifat=" << header.firstDifatSector
        << " difatSectors=" << header.numDifatSectors << "\n";
    out << "Findings: " << findings.size() << " total (" << errors
        << " error, " << warnings << " warning, " << infos << " info)\n";
    for (const CfbFinding& finding : findings) {
        out << "[" << severityName(finding.severity) << "] " << finding.code
            << " " << defectName(finding.defect) << "\n";
        out << "    " << finding.message << "\n";
        if (finding.sector != kNoSector || finding.entryIndex >= 0 ||
            !finding.path.empty() || !finding.relatedPath.empty()) {
            out << "    context:";
            if (finding.sector != kNoSector) {
                out << " sector=#" << finding.sector;
            }
            if (finding.entryIndex >= 0) {
                out << " entry=#" << finding.entryIndex;
            }
            if (!finding.path.empty()) {
                out << " path='" << finding.path << "'";
            }
            if (!finding.relatedPath.empty()) {
                out << " conflictWith='" << finding.relatedPath << "'";
            }
            if (finding.value != 0) {
                out << " value=" << finding.value;
            }
            out << "\n";
        }
    }
    out << "Directory entries: " << entries.size() << "\n";
    for (const CfbEntryInfo& entry : entries) {
        out << "  [#" << entry.index << "] type="
            << static_cast<unsigned>(entry.objectType)
            << (entry.isRoot ? " ROOT" : "")
            << " reachable=" << (entry.reachable ? "yes" : "NO")
            << " size=" << entry.size
            << " start=" << entry.startSector
            << " path='" << entry.path << "'"
            << " data=" << entry.data.size() << "B"
            << (entry.dataComplete ? " complete" : " partial") << "\n";
    }
    out << "Verdict: " << (hasErrors() ? "ANOMALY/ATTACK INDICATED"
                                       : "STRUCTURALLY CLEAN")
        << "\n";
    return out.str();
}

CfbReport CfbInspector::inspect(const uint8_t* data, size_t size) {
    CfbReport report;
    try {
        Engine engine;
        engine.data = data;
        engine.size = size;
        engine.run();
        report = std::move(engine.report);
    } catch (const std::exception& ex) {
        CfbFinding finding;
        finding.defect = CfbDefect::InternalError;
        finding.severity = CfbSeverity::Error;
        finding.code = defectCode(CfbDefect::InternalError);
        finding.message = std::string("internal inspection error: ") + ex.what();
        report.findings.push_back(std::move(finding));
    } catch (...) {
        CfbFinding finding;
        finding.defect = CfbDefect::InternalError;
        finding.severity = CfbSeverity::Error;
        finding.code = defectCode(CfbDefect::InternalError);
        finding.message = "internal inspection error: unknown exception";
        report.findings.push_back(std::move(finding));
    }
    return report;
}

CfbReport CfbInspector::inspect(const std::vector<uint8_t>& bytes) {
    return inspect(bytes.empty() ? nullptr : bytes.data(), bytes.size());
}

CfbReport CfbInspector::inspectFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.good()) {
        CfbReport report;
        CfbFinding finding;
        finding.defect = CfbDefect::InputUnreadable;
        finding.severity = CfbSeverity::Error;
        finding.code = defectCode(CfbDefect::InputUnreadable);
        finding.message = "cannot open file for reading: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        CfbReport report;
        CfbFinding finding;
        finding.defect = CfbDefect::InputUnreadable;
        finding.severity = CfbSeverity::Error;
        finding.code = defectCode(CfbDefect::InputUnreadable);
        finding.message = "error while reading file: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    return inspect(bytes);
}

const char* CfbInspector::defectCode(CfbDefect defect) {
    return cfb::defectCode(defect);
}

const char* CfbInspector::defectName(CfbDefect defect) {
    return cfb::defectName(defect);
}

const char* CfbInspector::severityName(CfbSeverity severity) {
    return cfb::severityName(severity);
}

} // namespace cfb
