#include "icc_validator.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace icc {

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "None";
        case ErrorCode::NullInput:
            return "NullInput";
        case ErrorCode::ProfileTooSmall:
            return "ProfileTooSmall";
        case ErrorCode::ProfileTooLarge:
            return "ProfileTooLarge";
        case ErrorCode::ProfileSizeMismatch:
            return "ProfileSizeMismatch";
        case ErrorCode::BadMagic:
            return "BadMagic";
        case ErrorCode::UnsupportedVersion:
            return "UnsupportedVersion";
        case ErrorCode::InvalidDeviceClass:
            return "InvalidDeviceClass";
        case ErrorCode::InvalidColorSpace:
            return "InvalidColorSpace";
        case ErrorCode::InvalidPcs:
            return "InvalidPcs";
        case ErrorCode::InvalidTagCount:
            return "InvalidTagCount";
        case ErrorCode::TagTableOutOfBounds:
            return "TagTableOutOfBounds";
        case ErrorCode::DuplicateTagSignature:
            return "DuplicateTagSignature";
        case ErrorCode::TagOffsetUnaligned:
            return "TagOffsetUnaligned";
        case ErrorCode::TagOffsetBeforeTagTable:
            return "TagOffsetBeforeTagTable";
        case ErrorCode::TagSizeTooSmall:
            return "TagSizeTooSmall";
        case ErrorCode::TagRangeOverflow:
            return "TagRangeOverflow";
        case ErrorCode::TagOutOfBounds:
            return "TagOutOfBounds";
        case ErrorCode::PartialTagOverlap:
            return "PartialTagOverlap";
        case ErrorCode::UnsupportedCurveType:
            return "UnsupportedCurveType";
        case ErrorCode::CurveTruncated:
            return "CurveTruncated";
        case ErrorCode::InvalidParametricCurve:
            return "InvalidParametricCurve";
        case ErrorCode::InvalidMluc:
            return "InvalidMluc";
        case ErrorCode::InvalidLutChannels:
            return "InvalidLutChannels";
        case ErrorCode::InvalidGridPoints:
            return "InvalidGridPoints";
        case ErrorCode::ClutElementOverflow:
            return "ClutElementOverflow";
        case ErrorCode::ClutByteOverflow:
            return "ClutByteOverflow";
        case ErrorCode::ClutLimitExceeded:
            return "ClutLimitExceeded";
        case ErrorCode::LutLengthExceedsTag:
            return "LutLengthExceedsTag";
        case ErrorCode::InvalidSubOffset:
            return "InvalidSubOffset";
        case ErrorCode::SubOffsetOverlap:
            return "SubOffsetOverlap";
    }
    return "Unknown";
}

namespace {

constexpr std::uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(a)) << 24U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 16U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 8U) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(d));
}

constexpr std::uint32_t kMagic = fourcc('a', 'c', 's', 'p');
constexpr std::uint32_t kXyz = fourcc('X', 'Y', 'Z', ' ');
constexpr std::uint32_t kLab = fourcc('L', 'a', 'b', ' ');
constexpr std::uint32_t kMft1 = fourcc('m', 'f', 't', '1');
constexpr std::uint32_t kMft2 = fourcc('m', 'f', 't', '2');
constexpr std::uint32_t kMab = fourcc('m', 'A', 'B', ' ');
constexpr std::uint32_t kMba = fourcc('m', 'B', 'A', ' ');
constexpr std::uint32_t kCurv = fourcc('c', 'u', 'r', 'v');
constexpr std::uint32_t kPara = fourcc('p', 'a', 'r', 'a');
constexpr std::uint32_t kMluc = fourcc('m', 'l', 'u', 'c');

constexpr std::uint64_t align4(std::uint64_t value) noexcept {
    return (value + UINT64_C(3)) & ~UINT64_C(3);
}

bool checked_add(std::uint64_t a, std::uint64_t b,
                 std::uint64_t& result) noexcept {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

bool checked_mul(std::uint64_t a, std::uint64_t b,
                 std::uint64_t& result) noexcept {
    if (a != 0U && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    result = a * b;
    return true;
}

std::uint8_t read_u8(const std::uint8_t* data, std::uint64_t offset) noexcept {
    return data[static_cast<std::size_t>(offset)];
}

std::uint16_t read_u16(const std::uint8_t* data,
                       std::uint64_t offset) noexcept {
    const auto i = static_cast<std::size_t>(offset);
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[i]) << 8U) |
        static_cast<std::uint16_t>(data[i + 1U]));
}

std::uint32_t read_u32(const std::uint8_t* data,
                       std::uint64_t offset) noexcept {
    const auto i = static_cast<std::size_t>(offset);
    return (static_cast<std::uint32_t>(data[i]) << 24U) |
           (static_cast<std::uint32_t>(data[i + 1U]) << 16U) |
           (static_cast<std::uint32_t>(data[i + 2U]) << 8U) |
           static_cast<std::uint32_t>(data[i + 3U]);
}

class Reader {
public:
    Reader(const std::uint8_t* data, std::uint64_t size) noexcept
        : data_(data), size_(size) {}

    bool contains(std::uint64_t offset, std::uint64_t length) const noexcept {
        return offset <= size_ && length <= size_ - offset;
    }

    std::uint8_t u8(std::uint64_t offset) const noexcept {
        return read_u8(data_, offset);
    }

    std::uint16_t u16(std::uint64_t offset) const noexcept {
        return read_u16(data_, offset);
    }

    std::uint32_t u32(std::uint64_t offset) const noexcept {
        return read_u32(data_, offset);
    }

    std::uint64_t size() const noexcept { return size_; }

private:
    const std::uint8_t* data_;
    std::uint64_t size_;
};

class TagReader {
public:
    TagReader(const std::uint8_t* profile, std::uint32_t tag_offset,
              std::uint32_t tag_size) noexcept
        : profile_(profile),
          tag_offset_(static_cast<std::uint64_t>(tag_offset)),
          tag_size_(static_cast<std::uint64_t>(tag_size)) {}

    bool contains(std::uint64_t relative_offset,
                  std::uint64_t length) const noexcept {
        return relative_offset <= tag_size_ &&
               length <= tag_size_ - relative_offset;
    }

    std::uint8_t u8(std::uint64_t relative_offset) const noexcept {
        return read_u8(profile_, tag_offset_ + relative_offset);
    }

    std::uint16_t u16(std::uint64_t relative_offset) const noexcept {
        return read_u16(profile_, tag_offset_ + relative_offset);
    }

    std::uint32_t u32(std::uint64_t relative_offset) const noexcept {
        return read_u32(profile_, tag_offset_ + relative_offset);
    }

    std::uint64_t size() const noexcept { return tag_size_; }

private:
    const std::uint8_t* profile_;
    std::uint64_t tag_offset_;
    std::uint64_t tag_size_;
};

struct TagRecord {
    std::uint32_t signature = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::size_t index = 0;
};

struct ParseIssue {
    ErrorCode code = ErrorCode::None;
    std::string message;
    std::uint64_t relative_offset = 0;
};

ParseIssue no_issue() {
    return {};
}

ParseIssue issue(ErrorCode code, std::string message,
                 std::uint64_t relative_offset = 0) {
    ParseIssue result;
    result.code = code;
    result.message = std::move(message);
    result.relative_offset = relative_offset;
    return result;
}

ValidationResult valid_result() {
    ValidationResult result;
    result.valid = true;
    result.error.code = ErrorCode::None;
    return result;
}

ValidationResult invalid_result(ErrorCode code, std::string message,
                                const TagRecord* tag = nullptr,
                                std::uint64_t absolute_offset = 0) {
    ValidationResult result;
    result.valid = false;
    result.error.code = code;
    result.error.message = std::move(message);
    if (tag != nullptr) {
        result.error.tag_index = tag->index;
        result.error.tag_signature = tag->signature;
        result.error.offset =
            static_cast<std::uint64_t>(tag->offset) + absolute_offset;
    }
    return result;
}

bool is_valid_device_class(std::uint32_t signature) noexcept {
    return signature == fourcc('s', 'c', 'n', 'r') ||
           signature == fourcc('m', 'n', 't', 'r') ||
           signature == fourcc('p', 'r', 't', 'r') ||
           signature == fourcc('l', 'i', 'n', 'k') ||
           signature == fourcc('s', 'p', 'a', 'c') ||
           signature == fourcc('a', 'b', 's', 't') ||
           signature == fourcc('n', 'm', 'c', 'l');
}

bool is_generic_n_color_space(std::uint32_t signature) noexcept {
    const auto channel = static_cast<std::uint8_t>(signature >> 24U);
    const auto c = static_cast<std::uint8_t>(signature >> 16U);
    const auto l = static_cast<std::uint8_t>(signature >> 8U);
    const auto r = static_cast<std::uint8_t>(signature);
    const bool digit = channel >= static_cast<std::uint8_t>('2') &&
                       channel <= static_cast<std::uint8_t>('9');
    const bool upper = channel >= static_cast<std::uint8_t>('A') &&
                       channel <= static_cast<std::uint8_t>('F');
    return (digit || upper) && c == static_cast<std::uint8_t>('C') &&
           l == static_cast<std::uint8_t>('L') &&
           r == static_cast<std::uint8_t>('R');
}

bool is_valid_data_color_space(std::uint32_t signature) noexcept {
    if (is_generic_n_color_space(signature)) {
        return true;
    }
    return signature == kXyz || signature == kLab ||
           signature == fourcc('L', 'u', 'v', ' ') ||
           signature == fourcc('Y', 'C', 'b', 'r') ||
           signature == fourcc('Y', 'x', 'y', ' ') ||
           signature == fourcc('R', 'G', 'B', ' ') ||
           signature == fourcc('G', 'R', 'A', 'Y') ||
           signature == fourcc('H', 'S', 'V', ' ') ||
           signature == fourcc('H', 'L', 'S', ' ') ||
           signature == fourcc('C', 'M', 'Y', 'K') ||
           signature == fourcc('C', 'M', 'Y', ' ') ||
           signature == fourcc('n', 'm', 'c', 'l');
}

bool is_valid_pcs(std::uint32_t signature) noexcept {
    return signature == kXyz || signature == kLab;
}

bool parse_curve_length(const TagReader& reader, std::uint64_t relative_offset,
                        std::uint64_t& length, ParseIssue& error) {
    if (!reader.contains(relative_offset, UINT64_C(8))) {
        error = issue(ErrorCode::CurveTruncated,
                      "curve type header is truncated", relative_offset);
        return false;
    }

    const std::uint32_t type = reader.u32(relative_offset);
    if (type == kCurv) {
        if (!reader.contains(relative_offset, UINT64_C(12))) {
            error = issue(ErrorCode::CurveTruncated,
                          "curv count field is truncated", relative_offset);
            return false;
        }
        const std::uint32_t count = reader.u32(relative_offset + UINT64_C(8));
        if (count == 0U) {
            length = UINT64_C(12);
        } else if (count == 1U) {
            length = UINT64_C(14);
        } else {
            std::uint64_t table_bytes = 0;
            if (!checked_mul(static_cast<std::uint64_t>(count), UINT64_C(2),
                             table_bytes) ||
                !checked_add(UINT64_C(12), table_bytes, length)) {
                error = issue(ErrorCode::CurveTruncated,
                              "curv table length overflows", relative_offset);
                return false;
            }
        }
        if (!reader.contains(relative_offset, length)) {
            error = issue(ErrorCode::CurveTruncated,
                          "curv table extends beyond the tag", relative_offset);
            return false;
        }
        return true;
    }

    if (type == kPara) {
        if (!reader.contains(relative_offset, UINT64_C(12))) {
            error = issue(ErrorCode::InvalidParametricCurve,
                          "para function header is truncated", relative_offset);
            return false;
        }
        const std::uint16_t function_type =
            reader.u16(relative_offset + UINT64_C(8));
        std::uint64_t parameter_count = 0;
        switch (function_type) {
            case 0:
                parameter_count = 1;
                break;
            case 1:
                parameter_count = 3;
                break;
            case 2:
                parameter_count = 4;
                break;
            case 3:
                parameter_count = 5;
                break;
            case 4:
                parameter_count = 7;
                break;
            default:
                error = issue(ErrorCode::InvalidParametricCurve,
                              "para funcType must be in the range 0..4",
                              relative_offset);
                return false;
        }

        std::uint64_t parameter_bytes = 0;
        if (!checked_mul(parameter_count, UINT64_C(4), parameter_bytes) ||
            !checked_add(UINT64_C(12), parameter_bytes, length)) {
            error = issue(ErrorCode::InvalidParametricCurve,
                          "para parameter length overflows", relative_offset);
            return false;
        }
        if (!reader.contains(relative_offset, length)) {
            error = issue(ErrorCode::InvalidParametricCurve,
                          "para parameters extend beyond the tag",
                          relative_offset);
            return false;
        }
        return true;
    }

    error = issue(ErrorCode::UnsupportedCurveType,
                  "embedded curve type is neither curv nor para",
                  relative_offset);
    return false;
}

bool parse_curve_list(const TagReader& reader, std::uint64_t start,
                      std::uint32_t curve_count, std::uint64_t& span_end,
                      ParseIssue& error) {
    if (curve_count == 0U) {
        error = issue(ErrorCode::InvalidLutChannels,
                      "mAB curve list has zero channels", start);
        return false;
    }
    if (!reader.contains(start, UINT64_C(1))) {
        error = issue(ErrorCode::InvalidSubOffset,
                      "mAB curve list offset is outside the tag", start);
        return false;
    }

    std::uint64_t cursor = start;
    for (std::uint32_t index = 0; index < curve_count; ++index) {
        std::uint64_t curve_length = 0;
        if (!parse_curve_length(reader, cursor, curve_length, error)) {
            return false;
        }
        if (!checked_add(cursor, curve_length, cursor)) {
            error = issue(ErrorCode::CurveTruncated,
                          "mAB curve list length overflows", start);
            return false;
        }
        if (index + 1U < curve_count) {
            const std::uint64_t aligned = align4(cursor);
            if (aligned < cursor || !reader.contains(aligned, UINT64_C(1))) {
                error = issue(ErrorCode::InvalidSubOffset,
                              "mAB curve list crosses the tag boundary", start);
                return false;
            }
            cursor = aligned;
        }
    }

    // ICC v4 embedded curve structures are aligned to four bytes. Include
    // available trailing alignment in the occupied span so a following
    // substructure cannot hide in that padding.
    const std::uint64_t aligned_end = align4(cursor);
    if (aligned_end >= cursor && aligned_end <= reader.size()) {
        cursor = aligned_end;
    }
    span_end = cursor;
    return true;
}

bool checked_clut_limits(std::uint64_t elements, std::uint64_t bytes,
                         const ValidationOptions& options,
                         ParseIssue& error, std::uint64_t relative_offset) {
    if (elements > options.max_clut_elements) {
        error = issue(ErrorCode::ClutLimitExceeded,
                      "CLUT element count exceeds the configured limit",
                      relative_offset);
        return false;
    }
    if (bytes > options.max_clut_bytes) {
        error = issue(ErrorCode::ClutLimitExceeded,
                      "CLUT byte count exceeds the configured limit",
                      relative_offset);
        return false;
    }
    return true;
}

ParseIssue validate_mft(const TagReader& reader,
                        const ValidationOptions& options,
                        std::uint32_t precision) {
    if (reader.size() < UINT64_C(48)) {
        return issue(ErrorCode::LutLengthExceedsTag,
                     "LUT tag is shorter than its 48-byte header");
    }

    const std::uint32_t input_channels = reader.u8(UINT64_C(8));
    const std::uint32_t output_channels = reader.u8(UINT64_C(9));
    if (input_channels < 1U || input_channels > 15U ||
        output_channels < 1U || output_channels > 15U) {
        return issue(ErrorCode::InvalidLutChannels,
                     "LUT input and output channel counts must be 1..15");
    }

    const std::uint32_t grid_points =
        precision == 1U ? static_cast<std::uint32_t>(reader.u8(UINT64_C(10)))
                        : static_cast<std::uint32_t>(reader.u16(UINT64_C(10)));
    if (grid_points < 2U || grid_points > 255U) {
        return issue(ErrorCode::InvalidGridPoints,
                     "LUT grid point count must be 2..255");
    }

    std::uint64_t grid_product = 1;
    for (std::uint32_t dimension = 0; dimension < input_channels;
         ++dimension) {
        if (!checked_mul(grid_product, static_cast<std::uint64_t>(grid_points),
                         grid_product)) {
            return issue(ErrorCode::ClutElementOverflow,
                         "LUT grid product overflows 64 bits");
        }
    }

    std::uint64_t clut_elements = 0;
    if (!checked_mul(static_cast<std::uint64_t>(output_channels),
                     grid_product, clut_elements)) {
        return issue(ErrorCode::ClutElementOverflow,
                     "LUT CLUT element count overflows 64 bits");
    }
    std::uint64_t clut_bytes = 0;
    if (!checked_mul(clut_elements, static_cast<std::uint64_t>(precision),
                     clut_bytes)) {
        return issue(ErrorCode::ClutByteOverflow,
                     "LUT CLUT byte count overflows 64 bits");
    }

    ParseIssue limit_error;
    if (!checked_clut_limits(clut_elements, clut_bytes, options, limit_error,
                             UINT64_C(48))) {
        return limit_error;
    }

    const std::uint64_t table_bytes =
        static_cast<std::uint64_t>(256U) *
        static_cast<std::uint64_t>(precision);
    std::uint64_t total = UINT64_C(48);
    std::uint64_t input_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(input_channels), table_bytes,
                     input_bytes) ||
        !checked_add(total, input_bytes, total) ||
        !checked_add(total, clut_bytes, total)) {
        return issue(ErrorCode::LutLengthExceedsTag,
                     "LUT total length overflows 64 bits");
    }
    std::uint64_t output_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(output_channels), table_bytes,
                     output_bytes) ||
        !checked_add(total, output_bytes, total)) {
        return issue(ErrorCode::LutLengthExceedsTag,
                     "LUT total length overflows 64 bits");
    }

    if (total > reader.size()) {
        return issue(ErrorCode::LutLengthExceedsTag,
                     "input tables, CLUT and output tables exceed the tag size");
    }
    return no_issue();
}

ParseIssue validate_mab(const TagReader& reader,
                        const ValidationOptions& options,
                        bool b_to_a) {
    if (reader.size() < UINT64_C(32)) {
        return issue(ErrorCode::InvalidSubOffset,
                     "mAB/mBA header is shorter than 32 bytes");
    }

    const std::uint32_t input_channels = reader.u8(UINT64_C(8));
    const std::uint32_t output_channels = reader.u8(UINT64_C(9));
    if (input_channels < 1U || input_channels > 15U ||
        output_channels < 1U || output_channels > 15U) {
        return issue(ErrorCode::InvalidLutChannels,
                     "mAB/mBA input and output channel counts must be 1..15");
    }

    std::array<std::uint32_t, 5> offsets{};
    for (std::size_t index = 0; index < offsets.size(); ++index) {
        offsets[index] = reader.u32(UINT64_C(12) +
                                    static_cast<std::uint64_t>(index) *
                                        UINT64_C(4));
    }

    for (const std::uint32_t offset : offsets) {
        if (offset == 0U) {
            continue;
        }
        if ((offset & 3U) != 0U) {
            return issue(ErrorCode::InvalidSubOffset,
                         "mAB/mBA substructure offset is not 4-byte aligned",
                         offset);
        }
        if (offset < 32U || static_cast<std::uint64_t>(offset) >= reader.size()) {
            return issue(ErrorCode::InvalidSubOffset,
                         "mAB/mBA substructure offset is outside the tag",
                         offset);
        }
    }
    for (std::size_t left = 0; left < offsets.size(); ++left) {
        if (offsets[left] == 0U) {
            continue;
        }
        for (std::size_t right = left + 1U; right < offsets.size(); ++right) {
            if (offsets[left] == offsets[right]) {
                return issue(ErrorCode::SubOffsetOverlap,
                             "mAB/mBA substructures share the same offset",
                             offsets[left]);
            }
        }
    }

    struct Span {
        std::uint64_t start = 0;
        std::uint64_t end = 0;
    };
    std::vector<Span> spans;
    spans.reserve(5U);

    const std::uint32_t a_curves =
        b_to_a ? output_channels : input_channels;
    const std::uint32_t b_curves =
        b_to_a ? input_channels : output_channels;
    const std::uint32_t m_curves =
        b_to_a ? input_channels : output_channels;

    // Offsets: B curves, matrix, M curves, CLUT, A curves.
    if (offsets[0] != 0U) {
        std::uint64_t end = 0;
        ParseIssue error;
        if (!parse_curve_list(reader, offsets[0], b_curves, end, error)) {
            return error;
        }
        spans.push_back({offsets[0], end});
    }

    if (offsets[1] != 0U) {
        std::uint64_t end = 0;
        if (!checked_add(static_cast<std::uint64_t>(offsets[1]),
                         UINT64_C(48), end) ||
            end > reader.size()) {
            return issue(ErrorCode::InvalidSubOffset,
                         "mAB/mBA matrix extends beyond the tag", offsets[1]);
        }
        spans.push_back({offsets[1], end});
    }

    if (offsets[2] != 0U) {
        std::uint64_t end = 0;
        ParseIssue error;
        if (!parse_curve_list(reader, offsets[2], m_curves, end, error)) {
            return error;
        }
        spans.push_back({offsets[2], end});
    }

    if (offsets[3] != 0U) {
        const std::uint64_t clut_offset = offsets[3];
        const std::uint64_t prefix =
            static_cast<std::uint64_t>(input_channels) + UINT64_C(4);
        if (!reader.contains(clut_offset, prefix)) {
            return issue(ErrorCode::InvalidSubOffset,
                         "mAB/mBA CLUT header extends beyond the tag",
                         clut_offset);
        }

        std::uint64_t grid_product = 1;
        for (std::uint32_t dimension = 0; dimension < input_channels;
             ++dimension) {
            const std::uint32_t grid_points =
                reader.u8(clut_offset + static_cast<std::uint64_t>(dimension));
            if (grid_points < 2U) {
                return issue(ErrorCode::InvalidGridPoints,
                             "mAB/mBA CLUT grid points must be at least 2",
                             clut_offset + static_cast<std::uint64_t>(dimension));
            }
            if (!checked_mul(grid_product,
                             static_cast<std::uint64_t>(grid_points),
                             grid_product)) {
                return issue(ErrorCode::ClutElementOverflow,
                             "mAB/mBA CLUT grid product overflows 64 bits",
                             clut_offset);
            }
        }

        const std::uint32_t precision =
            reader.u8(clut_offset + static_cast<std::uint64_t>(input_channels));
        if (precision != 1U && precision != 2U) {
            return issue(ErrorCode::InvalidGridPoints,
                         "mAB/mBA CLUT precision must be 1 or 2",
                         clut_offset + static_cast<std::uint64_t>(input_channels));
        }

        std::uint64_t elements = 0;
        if (!checked_mul(static_cast<std::uint64_t>(output_channels),
                         grid_product, elements)) {
            return issue(ErrorCode::ClutElementOverflow,
                         "mAB/mBA CLUT element count overflows 64 bits",
                         clut_offset);
        }
        std::uint64_t bytes = 0;
        if (!checked_mul(elements, static_cast<std::uint64_t>(precision),
                         bytes)) {
            return issue(ErrorCode::ClutByteOverflow,
                         "mAB/mBA CLUT byte count overflows 64 bits",
                         clut_offset);
        }

        ParseIssue limit_error;
        if (!checked_clut_limits(elements, bytes, options, limit_error,
                                 clut_offset)) {
            return limit_error;
        }

        std::uint64_t end = 0;
        if (!checked_add(clut_offset, prefix, end) ||
            !checked_add(end, bytes, end) || end > reader.size()) {
            return issue(ErrorCode::InvalidSubOffset,
                         "mAB/mBA CLUT extends beyond the tag", clut_offset);
        }
        spans.push_back({clut_offset, align4(end)});
    }

    if (offsets[4] != 0U) {
        std::uint64_t end = 0;
        ParseIssue error;
        if (!parse_curve_list(reader, offsets[4], a_curves, end, error)) {
            return error;
        }
        spans.push_back({offsets[4], end});
    }

    std::sort(spans.begin(), spans.end(),
              [](const Span& lhs, const Span& rhs) {
                  if (lhs.start != rhs.start) {
                      return lhs.start < rhs.start;
                  }
                  return lhs.end < rhs.end;
              });

    std::uint64_t farthest_end = 0;
    bool have_span = false;
    for (const Span& span : spans) {
        if (have_span && span.start < farthest_end) {
            return issue(ErrorCode::SubOffsetOverlap,
                         "mAB/mBA substructures overlap", span.start);
        }
        if (!have_span || span.end > farthest_end) {
            farthest_end = span.end;
        }
        have_span = true;
    }

    return no_issue();
}

ParseIssue validate_mluc(const TagReader& reader) {
    if (reader.size() < UINT64_C(16)) {
        return issue(ErrorCode::InvalidMluc,
                     "mluc header is shorter than 16 bytes");
    }

    const std::uint32_t record_count = reader.u32(UINT64_C(8));
    const std::uint32_t record_size = reader.u32(UINT64_C(12));
    if (record_size < 12U) {
        return issue(ErrorCode::InvalidMluc,
                     "mluc record size must be at least 12 bytes");
    }

    std::uint64_t table_bytes = 0;
    if (!checked_mul(static_cast<std::uint64_t>(record_count),
                     static_cast<std::uint64_t>(record_size), table_bytes) ||
        !reader.contains(UINT64_C(16), table_bytes)) {
        return issue(ErrorCode::InvalidMluc,
                     "mluc record table extends beyond the tag");
    }

    for (std::uint32_t index = 0; index < record_count; ++index) {
        const std::uint64_t record_offset =
            UINT64_C(16) + static_cast<std::uint64_t>(index) *
                               static_cast<std::uint64_t>(record_size);
        const std::uint32_t string_length =
            reader.u32(record_offset + UINT64_C(4));
        const std::uint32_t string_offset =
            reader.u32(record_offset + UINT64_C(8));
        if ((string_length & 1U) != 0U) {
            return issue(ErrorCode::InvalidMluc,
                         "mluc string length is not an even UTF-16BE length",
                         record_offset + UINT64_C(4));
        }

        std::uint64_t string_end = 0;
        if (!checked_add(static_cast<std::uint64_t>(string_offset),
                         static_cast<std::uint64_t>(string_length),
                         string_end) ||
            string_end > reader.size()) {
            return issue(ErrorCode::InvalidMluc,
                         "mluc string range extends beyond the tag",
                         record_offset + UINT64_C(8));
        }
    }

    return no_issue();
}

ParseIssue validate_payload(const std::uint8_t* profile,
                            const TagRecord& tag,
                            const ValidationOptions& options) {
    TagReader reader(profile, tag.offset, tag.size);
    const std::uint32_t type = reader.u32(0);

    switch (type) {
        case kMft1:
            return validate_mft(reader, options, 1U);
        case kMft2:
            return validate_mft(reader, options, 2U);
        case kMab:
            return validate_mab(reader, options, false);
        case kMba:
            return validate_mab(reader, options, true);
        case kCurv:
        case kPara: {
            std::uint64_t length = 0;
            ParseIssue error;
            if (!parse_curve_length(reader, 0, length, error)) {
                if (error.relative_offset != 0U) {
                    error.relative_offset = 0;
                }
                return error;
            }
            return no_issue();
        }
        case kMluc:
            return validate_mluc(reader);
        default:
            // Unknown tag data remains opaque, but its type header and full
            // range were already checked by the tag-table validator.
            return no_issue();
    }
}

}  // namespace

ValidationResult validate_profile(const std::uint8_t* data,
                                  std::size_t size,
                                  const ValidationOptions& options) {
    if (data == nullptr) {
        return invalid_result(ErrorCode::NullInput,
                              "profile pointer is null");
    }
    if (size < 128U) {
        return invalid_result(ErrorCode::ProfileTooSmall,
                              "profile is shorter than the 128-byte header");
    }
    if (size > static_cast<std::size_t>(
                   std::numeric_limits<std::uint32_t>::max())) {
        return invalid_result(ErrorCode::ProfileTooLarge,
                              "profile is larger than a 32-bit ProfileSize");
    }

    const Reader reader(data, static_cast<std::uint64_t>(size));
    const std::uint32_t profile_size = reader.u32(0);
    if (static_cast<std::uint64_t>(profile_size) !=
        static_cast<std::uint64_t>(size)) {
        return invalid_result(
            ErrorCode::ProfileSizeMismatch,
            "ProfileSize does not exactly match the input byte length");
    }
    if (reader.u32(UINT64_C(36)) != kMagic) {
        return invalid_result(ErrorCode::BadMagic,
                              "profile magic at offset 36 is not 'acsp'");
    }

    const std::uint8_t major_version = reader.u8(UINT64_C(8));
    if (major_version != 2U && major_version != 4U) {
        return invalid_result(ErrorCode::UnsupportedVersion,
                              "ICC major version must be 2 or 4");
    }
    if (!is_valid_device_class(reader.u32(UINT64_C(12)))) {
        return invalid_result(ErrorCode::InvalidDeviceClass,
                              "device class is not an ICC profile class");
    }
    if (!is_valid_data_color_space(reader.u32(UINT64_C(16)))) {
        return invalid_result(ErrorCode::InvalidColorSpace,
                              "data color space signature is invalid");
    }
    if (!is_valid_pcs(reader.u32(UINT64_C(20)))) {
        return invalid_result(ErrorCode::InvalidPcs,
                              "PCS must be 'XYZ ' or 'Lab '");
    }

    if (!reader.contains(UINT64_C(128), UINT64_C(4))) {
        return invalid_result(ErrorCode::InvalidTagCount,
                              "TagCount field is truncated");
    }
    const std::uint32_t tag_count = reader.u32(UINT64_C(128));
    const std::uint64_t table_bytes =
        static_cast<std::uint64_t>(tag_count) * UINT64_C(12);
    std::uint64_t table_end = 0;
    if (!checked_add(UINT64_C(132), table_bytes, table_end) ||
        table_end > reader.size()) {
        return invalid_result(ErrorCode::TagTableOutOfBounds,
                              "tag table extends beyond ProfileSize");
    }
    if ((table_end & UINT64_C(3)) != 0U) {
        return invalid_result(ErrorCode::InvalidTagCount,
                              "tag table end is not 4-byte aligned");
    }

    std::vector<TagRecord> tags;
    tags.reserve(static_cast<std::size_t>(tag_count));
    std::vector<std::pair<std::uint32_t, std::size_t>> signatures;
    signatures.reserve(static_cast<std::size_t>(tag_count));

    for (std::uint32_t index = 0; index < tag_count; ++index) {
        const std::uint64_t entry_offset =
            UINT64_C(132) + static_cast<std::uint64_t>(index) * UINT64_C(12);
        TagRecord tag;
        tag.signature = reader.u32(entry_offset);
        tag.offset = reader.u32(entry_offset + UINT64_C(4));
        tag.size = reader.u32(entry_offset + UINT64_C(8));
        tag.index = static_cast<std::size_t>(index);

        if (tag.offset < table_end) {
            return invalid_result(
                ErrorCode::TagOffsetBeforeTagTable,
                "tag offset points into the header or tag table", &tag);
        }
        if ((tag.offset & 3U) != 0U) {
            return invalid_result(ErrorCode::TagOffsetUnaligned,
                                  "tag offset is not 4-byte aligned", &tag);
        }
        if (tag.size < 8U) {
            return invalid_result(
                ErrorCode::TagSizeTooSmall,
                "tag size is smaller than its 8-byte type header", &tag);
        }

        const std::uint64_t tag_offset = static_cast<std::uint64_t>(tag.offset);
        const std::uint64_t tag_size = static_cast<std::uint64_t>(tag.size);
        if (tag_offset >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::uint32_t>::max()) -
                tag_size) {
            return invalid_result(ErrorCode::TagRangeOverflow,
                                  "tag offset plus size overflows 32 bits",
                                  &tag);
        }
        if (tag_offset + tag_size > reader.size()) {
            return invalid_result(ErrorCode::TagOutOfBounds,
                                  "tag range extends beyond ProfileSize", &tag);
        }

        signatures.emplace_back(tag.signature, tag.index);
        tags.push_back(tag);
    }

    std::sort(signatures.begin(), signatures.end());
    for (std::size_t index = 1; index < signatures.size(); ++index) {
        if (signatures[index - 1U].first == signatures[index].first) {
            const std::size_t tag_index = signatures[index].second;
            return invalid_result(ErrorCode::DuplicateTagSignature,
                                  "duplicate tag signature is not allowed",
                                  &tags[tag_index]);
        }
    }

    struct Interval {
        std::uint64_t start = 0;
        std::uint64_t end = 0;
        std::size_t tag_index = 0;
    };
    std::vector<Interval> intervals;
    intervals.reserve(tags.size());
    for (const TagRecord& tag : tags) {
        const std::uint64_t start = static_cast<std::uint64_t>(tag.offset);
        intervals.push_back(
            {start, start + static_cast<std::uint64_t>(tag.size), tag.index});
    }
    std::sort(intervals.begin(), intervals.end(),
              [](const Interval& lhs, const Interval& rhs) {
                  if (lhs.start != rhs.start) {
                      return lhs.start < rhs.start;
                  }
                  if (lhs.end != rhs.end) {
                      return lhs.end < rhs.end;
                  }
                  return lhs.tag_index < rhs.tag_index;
              });

    std::uint64_t previous_start = 0;
    std::uint64_t previous_end = 0;
    std::uint64_t farthest_end = 0;
    bool have_interval = false;
    for (const Interval& interval : intervals) {
        if (have_interval && interval.start == previous_start &&
            interval.end == previous_end) {
            continue;  // The ICC spec permits exact (offset, size) sharing.
        }
        if (have_interval && interval.start < farthest_end) {
            const TagRecord& tag = tags[interval.tag_index];
            return invalid_result(
                ErrorCode::PartialTagOverlap,
                "tag ranges partially overlap; only exact sharing is allowed",
                &tag, interval.start - static_cast<std::uint64_t>(tag.offset));
        }
        previous_start = interval.start;
        previous_end = interval.end;
        if (!have_interval || interval.end > farthest_end) {
            farthest_end = interval.end;
        }
        have_interval = true;
    }

    for (const TagRecord& tag : tags) {
        const ParseIssue payload_issue =
            validate_payload(data, tag, options);
        if (payload_issue.code != ErrorCode::None) {
            return invalid_result(payload_issue.code, payload_issue.message,
                                  &tag, payload_issue.relative_offset);
        }
    }

    return valid_result();
}

}  // namespace icc
