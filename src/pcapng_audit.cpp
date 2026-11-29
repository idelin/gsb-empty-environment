#include "pcapng_audit/pcapng_audit.hpp"

#include <cstddef>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "pcapng_audit/sha256.hpp"

namespace pcapng_audit {
namespace {

enum class Endian { Little, Big };

constexpr uint32_t kByteOrderMagicLittle = 0x1A2B3C4Du;
constexpr uint32_t kByteOrderMagicBig = 0x4D3C2B1Au;
constexpr uint64_t kSectionLengthUnspecified = 0xFFFFFFFFFFFFFFFFull;

constexpr size_t kBlockHeaderSize = 8;
constexpr size_t kBlockTrailerSize = 4;
constexpr size_t kShbFixedBodySize = 16;   // major/minor + section length
constexpr size_t kIdbFixedBodySize = 8;    // link type/reserved + snap length
constexpr size_t kEpbFixedBodySize = 12;   // interface id + caplen + origlen
constexpr size_t kIsbFixedBodySize = 16;   // interface id + 64-bit timestamp

inline size_t align4(size_t value) noexcept {
    return (value + 3u) & ~static_cast<size_t>(3u);
}

bool read_u16(const uint8_t* base, size_t offset, Endian endian,
              uint16_t& out) noexcept {
    if (offset > SIZE_MAX - 2) {
        return false;
    }
    const uint8_t* p = base + offset;
    if (endian == Endian::Little) {
        out = static_cast<uint16_t>(
            static_cast<uint16_t>(p[0]) |
            (static_cast<uint16_t>(p[1]) << 8));
    } else {
        out = static_cast<uint16_t>(
            (static_cast<uint16_t>(p[0]) << 8) |
            static_cast<uint16_t>(p[1]));
    }
    return true;
}

bool read_u32(const uint8_t* base, size_t offset, Endian endian,
              uint32_t& out) noexcept {
    if (offset > SIZE_MAX - 4) {
        return false;
    }
    const uint8_t* p = base + offset;
    if (endian == Endian::Little) {
        out = static_cast<uint32_t>(p[0]) |
              (static_cast<uint32_t>(p[1]) << 8) |
              (static_cast<uint32_t>(p[2]) << 16) |
              (static_cast<uint32_t>(p[3]) << 24);
    } else {
        out = (static_cast<uint32_t>(p[0]) << 24) |
              (static_cast<uint32_t>(p[1]) << 16) |
              (static_cast<uint32_t>(p[2]) << 8) |
              static_cast<uint32_t>(p[3]);
    }
    return true;
}

bool read_u64(const uint8_t* base, size_t offset, Endian endian,
              uint64_t& out) noexcept {
    if (offset > SIZE_MAX - 8) {
        return false;
    }
    const uint8_t* p = base + offset;
    uint64_t value = 0;
    if (endian == Endian::Little) {
        for (size_t i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(p[i]) << (i * 8);
        }
    } else {
        for (size_t i = 0; i < 8; ++i) {
            value = (value << 8) | static_cast<uint64_t>(p[i]);
        }
    }
    out = value;
    return true;
}

// Standard "multiple allowed? no" option codes, used to reject duplicated
// single-valued options within one block. Local-use codes (MSB set) are
// never constrained by this table.
bool is_single_value_option(uint32_t block_type, uint16_t code) noexcept {
    if (code >= 0x8000u) {
        return false;
    }
    static constexpr uint16_t kIdbSingle[] = {
        2,   // if_name
        3,   // if_description
        6,   // if_MACaddr
        7,   // if_EUIaddr
        8,   // if_speed
        9,   // if_tsresol
        10,  // if_tzone
        11,  // if_filter
        12,  // if_os
        13,  // if_fcslen
        14,  // if_tsoffset
    };
    static constexpr uint16_t kEpbSingle[] = {
        4,  // epb_flags
    };
    static constexpr uint16_t kIsbSingle[] = {
        2,  // isb_starttime
        3,  // isb_endtime
        4,  // isb_ifrecv
        5,  // isb_ifdrop
        6,  // isb_filteraccept
        7,  // isb_osdrop
        8,  // isb_usrdeliv
    };

    const uint16_t* table = nullptr;
    size_t count = 0;
    switch (block_type) {
        case kBlockTypeIdb:
            table = kIdbSingle;
            count = std::size(kIdbSingle);
            break;
        case kBlockTypeEpb:
            table = kEpbSingle;
            count = std::size(kEpbSingle);
            break;
        case kBlockTypeIsb:
            table = kIsbSingle;
            count = std::size(kIsbSingle);
            break;
        default:
            return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (table[i] == code) {
            return true;
        }
    }
    return false;
}

struct ParseFailure {
    AuditError error;
    size_t offset;
    std::string detail;
};

class Auditor {
public:
    Auditor(const uint8_t* data, size_t size)
        : data_(data), size_(size) {}

    AuditReport run();

private:
    AuditReport fail(AuditError error, size_t offset,
                     const std::string& detail) const;
    std::optional<ParseFailure> read_frame(size_t block_start,
                                           Endian endian,
                                           uint32_t& block_length) const;
    std::optional<ParseFailure> finalize_section(size_t at_offset);
    std::optional<ParseFailure> parse_shb(size_t block_start);
    std::optional<ParseFailure> parse_ordinary_block(size_t block_start);
    std::optional<ParseFailure> parse_idb(size_t block_start,
                                          uint32_t block_length);
    std::optional<ParseFailure> parse_epb(size_t block_start,
                                          uint32_t block_length);
    std::optional<ParseFailure> parse_isb(size_t block_start,
                                          uint32_t block_length);
    std::optional<ParseFailure> parse_nrb(size_t block_start,
                                          uint32_t block_length);
    std::optional<ParseFailure> parse_options(
        uint32_t block_type, size_t begin, size_t end, Endian endian,
        const uint8_t* packet_data, size_t packet_length);

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    size_t block_index_ = 0;
    size_t section_index_ = 0;
    size_t section_body_bytes_ = 0;
    uint64_t pending_section_length_ = kSectionLengthUnspecified;
    bool section_open_ = false;
    Endian endian_ = Endian::Little;
    std::vector<InterfaceInfo> interfaces_;
    AuditCounters counters_;
};

AuditReport Auditor::run() {
    if (size_ == 0) {
        return fail(AuditError::EmptyInput, 0, "input is empty");
    }

    while (pos_ < size_) {
        const size_t block_start = pos_;

        if (size_ - block_start < 4) {
            return fail(AuditError::TruncatedInput, block_start,
                        "truncated block type field");
        }
        uint32_t raw_type = 0;
        read_u32(data_, block_start, Endian::Little, raw_type);

        if (raw_type == kBlockTypeShb) {
            auto failure = parse_shb(block_start);
            if (failure.has_value()) {
                return fail(failure->error, failure->offset,
                            failure->detail);
            }
        } else {
            if (!section_open_) {
                return fail(AuditError::FirstBlockNotShb, block_start,
                            "first block is not a Section Header Block");
            }
            auto failure = parse_ordinary_block(block_start);
            if (failure.has_value()) {
                return fail(failure->error, failure->offset,
                            failure->detail);
            }
        }
    }

    if (!section_open_) {
        return fail(AuditError::FirstBlockNotShb, 0,
                    "capture contains no Section Header Block");
    }
    auto section_failure = finalize_section(size_);
    if (section_failure.has_value()) {
        return fail(section_failure->error, section_failure->offset,
                    section_failure->detail);
    }

    AuditReport report;
    report.ok = true;
    report.error = AuditError::None;
    report.counters = counters_;
    report.block_index = block_index_;
    report.section_index = section_index_ + 1;
    return report;
}

AuditReport Auditor::fail(AuditError error, size_t offset,
                          const std::string& detail) const {
    AuditReport report;
    report.ok = false;
    report.error = error;
    report.error_offset = offset;
    report.block_index = block_index_;
    report.section_index = section_index_;
    report.counters = counters_;
    report.message = error_string(error);
    if (!detail.empty()) {
        report.message += ": ";
        report.message += detail;
    }
    return report;
}

// Validates the common block frame (Block Total Length bounds, 32-bit
// alignment, stream bounds and trailing duplicate length).
std::optional<ParseFailure> Auditor::read_frame(
    size_t block_start, Endian endian, uint32_t& block_length) const {
    if (size_ - block_start < kBlockHeaderSize) {
        return ParseFailure{AuditError::TruncatedInput, block_start,
                            "truncated block header"};
    }
    uint32_t length = 0;
    read_u32(data_, block_start + 4, endian, length);

    if (length < 12u) {
        return ParseFailure{AuditError::BlockTooSmall, block_start + 4,
                            "Block Total Length is smaller than 12"};
    }
    if ((length & 3u) != 0u) {
        return ParseFailure{AuditError::BlockNotAligned, block_start + 4,
                            "Block Total Length is not 32-bit aligned"};
    }
    const uint64_t end64 =
        static_cast<uint64_t>(block_start) + static_cast<uint64_t>(length);
    if (end64 > static_cast<uint64_t>(size_)) {
        return ParseFailure{AuditError::BlockOutOfBounds, block_start + 4,
                            "block extends past the input stream"};
    }
    const size_t block_end = static_cast<size_t>(end64);
    uint32_t trailing_length = 0;
    read_u32(data_, block_end - 4, endian, trailing_length);
    if (trailing_length != length) {
        return ParseFailure{
            AuditError::BlockLengthMismatch, block_end - 4,
            "trailing Block Total Length differs from the leading one"};
    }
    block_length = length;
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::finalize_section(size_t at_offset) {
    if (section_open_ &&
        pending_section_length_ != kSectionLengthUnspecified &&
        static_cast<uint64_t>(section_body_bytes_) !=
            pending_section_length_) {
        return ParseFailure{
            AuditError::SectionLengthMismatch, at_offset,
            "declared Section Length does not match the summed size of "
            "all non-SHB blocks in the section"};
    }
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::parse_shb(size_t block_start) {
    // The Byte-Order Magic at offset 8 is the only field decodable
    // before the section endianness is known.
    if (size_ - block_start < 12) {
        return ParseFailure{AuditError::TruncatedInput, block_start,
                            "truncated Section Header Block"};
    }
    uint32_t magic = 0;
    read_u32(data_, block_start + 8, Endian::Little, magic);
    Endian endian;
    if (magic == kByteOrderMagicLittle) {
        endian = Endian::Little;
    } else if (magic == kByteOrderMagicBig) {
        endian = Endian::Big;
    } else {
        return ParseFailure{AuditError::BadByteOrderMagic, block_start + 8,
                            "unrecognized Byte-Order Magic"};
    }

    uint32_t block_length = 0;
    auto frame_failure = read_frame(block_start, endian, block_length);
    if (frame_failure.has_value()) {
        return frame_failure;
    }
    if (block_length <
        kBlockHeaderSize + kShbFixedBodySize + kBlockTrailerSize) {
        return ParseFailure{AuditError::BlockTooSmall, block_start,
                            "Section Header Block is too small"};
    }

    uint16_t major = 0;
    uint16_t minor = 0;
    read_u16(data_, block_start + 12, endian, major);
    read_u16(data_, block_start + 14, endian, minor);
    if (major != 1u || minor != 0u) {
        return ParseFailure{AuditError::UnsupportedVersion, block_start + 12,
                            "unsupported PCAPNG version (requires 1.0)"};
    }

    uint64_t section_length = 0;
    read_u64(data_, block_start + 16, endian, section_length);
    if (section_length != kSectionLengthUnspecified &&
        (section_length & (uint64_t{1} << 63)) != 0) {
        return ParseFailure{AuditError::BadSectionLength, block_start + 16,
                            "negative Section Length values are invalid"};
    }

    // Close and check the previously open section before state switch.
    auto section_failure = finalize_section(block_start);
    if (section_failure.has_value()) {
        return section_failure;
    }

    const size_t options_begin = block_start + 24;
    const size_t options_end =
        block_start + static_cast<size_t>(block_length) - 4;
    auto option_failure =
        parse_options(kBlockTypeShb, options_begin, options_end, endian,
                      nullptr, 0);
    if (option_failure.has_value()) {
        return option_failure;
    }

    endian_ = endian;
    interfaces_.clear();
    section_open_ = true;
    pending_section_length_ = section_length;
    section_body_bytes_ = 0;
    section_index_ = counters_.sections;
    counters_.sections++;
    counters_.shb_blocks++;
    counters_.blocks_total++;
    block_index_++;
    pos_ = block_start + static_cast<size_t>(block_length);
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::parse_ordinary_block(
    size_t block_start) {
    uint32_t block_type = 0;
    read_u32(data_, block_start, endian_, block_type);
    uint32_t block_length = 0;
    auto frame_failure = read_frame(block_start, endian_, block_length);
    if (frame_failure.has_value()) {
        return frame_failure;
    }

    std::optional<ParseFailure> failure;
    switch (block_type) {
        case kBlockTypeIdb:
            failure = parse_idb(block_start, block_length);
            counters_.idb_blocks++;
            break;
        case kBlockTypeEpb:
            failure = parse_epb(block_start, block_length);
            counters_.epb_blocks++;
            break;
        case kBlockTypeIsb:
            failure = parse_isb(block_start, block_length);
            counters_.isb_blocks++;
            break;
        case kBlockTypeNrb:
            failure = parse_nrb(block_start, block_length);
            counters_.nrb_blocks++;
            break;
        default:
            // Unknown block types still had their frame validated; their
            // interior is treated as opaque per the extension rule.
            counters_.unknown_blocks++;
            break;
    }
    if (failure.has_value()) {
        return failure;
    }

    section_body_bytes_ += block_length;
    counters_.blocks_total++;
    block_index_++;
    pos_ = block_start + static_cast<size_t>(block_length);
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::parse_idb(
    size_t block_start, uint32_t block_length) {
    if (block_length <
        kBlockHeaderSize + kIdbFixedBodySize + kBlockTrailerSize) {
        return ParseFailure{AuditError::BlockTooSmall, block_start,
                            "Interface Description Block is too small"};
    }
    uint16_t reserved = 0;
    read_u16(data_, block_start + 10, endian_, reserved);
    if (reserved != 0u) {
        return ParseFailure{AuditError::IdbReservedNonZero, block_start + 10,
                            "IDB Reserved field must be zero"};
    }
    uint32_t snap_len = 0;
    read_u32(data_, block_start + 12, endian_, snap_len);

    InterfaceInfo interface;
    uint16_t link_type = 0;
    read_u16(data_, block_start + 8, endian_, link_type);
    interface.link_type = link_type;
    interface.reserved = reserved;
    interface.snap_len = snap_len;

    const size_t options_begin = block_start + 16;
    const size_t options_end =
        block_start + static_cast<size_t>(block_length) - 4;
    auto failure = parse_options(kBlockTypeIdb, options_begin, options_end,
                                 endian_, nullptr, 0);
    if (failure.has_value()) {
        return failure;
    }

    // Surface if_tsresol (code 9, length 1) on the interface record.
    size_t cursor = options_begin;
    while (cursor < options_end) {
        uint16_t code = 0;
        uint16_t length = 0;
        read_u16(data_, cursor, endian_, code);
        read_u16(data_, cursor + 2, endian_, length);
        if (code == kOptEndOfOpt) {
            break;
        }
        if (code == kOptIfTsresol && length >= 1u) {
            interface.has_tsresol = true;
            interface.tsresol = data_[cursor + 4];
        }
        cursor += 4u + align4(static_cast<size_t>(length));
    }

    interfaces_.push_back(interface);
    counters_.interfaces++;
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::parse_epb(
    size_t block_start, uint32_t block_length) {
    if (block_length <
        kBlockHeaderSize + kEpbFixedBodySize + kBlockTrailerSize) {
        return ParseFailure{AuditError::BlockTooSmall, block_start,
                            "Enhanced Packet Block is too small"};
    }
    uint32_t interface_id = 0;
    uint32_t captured_len = 0;
    uint32_t original_len = 0;
    read_u32(data_, block_start + 8, endian_, interface_id);
    read_u32(data_, block_start + 12, endian_, captured_len);
    read_u32(data_, block_start + 16, endian_, original_len);

    if (interface_id >= interfaces_.size()) {
        return ParseFailure{
            AuditError::BadInterfaceId, block_start + 8,
            "EPB Interface ID has no matching Interface Description Block"};
    }
    if (captured_len > original_len) {
        return ParseFailure{AuditError::CapturedExceedsOriginal,
                            block_start + 12,
                            "Captured Packet Length exceeds Original "
                            "Packet Length"};
    }
    const uint32_t snap_len = interfaces_[interface_id].snap_len;
    if (snap_len != 0u && captured_len > snap_len) {
        return ParseFailure{AuditError::CapturedExceedsSnapLen,
                            block_start + 12,
                            "Captured Packet Length exceeds the interface "
                            "SnapLen"};
    }

    const size_t aligned_captured = align4(static_cast<size_t>(captured_len));
    const size_t block_len_s = static_cast<size_t>(block_length);
    // Packet data + options area must fill the block exactly.
    const size_t payload_end = block_start + kBlockHeaderSize +
                               kEpbFixedBodySize + aligned_captured;
    if (payload_end > block_start + block_len_s - kBlockTrailerSize) {
        return ParseFailure{AuditError::BadBlockLayout, block_start + 12,
                            "EPB packet data does not fit inside the block"};
    }

    const size_t packet_begin = block_start + 20;
    const size_t padding_begin = packet_begin + captured_len;
    for (size_t i = padding_begin; i < packet_begin + aligned_captured; ++i) {
        if (data_[i] != 0u) {
            return ParseFailure{AuditError::PacketPaddingNonZero, i,
                                "EPB packet alignment padding must be zero"};
        }
    }

    const size_t options_end = block_start + block_len_s - 4;
    auto failure =
        parse_options(kBlockTypeEpb, payload_end, options_end, endian_,
                      data_ + packet_begin,
                      static_cast<size_t>(captured_len));
    if (failure.has_value()) {
        return failure;
    }
    return std::nullopt;
}

std::optional<ParseFailure> Auditor::parse_isb(
    size_t block_start, uint32_t block_length) {
    if (block_length <
        kBlockHeaderSize + kIsbFixedBodySize + kBlockTrailerSize) {
        return ParseFailure{AuditError::BlockTooSmall, block_start,
                            "Interface Statistics Block is too small"};
    }
    uint32_t interface_id = 0;
    read_u32(data_, block_start + 8, endian_, interface_id);
    if (interface_id >= interfaces_.size()) {
        return ParseFailure{
            AuditError::BadInterfaceId, block_start + 8,
            "ISB Interface ID has no matching Interface Description Block"};
    }

    const size_t options_begin = block_start + 24;
    const size_t options_end =
        block_start + static_cast<size_t>(block_length) - 4;
    return parse_options(kBlockTypeIsb, options_begin, options_end, endian_,
                         nullptr, 0);
}

std::optional<ParseFailure> Auditor::parse_nrb(
    size_t block_start, uint32_t block_length) {
    const size_t records_begin = block_start + 8;
    const size_t block_end = block_start + static_cast<size_t>(block_length);

    // Name Resolution records share the option TLV framing and end with
    // a zero (type, length) pair.
    size_t cursor = records_begin;
    while (true) {
        if (cursor > block_end - 4 - 4) {
            return ParseFailure{AuditError::NrbRecordMalformed, cursor,
                                "NRB record list has no nrb_record_end"};
        }
        uint16_t record_type = 0;
        uint16_t record_length = 0;
        read_u16(data_, cursor, endian_, record_type);
        read_u16(data_, cursor + 2, endian_, record_length);
        if (record_type == 0u && record_length == 0u) {
            cursor += 4;
            break;
        }
        const size_t record_size =
            4u + align4(static_cast<size_t>(record_length));
        if (record_size > block_end - 4 - cursor) {
            return ParseFailure{AuditError::NrbRecordMalformed, cursor,
                                "NRB record runs past the block options area"};
        }
        for (size_t i = 4u + record_length; i < record_size; ++i) {
            if (data_[cursor + i] != 0u) {
                return ParseFailure{AuditError::OptionPaddingNonZero,
                                    cursor + i,
                                    "NRB record alignment padding must be "
                                    "zero"};
            }
        }
        cursor += record_size;
    }

    const size_t options_end = block_end - 4;
    return parse_options(kBlockTypeNrb, cursor, options_end, endian_,
                         nullptr, 0);
}

// Parses and audits one option TLV chain. When packet_data is non-null,
// epb_hash options are verified against that captured packet payload.
std::optional<ParseFailure> Auditor::parse_options(
    uint32_t block_type, size_t begin, size_t end, Endian endian,
    const uint8_t* packet_data, size_t packet_length) {
    if (begin > end) {
        return ParseFailure{AuditError::OptionOutOfBounds, begin,
                            "option area lies outside of the block"};
    }

    const size_t option_area_size = end - begin;
    if (option_area_size == 0) {
        // An empty option area is legal; opt_endofopt is optional there.
        return std::nullopt;
    }

    std::vector<uint16_t> seen_single;
    size_t cursor = begin;

    while (cursor < end) {
        if (end - cursor < 4u) {
            return ParseFailure{AuditError::OptionOutOfBounds, cursor,
                                "truncated option header inside option area"};
        }
        uint16_t code = 0;
        uint16_t length = 0;
        read_u16(data_, cursor, endian, code);
        read_u16(data_, cursor + 2, endian, length);

        // opt_endofopt must always be an exact 4-byte terminator with no
        // trailing bytes; validate its semantics before generic bounds.
        if (code == kOptEndOfOpt) {
            if (length != 0u) {
                return ParseFailure{AuditError::EndOfOptWithNonZeroLength,
                                    cursor + 2,
                                    "opt_endofopt must carry a zero option "
                                    "length"};
            }
            if (cursor + 4u != end) {
                return ParseFailure{AuditError::TrailingBytesAfterEndOfOpt,
                                    cursor + 4u,
                                    "bytes hidden after opt_endofopt"};
            }
            return std::nullopt;
        }

        const size_t value_size = static_cast<size_t>(length);
        const size_t aligned_size = align4(value_size);
        const size_t record_size = 4u + aligned_size;
        if (record_size > end - cursor) {
            return ParseFailure{AuditError::OptionOutOfBounds, cursor,
                                "option value runs past the option area"};
        }

        for (size_t i = value_size; i < aligned_size; ++i) {
            if (data_[cursor + 4u + i] != 0u) {
                return ParseFailure{AuditError::OptionPaddingNonZero,
                                    cursor + 4u + i,
                                    "option alignment padding must be zero"};
            }
        }

        if (is_single_value_option(block_type, code)) {
            for (uint16_t seen : seen_single) {
                if (seen == code) {
                    return ParseFailure{
                        AuditError::DuplicateSingleValueOption, cursor,
                        "single-valued option appears more than once"};
                }
            }
            seen_single.push_back(code);
        }

        if (block_type == kBlockTypeEpb && code == kOptEpbHash) {
            if (value_size < 1u) {
                return ParseFailure{AuditError::EpbHashBadLength, cursor + 2,
                                    "epb_hash option carries no algorithm "
                                    "identifier"};
            }
            const uint8_t algorithm = data_[cursor + 4u];
            if (algorithm == kEpbHashAlgSha256) {
                if (length != kEpbHashSha256Length) {
                    return ParseFailure{
                        AuditError::EpbHashBadLength, cursor + 2,
                        "SHA-256 epb_hash option must be exactly 33 bytes"};
                }
                uint8_t digest[Sha256::kDigestSize];
                Sha256::hash(packet_data, packet_length, digest);
                const uint8_t* recorded = data_ + cursor + 5u;
                if (std::memcmp(digest, recorded, Sha256::kDigestSize) !=
                    0) {
                    return ParseFailure{AuditError::EpbHashMismatch,
                                        cursor + 5u,
                                        "captured packet SHA-256 does not "
                                        "match epb_hash"};
                }
                counters_.epb_hash_verified++;
            }
        }

        cursor += record_size;
    }

    return ParseFailure{AuditError::MissingEndOfOptions, end,
                        "non-empty option area is not terminated by "
                        "opt_endofopt"};
}

}  // namespace

const char* error_string(AuditError error) noexcept {
    switch (error) {
        case AuditError::None:
            return "ok";
        case AuditError::EmptyInput:
            return "empty input";
        case AuditError::TruncatedInput:
            return "truncated input";
        case AuditError::FirstBlockNotShb:
            return "first block is not a Section Header Block";
        case AuditError::BadByteOrderMagic:
            return "invalid Byte-Order Magic";
        case AuditError::BlockTooSmall:
            return "Block Total Length is smaller than 12";
        case AuditError::BlockNotAligned:
            return "Block Total Length is not 32-bit aligned";
        case AuditError::BlockOutOfBounds:
            return "block extends past the input stream";
        case AuditError::BlockLengthMismatch:
            return "leading and trailing Block Total Length disagree";
        case AuditError::UnsupportedVersion:
            return "unsupported PCAPNG version";
        case AuditError::BadSectionLength:
            return "invalid Section Length";
        case AuditError::SectionLengthMismatch:
            return "Section Length does not match section contents";
        case AuditError::OptionOutOfBounds:
            return "option TLV extends past its option area";
        case AuditError::OptionPaddingNonZero:
            return "non-zero byte in option alignment padding";
        case AuditError::MalformedOption:
            return "malformed option";
        case AuditError::MissingEndOfOptions:
            return "option area missing opt_endofopt";
        case AuditError::TrailingBytesAfterEndOfOpt:
            return "trailing bytes after opt_endofopt";
        case AuditError::EndOfOptWithNonZeroLength:
            return "opt_endofopt carries a non-zero length";
        case AuditError::DuplicateSingleValueOption:
            return "duplicate single-valued option";
        case AuditError::IdbReservedNonZero:
            return "IDB Reserved field is non-zero";
        case AuditError::BadInterfaceId:
            return "Interface ID has no matching IDB";
        case AuditError::CapturedExceedsOriginal:
            return "Captured Packet Length exceeds Original Packet Length";
        case AuditError::CapturedExceedsSnapLen:
            return "Captured Packet Length exceeds interface SnapLen";
        case AuditError::PacketPaddingNonZero:
            return "non-zero byte in packet alignment padding";
        case AuditError::BadBlockLayout:
            return "block body does not fill Block Total Length correctly";
        case AuditError::NrbRecordMalformed:
            return "malformed Name Resolution Block record chain";
        case AuditError::EpbHashBadLength:
            return "epb_hash option has an invalid length";
        case AuditError::EpbHashMismatch:
            return "epb_hash digest mismatch";
    }
    return "unknown audit error";
}

AuditReport audit(const uint8_t* data, size_t size) {
    if (data == nullptr && size != 0) {
        AuditReport report;
        report.ok = false;
        report.error = AuditError::EmptyInput;
        report.message = error_string(AuditError::EmptyInput);
        return report;
    }
    Auditor auditor(data, size);
    return auditor.run();
}

AuditReport audit(const std::string& data) {
    return audit(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

}  // namespace pcapng_audit
