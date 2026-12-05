// lmdb_audit - static pre-mapping memory-safety auditor for external LMDB data.mdb images.
//
// This header describes the on-disk model understood by the auditor.  The primary
// profile ("lmdb09") mirrors the stable LMDB 0.9 internal structures as written by
// 64-bit little-endian builds (the deployment shape used by essentially every
// data.mdb in the wild):
//
//   MDB_page (16 byte header, PAGEHDRSZ == offsetof(MDB_page, mp_ptrs)):
//     0  u64  mp_pgno / mp_p.p_pgno   (pgno_t == MDB_ID == size_t)
//     8  u16  mp_pad / mp_tf
//    10  u16  mp_flags                 (P_BRANCH/P_LEAF/P_OVERFLOW/P_SUBP/...)
//    12  u16  mp_lower / pb_lower     (end of the u16 slot array)
//    14  u16  mp_upper / pb_upper     (start of packed node area)
//    16  u16  mp_ptrs[]                (slot values are in-page node offsets)
//
//   MDB_node (8 byte header, NODESIZE == offsetof(MDB_node, mn_data)):
//     0  u16  mn_lo    (leaf: low 16 bits of data size; branch: child pgno low)
//     2  u16  mn_hi    (leaf: high 16 bits of data size; branch: child pgno mid)
//     4  u16  mn_flags (leaf: F_BIGDATA/F_SUBDATA/...; branch: child pgno top word)
//     6  u16  mn_ksize (key length)
//     8  bytes mn_data: key[mn_ksize] followed by value/data
//
//   MDB_meta (one record at the start of meta pages 0 and 1):
//     0  u32 mm_magic = 0xBEEFC0DE
//     4  u32 mm_version
//     8  u64 mm_address (runtime fixed-map address, not trusted)
//    16  u64 mm_mapsize
//    24  MDB_db mm_dbs[2] (stride 32): [0] = FREE_DBI, [1] = MAIN_DBI
//          db+ 0 u32 md_pad    (FREE_DBI copy carries mm_psize, the page size)
//          db+ 4 u32 md_flags
//          db+ 8 u64 md_depth
//          db+16 u32 md_root
//          db+24 u64 md_entries
//    88  u64 mm_last_pg
//    96  u64 mm_txnid
//
// A second, flat "flat64" meta dialect (explicit 64-bit mm_psize) is accepted so
// that synthetic / reference-style images using a flat MDB_meta layout are audited
// with the same checks.
//
// All multi-byte integers are decoded as little-endian.  The auditor never relies
// on the host C ABI of the structures above.

#ifndef LMDB_AUDIT_LMDB_FORMAT_H
#define LMDB_AUDIT_LMDB_FORMAT_H

#include <cstddef>
#include <cstdint>

namespace lmdb_audit {
namespace fmt {

constexpr uint32_t kMdbMagic = 0xBEEFC0DEu;
constexpr uint32_t kMdbDataVersion = 3u;

constexpr uint32_t kFreeDbi = 0;
constexpr uint32_t kMainDbi = 1;
constexpr uint32_t kCoreDbs = 2;

// MDB_page.mp_flags values (LMDB mdb.c).
constexpr uint16_t kPageBranch = 0x0001u;
constexpr uint16_t kPageLeaf = 0x0002u;
constexpr uint16_t kPageOverflow = 0x0004u;
constexpr uint16_t kPageMeta = 0x0008u;
constexpr uint16_t kPageDirty = 0x0010u;
constexpr uint16_t kPageLeaf2 = 0x0020u;
constexpr uint16_t kPageSubp = 0x0040u;

// MDB_node.mn_flags values (LMDB mdb.c).
constexpr uint16_t kNodeBigData = 0x0001u;
constexpr uint16_t kNodeSubData = 0x0002u;
constexpr uint16_t kNodeDupData = 0x0004u;

// Canonical MDB_page offsets.
constexpr size_t kPagePgnoOff = 0;
constexpr size_t kPagePadOff = 8;
constexpr size_t kPageFlagsOff = 10;
constexpr size_t kPageLowerOff = 12;
constexpr size_t kPageUpperOff = 14;
constexpr size_t kPagePtrsOff = 16;
constexpr size_t kPageHeaderSize = 16;

// For P_OVERFLOW pages the mp_pb union word at offset 12 is the overflow
// chain/run word used by the auditor's overflow graph walker.
constexpr size_t kOverflowLinkOff = 12;
constexpr size_t kOverflowRefWidth = 4;  // F_BIGDATA inline overflow pgno (u32)

// Canonical MDB_node offsets.
constexpr size_t kNodeLoOff = 0;
constexpr size_t kNodeHiOff = 2;
constexpr size_t kNodeFlagsOff = 4;
constexpr size_t kNodeKsizeOff = 6;
constexpr size_t kNodeDataOff = 8;
constexpr size_t kNodeHeaderSize = 8;

// Canonical MDB_db record (on-disk, LP64 profile).
constexpr size_t kDbSize = 32;
constexpr size_t kDbPadOff = 0;
constexpr size_t kDbFlagsOff = 4;
constexpr size_t kDbDepthOff = 8;
constexpr size_t kDbRootOff = 16;
constexpr size_t kDbEntriesOff = 24;

// Canonical MDB_meta ("lmdb09") offsets.
constexpr size_t kMetaMagicOff = 0;
constexpr size_t kMetaVersionOff = 4;
constexpr size_t kMetaAddressOff = 8;
constexpr size_t kMetaMapsizeOff = 16;
constexpr size_t kMetaDbsOff = 24;
constexpr size_t kMetaFreeDbOff = kMetaDbsOff + kFreeDbi * kDbSize;  // 24
constexpr size_t kMetaMainDbOff = kMetaDbsOff + kMainDbi * kDbSize;  // 56
constexpr size_t kMetaPsizeOff = kMetaFreeDbOff + kDbPadOff;        // 24 (u32)
constexpr size_t kMetaFreeFlagsOff = kMetaFreeDbOff + kDbFlagsOff;   // 28
constexpr size_t kMetaFreeDepthOff = kMetaFreeDbOff + kDbDepthOff;   // 32 (u64)
constexpr size_t kMetaFreeRootOff = kMetaFreeDbOff + kDbRootOff;     // 40 (u32)
constexpr size_t kMetaFreeEntriesOff = kMetaFreeDbOff + kDbEntriesOff; // 48
constexpr size_t kMetaMainFlagsOff = kMetaMainDbOff + kDbFlagsOff;   // 60
constexpr size_t kMetaMainDepthOff = kMetaMainDbOff + kDbDepthOff;   // 64 (u64)
constexpr size_t kMetaMainRootOff = kMetaMainDbOff + kDbRootOff;     // 72 (u32)
constexpr size_t kMetaMainEntriesOff = kMetaMainDbOff + kDbEntriesOff; // 80
constexpr size_t kMetaLastPgOff = 88;  // u64
constexpr size_t kMetaTxnidOff = 96;   // u64
constexpr size_t kMetaMinSize = 104;

// Flat "flat64" meta dialect offsets (explicit 64-bit page size).
constexpr size_t kFlatMagicOff = 0;
constexpr size_t kFlatVersionOff = 4;
constexpr size_t kFlatTxnidOff = 8;    // u64
constexpr size_t kFlatPsizeOff = 16;   // u64 power of two
constexpr size_t kFlatLastPgOff = 24;   // u64
constexpr size_t kFlatFreeRootOff = 32; // u32
constexpr size_t kFlatMainRootOff = 36; // u32
constexpr size_t kFlatFreeDepthOff = 40; // u64
constexpr size_t kFlatMainDepthOff = 48; // u64
constexpr size_t kFlatMinSize = 56;

// Auditing limits (can be overridden through AuditOptions for depth/budget).
constexpr uint64_t kMinPageSize = 256;
constexpr uint64_t kCanonicalMaxPageSize = 65536;  // indx_t is u16 in LMDB 0.9
constexpr uint32_t kDefaultMaxTreeDepth = 64;
constexpr uint64_t kDefaultMaxPagesVisited = 2'000'000;
constexpr uint64_t kDefaultMaxFileBytes = 256ull * 1024ull * 1024ull;

inline uint16_t load_le_u16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t load_le_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t load_le_u64(const uint8_t* p) {
    return static_cast<uint64_t>(load_le_u32(p)) |
           (static_cast<uint64_t>(load_le_u32(p + 4)) << 32);
}

inline void store_le_u16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

inline void store_le_u32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

inline void store_le_u64(uint8_t* p, uint64_t v) {
    store_le_u32(p, static_cast<uint32_t>(v & 0xffffffffull));
    store_le_u32(p + 4, static_cast<uint32_t>((v >> 32) & 0xffffffffull));
}

inline bool is_power_of_two(uint64_t v) {
    return v != 0 && (v & (v - 1)) == 0;
}

// Checked unsigned multiplication.  Returns false when the mathematical product
// does not fit in uint64_t (the exact 64-bit wrap the auditor must report).
inline bool checked_mul_u64(uint64_t a, uint64_t b, uint64_t& out) {
    if (b != 0 && a > UINT64_MAX / b) {
        out = a * b;  // wrapped low 64 bits, retained for diagnostics
        return false;
    }
    out = a * b;
    return true;
}

inline bool checked_add_u64(uint64_t a, uint64_t b, uint64_t& out) {
    if (a > UINT64_MAX - b) {
        out = a + b;
        return false;
    }
    out = a + b;
    return true;
}

}  // namespace fmt
}  // namespace lmdb_audit

#endif  // LMDB_AUDIT_LMDB_FORMAT_H
