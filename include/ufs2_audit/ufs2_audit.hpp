// SPDX-License-Identifier: MIT
//
// ufs2_audit - zero-dependency C++17 structural integrity and pointer-boundary
// auditor for raw UFS2 (Berkeley FFS2) disk slices.
//
// The library parses a raw UFS2 image slice (partition base == byte 0) and
// audits:
//   * primary superblock discovery at the canonical 64 KiB (SBLOCK_UFS2) and
//     256 KiB (SBLOCK_PIGGY) offsets, endianness detection from the magic,
//     geometry constraints and the fs_ckhash CRC-32C;
//   * every cylinder-group header (CG_MAGIC, contiguous cg_cgx, bitmap
//     offsets/ranges inside the group header block, no overlap);
//   * every 256-byte ufs2_dinode (12 direct + single/double/triple indirect);
//   * every 64-bit signed block/fragment pointer against the total fragment
//     count, block alignment, system-reserved regions and cycle formation;
//   * a global referenced-block table that detects cross-inode sharing and
//     "ghost" blocks whose fragment bitmap marks them free.
//
// Only the C++17 standard library is used.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ufs2audit {

// Severity of a single audit observation. Admission policy rejects an image
// when any Error or Critical finding is present.
enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable machine-readable finding codes. The names are part of the public
// contract for embedders and the CLI.
enum class FindingCode : std::uint16_t {
    None = 0,

    // Image / superblock level
    ImageReadFailed = 1,
    ImageTooShort = 2,
    SuperblockNotFound = 3,
    SuperblockMagicInvalid = 4,
    GeometryInvalid = 5,
    SuperblockCrcMismatch = 6,
    SuperblockByteOrderUnsupported = 7,

    // Cylinder group level
    CylinderGroupMagicInvalid = 20,
    CylinderGroupIndexGap = 21,
    CylinderGroupOutOfRange = 22,
    CylinderGroupRangeOverlap = 23,
    BitmapRangeInvalid = 24,
    InodeTableOutOfBounds = 25,
    ScanLimitReached = 26,

    // Pointer / indirect-tree level
    PointerNegative = 40,
    PointerOutOfRange = 41,
    BlockNotAligned = 42,
    BlockInReservedArea = 43,
    IndirectCycle = 44,
    IndirectBlockUnreadable = 45,

    // Global allocation consistency
    CrossInodeBlockConflict = 60,
    GhostBlockFreeBitmap = 61,
};

struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Info;
    std::string message;

    // Best-effort location context (0 / UINT32_MAX means "not applicable").
    std::uint64_t block = 0;   // fragment/block number involved
    std::uint32_t inode = 0;   // global inode number involved
    std::uint32_t cg = UINT32_MAX;
    std::uint64_t byte_offset = 0;
};

// Decoded superblock geometry and checksum state.
struct SuperblockInfo {
    bool found = false;

    std::uint64_t sb_byte_offset = 0;  // 65536 or 262144
    std::uint32_t magic_offset = 1372;
    int byte_order = 0;                // +1 = little-endian, -1 = big-endian
    std::uint32_t magic = 0;

    std::uint32_t fs_sblkno = 0;       // fragment offset of superblock
    std::uint32_t fs_cblkno = 0;       // fragment offset of first CG header
    std::uint32_t fs_iblkno = 0;       // CG-relative fragment offset of inode table
    std::uint32_t fs_dblkno = 0;       // CG-relative fragment offset of data area

    std::uint32_t fs_fsize = 0;        // fragment size (bytes, power of two)
    std::uint32_t fs_bsize = 0;        // block size (bytes, power of two)
    std::uint32_t frags_per_block = 0; // fs_bsize / fs_fsize, in [1, 8]

    std::uint32_t fs_ncg = 0;          // number of cylinder groups
    std::uint32_t fs_ipg = 0;          // inodes per cylinder group
    std::uint32_t fs_fpg = 0;          // fragments per cylinder group
    std::uint64_t fs_size = 0;         // total fragments (fs_size field)

    std::uint32_t fs_ckhash_stored = 0;
    std::uint32_t fs_ckhash_computed = 0;
    bool crc_checked = false;
    bool crc_ok = false;
};

struct AuditOptions {
    // Hard cap on the number of inodes scanned (defensive against crafted
    // fs_ncg/fs_ipg). 0 means the built-in default is used.
    std::uint64_t max_inodes = 0;

    // Hard cap on the number of 64-bit pointer slots walked while expanding
    // indirect trees. 0 means the built-in default is used.
    std::size_t max_pointer_slots = 0;

    // Maximum number of findings retained per report (the audit always keeps
    // counting internally; excess observations are collapsed).
    std::size_t max_findings = 4096;
};

struct AuditReport {
    bool admitted = true;          // true iff no Error/Critical finding
    bool structurally_valid = false; // superblock + CG geometry usable

    SuperblockInfo sb;
    std::vector<Finding> findings;

    std::uint64_t active_inodes_scanned = 0;
    std::uint64_t inodes_total = 0;
    std::uint64_t pointer_slots_walked = 0;
    std::uint64_t referenced_blocks = 0; // distinct physical blocks in table

    std::size_t countBySeverity(Severity s) const;
    bool hasCode(FindingCode code) const;

    // Human-readable multi-line report (used by the CLI and tests).
    std::string text() const;
};

// Audit a raw image held in memory. `data` must remain valid for the call.
AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options = {});
AuditReport auditBytes(const std::vector<std::uint8_t>& image,
                      const AuditOptions& options = {});

// Read an image file and audit it. Returns a report with an
// ImageReadFailed/Critical finding when the file cannot be opened/read.
AuditReport auditFile(const std::string& path,
                      const AuditOptions& options = {});

// Admission verdict for a gateway: the slice is safe to hand to the kernel
// read-only mount path only when the audit raised no Error/Critical.
bool isAdmitted(const AuditReport& report);

const char* findingCodeName(FindingCode code);
const char* severityName(Severity severity);

// Standard CRC-32C (Castagnoli, polynomial 0x1EDC6F41, reflected 0x82F63B78,
// init/xorout 0xFFFFFFFF). The UFS2 fs_ckhash uses this algorithm with the
// checksum field zeroed before calculation. Known vector:
//   crc32c("123456789") == 0xE3069283.
std::uint32_t crc32cCastagnoli(const std::uint8_t* data, std::size_t length);
std::uint32_t crc32cCastagnoli(const std::vector<std::uint8_t>& data);

} // namespace ufs2audit
