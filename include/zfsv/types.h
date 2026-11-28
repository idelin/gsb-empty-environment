// Common types, constants and status codes for the ZFS vdev forensic
// verification library (libzfsv).
#ifndef ZFSV_TYPES_H
#define ZFSV_TYPES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zfsv {

// ---------------------------------------------------------------------------
// On-disk layout constants (OpenZFS vdev / uberblock geometry)
// ---------------------------------------------------------------------------

// Size of one vdev label: 256 KB. Four labels per vdev: L0/L1 at the head
// of the device, L2/L3 at the tail.
inline constexpr uint64_t kLabelSize = 0x40000; // 256 KB

// Offset of the uberblock array inside a vdev label, and its size.
inline constexpr uint64_t kUberblockArrayOffset = 0x20000; // 128 KB into label
inline constexpr uint64_t kUberblockArraySize = 0x20000;   // 128 KB

// Size of a single uberblock (UBERBLOCK_SIZE in OpenZFS).
inline constexpr uint64_t kUberblockSize = 1024;

// Start of the allocatable data region (after the two head labels + boot
// blocks): DVA byte offsets are relative to this base.
inline constexpr uint64_t kDataRegionBase = 0x400000; // 4 MB

// Reserved space at the tail of the device (L2 + L3).
inline constexpr uint64_t kTailReserve = 0x80000; // 512 KB

// Magic values.
inline constexpr uint64_t kUberblockMagic = 0x00BAB10CULL;
inline constexpr uint64_t kEckMagic = 0x210DA7AB10C7A11ULL;

// blkptr_t / dva_t geometry.
inline constexpr size_t kBlkptrSize = 128;
inline constexpr size_t kDvaCount = 3;
inline constexpr uint64_t kSectorShift = 9; // SPA_MINBLOCKSHIFT
inline constexpr uint64_t kSectorSize = 1ULL << kSectorShift;

// Gang block header (zio_gbh_phys_t) is one 512-byte sector holding
// 3 blkptr_t followed by padding and a trailing zio_eck_t.
inline constexpr uint64_t kGangHeaderSize = 512;
inline constexpr size_t kGangHeaderBlkptrs = 3;

// zio_eck_t: 8-byte magic + 32-byte checksum, trailing a checksummed region.
inline constexpr size_t kEckSize = 40;

// ZIO checksum algorithm identifiers (enum zio_checksum).
inline constexpr uint8_t kChecksumInherit = 0;
inline constexpr uint8_t kChecksumOn = 1;
inline constexpr uint8_t kChecksumOff = 2;
inline constexpr uint8_t kChecksumLabel = 3;
inline constexpr uint8_t kChecksumGangHeader = 4;
inline constexpr uint8_t kChecksumFletcher2 = 6;
inline constexpr uint8_t kChecksumFletcher4 = 7;
inline constexpr uint8_t kChecksumSha256 = 8;

// ZIO compression identifiers (enum zio_compress) relevant to this library.
inline constexpr uint8_t kCompressInherit = 0;
inline constexpr uint8_t kCompressOn = 1;
inline constexpr uint8_t kCompressOff = 2;

// 256-bit checksum container (zio_cksum_t).
struct Checksum {
    uint64_t word[4];

    bool operator==(const Checksum& other) const {
        return word[0] == other.word[0] && word[1] == other.word[1] &&
               word[2] == other.word[2] && word[3] == other.word[3];
    }
    bool operator!=(const Checksum& other) const { return !(*this == other); }
};

// ---------------------------------------------------------------------------
// Verification status / findings
// ---------------------------------------------------------------------------

enum class Status {
    Ok = 0,
    ImageTooSmall,          // image cannot hold 4 labels + data region
    IoError,                // image reader failed
    NoValidUberblock,       // no uberblock passed magic + checksum validation
    UberblockConflict,      // same txg, different root blkptr across labels
    InvalidRootPointer,     // active uberblock carries an empty/invalid rootbp
    BadVdev,                // DVA references an unexpected vdev id
    DvaOutOfBounds,         // DVA escapes the data region / covers labels
    DvaOverflow,            // DVA arithmetic would wrap 64 bits
    BadChecksum,            // recomputed block checksum != blk_cksum
    UnsafeMetadataChecksum, // metadata block with OFF/unverifiable checksum
    UnsupportedChecksum,    // checksum algorithm this build cannot verify
    UnsupportedCompression, // indirect block uses an unsupported compression
    BadGangHeader,          // gang header tail eck invalid
    CycleDetected,          // (vdev, offset) revisited without dedup flag
    BirthTxgViolation,      // birth_txg monotonicity broken / future txg
    LevelViolation,         // indirect level does not decrease strictly
    TooManyBlocks,          // traversal budget exhausted (DoS guard)
    DepthExceeded,          // recursion budget exhausted (DoS guard)
};

const char* status_string(Status st);

enum class Severity { kInfo, kWarning, kError };

struct Finding {
    Severity severity;
    Status code;
    uint64_t offset; // physical byte offset related to the finding (0 if n/a)
    std::string message;
};

struct VerifyOptions {
    uint32_t expected_vdev = 0;    // only this vdev id is accepted in DVAs
    uint32_t ashift = 9;           // 9 -> 1 KB uberblock slots, 12 -> 4 KB
    uint64_t max_blocks = 1000000; // traversal budget
    uint32_t max_level = 6;        // maximum accepted indirect level
    uint32_t max_depth = 64;       // maximum recursion depth (gang nesting)
    bool require_metadata_checksum = true; // reject OFF/NONE on metadata
};

struct UberblockInfo {
    uint64_t version = 0;
    uint64_t txg = 0;
    uint64_t guid_sum = 0;
    uint64_t timestamp = 0;
    uint64_t software_version = 0;
    std::array<uint8_t, kBlkptrSize> rootbp{};
    uint32_t label_index = 0; // 0..3
    uint32_t slot = 0;        // slot inside the uberblock array
    uint64_t phys_offset = 0; // absolute byte offset in the image
};

struct UberblockScanStats {
    uint32_t slots_examined = 0;
    uint32_t magic_found = 0;       // slots whose magic matched 0x00BAB10C
    uint32_t checksum_rejected = 0; // magic ok but eck/checksum invalid
    uint32_t valid = 0;             // fully validated uberblocks
};

struct VerifyResult {
    Status status = Status::Ok;
    std::string message;           // human readable detail when != Ok
    std::vector<Finding> findings; // warnings collected during the scan
    UberblockScanStats scan;
    UberblockInfo active; // selected uberblock (when found)
    bool has_active = false;
    uint64_t blocks_visited = 0;
};

// ---------------------------------------------------------------------------
// Little/big-endian helpers (on-disk structures are little-endian unless
// the blkptr byteorder bit says otherwise).
// ---------------------------------------------------------------------------

inline uint64_t read_le64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) {
        v = (v << 8) | static_cast<uint64_t>(p[i]);
    }
    return v;
}

inline uint64_t read_be64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<uint64_t>(p[i]);
    }
    return v;
}

inline void write_le64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFFU);
    }
}

inline void write_be64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (8 * (7 - i))) & 0xFFU);
    }
}

} // namespace zfsv

#endif // ZFSV_TYPES_H
