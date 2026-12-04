#include "xz_audit/xz_audit.hpp"

#include "lzma2_detail.hpp"
#include "xz_audit/crc.hpp"
#include "xz_audit/vli.hpp"

#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace xz_audit {

const char *error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InputEmpty: return "InputEmpty";
    case ErrorCode::InputTooLarge: return "InputTooLarge";
    case ErrorCode::Truncated: return "Truncated";
    case ErrorCode::BadMagic: return "BadMagic";
    case ErrorCode::BadStreamFlagsReserved: return "BadStreamFlagsReserved";
    case ErrorCode::UnsupportedCheckType: return "UnsupportedCheckType";
    case ErrorCode::HeaderCrcMismatch: return "HeaderCrcMismatch";
    case ErrorCode::FooterCrcMismatch: return "FooterCrcMismatch";
    case ErrorCode::IndexCrcMismatch: return "IndexCrcMismatch";
    case ErrorCode::BlockHeaderCrcMismatch: return "BlockHeaderCrcMismatch";
    case ErrorCode::BadBlockHeaderSize: return "BadBlockHeaderSize";
    case ErrorCode::BadBlockHeaderFlags: return "BadBlockHeaderFlags";
    case ErrorCode::HeaderPaddingNonZero: return "HeaderPaddingNonZero";
    case ErrorCode::VliTruncated: return "VliTruncated";
    case ErrorCode::VliOverflow: return "VliOverflow";
    case ErrorCode::VliNonCanonical: return "VliNonCanonical";
    case ErrorCode::FilterTruncated: return "FilterTruncated";
    case ErrorCode::FilterCountInvalid: return "FilterCountInvalid";
    case ErrorCode::Lzma2NotLast: return "Lzma2NotLast";
    case ErrorCode::BadLzma2Properties: return "BadLzma2Properties";
    case ErrorCode::UnsupportedFilterChain: return "UnsupportedFilterChain";
    case ErrorCode::MalformedLzma2Stream: return "MalformedLzma2Stream";
    case ErrorCode::OptionalSizeOverflow: return "OptionalSizeOverflow";
    case ErrorCode::BlockSizeMismatch: return "BlockSizeMismatch";
    case ErrorCode::IndexCountMismatch: return "IndexCountMismatch";
    case ErrorCode::IndexRecordMismatch: return "IndexRecordMismatch";
    case ErrorCode::BackwardSizeMismatch: return "BackwardSizeMismatch";
    case ErrorCode::StreamFlagsMismatch: return "StreamFlagsMismatch";
    case ErrorCode::IndexPaddingNonZero: return "IndexPaddingNonZero";
    case ErrorCode::BlockPaddingNonZero: return "BlockPaddingNonZero";
    case ErrorCode::StreamPaddingInvalid: return "StreamPaddingInvalid";
    case ErrorCode::TrailingData: return "TrailingData";
    case ErrorCode::TooManyStreams: return "TooManyStreams";
    case ErrorCode::TooManyBlocks: return "TooManyBlocks";
    case ErrorCode::ExpansionRatioExceeded: return "ExpansionRatioExceeded";
    case ErrorCode::UncompressedLimitExceeded: return "UncompressedLimitExceeded";
    case ErrorCode::IoError: return "IoError";
    case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

namespace {

constexpr std::uint8_t kStreamMagic[6] = {0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00};
constexpr std::uint8_t kFooterMagic[2] = {0x59, 0x5A}; // "YZ"
constexpr std::uint64_t kIndexMaxSize = (std::uint64_t{1} << 34); // 16 GiB

// Checked unsigned addition; returns false on 64-bit wraparound.
bool checked_add_u64(std::uint64_t a, std::uint64_t b, std::uint64_t &out) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    out = a + b;
    return true;
}

// Exact integer test for `uncompressed > ratio * compressed` without
// multiplying (which could overflow). `compressed` must be >= 1.
bool exceeds_ratio_cap(std::uint64_t uncompressed,
                       std::uint64_t compressed, std::uint64_t ratio) {
    if (ratio == 0) {
        return false; // ratio check disabled
    }
    if (compressed == 0) {
        return uncompressed != 0;
    }
    const std::uint64_t quotient = uncompressed / compressed;
    const std::uint64_t remainder = uncompressed % compressed;
    return quotient > ratio || (quotient == ratio && remainder != 0);
}

std::uint32_t read_le32(const std::uint8_t *p) {
    std::uint32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

ErrorCode map_vli_status(VliStatus status) {
    switch (status) {
    case VliStatus::Ok: return ErrorCode::Ok;
    case VliStatus::Truncated: return ErrorCode::VliTruncated;
    case VliStatus::Overflow: return ErrorCode::VliOverflow;
    case VliStatus::NonCanonical: return ErrorCode::VliNonCanonical;
    }
    return ErrorCode::InternalError;
}

// Size of the Block Check field for a Stream check type. Returns false for
// check types that are not defined by the .xz specification.
bool check_field_size(std::uint8_t check_type, std::size_t &size) {
    switch (check_type) {
    case 0: size = 0; return true;  // LZMA_CHECK_NONE
    case 1: size = 4; return true;  // LZMA_CHECK_CRC32
    case 4: size = 8; return true;  // LZMA_CHECK_CRC64
    case 10: size = 32; return true; // LZMA_CHECK_SHA256
    default: return false;
    }
}

struct IndexRecord {
    std::uint64_t unpadded_size = 0;
    std::uint64_t uncompressed_size = 0;
};

struct BlockHeader {
    std::size_t start = 0;
    std::size_t header_size = 0;
    std::uint8_t flags = 0;
    bool has_compressed_size = false;
    bool has_uncompressed_size = false;
    std::uint64_t compressed_size = 0;
    std::uint64_t uncompressed_size = 0;
    std::vector<FilterInfo> filters;
};

class Parser {
public:
    Parser(const std::uint8_t *data, std::size_t size, const Limits &limits,
           AuditResult &result)
        : data_(data), size_(size), limits_(limits), result_(result) {}

    void run() {
        if (data_ == nullptr || size_ == 0) {
            fail(ErrorCode::InputEmpty, "input buffer is empty", 0);
            return;
        }
        if (limits_.max_input_bytes != 0 && size_ > limits_.max_input_bytes) {
            fail(ErrorCode::InputTooLarge,
                 "input size exceeds max_input_bytes policy", size_);
            return;
        }

        std::size_t pos = 0;
        std::uint32_t stream_count = 0;
        std::uint64_t grand_uncompressed = 0;
        std::uint64_t grand_compressed = 0;

        while (pos < size_) {
            if (data_[pos] == 0x00) {
                // Stream Padding run (only legal between/after Streams).
                std::size_t zeros = 0;
                while (pos + zeros < size_ && data_[pos + zeros] == 0x00) {
                    ++zeros;
                }
                if (pos == 0) {
                    fail(ErrorCode::BadMagic,
                         "file does not begin with the .xz Stream magic", 0);
                    return;
                }
                if (!limits_.allow_stream_padding || (zeros % 4) != 0) {
                    fail(ErrorCode::StreamPaddingInvalid,
                         "Stream Padding must be null bytes with a length that "
                         "is a multiple of four",
                         pos);
                    return;
                }
                pos += zeros;
                continue;
            }

            if (!limits_.allow_concatenated_streams && stream_count >= 1) {
                fail(ErrorCode::TooManyStreams,
                     "concatenated Streams are not allowed by policy", pos);
                return;
            }
            if (static_cast<std::uint64_t>(stream_count) >= limits_.max_streams) {
                fail(ErrorCode::TooManyStreams,
                     "number of concatenated Streams exceeds max_streams", pos);
                return;
            }

            // After at least one complete Stream, non-magic bytes are trailing
            // smuggling rather than the start of a Stream. At file start the
            // Stream parser reports BadMagic itself.
            if (stream_count >= 1 &&
                (size_ - pos < sizeof(kStreamMagic) ||
                 std::memcmp(data_ + pos, kStreamMagic, sizeof(kStreamMagic)) != 0)) {
                fail(ErrorCode::TrailingData,
                     "unexpected non-xz data after the last Stream (possible "
                     "trailing smuggling)",
                     pos);
                return;
            }

            StreamInfo stream;
            std::size_t next = 0;
            if (!parse_stream(pos, stream, next)) {
                return;
            }

            std::uint64_t next_grand_total = 0;
            if (!checked_add_u64(grand_uncompressed, stream.total_uncompressed,
                                 next_grand_total) ||
                (limits_.max_total_uncompressed != 0 &&
                 next_grand_total > limits_.max_total_uncompressed)) {
                fail(ErrorCode::UncompressedLimitExceeded,
                     "aggregate uncompressed size exceeds max_total_uncompressed",
                     pos);
                return;
            }
            grand_uncompressed = next_grand_total;
            checked_add_u64(grand_compressed, stream.total_compressed_data,
                            grand_compressed);

            result_.streams.push_back(std::move(stream));
            stream_count += 1;
            result_.stream_count = stream_count;
            result_.total_uncompressed = grand_uncompressed;
            result_.total_compressed_data = grand_compressed;

            pos = next;
        }

        if (exceeds_ratio_cap(grand_uncompressed,
                              grand_compressed == 0 ? 1 : grand_compressed,
                              limits_.max_total_expansion_ratio)) {
            fail(ErrorCode::ExpansionRatioExceeded,
                 "aggregate expansion ratio exceeds max_total_expansion_ratio",
                 0);
            return;
        }

        result_.ok = true;
        result_.code = ErrorCode::Ok;
        result_.message = "OK";
    }

private:
    const std::uint8_t *data_;
    std::size_t size_;
    const Limits &limits_;
    AuditResult &result_;

    void fail(ErrorCode code, const std::string &message, std::size_t offset) {
        result_.ok = false;
        result_.code = code;
        result_.message = message;
        result_.error_offset = offset;
        result_.findings.push_back(Finding{code, offset, message});
    }

    bool read_vli(std::size_t &pos, std::uint64_t &value, ErrorCode &error) {
        std::size_t bytes = 0;
        const VliStatus status =
            decode_vli(data_ + pos, size_ - pos, value, bytes);
        if (status != VliStatus::Ok) {
            error = map_vli_status(status);
            return false;
        }
        pos += bytes;
        return true;
    }

    // VLI read bounded to [pos, limit), used for fields inside a Block Header
    // so a malformed VLI cannot run into the header CRC or beyond.
    bool read_vli_limited(std::size_t &pos, std::size_t limit,
                          std::uint64_t &value, ErrorCode &error) {
        if (pos > limit) {
            error = ErrorCode::Truncated;
            return false;
        }
        std::size_t bytes = 0;
        const VliStatus status =
            decode_vli(data_ + pos, limit - pos, value, bytes);
        if (status != VliStatus::Ok) {
            error = map_vli_status(status);
            return false;
        }
        pos += bytes;
        return true;
    }

    bool parse_block_header(std::size_t p, BlockHeader &bh) {
        bh.start = p;
        if (size_ - p < 2) {
            fail(ErrorCode::Truncated, "Block Header truncated", p);
            return false;
        }

        const std::uint8_t size_code = data_[p];
        // Spec: valid Block Header Size codes are [0x01, 0xFF]; the real size
        // is (code + 1) * 4, with a minimum of 8 bytes.
        if (size_code < 0x01) {
            fail(ErrorCode::BadBlockHeaderSize,
                 "Block Header Size code must be in [0x01, 0xFF]", p);
            return false;
        }
        const std::size_t header_size =
            static_cast<std::size_t>(static_cast<unsigned>(size_code) + 1) * 4u;
        if (header_size > size_ - p) {
            fail(ErrorCode::Truncated, "Block Header exceeds input bounds", p);
            return false;
        }
        bh.header_size = header_size;

        const std::uint32_t stored_crc = read_le32(data_ + p + header_size - 4);
        const std::uint32_t actual_crc =
            crc32_ieee(data_ + p, header_size - 4);
        if (stored_crc != actual_crc) {
            fail(ErrorCode::BlockHeaderCrcMismatch,
                 "Block Header CRC32 does not match", p + header_size - 4);
            return false;
        }

        const std::uint8_t flags = data_[p + 1];
        bh.flags = flags;
        // Bits 2..5 are reserved and must be zero.
        if ((flags & 0x3Cu) != 0) {
            fail(ErrorCode::BadBlockHeaderFlags,
                 "Block Header Flags contain reserved bits", p + 1);
            return false;
        }

        const unsigned filter_count = (flags & 0x03u) + 1u; // 1..4
        if (filter_count < 1 || filter_count > 4) {
            fail(ErrorCode::FilterCountInvalid,
                 "filter count must be in [1, 4]", p + 1);
            return false;
        }
        bh.has_compressed_size = (flags & 0x40u) != 0;
        bh.has_uncompressed_size = (flags & 0x80u) != 0;

        std::size_t q = p + 2;
        const std::size_t fields_end = p + header_size - 4;
        ErrorCode error = ErrorCode::Ok;

        if (bh.has_compressed_size) {
            if (!read_vli_limited(q, fields_end, bh.compressed_size, error)) {
                fail(error, "truncated/invalid Block Compressed Size VLI", q);
                return false;
            }
        }
        if (bh.has_uncompressed_size) {
            if (!read_vli_limited(q, fields_end, bh.uncompressed_size, error)) {
                fail(error, "truncated/invalid Block Uncompressed Size VLI", q);
                return false;
            }
        }

        bh.filters.reserve(filter_count);
        bool lzma2_present = false;
        std::size_t lzma2_index = 0;
        for (unsigned i = 0; i < filter_count; ++i) {
            FilterInfo filter;
            filter.filter_offset = q;
            if (!read_vli_limited(q, fields_end, filter.id, error)) {
                fail(error, "truncated/invalid Filter ID VLI", q);
                return false;
            }
            std::uint64_t properties_size = 0;
            if (!read_vli_limited(q, fields_end, properties_size, error)) {
                fail(error, "truncated/invalid Filter Properties Size VLI", q);
                return false;
            }
            filter.properties_size = static_cast<std::size_t>(properties_size);
            if (properties_size > static_cast<std::uint64_t>(fields_end - q)) {
                fail(ErrorCode::FilterTruncated,
                     "Filter Properties extend past Block Header", q);
                return false;
            }
            filter.properties_offset = q;
            filter.properties.assign(data_ + q, data_ + q + properties_size);
            q += static_cast<std::size_t>(properties_size);

            if (filter.id == 0x21u) { // LZMA2
                lzma2_present = true;
                lzma2_index = i;
            }
            bh.filters.push_back(std::move(filter));
        }

        // Remaining header bytes before the CRC are Header Padding (zeros).
        while (q < fields_end) {
            if (data_[q] != 0x00) {
                fail(ErrorCode::HeaderPaddingNonZero,
                     "non-zero byte in Block Header Padding", q);
                return false;
            }
            ++q;
        }

        if (lzma2_present && lzma2_index != filter_count - 1) {
            fail(ErrorCode::Lzma2NotLast,
                 "LZMA2 filter (0x21) must be the last filter in the chain",
                 bh.filters[lzma2_index].filter_offset);
            return false;
        }
        if (!lzma2_present) {
            fail(ErrorCode::UnsupportedFilterChain,
                 "Block filter chain does not end with LZMA2 (0x21); "
                 "boundary auditing requires the LZMA2 framing",
                 p);
            return false;
        }

        const FilterInfo &lzma2 = bh.filters.back();
        if (lzma2.id != 0x21u) {
            fail(ErrorCode::Lzma2NotLast,
                 "LZMA2 filter (0x21) must be the last filter in the chain", p);
            return false;
        }
        if (lzma2.properties_size != 1) {
            fail(ErrorCode::BadLzma2Properties,
                 "LZMA2 Filter Properties must be exactly one dictionary byte",
                 lzma2.properties_offset);
            return false;
        }
        const std::uint8_t dictionary_byte = lzma2.properties[0];
        if (dictionary_byte > 40) {
            fail(ErrorCode::BadLzma2Properties,
                 "LZMA2 dictionary size encoding byte must be <= 40",
                 lzma2.properties_offset);
            return false;
        }

        return true;
    }

    bool parse_stream(std::size_t start, StreamInfo &stream, std::size_t &next) {
        stream.start_offset = start;

        if (size_ - start < 12) {
            fail(ErrorCode::Truncated, "Stream Header truncated", start);
            return false;
        }
        if (std::memcmp(data_ + start, kStreamMagic, sizeof(kStreamMagic)) != 0) {
            fail(ErrorCode::BadMagic, "bad Stream Header magic", start);
            return false;
        }

        const std::uint8_t flags0 = data_[start + 6];
        const std::uint8_t flags1 = data_[start + 7];
        if (flags0 != 0x00 || (flags1 & 0xF0u) != 0) {
            fail(ErrorCode::BadStreamFlagsReserved,
                 "Stream Flags contain reserved zero bits that are set",
                 start + 6);
            return false;
        }
        const std::uint8_t check_type = static_cast<std::uint8_t>(flags1 & 0x0Fu);
        std::size_t check_size = 0;
        if (!check_field_size(check_type, check_size)) {
            fail(ErrorCode::UnsupportedCheckType,
                 "Stream Flags advertise an unsupported/reserved Check type",
                 start + 7);
            return false;
        }
        stream.check_type = check_type;

        const std::uint32_t header_crc_stored = read_le32(data_ + start + 8);
        const std::uint32_t header_crc_actual =
            crc32_ieee(data_ + start + 6, 2);
        if (header_crc_stored != header_crc_actual) {
            fail(ErrorCode::HeaderCrcMismatch,
                 "Stream Header CRC32 of Stream Flags does not match",
                 start + 8);
            return false;
        }

        // Forward walk over Blocks, using the self-delimiting LZMA2 framing
        // (or the optional Block Header Compressed Size) to find boundaries.
        std::size_t p = start + 12;
        std::size_t index_pos = 0;
        std::vector<BlockInfo> blocks;

        while (true) {
            if (p >= size_) {
                fail(ErrorCode::Truncated,
                     "input ended while scanning for Block/Index boundary", p);
                return false;
            }
            // A zero byte at a verified boundary after at least one Block is the
            // Index Indicator. At the first Block position a zero size code is
            // an illegal Block Header and parse_block_header reports it.
            if (data_[p] == 0x00 && !blocks.empty()) {
                index_pos = p; // Index Indicator
                break;
            }

            BlockHeader bh;
            if (!parse_block_header(p, bh)) {
                return false;
            }

            BlockInfo block;
            block.index = static_cast<std::uint64_t>(blocks.size());
            block.start_offset = p;
            block.header_size = bh.header_size;
            block.header_flags = bh.flags;
            block.filters = bh.filters;
            block.has_compressed_size = bh.has_compressed_size;
            block.header_compressed_size = bh.compressed_size;
            block.has_uncompressed_size = bh.has_uncompressed_size;
            block.header_uncompressed_size = bh.uncompressed_size;
            block.check_size = check_size;

            const std::size_t data_start = p + bh.header_size;
            std::uint64_t compressed_size = 0;

            if (bh.has_compressed_size) {
                compressed_size = bh.compressed_size;
                if (compressed_size == 0) {
                    fail(ErrorCode::BlockSizeMismatch,
                         "optional Compressed Size must be non-zero", p + 2);
                    return false;
                }
            } else {
                std::size_t consumed = 0;
                ErrorCode walk_error = ErrorCode::Ok;
                if (!detail::lzma2_stream_length(data_ + data_start,
                                                  size_ - data_start,
                                                  consumed, walk_error)) {
                    fail(walk_error,
                         "could not determine LZMA2 Compressed Data length",
                         data_start);
                    return false;
                }
                compressed_size = static_cast<std::uint64_t>(consumed);
            }

            // Always cross-check the header-declared size against the actual
            // LZMA2 chunk framing when both are available.
            {
                std::size_t consumed = 0;
                ErrorCode walk_error = ErrorCode::Ok;
                if (!detail::lzma2_stream_length(data_ + data_start,
                                                  size_ - data_start,
                                                  consumed, walk_error)) {
                    fail(walk_error,
                         "LZMA2 Compressed Data framing is malformed",
                         data_start);
                    return false;
                }
                if (static_cast<std::uint64_t>(consumed) != compressed_size) {
                    fail(ErrorCode::BlockSizeMismatch,
                         "Block Header Compressed Size does not match the "
                         "actual LZMA2 stream length",
                         data_start);
                    return false;
                }
            }

            if (compressed_size == 0) {
                fail(ErrorCode::BlockSizeMismatch,
                     "Block Compressed Data is empty", data_start);
                return false;
            }

            std::uint64_t header_plus_data = 0;
            if (!checked_add_u64(static_cast<std::uint64_t>(bh.header_size),
                                 compressed_size, header_plus_data)) {
                fail(ErrorCode::OptionalSizeOverflow,
                     "Block Header + Compressed Size overflows 64 bits", p);
                return false;
            }
            std::uint64_t unpadded_size = 0;
            if (!checked_add_u64(header_plus_data,
                                 static_cast<std::uint64_t>(check_size),
                                 unpadded_size)) {
                fail(ErrorCode::OptionalSizeOverflow,
                     "Block Unpadded Size would overflow 64 bits", p);
                return false;
            }
            const unsigned padding =
                static_cast<unsigned>((4u - (header_plus_data % 4u)) % 4u);
            std::uint64_t stride64 = 0;
            if (!checked_add_u64(header_plus_data,
                                  static_cast<std::uint64_t>(padding), stride64) ||
                !checked_add_u64(stride64, static_cast<std::uint64_t>(check_size),
                                  stride64) ||
                stride64 > std::numeric_limits<std::size_t>::max() ||
                stride64 > size_ - p) {
                fail(ErrorCode::Truncated, "Block layout exceeds input bounds",
                     p);
                return false;
            }
            const std::size_t stride = static_cast<std::size_t>(stride64);

            for (unsigned i = 0; i < padding; ++i) {
                const std::size_t padding_offset =
                    p + static_cast<std::size_t>(header_plus_data) + i;
                if (data_[padding_offset] != 0x00) {
                    fail(ErrorCode::BlockPaddingNonZero,
                         "Block Padding contains a non-zero byte",
                         padding_offset);
                    return false;
                }
            }

            block.compressed_data_size = compressed_size;
            block.unpadded_size = unpadded_size;
            block.padding_offset =
                p + static_cast<std::size_t>(header_plus_data);
            block.padding_size = padding;
            block.check_offset =
                p + static_cast<std::size_t>(header_plus_data) + padding;
            block.next_offset = p + stride;

            blocks.push_back(std::move(block));
            if (blocks.size() > limits_.max_blocks_per_stream) {
                fail(ErrorCode::TooManyBlocks,
                     "Block count exceeds max_blocks_per_stream", p);
                return false;
            }
            p = blocks.back().next_offset;
        }

        // ---- Index -------------------------------------------------------
        std::size_t ip = index_pos + 1; // skip Index Indicator (0x00)
        std::uint64_t record_count = 0;
        ErrorCode error = ErrorCode::Ok;
        if (!read_vli(ip, record_count, error)) {
            fail(error, "invalid Index Number of Records VLI", index_pos + 1);
            return false;
        }
        if (record_count > limits_.max_blocks_per_stream) {
            fail(ErrorCode::TooManyBlocks,
                 "Index record count exceeds max_blocks_per_stream",
                 index_pos + 1);
            return false;
        }

        std::vector<IndexRecord> records;
        records.reserve(static_cast<std::size_t>(record_count));
        for (std::uint64_t i = 0; i < record_count; ++i) {
            IndexRecord record;
            if (!read_vli(ip, record.unpadded_size, error)) {
                fail(error, "invalid Index Unpadded Size VLI", ip);
                return false;
            }
            if (!read_vli(ip, record.uncompressed_size, error)) {
                fail(error, "invalid Index Uncompressed Size VLI", ip);
                return false;
            }
            if (record.unpadded_size == 0) {
                fail(ErrorCode::IndexRecordMismatch,
                     "Index Unpadded Size must be non-zero", ip);
                return false;
            }
            records.push_back(record);
        }

        const std::size_t index_content_len = ip - index_pos;
        const unsigned index_padding =
            static_cast<unsigned>((4u - (index_content_len % 4u)) % 4u);
        if (ip + index_padding + 4 > size_) {
            fail(ErrorCode::Truncated, "Index CRC32 truncated", ip);
            return false;
        }
        for (unsigned i = 0; i < index_padding; ++i) {
            if (data_[ip + i] != 0x00) {
                fail(ErrorCode::IndexPaddingNonZero,
                     "Index Padding contains a non-zero byte", ip + i);
                return false;
            }
        }

        const std::size_t index_crc_offset = ip + index_padding;
        const std::uint32_t index_crc_stored = read_le32(data_ + index_crc_offset);
        const std::uint32_t index_crc_actual =
            crc32_ieee(data_ + index_pos, index_content_len + index_padding);
        if (index_crc_stored != index_crc_actual) {
            fail(ErrorCode::IndexCrcMismatch,
                 "Index CRC32 does not match", index_crc_offset);
            return false;
        }
        const std::uint64_t index_size =
            static_cast<std::uint64_t>(index_content_len + index_padding + 4);

        // ---- Stream Footer ----------------------------------------------
        const std::size_t footer_pos = index_pos + static_cast<std::size_t>(index_size);
        if (footer_pos + 12 > size_) {
            fail(ErrorCode::Truncated, "Stream Footer truncated", footer_pos);
            return false;
        }
        if (std::memcmp(data_ + footer_pos + 10, kFooterMagic,
                        sizeof(kFooterMagic)) != 0) {
            fail(ErrorCode::BadMagic, "bad Stream Footer magic (expected 59 5A)",
                 footer_pos + 10);
            return false;
        }
        // The Footer CRC32 covers Backward Size + Stream Flags (6 bytes);
        // the trailing "YZ" magic is checked separately.
        const std::uint32_t footer_crc_stored = read_le32(data_ + footer_pos);
        const std::uint32_t footer_crc_actual =
            crc32_ieee(data_ + footer_pos + 4, 6);
        if (footer_crc_stored != footer_crc_actual) {
            fail(ErrorCode::FooterCrcMismatch,
                 "Stream Footer CRC32 does not match", footer_pos);
            return false;
        }

        const std::uint32_t backward_code = read_le32(data_ + footer_pos + 4);
        const std::uint64_t backward_index_size =
            (static_cast<std::uint64_t>(backward_code) + 1u) * 4u;
        if (backward_index_size != index_size ||
            backward_index_size > kIndexMaxSize) {
            fail(ErrorCode::BackwardSizeMismatch,
                 "Footer Backward Size does not match the actual Index size",
                 footer_pos + 4);
            return false;
        }

        if (std::memcmp(data_ + start + 6, data_ + footer_pos + 8, 2) != 0) {
            fail(ErrorCode::StreamFlagsMismatch,
                 "Stream Header and Stream Footer Flags disagree",
                 footer_pos + 8);
            return false;
        }

        // ---- Bidirectional Block <-> Index cross-check ------------------
        if (blocks.size() != static_cast<std::size_t>(record_count)) {
            fail(ErrorCode::IndexCountMismatch,
                 "number of parsed Blocks does not match Index record count",
                 index_pos + 1);
            return false;
        }

        std::uint64_t stream_uncompressed = 0;
        std::uint64_t stream_compressed = 0;
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            BlockInfo &block = blocks[i];
            const IndexRecord &record = records[i];

            if (block.unpadded_size != record.unpadded_size) {
                fail(ErrorCode::IndexRecordMismatch,
                     "Block actual Unpadded Size disagrees with Index record",
                     block.start_offset);
                return false;
            }
            if (block.has_uncompressed_size &&
                block.header_uncompressed_size != record.uncompressed_size) {
                fail(ErrorCode::IndexRecordMismatch,
                     "Block Header Uncompressed Size disagrees with Index record",
                     block.start_offset);
                return false;
            }
            if (i + 1 < blocks.size() &&
                block.next_offset != blocks[i + 1].start_offset) {
                fail(ErrorCode::BlockSizeMismatch,
                     "Block stride does not reach the next Block",
                     block.next_offset);
                return false;
            }
            if (i + 1 == blocks.size() && block.next_offset != index_pos) {
                fail(ErrorCode::BlockSizeMismatch,
                     "last Block stride does not reach the Index",
                     block.next_offset);
                return false;
            }

            block.uncompressed_size = record.uncompressed_size;

            if (record.uncompressed_size > limits_.max_block_uncompressed) {
                fail(ErrorCode::UncompressedLimitExceeded,
                     "Block uncompressed size exceeds max_block_uncompressed",
                     block.start_offset);
                return false;
            }
            if (exceeds_ratio_cap(
                    record.uncompressed_size,
                    block.compressed_data_size == 0
                        ? 1
                        : block.compressed_data_size,
                    limits_.max_block_expansion_ratio)) {
                fail(ErrorCode::ExpansionRatioExceeded,
                     "Block expansion ratio exceeds "
                     "max_block_expansion_ratio",
                     block.start_offset);
                return false;
            }

            std::uint64_t new_stream_total = 0;
            if (!checked_add_u64(stream_uncompressed, record.uncompressed_size,
                                 new_stream_total) ||
                (limits_.max_total_uncompressed != 0 &&
                 new_stream_total > limits_.max_total_uncompressed)) {
                fail(ErrorCode::UncompressedLimitExceeded,
                     "Stream uncompressed total exceeds max_total_uncompressed",
                     block.start_offset);
                return false;
            }
            stream_uncompressed = new_stream_total;
            checked_add_u64(stream_compressed, block.compressed_data_size,
                            stream_compressed);
        }

        stream.index_size = index_size;
        stream.block_count = record_count;
        stream.total_uncompressed = stream_uncompressed;
        stream.total_compressed_data = stream_compressed;
        stream.blocks = std::move(blocks);
        stream.end_offset = footer_pos + 12;
        next = stream.end_offset;
        return true;
    }
};

} // namespace

Auditor::Auditor(Limits limits) : limits_(std::move(limits)) {}

AuditResult Auditor::audit(const std::uint8_t *data, std::size_t size) const {
    AuditResult result;
    Parser parser(data, size, limits_, result);
    parser.run();
    return result;
}

AuditResult Auditor::audit(const std::vector<std::uint8_t> &buffer) const {
    return audit(buffer.empty() ? nullptr : buffer.data(), buffer.size());
}

AuditResult audit_xz(const std::uint8_t *data, std::size_t size,
                     const Limits &limits) {
    return Auditor(limits).audit(data, size);
}

AuditResult audit_xz(const std::vector<std::uint8_t> &buffer,
                    const Limits &limits) {
    return Auditor(limits).audit(buffer);
}

AuditResult audit_file(const std::string &path, const Limits &limits) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        AuditResult result;
        result.ok = false;
        result.code = ErrorCode::IoError;
        result.message = "cannot open file: " + path;
        result.findings.push_back(
            Finding{ErrorCode::IoError, 0, result.message});
        return result;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    file.seekg(0, std::ios::beg);
    if (length < 0) {
        AuditResult result;
        result.ok = false;
        result.code = ErrorCode::IoError;
        result.message = "cannot determine file size: " + path;
        result.findings.push_back(
            Finding{ErrorCode::IoError, 0, result.message});
        return result;
    }
    if (limits.max_input_bytes != 0 &&
        static_cast<std::uint64_t>(length) > limits.max_input_bytes) {
        AuditResult result;
        result.ok = false;
        result.code = ErrorCode::InputTooLarge;
        result.error_offset = static_cast<std::size_t>(length);
        result.message = "file size exceeds max_input_bytes policy";
        result.findings.push_back(
            Finding{ErrorCode::InputTooLarge, result.error_offset,
                    result.message});
        return result;
    }
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 &&
        !file.read(reinterpret_cast<char *>(buffer.data()), length)) {
        AuditResult result;
        result.ok = false;
        result.code = ErrorCode::IoError;
        result.message = "cannot read file: " + path;
        result.findings.push_back(
            Finding{ErrorCode::IoError, 0, result.message});
        return result;
    }
    return audit_xz(buffer, limits);
}

} // namespace xz_audit
