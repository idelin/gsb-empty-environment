// SPDX-License-Identifier: MIT
//
// xz_audit: embeddable C++17 pre-decompression auditor for .xz containers.
//
// The library performs only structural parsing and policy checks; it never
// decompresses LZMA2 payloads. It is intended to run inside firmware/package
// gateways before handing an .xz blob to the real decompression library, so
// that malformed containers and decompression bombs are rejected up front.
//
// The implemented wire format follows the published .xz File Format
// specification (Stream Header/Footer, VLI, Block Header, Index, Stream/Block
// padding, concatenated Streams and Stream Padding).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xz_audit {

// Primary rejection reason. `Ok` means the container passed every check.
enum class ErrorCode {
    Ok = 0,
    InputEmpty,
    InputTooLarge,
    Truncated,
    BadMagic,
    BadStreamFlagsReserved,
    UnsupportedCheckType,
    HeaderCrcMismatch,
    FooterCrcMismatch,
    IndexCrcMismatch,
    BlockHeaderCrcMismatch,
    BadBlockHeaderSize,
    BadBlockHeaderFlags,
    HeaderPaddingNonZero,
    VliTruncated,
    VliOverflow,
    VliNonCanonical,
    FilterTruncated,
    FilterCountInvalid,
    Lzma2NotLast,
    BadLzma2Properties,
    UnsupportedFilterChain,
    MalformedLzma2Stream,
    OptionalSizeOverflow,
    BlockSizeMismatch,
    IndexCountMismatch,
    IndexRecordMismatch,
    BackwardSizeMismatch,
    StreamFlagsMismatch,
    IndexPaddingNonZero,
    BlockPaddingNonZero,
    StreamPaddingInvalid,
    TrailingData,
    TooManyStreams,
    TooManyBlocks,
    ExpansionRatioExceeded,
    UncompressedLimitExceeded,
    IoError,
    InternalError,
};

// Human readable name for an error code (stable string, no allocation issue).
const char *error_code_name(ErrorCode code);

// Configurable security policy. All limits are inclusive unless noted.
struct Limits {
    // Reject inputs larger than this many bytes (0 disables the cap).
    std::uint64_t max_input_bytes = 256ULL * 1024 * 1024;

    // Maximum number of concatenated Streams accepted in one buffer.
    std::uint64_t max_streams = 16;

    // Maximum number of Blocks (== Index records) per Stream.
    std::uint64_t max_blocks_per_stream = 1'000'000;

    // Maximum claimed uncompressed bytes for a single Block.
    std::uint64_t max_block_uncompressed = 512ULL * 1024 * 1024;

    // Maximum aggregate claimed uncompressed bytes across all Streams.
    std::uint64_t max_total_uncompressed = 2ULL * 1024 * 1024 * 1024;

    // Reject a Block when uncompressed_size > ratio * compressed_data_size.
    // 0 disables the ratio check. Default is generous for legitimate
    // highly-compressible firmware images; gateways should tighten it.
    std::uint64_t max_block_expansion_ratio = 10'000;

    // Reject the whole file when total uncompressed > ratio * total compressed.
    std::uint64_t max_total_expansion_ratio = 10'000;

    // Accept spec-conformant null Stream Padding (multiple of four) between
    // or after Streams.
    bool allow_stream_padding = true;

    // When false, more than one concatenated Stream is rejected.
    bool allow_concatenated_streams = true;
};

struct Finding {
    ErrorCode code = ErrorCode::Ok;
    std::size_t offset = 0;
    std::string message;
};

struct FilterInfo {
    std::uint64_t id = 0;          // Filter ID as VLI (0x21 == LZMA2)
    std::size_t filter_offset = 0; // Absolute offset of the Filter ID VLI
    std::size_t properties_offset = 0;
    std::size_t properties_size = 0;
    std::vector<std::uint8_t> properties;
};

struct BlockInfo {
    std::uint64_t index = 0;                 // 0-based Block ordinal in Stream
    std::size_t start_offset = 0;            // Absolute buffer offset of header
    std::size_t header_size = 0;             // Decoded Block Header size
    std::uint8_t header_flags = 0;
    std::vector<FilterInfo> filters;

    bool has_compressed_size = false;        // Optional header field present
    std::uint64_t header_compressed_size = 0;
    bool has_uncompressed_size = false;      // Optional header field present
    std::uint64_t header_uncompressed_size = 0;

    std::uint64_t compressed_data_size = 0;  // Actual Compressed Data length
    std::uint64_t unpadded_size = 0;         // H + C + Check (Index record U)
    std::uint64_t uncompressed_size = 0;      // Index record Uncompressed Size

    std::size_t padding_offset = 0;          // Block Padding bytes
    std::size_t padding_size = 0;
    std::size_t check_offset = 0;            // Block Check field
    std::size_t check_size = 0;
    std::size_t next_offset = 0;             // Start of next Block / Index
};

struct StreamInfo {
    std::size_t start_offset = 0;            // Absolute Stream Header offset
    std::size_t end_offset = 0;              // Offset just past Stream Footer
    std::uint8_t check_type = 0;             // 0 none, 1 CRC32, 4 CRC64, 10 SHA256
    std::uint64_t index_size = 0;
    std::uint64_t block_count = 0;
    std::uint64_t total_uncompressed = 0;
    std::uint64_t total_compressed_data = 0;
    std::vector<BlockInfo> blocks;
};

struct AuditResult {
    bool ok = false;
    ErrorCode code = ErrorCode::Ok;          // Primary/first fatal error
    std::string message;
    std::size_t error_offset = 0;

    std::vector<Finding> findings;
    std::vector<StreamInfo> streams;

    std::uint32_t stream_count = 0;
    std::uint64_t total_uncompressed = 0;     // Sum over all Streams
    std::uint64_t total_compressed_data = 0;

    // Convenience predicate for gateways: `if (result) { ... }`.
    explicit operator bool() const noexcept { return ok; }
};

// Stateless auditor. Construct once with policy and call audit() per blob;
// the object is thread-safe for concurrent audit() calls.
class Auditor {
public:
    explicit Auditor(Limits limits = Limits{});

    const Limits &limits() const noexcept { return limits_; }

    AuditResult audit(const std::uint8_t *data, std::size_t size) const;
    AuditResult audit(const std::vector<std::uint8_t> &buffer) const;

private:
    Limits limits_;
};

// One-shot convenience entry points.
AuditResult audit_xz(const std::uint8_t *data, std::size_t size,
                     const Limits &limits = Limits{});
AuditResult audit_xz(const std::vector<std::uint8_t> &buffer,
                    const Limits &limits = Limits{});

// Reads a whole file and audits it. Returns IoError if the file cannot be
// opened or read. The max_input_bytes policy still applies to the content.
AuditResult audit_file(const std::string &path,
                        const Limits &limits = Limits{});

} // namespace xz_audit
