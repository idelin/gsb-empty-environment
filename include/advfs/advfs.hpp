// SPDX-License-Identifier: MIT
//
// advfs.hpp - Tru64 AdvFS raw-byte stream static vulnerability detector.
//
// Pure C++17 standard library. The engine parses the synthetic forensic byte
// contract used by this toolkit:
//
//   * 8 KiB pages, all multi-byte integers little-endian.
//   * A 128-byte volume header on page 0 locates the RBMT, BMT and SBM.
//   * Each RBMT/BMT page carries a 128-byte page header followed by exactly
//     28 fixed-stride Mcell slots (288 bytes each = 32-byte Mcell header plus
//     256 bytes of variable bsMRT record payload).
//   * bsMRT records start with uint32 bCnt (total record length including the
//     8-byte record header) and uint32 bType. Types:
//       BSR_ATTR=1, BSR_XTNTS=2, BSR_XTRA_XTNTS=3, BSR_SHADOW_XTNTS=4.
//   * Each SBM page has a 32-byte header (including a uint32 XOR check word
//     over the 4096-byte bitmap) followed by the bitmap (one bit per physical
//     allocation block; bit=1 means used).
//
// The on-disk contract is intentionally small and fully documented so that
// crafted images (and the bundled unit-test image builder) are unambiguous.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace advfs {

namespace layout {

constexpr std::uint32_t kPageSize = 8192u;
constexpr std::uint32_t kMcellsPerPage = 28u;

// Volume header (page 0), 128 bytes.
constexpr char kVolumeMagic[8] = {'A', 'D', 'V', 'F', 'S', 'G', 'S', '1'};
constexpr std::uint32_t kVolumeVersion = 1u;
constexpr std::uint32_t kVolumeHeaderBytes = 128u;

constexpr std::uint32_t kVolMagicOffset = 0;       // char[8]
constexpr std::uint32_t kVolVersionOffset = 8;     // u32
constexpr std::uint32_t kVolPageSizeOffset = 12;   // u32 == 8192
constexpr std::uint32_t kVolBlockSizeOffset = 16;  // u32, bytes per vdBlk unit
constexpr std::uint32_t kVolVolumeBlocksOffset = 24; // u64, volume boundary
constexpr std::uint32_t kVolRbmtPagesOffset = 32;  // u32
constexpr std::uint32_t kVolBmtPagesOffset = 36;   // u32
constexpr std::uint32_t kVolSbmPagesOffset = 40;   // u32
constexpr std::uint32_t kVolRbmtStartOffset = 44;  // u32 absolute page
constexpr std::uint32_t kVolBmtStartOffset = 48;   // u32 absolute page
constexpr std::uint32_t kVolSbmStartOffset = 52;   // u32 absolute page
constexpr std::uint32_t kVolFlagsOffset = 56;      // u32

// RBMT/BMT page: 128-byte page header + 28 Mcell slots.
constexpr std::uint32_t kTablePageHeaderBytes = 128u;
constexpr std::uint32_t kMcellHeaderBytes = 32u;
constexpr std::uint32_t kMcellPayloadCap = 256u;
constexpr std::uint32_t kMcellStride = kMcellHeaderBytes + kMcellPayloadCap; // 288
static_assert(kTablePageHeaderBytes + kMcellsPerPage * kMcellStride == kPageSize,
              "28 Mcell slots must exactly fill an 8 KiB page after the header");

// Mcell slot header offsets.
constexpr std::uint32_t kMcellNextMcidOffset = 0;   // u32 packed MCId
constexpr std::uint32_t kMcellTagOffset = 4;         // u32; 0 == free slot
constexpr std::uint32_t kMcellFlagsOffset = 8;       // u32
constexpr std::uint32_t kMcellBsmrtBytesOffset = 12; // u32 declared array length
constexpr std::uint32_t kMcellPayloadOffset = kMcellHeaderBytes; // 32

// MCId packing: high 16 bits = table-relative page, low 16 bits = slot.
constexpr std::uint32_t kMcidEnd = 0xFFFFFFFFu;
constexpr std::uint32_t kMcidPageShift = 16u;
constexpr std::uint32_t kMcidSlotMask = 0xFFFFu;

inline constexpr std::uint32_t makeMcid(std::uint32_t page, std::uint32_t slot) {
    return (page << kMcidPageShift) | (slot & kMcidSlotMask);
}
inline constexpr std::uint32_t mcidPage(std::uint32_t mcid) {
    return mcid >> kMcidPageShift;
}
inline constexpr std::uint32_t mcidSlot(std::uint32_t mcid) {
    return mcid & kMcidSlotMask;
}

constexpr std::uint32_t kTagFree = 0x00000000u;
constexpr std::uint32_t kTagMcellUsed = 0x4D434C31u; // 'MCL1'

// bsMRT record types.
constexpr std::uint32_t kBsMrtHeaderSize = 8u;
constexpr std::uint32_t kBsTypeAttr = 1u;
constexpr std::uint32_t kBsTypeXtnts = 2u;
constexpr std::uint32_t kBsTypeXtraXtnts = 3u;
constexpr std::uint32_t kBsTypeShadowXtnts = 4u;

// BSR_ATTR fixed payload (24 bytes -> bCnt == 32).
constexpr std::uint32_t kAttrBfIdOffset = 0;       // u64
constexpr std::uint32_t kAttrFlagsOffset = 8;       // u32
constexpr std::uint32_t kAttrFileTypeOffset = 12;  // u32
constexpr std::uint32_t kAttrSizeOffset = 16;       // u64
constexpr std::uint32_t kAttrPayloadBytes = 24u;
constexpr std::uint32_t kAttrFlagActive = 0x1u;

// BSR_*XTNTS payload: u32 entryCount, u32 flags, ExtentEntry[entryCount].
constexpr std::uint32_t kXtEntryCountOffset = 0; // u32
constexpr std::uint32_t kXtFlagsOffset = 4;     // u32
constexpr std::uint32_t kXtEntriesOffset = 8;     // relative to record payload
constexpr std::uint32_t kXtEntrySize = 24u;
constexpr std::uint32_t kXtLogicalPageOffset = 0; // u64 within entry
constexpr std::uint32_t kXtVdBlkOffset = 8;        // u64 within entry
constexpr std::uint32_t kXtBlockLenOffset = 16;    // u32 within entry
constexpr std::uint32_t kXtEntryFlagsOffset = 20; // u32 within entry

// SBM page layout.
constexpr std::uint32_t kSbmMagic = 0x314D4253u; // 'SBM1' in little-endian
constexpr std::uint32_t kSbmHeaderBytes = 32u;
constexpr std::uint32_t kSbmMagicOffset = 0;
constexpr std::uint32_t kSbmPageIndexOffset = 4;
constexpr std::uint32_t kSbmBitCountOffset = 8;
constexpr std::uint32_t kSbmBitmapBytesOffset = 12;
constexpr std::uint32_t kSbmXorCheckOffset = 16; // u32 XOR of bitmap words
constexpr std::uint32_t kSbmFlagsOffset = 20;
constexpr std::uint32_t kSbmBitmapOffset = kSbmHeaderBytes; // 32
constexpr std::uint32_t kSbmBitmapCapBytes = 4096u;
constexpr std::uint32_t kSbmBitsPerPage = kSbmBitmapCapBytes * 8u; // 32768

} // namespace layout

// ---------------------------------------------------------------------------
// Little-endian codec (also used by the test image builder).
// ---------------------------------------------------------------------------
inline std::uint16_t loadLe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t loadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t loadLe64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

inline void storeLe16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

inline void storeLe32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

inline void storeLe64(std::uint8_t* p, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

// ---------------------------------------------------------------------------
// Structured vulnerability model.
// ---------------------------------------------------------------------------

enum class TableKind : std::uint8_t {
    Volume = 0,
    Rbmt = 1,
    Bmt = 2,
    Sbm = 3,
};

const char* tableKindName(TableKind kind);

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

const char* severityName(Severity severity);

enum class FindingCode {
    Ok = 0,
    ImageTooShort,             // Image smaller than the volume header.
    BadMagic,                  // Volume magic mismatch.
    BadPageSize,               // Header page size is not 8192.
    TablePagesTruncated,       // Declared table pages are absent from the stream.
    McidOutOfRange,            // nextMCId page/slot exceeds table limits.
    McidSelfReference,         // nextMCId points at the Mcell itself.
    McellChainCycle,           // Mcell chain contains a closed loop.
    McellPayloadLenInvalid,    // Declared bsMRT length exceeds the slot payload.
    BsmrtLenZero,              // bsMRT bCnt == 0.
    BsmrtLenUnaligned,         // bsMRT bCnt is not a multiple of 4.
    BsmrtRecordOverrun,        // bsMRT record ends past the Mcell payload.
    BsmrtRecordTruncated,      // Record header/body is truncated or too small.
    BsrLogicalPageNotMonotonic,// Logical page numbers are not strictly increasing.
    ExtentPhysicalWrap,        // vdBlk + block length wraps uint64.
    ExtentOutOfVolume,         // Physical extent exceeds the volume boundary.
    SbmXorMismatch,             // SBM page XOR check word does not match.
    SbmBlockFreeButReferenced, // Active bitfile block is marked free in the SBM.
    BlockAlias,                 // One physical block is referenced by two bitfiles.
    ReadFailed,                // Input file could not be read.
};

// Stable machine-readable code name (used by JSON and the CLI --require-code).
const char* findingCodeName(FindingCode code);

// Parse a code name produced by findingCodeName(); returns false if unknown.
bool findingCodeFromName(const std::string& name, FindingCode& out);

Severity defaultSeverity(FindingCode code);

struct SourceLocation {
    TableKind table = TableKind::Volume;
    std::uint32_t page = 0;       // Table-relative page index.
    int slot = -1;                // Mcell slot 0..27, -1 when not applicable.
    std::uint32_t mcid = 0;       // Packed MCId of the owning Mcell.
    int record_index = -1;       // bsMRT record ordinal inside the Mcell.
    std::uint32_t record_type = 0;
    std::uint64_t block = 0;
    bool has_block = false;
};

struct FindingDetail {
    std::string key;
    bool is_number = false;
    std::uint64_t number = 0;
    std::string text;
};

struct Finding {
    FindingCode code = FindingCode::Ok;
    Severity severity = Severity::Error;
    std::string code_name;
    std::string message;
    SourceLocation location;
    std::vector<FindingDetail> details;

    void addText(const std::string& key, const std::string& value);
    void addNumber(const std::string& key, std::uint64_t value);
    const FindingDetail* findDetail(const std::string& key) const;
    std::string detailText(const std::string& key, const std::string& fallback = "") const;
    std::uint64_t detailNumber(const std::string& key, std::uint64_t fallback = 0) const;
};

struct ExtentInfo {
    std::uint32_t table = 0;      // TableKind ordinal (1=RBMT, 2=BMT).
    std::uint32_t page = 0;
    std::uint32_t slot = 0;
    std::uint32_t mcid = 0;
    std::uint32_t record_index = 0;
    std::uint32_t record_type = 0; // kBsTypeXtnts / Xtra / Shadow.
    std::uint64_t logical_page = 0;
    std::uint64_t vd_blk = 0;
    std::uint64_t block_len = 0;
};

struct BitFileInfo {
    std::uint64_t bf_id = 0;
    bool active = false;
    bool synthetic = false;       // Ownership inferred from an orphan extent map.
    std::string label;
    std::uint32_t primary_mcid = 0;
    std::vector<ExtentInfo> extents;
};

struct SbmPageInfo {
    std::uint32_t page_index = 0;
    std::uint32_t stored_xor = 0;
    std::uint32_t computed_xor = 0;
    bool xor_ok = false;
    std::uint32_t bit_count = 0;
    std::uint32_t bitmap_bytes = 0;
};

struct ScanStats {
    std::uint64_t image_bytes = 0;
    std::uint32_t page_size = layout::kPageSize;
    std::uint32_t block_size = 512;
    std::uint64_t volume_blocks = 0;
    std::uint32_t rbmt_pages = 0;
    std::uint32_t bmt_pages = 0;
    std::uint32_t sbm_pages = 0;
    std::uint32_t mcells_decoded = 0;
    std::uint32_t records_decoded = 0;
    std::uint32_t bit_files = 0;
};

struct ScanOptions {
    bool build_model = true; // Populate bit_files and sbm_pages.
};

struct ScanResult {
    bool ok = false; // False only for a fatal container/read failure.
    std::string error;
    ScanStats stats;
    std::vector<Finding> findings;
    std::vector<BitFileInfo> bit_files;
    std::vector<SbmPageInfo> sbm_pages;

    bool has(FindingCode code) const;
    std::size_t count(FindingCode code) const;
    const Finding* find(FindingCode code) const;

    // Structured output. indent == 0 emits compact JSON.
    std::string toJson(int indent = 2) const;
    std::string toText() const;
};

// Scan a complete container image (128-byte volume header + table pages).
ScanResult scanView(const std::uint8_t* data, std::size_t size,
                    const ScanOptions& options = {});
ScanResult scanBytes(const std::vector<std::uint8_t>& image,
                     const ScanOptions& options = {});
ScanResult scanFile(const std::string& path, const ScanOptions& options = {});

// Scan raw table byte streams directly. Each vector is a concatenation of
// 8 KiB pages for one table; volume_blocks is the physical block boundary.
ScanResult scanTables(const std::vector<std::uint8_t>& rbmt_pages,
                      const std::vector<std::uint8_t>& bmt_pages,
                      const std::vector<std::uint8_t>& sbm_pages,
                      std::uint64_t volume_blocks,
                      std::uint32_t block_size = 512,
                      const ScanOptions& options = {});

} // namespace advfs
