// zstd_audit: pre-decompression, parse-only memory-safety auditor for
// RFC 8878 (Zstandard) frame streams.
//
// The library is pure C++17 with no external dependencies. It never
// decompresses payloads and never allocates decompression buffers; it only
// walks the on-wire structure and validates the entropy-table descriptions
// that a real decoder would consume. Every read is bounds-checked.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zstd_audit {

// Stable, named finding codes. Numeric values are part of the ABI for the
// test suite and for the boundary agent that consumes this library.
enum class Code : std::uint32_t {
    Ok = 0,

    // Stream / frame framing
    InputTruncated = 100,
    BadMagic = 101,
    SkippableLengthOverflow = 102,
    SkippableTruncated = 103,
    FrameHeaderTruncated = 104,
    ReservedBitSet = 105,
    UnusedBitSet = 106,
    DictionaryIdTruncated = 107,
    ContentSizeTruncated = 108,
    WindowDescriptorTruncated = 109,
    WindowSizeTooLarge = 110,
    ContentSizeTooLarge = 111,
    SingleSegmentSizeConflict = 112,
    ChecksumTruncated = 113,

    // Blocks
    BlockHeaderTruncated = 200,
    ReservedBlockType = 201,
    BlockSizeLimitExceeded = 202,
    BlockPayloadTruncated = 203,
    RlePayloadTruncated = 204,

    // Literals section
    LiteralsHeaderTruncated = 300,
    LiteralsSectionTruncated = 301,
    JumpTableTruncated = 302,
    JumpTableSizeConflict = 303,
    HuffmanHeaderTruncated = 310,
    HuffmanFseSeriesTruncated = 311,
    HuffmanTableInvalid = 312,
    HuffmanWeightOutOfRange = 313,
    HuffmanKraftInvalid = 314,
    HuffmanTableLogTooLarge = 315,
    TreelessWithoutPreviousTable = 316,

    // Sequences section / FSE tables
    SequencesHeaderTruncated = 400,
    SequenceCountInvalid = 401,
    CompressionModesReservedBits = 402,
    FseTableTruncated = 410,
    FseAccuracyLogInvalid = 411,
    FseAccuracyLogTooLarge = 412,
    FseSymbolOutOfRange = 413,
    FseTooFewSymbols = 414,
    FseProbabilitySumMismatch = 415,
    RepeatWithoutPreviousTable = 416,
};

const char* code_name(Code code) noexcept;
const char* code_description(Code code) noexcept;

struct Finding {
    Code code = Code::Ok;
    std::uint64_t offset = 0;   // absolute byte offset in the audited buffer
    int frame = -1;             // 0-based top-level frame ordinal
    int block = -1;             // 0-based block index inside the frame (-1 if n/a)
    std::string detail;
};

// Summary of one entropy table discovered inside a block.
struct TableReport {
    std::string kind;                // e.g. "huffman-direct", "fse-LL"
    unsigned table_log = 0;         // Accuracy_Log / Huffman scale
    unsigned symbols = 0;            // decoded symbol count
    long long probability_sum = 0;   // sum of normalized counts (FSE)
    bool kraft_ok = false;           // Kraft completeness (direct Huffman)
    bool valid = false;
    std::string note;
};

struct BlockReport {
    int index = -1;
    std::uint64_t header_offset = 0;
    std::uint64_t payload_offset = 0;
    std::uint32_t header_word = 0;  // raw 24-bit block header
    int type = -1;                  // 0 Raw, 1 RLE, 2 Compressed, 3 Reserved
    bool last = false;
    std::uint32_t block_size = 0;   // 21-bit Block_Size field
    std::uint64_t wire_size = 0;   // payload bytes actually consumed on wire
    std::uint64_t end_offset = 0;
    unsigned repeated_byte = 0;    // RLE block repeated byte
    std::vector<TableReport> tables;
    std::vector<Finding> findings;
};

struct FrameReport {
    int ordinal = -1;          // 0-based ordinal among ALL top-level frames
    int standard_ordinal = -1; // 0-based ordinal among standard zstd frames (-1 skippable)
    bool skippable = false;
    std::uint32_t magic = 0;
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    bool accepted = false;

    // Parsed Frame_Header_Descriptor fields
    std::uint8_t fhd = 0;
    bool single_segment = false;
    bool content_checksum = false;
    std::uint8_t dictionary_id_flag = 0;
    std::uint64_t dictionary_id = 0;
    bool has_content_size = false;
    std::uint64_t content_size = 0;
    bool has_window = false;
    std::uint8_t window_descriptor = 0;
    std::uint64_t window_size = 0;
    std::uint32_t skippable_length = 0;

    std::vector<BlockReport> blocks;
    std::vector<Finding> findings;
};

struct Options {
    // Policy caps. Values are deliberately conservative for a pre-decompress
    // gate; legitimate RFC frames in the test corpus are far below them.
    std::uint64_t max_window_bytes = (1ull << 30);  // 1 GiB
    std::uint64_t max_content_bytes = (1ull << 32);  // 4 GiB
    // RFC marks the FHD "Unused" bit as reserved-for-future-use; a strict
    // security gate rejects frames that smuggle it set.
    bool reject_unused_bit = true;
    // Parse and validate Huffman/FSE table descriptions inside blocks.
    bool audit_entropy_tables = true;
};

struct Report {
    std::size_t input_size = 0;
    std::vector<FrameReport> frames;
    std::vector<Finding> findings;
    bool accepted = false;
    std::size_t error_count = 0;

    // Human-readable multi-line audit trace (frame numbers, offsets, codes).
    std::string describe() const;
};

// Audit an in-memory buffer of `size` bytes. Never throws for malformed
// input (only std::bad_alloc could propagate). The buffer is not retained.
Report audit(const std::uint8_t* data, std::size_t size, const Options& options = {});
Report audit(const std::vector<std::uint8_t>& data, const Options& options = {});

// Convenience for the boundary agent that spills the archive to a file.
Report audit_file(const std::string& path, const Options& options = {});

}  // namespace zstd_audit
