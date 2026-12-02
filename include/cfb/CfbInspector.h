// SPDX-License-Identifier: MIT
//
// CfbInspector - pure standard-library MS-CFB (Compound File Binary,
// [MS-CFB] v3/v4) structural integrity and adversarial anomaly detector.
//
// Zero external dependencies. C++17. Safe against malformed input: every
// buffer access is bounds checked and every sector chain is traversed with
// cycle guards, so hostile CFB images can never drive the parser into an
// infinite loop or an out-of-bounds read.

#ifndef CFB_INSPECTOR_CFB_INSPECTOR_H
#define CFB_INSPECTOR_CFB_INSPECTOR_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cfb {

// Sentinel used by CfbFinding::sector / CfbEntryInfo pointers when a field
// does not carry a sector number. Note that 0xFFFFFFFF is also the CFB
// FREESECT / NOSTREAM marker; physical sector ids in a real buffer are far
// smaller, so the ambiguity is harmless for diagnostics.
constexpr uint32_t kNoSector = 0xFFFFFFFFu;

// Stable defect catalog. The numeric values are part of the public ABI-ish
// surface used by downstream gateways / tests.
enum class CfbDefect : uint16_t {
    None = 0,

    // ---- Rule 1: CFB header strong validation ---------------------------
    InputEmpty = 100,              // zero-length input
    HeaderTooShort = 101,           // fewer than 512 header bytes
    BadSignature = 102,            // wrong D0 CF 11 E0 ... magic
    BadByteOrder = 103,             // ByteOrder != 0xFFFE
    UnsupportedMajorVersion = 104, // MajorVersion not 3 or 4
    VersionShiftMismatch = 105,    // v3/shift9 or v4/shift12 mixed
    UnsupportedSectorShift = 106,   // SectorShift not 9 or 12
    MiniSectorShiftInvalid = 107,   // MiniSectorShift != 6
    MiniCutoffInvalid = 108,        // MiniStreamCutoffSize != 4096
    DirectorySectorsV3NonZero = 109,
    HeaderReservedNonZero = 110,    // reserved header bytes not zero
    HeaderFieldOverflow = 111,      // declared geometry overflows / exceeds buffer

    // ---- Rule 2: DIFAT / FAT chains and physical ownership --------------
    DifatIllegalReference = 200,    // DIFAT slot holds reserved/self marker
    DifatSectorOutOfRange = 201,     // DIFAT references sector outside buffer
    DifatChainCycle = 202,           // DIFAT sector chain loops
    DifatChainSelfReference = 203,    // DIFAT sector next-pointer points to itself
    DifatSectorLocationInvalid = 204,// DIFAT[ k ] FAT-sector location invalid
    DifatEntryDuplicate = 205,       // same FAT sector listed by two DIFAT slots
    FatTableEntryMissing = 206,      // FAT segment covering a sector is absent
    FatEntryReservedValue = 207,      // chain links through FATSECT/DIFSECT/reserved
    FatChainCycle = 208,             // main FAT sector chain loops
    FatChainSelfReference = 209,
    FatChainSectorOutOfRange = 210,  // FAT chain references sector outside buffer
    FatChainBadTerminator = 211,     // chain continues from FREE / bad marker
    FatChainTooShort = 212,          // chain bytes < directory StreamSize
    SectorOwnershipConflict = 213,   // one physical sector owned twice (dual view)

    // ---- Rule 3: directory entries and sibling red-black trees -----------
    DirectoryChainOutOfRange = 300,
    DirectoryChainCycle = 301,
    RootEntryMissing = 302,          // slot 0 absent / unallocated
    RootEntryInvalid = 303,           // slot 0 not "Root Storage" type 5
    DirectoryEntryTypeInvalid = 304,  // Object Type not 0/1/2/5
    DirectoryNameLengthInvalid = 305, // NameLength 0 / odd / > 64
    DirectoryNameNotTerminated = 306, // no UTF-16 NUL at declared length
    DirectoryNameIllegalChar = 307,  // contains / \ : !
    TreePointerOutOfRange = 308,     // sibling/child id >= entry count or unused
    TreeCycle = 309,                 // sibling/child graph contains a cycle
    TreeDuplicateName = 310,         // sibling names collide case-insensitively
    OrphanDirectoryEntry = 311,      // valid entry unreachable from root tree

    // ---- Rule 4: MiniStream / main-FAT routing boundary ------------------
    MiniFatMissing = 400,            // small stream exists but no MiniFAT chain
    MiniFatSectorOutOfRange = 401,   // MiniFAT / mini sector id out of table/bounds
    MiniFatChainCycle = 402,
    MiniFatReservedValue = 403,
    MiniChainTooShort = 404,         // mini chain bytes < declared stream size
    MiniStreamBoundaryOverflow = 405,// mini sector beyond Root StreamSize
    MiniStreamChainTooShort = 406,    // root mini-stream main chain < RootSize
    StreamRoutingMismatch = 407,     // size class routed through wrong allocator
    StreamSizeHigh32NonZeroV3 = 408,  // v3 StreamSize high 32 bits non-zero

    // ---- I/O / internal --------------------------------------------------
    InputUnreadable = 900,
    InternalError = 999
};

enum class CfbSeverity : uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2
};

// One concrete structural / adversarial finding.
struct CfbFinding {
    CfbDefect defect = CfbDefect::None;
    CfbSeverity severity = CfbSeverity::Error;

    // Stable machine-readable code, e.g. "CFB-FAT-CYCLE".
    std::string code;

    // Human-readable English diagnostic (names and numbers embedded).
    std::string message;

    // Physical CFB sector id involved, or kNoSector when the finding is not
    // tied to a physical sector (e.g. a tree pointer carries its value in
    // `value`).
    uint32_t sector = kNoSector;

    // Directory entry index (128-byte slot index), -1 when not applicable.
    int32_t entryIndex = -1;

    // Full stream/storage path, e.g. "/Reports/Q1.xls". For hidden entries the
    // path is the name with reachable=false on CfbEntryInfo.
    std::string path;

    // Name/label of the conflicting second owner for overlap findings.
    std::string relatedPath;

    // Auxiliary numeric value (bad pointer, declared size, root boundary...).
    uint64_t value = 0;
};

// Decoded header geometry.
struct CfbHeaderInfo {
    bool signatureOk = false;
    bool byteOrderOk = false;
    uint16_t minorVersion = 0;
    uint16_t majorVersion = 0;
    uint16_t byteOrder = 0;
    uint16_t sectorShift = 0;
    uint32_t sectorSize = 0;          // 1 << SectorShift (512 or 4096)
    uint16_t miniSectorShift = 0;
    uint32_t miniSectorSize = 0;      // 64
    uint32_t numDirectorySectors = 0;
    uint32_t numFatSectors = 0;
    uint32_t firstDirectorySector = kNoSector;
    uint32_t transactionSignature = 0;
    uint32_t miniStreamCutoffSize = 0;
    uint32_t firstMiniFatSector = kNoSector;
    uint32_t numMiniFatSectors = 0;
    uint32_t firstDifatSector = kNoSector;
    uint32_t numDifatSectors = 0;
    size_t bufferSize = 0;
    uint64_t addressableSectorCount = 0;
};

// One directory entry (a 128-byte slot that looked like a used entry).
struct CfbEntryInfo {
    int index = -1;                   // directory slot / entry id
    uint8_t objectType = 0;           // 1=Storage 2=Stream 5=Root Storage
    uint8_t colorFlag = 0;
    std::string name;                 // UTF-8 decoded name
    std::string path;                 // "/Root/Name" (best effort for orphans)

    uint32_t leftSiblingId = kNoSector;
    uint32_t rightSiblingId = kNoSector;
    uint32_t childId = kNoSector;

    uint32_t startSector = kNoSector; // main sector or mini sector id
    uint64_t size = 0;                 // full 64-bit StreamSize

    bool nameValid = true;
    bool reachable = false;            // reachable from Root Storage tree
    bool isRoot = false;
    bool dataComplete = false;        // extracted data matches declared size

    // Extracted stream bytes (empty for storages and for unreadable chains).
    std::vector<uint8_t> data;
};

// Full inspection result.
struct CfbReport {
    // False when the input was too short / header unusable for deep parsing.
    bool headerParsed = false;

    CfbHeaderInfo header;
    std::vector<CfbFinding> findings;
    std::vector<CfbEntryInfo> entries;

    // True when no Error-severity defect was found. Warnings/Info do not fail
    // the structural verdict.
    bool clean() const;
    bool hasErrors() const;
    size_t errorCount() const;
    size_t countDefect(CfbDefect defect) const;
    bool hasDefect(CfbDefect defect) const;

    std::vector<const CfbFinding*> findingsOf(CfbDefect defect) const;
    const CfbEntryInfo* entryAt(int index) const;
    const CfbEntryInfo* entryByPath(const std::string& path) const;

    // Human-readable multi-line report (used by the CLI and tests).
    std::string formatText() const;
};

// Stateless, re-entrant inspector. All methods are thread-safe (no shared
// mutable state) apart from the returned report.
class CfbInspector {
public:
    // Inspect an in-memory buffer. `data` may be null when size==0.
    static CfbReport inspect(const uint8_t* data, size_t size);
    static CfbReport inspect(const std::vector<uint8_t>& bytes);

    // Convenience wrapper that reads a file in binary mode.
    static CfbReport inspectFile(const std::string& path);

    // Stable code / symbolic name for a defect.
    static const char* defectCode(CfbDefect defect);
    static const char* defectName(CfbDefect defect);
    static const char* severityName(CfbSeverity severity);
};

} // namespace cfb

// Global-scope aliases so callers that use the bare names from the task
// specification (`CfbInspector`, `CfbFinding`, `CfbReport`, ...) work without
// a namespace qualifier, while `cfb::CfbInspector` remains fully supported.
using CfbDefect = cfb::CfbDefect;
using CfbSeverity = cfb::CfbSeverity;
using CfbFinding = cfb::CfbFinding;
using CfbHeaderInfo = cfb::CfbHeaderInfo;
using CfbEntryInfo = cfb::CfbEntryInfo;
using CfbReport = cfb::CfbReport;
using CfbInspector = cfb::CfbInspector;

#endif // CFB_INSPECTOR_CFB_INSPECTOR_H
