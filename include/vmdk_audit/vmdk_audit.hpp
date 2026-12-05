// SPDX-License-Identifier: MIT
//
// vmdk_audit - embeddable static security auditor for VMware HostedSparseExtent
// (VMDK "KDMV" sparse images). C++17, standard library only.
//
// The library performs parse-time static analysis of an untrusted VMDK sparse
// extent BEFORE it is mounted by a compute node. It never allocates grain
// buffers or decompresses data; every table walk is bounded by the readable
// image, and all sector->byte arithmetic is overflow checked.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vmdk_audit {

// Canonical constants of the 512-byte little-endian SparseExtentHeader.
constexpr uint32_t kMagicKdmv = 0x564D444Bu; // on-disk bytes: 4B 44 4D 56 ("KDMV")
constexpr uint32_t kSectorSize = 512u;
constexpr uint32_t kHeaderSize = 512u;
constexpr uint32_t kBaseParentCid = 0xFFFFFFFFu; // parentCID marker of a base disk

// Field offsets inside SparseExtentHeader (see VMware Virtual Disk Format).
// The hosted sparse layout uses 64-bit sector offsets for RGD/GD/overHead.
namespace layout {
constexpr size_t kOffMagic = 0;        // u32
constexpr size_t kOffVersion = 4;      // u32
constexpr size_t kOffFlags = 8;        // u32
constexpr size_t kOffCapacity = 12;    // u64, sectors
constexpr size_t kOffGrainSize = 20;   // u64, sectors (>= 8, power of two)
constexpr size_t kOffDescriptorOffset = 28; // u64, sectors
constexpr size_t kOffDescriptorSize = 36;   // u64, sectors
constexpr size_t kOffNumGTEsPerGT = 44;     // u32 (typically 512)
constexpr size_t kOffRgdOffset = 48;   // u64, sectors (redundant GD)
constexpr size_t kOffGdOffset = 56;    // u64, sectors (primary GD)
constexpr size_t kOffOverHead = 64;    // u64, sectors of metadata
constexpr size_t kOffUncleanShutdown = 72; // u8
constexpr size_t kOffSingleLineEnd = 73;    // u8 (0x0A)
constexpr size_t kOffNonEmpty = 74;         // u8
constexpr size_t kOffDoubleEndChar1 = 75;   // u8
constexpr size_t kOffDoubleEndChar2 = 76;   // u8
constexpr size_t kOffCompressAlgorithm = 77; // u16 (0 = none, 1 = zlib)
} // namespace layout

// ---------------------------------------------------------------------------
// Read-only random-access image abstraction.
// ---------------------------------------------------------------------------
class IImageReader {
public:
    virtual ~IImageReader() = default;
    virtual uint64_t size() const = 0;
    // Read exactly `length` bytes at `offset`. Must return false when the
    // range is outside the image or the underlying callback fails.
    virtual bool readAt(uint64_t offset, void* destination, std::size_t length) = 0;
};

// Non-owning view over a contiguous raw image buffer. The caller must keep
// the buffer alive for the lifetime of the reader/audit call.
class BufferReader final : public IImageReader {
public:
    BufferReader(const uint8_t* data, std::size_t size);
    uint64_t size() const override;
    bool readAt(uint64_t offset, void* destination, std::size_t length) override;

private:
    const uint8_t* data_;
    std::size_t size_;
};

using ReadCallback =
    std::function<bool(uint64_t offset, void* destination, std::size_t length)>;

// Adapter for a read-only random-access callback (e.g. a file descriptor or
// an object store range reader).
class CallbackReader final : public IImageReader {
public:
    CallbackReader(uint64_t image_size, ReadCallback callback);
    uint64_t size() const override;
    bool readAt(uint64_t offset, void* destination, std::size_t length) override;

private:
    uint64_t size_;
    ReadCallback callback_;
};

// ---------------------------------------------------------------------------
// Structured report model.
// ---------------------------------------------------------------------------
enum class Severity : uint8_t {
    Info = 0,
    Warning = 1,
    Critical = 2,
};

enum class Verdict : uint8_t {
    Admit = 0,  // no findings: image may be admitted for mounting
    Review = 1, // only warnings: requires operator review
    Reject = 2, // critical vulnerability / malformed structure: block
};

// Stable machine-readable finding codes. Names are part of the embedding
// API and must not be renumbered/reused.
enum class Code : uint32_t {
    None = 0,
    ImageTooSmall,
    BadMagic,
    HeaderTruncated,
    UnsupportedVersion,
    GrainSizeInvalid,
    GrainSizeMulOverflow,
    CapacityMulOverflow,
    OffsetMulOverflow,
    GeometryOverflow,
    GteCountInvalid,
    DescriptorOutOfRange,
    GdOutOfRange,
    RgdOutOfRange,
    RegionOutOfBounds,
    DirectoryTruncated,
    GtTruncated,
    GrainOutOfBounds,
    MetadataRegionOverlap,
    GrainOverlapsMetadata,
    GrainRegionOverlap,
    GdEntryAlias,
    AliasedGrain,
    GdRgdMismatch,
    ChainSelfReference,
    ChainCycle,
    ChainTooDeep,
    ChainPathTraversal,
    ChainCidMismatch,
    ChainParentMissing,
    UnknownCompression,
    ScanBudgetExceeded,
    ReadError,
    InternalError,
};

struct Issue {
    Code code = Code::None;
    Severity severity = Severity::Critical;
    // Hierarchical stable type id, e.g. "VMDK/ARITH/OFFSET_MUL64_OVERFLOW".
    std::string type;
    // Human-readable description (Chinese, for gateway operators).
    std::string message;
    // Provenance of `offset`: "image" for offsets inside the audited buffer,
    // or "chain-table:<hint>" for offsets inside a table entry descriptor.
    std::string source = "image";
    // Primary evidence byte offset within `source` (header field, table entry
    // or descriptor token). 0 when not applicable.
    uint64_t offset = 0;
    // Related 32/64-bit sector value carried by the malformed structure.
    uint64_t sector = 0;
    // Additional key=value context.
    std::string detail;
};

struct HeaderInfo {
    bool magicOk = false;
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t flags = 0;
    uint64_t capacity = 0;          // sectors
    uint64_t grainSize = 0;        // sectors
    uint64_t descriptorOffset = 0;// sectors
    uint64_t descriptorSize = 0;   // sectors
    uint32_t numGTEsPerGT = 0;
    uint64_t rgdOffset = 0;        // sectors
    uint64_t gdOffset = 0;         // sectors
    uint64_t overHead = 0;         // sectors
    uint16_t compressAlgorithm = 0;
    uint8_t singleLineEndChar = 0;
    // Derived geometry.
    uint64_t gdEntryCount = 0;     // GD slots required by capacity/geometry
    uint64_t gtSectorCount = 0;    // sectors occupied by one GT table
    uint64_t gdSectorCount = 0;    // sectors occupied by the GD table
};

struct RegionInfo {
    std::string name;
    uint64_t sectorStart = 0;
    uint64_t sectorCount = 0;
    uint64_t byteStart = 0;
    uint64_t byteLength = 0;
};

struct ChainInfo {
    bool hasParentHint = false;
    uint32_t rootCid = 0;
    uint32_t rootParentCid = kBaseParentCid;
    uint32_t validatedDepth = 0;   // parent hops successfully resolved
    std::vector<std::string> walkedHints;
};

// One entry of the optional parent-chain image table. The table maps the
// `parentFileNameHint` values found in snapshot descriptors to the metadata
// of the referenced parent images. `descriptor` may optionally carry the raw
// descriptor text of that parent (used for offset-precise chain findings).
struct ChainEntry {
    std::string hint;                          // referenced file name / hint key
    uint32_t cid = 0;
    uint32_t parentCid = kBaseParentCid;       // 0xFFFFFFFF marks the base disk
    std::string parentHint;                    // next parentFileNameHint
    std::vector<uint8_t> descriptor;           // optional raw descriptor text
};

struct ParentChainTable {
    std::vector<ChainEntry> entries;
    // Exact hint match first, then basename match (path separators '/' and
    // '\\'). Path traversal is detected on the raw hint before normalization.
    const ChainEntry* findByHint(const std::string& hint) const;
};

struct AuditOptions {
    // Maximum allowed parent hops; chains deeper than this are rejected.
    uint32_t maxChainDepth = 32;
    // Safety budget for table walks: at most this many GD slots and at most
    // this many GT entries are inspected per audit. Keeps the auditor itself
    // bounded against pathologically forged geometry. 0 means unlimited
    // (walks are still bounded by the readable image).
    uint64_t maxScanEntries = 200000;
    // Compare primary GD against redundant RGD entry by entry.
    bool compareRedundantGd = true;
    // Optional non-owning parent chain table (must outlive the audit call).
    const ParentChainTable* chainTable = nullptr;
};

struct AuditReport {
    Verdict verdict = Verdict::Reject;
    bool admitted = false;
    uint64_t imageSize = 0;
    HeaderInfo header;
    ChainInfo chain;
    std::vector<Issue> issues;
    std::vector<RegionInfo> regions;
    uint64_t gtEntriesScanned = 0;
    uint64_t grainAllocations = 0;
    uint64_t aliasCount = 0;
    uint64_t criticalCount = 0;
    uint64_t warningCount = 0;
    std::string summary;

    bool hasCode(Code code) const;
    const Issue* findIssue(Code code) const;
    std::string toJson() const;
    std::string toText() const;
};

// ---------------------------------------------------------------------------
// Descriptor text helpers (the embedded descriptor is line-oriented text).
// ---------------------------------------------------------------------------
struct DescriptorField {
    std::string key;
    std::string value;
    // Byte offset of the unquoted value start relative to the descriptor
    // buffer (points at the first content character, after an opening quote).
    std::size_t valueOffset = 0;
};

struct ParsedDescriptor {
    std::vector<DescriptorField> fields;
    const DescriptorField* find(const std::string& key) const; // case-insensitive
};

ParsedDescriptor parseDescriptor(const uint8_t* data, std::size_t length);
ParsedDescriptor parseDescriptor(const std::vector<uint8_t>& bytes);

// ---------------------------------------------------------------------------
// Main entry points.
// ---------------------------------------------------------------------------
AuditReport auditBuffer(const uint8_t* data, std::size_t size,
                        const AuditOptions& options = {});
AuditReport auditBuffer(const std::vector<uint8_t>& image,
                        const AuditOptions& options = {});
AuditReport auditReader(std::shared_ptr<IImageReader> reader,
                        const AuditOptions& options = {});
AuditReport auditCallback(uint64_t image_size, ReadCallback callback,
                          const AuditOptions& options = {});

// Stable name / hierarchy / verdict helpers.
const char* codeName(Code code);
const char* codeType(Code code);
const char* severityName(Severity severity);
const char* verdictName(Verdict verdict);

} // namespace vmdk_audit
