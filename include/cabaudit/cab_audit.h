#ifndef CABAUDIT_CAB_AUDIT_H
#define CABAUDIT_CAB_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cabaudit {

// Result codes for a cabinet audit. Every value except Ok describes the first
// security invariant that failed while scanning the raw little-endian image.
enum class CabStatus {
    Ok = 0,
    Truncated,                      // buffer ends before a declared structure
    BadSignature,                   // missing "MSCF" magic at offset 0
    ReservedFieldNonZero,           // reserved1/reserved2/reserved3 != 0
    SizeMismatch,                   // cbCabinet != actual buffer length (polyglot)
    UnsupportedVersion,             // versionMinor != 3 or versionMajor != 1
    EmptyStructure,                 // cFolders == 0 or cFiles == 0
    BadFlags,                       // unknown flag bits set
    MultiVolumeCabinet,             // PREV_CABINET / NEXT_CABINET present
    BadReserveField,                // illegal reserve / header extension size
    FolderTableOutOfBounds,         // CFFOLDER table runs past cbCabinet
    InvalidFolder,                  // folder declares zero data blocks
    FileTableOutOfBounds,           // CFFILE table/name runs past cbCabinet
    MetadataOverlap,                // CFFILE table overlaps CFFOLDER table
    BadCompressionType,             // typeCompress is not None/MSZIP/Quantum/LZX
    DataBlockOutOfBounds,           // CFDATA header/body runs past cbCabinet
    DataBlockTooLarge,              // cbData > 38912 or cbUncomp > 32768
    ChecksumMismatch,               // recomputed CSUM32 != stored csum
    DataRegionOverlap,              // CFDATA intervals overlap or cover metadata
    BombCompressionRatio,           // uncompressed/compressed ratio too high
    BombCompressedSize,             // aggregate compressed payload too large
    BombUncompressedSize,           // aggregate uncompressed payload too large
    FileFolderIndexOutOfRange,      // CFFILE.iFolder >= cFolders
    FileOffsetOverflow,             // uoffFolderStart + cbFile wraps uint32
    FileRangeOutOfBounds,           // logical file range exceeds folder output
    FileRangeOverlap,               // two CFFILE ranges share logical bytes
    IllegalPath,                    // traversal / absolute / ADS / control char
    DuplicateFileName               // case-insensitive name collision
};

const char* statusName(CabStatus status);

// Tunable safety limits. Defaults reject multi-volume cabinets and anything
// that looks like a decompression bomb while accepting normal patch/driver
// packages. All thresholds are metadata based; the archive is never extracted.
struct CabAuditConfig {
    uint64_t maxUncompressedBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    uint64_t maxCompressedBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    double maxCompressionRatio = 100.0;
    bool rejectMultiVolume = true;
};

struct CabFolderInfo {
    uint32_t coffCabStart = 0;          // physical offset of first CFDATA
    uint16_t dataBlockCount = 0;        // declared cCFData
    uint16_t typeCompress = 0;          // base algorithm: 0/1/2/3
    uint16_t typeCompressRaw = 0;       // full tcomp word (level/window bits)
    uint64_t totalCompressedBytes = 0;  // sum of CFDATA.cbData
    uint64_t totalUncompressedBytes = 0;// sum of CFDATA.cbUncomp
    double compressionRatio = 1.0;
};

struct CabFileInfo {
    uint32_t cbFile = 0;
    uint32_t uoffFolderStart = 0;
    uint16_t iFolder = 0;
    uint16_t attribs = 0;
    std::string name;                   // raw NUL-terminated szName
};

struct CabReport {
    CabStatus status = CabStatus::Ok;
    std::string detail;                 // human-readable failure context
    size_t errorOffset = 0;             // physical offset related to the failure
    size_t headerSize = 0;              // bytes consumed by CFHEADER (+extensions)
    size_t metadataSize = 0;            // end of the CFFILE table
    uint16_t folderCount = 0;
    uint16_t fileCount = 0;
    bool multiVolume = false;
    uint64_t totalCompressedBytes = 0;
    uint64_t totalUncompressedBytes = 0;
    double compressionRatio = 1.0;
    std::vector<CabFolderInfo> folders;
    std::vector<CabFileInfo> files;

    explicit operator bool() const { return status == CabStatus::Ok; }
};

// Microsoft cabinet CSUM32: little-endian 32-bit XOR over complete words with
// big-endian treatment of the 1..3 byte tail. Exposed for direct unit testing.
uint32_t csum32(uint32_t seed, const uint8_t* data, size_t length);

// Checksum of a CFDATA block: the 4-byte (cbData, cbUncomp) prefix followed by
// the cbData-byte compressed body. A stored csum of 0 means "not supplied".
uint32_t cfdataChecksum(uint16_t cbData, uint16_t cbUncomp,
                        const uint8_t* body);

// Audit a complete cabinet image. The pointer must remain valid for the call.
CabReport auditBuffer(const uint8_t* data, size_t size,
                      const CabAuditConfig& config = CabAuditConfig{});

CabReport auditBuffer(const std::vector<uint8_t>& data,
                      const CabAuditConfig& config = CabAuditConfig{});

}  // namespace cabaudit

#endif  // CABAUDIT_CAB_AUDIT_H
