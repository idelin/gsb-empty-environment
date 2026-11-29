#include "axml_audit.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace axml_audit {
namespace {

constexpr std::uint16_t kResStringPoolType = 0x0001U;
constexpr std::uint16_t kResXmlType = 0x0003U;
constexpr std::uint16_t kResXmlStartNamespaceType = 0x0100U;
constexpr std::uint16_t kResXmlEndNamespaceType = 0x0101U;
constexpr std::uint16_t kResXmlStartElementType = 0x0102U;
constexpr std::uint16_t kResXmlEndElementType = 0x0103U;
constexpr std::uint16_t kResXmlCdataType = 0x0104U;
constexpr std::uint16_t kResXmlResourceMapType = 0x0180U;

constexpr std::uint32_t kNoIndex = 0xFFFFFFFFU;
constexpr std::uint32_t kUtf8Flag = 1U << 8U;
constexpr std::uint8_t kTypeString = 0x03U;
constexpr std::uint8_t kTypeIntDec = 0x10U;
constexpr std::uint8_t kTypeIntHex = 0x11U;
constexpr std::uint8_t kTypeIntBoolean = 0x12U;

constexpr std::size_t kChunkHeaderSize = 8U;
constexpr std::size_t kXmlNodeBaseHeaderSize = 16U;

constexpr const char* kAndroidNamespace =
    "http://schemas.android.com/apk/res/android";

bool checked_add(std::size_t lhs, std::size_t rhs, std::size_t& result) {
    if (lhs > std::numeric_limits<std::size_t>::max() - rhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

bool checked_mul(std::size_t lhs, std::size_t rhs, std::size_t& result) {
    if (lhs != 0U && rhs > std::numeric_limits<std::size_t>::max() / lhs) {
        return false;
    }
    result = lhs * rhs;
    return true;
}

std::string trim_ascii(std::string value) {
    std::size_t begin = 0U;
    while (begin < value.size() &&
           std::isspace(static_cast<unsigned char>(value[begin])) != 0) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(value[end - 1U])) != 0) {
        --end;
    }
    return value.substr(begin, end - begin);
}

bool parse_boolean_text(const std::string& value, bool& parsed) {
    const std::string text = trim_ascii(value);
    if (text == "true" || text == "TRUE" || text == "True" || text == "1") {
        parsed = true;
        return true;
    }
    if (text == "false" || text == "FALSE" || text == "False" || text == "0") {
        parsed = false;
        return true;
    }
    return false;
}

const char* canonical_framework_attribute(std::uint32_t resource_id) {
    switch (resource_id) {
        case kAndroidAttrName:
            return "name";
        case kAndroidAttrDebuggable:
            return "debuggable";
        case kAndroidAttrExported:
            return "exported";
        case kAndroidAttrAllowBackup:
            return "allowBackup";
        default:
            return nullptr;
    }
}

bool is_known_framework_attribute_name(const std::string& name) {
    return name == "name" || name == "debuggable" || name == "exported" ||
           name == "allowBackup";
}

bool is_sensitive_boolean_attribute(std::uint32_t resource_id,
                                    const std::string& namespace_uri,
                                    const std::string& name) {
    if (resource_id == kAndroidAttrDebuggable ||
        resource_id == kAndroidAttrExported ||
        resource_id == kAndroidAttrAllowBackup) {
        return true;
    }
    return namespace_uri == kAndroidNamespace &&
           (name == "debuggable" || name == "exported" ||
            name == "allowBackup");
}

class Parser {
public:
    Parser(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    AuditResult run() {
        if (data_ == nullptr || size_ < kChunkHeaderSize) {
            fail(IssueCode::input_too_small, 0U,
                 "input does not contain a complete chunk header");
            return std::move(result_);
        }

        std::uint16_t type = 0U;
        std::uint16_t header_size = 0U;
        std::uint32_t total_size = 0U;
        if (!read_u16(0U, type) || !read_u16(2U, header_size) ||
            !read_u32(4U, total_size)) {
            fail(IssueCode::chunk_header_truncated, 0U,
                 "top-level chunk header is truncated");
            return std::move(result_);
        }
        if (type != kResXmlType) {
            fail(IssueCode::top_level_type_mismatch, 0U,
                 "top-level chunk is not RES_XML_TYPE");
        }
        if (header_size != kChunkHeaderSize) {
            fail(IssueCode::top_level_header_size_mismatch, 0U,
                 "RES_XML_TYPE headerSize must be exactly 8");
        }
        if (static_cast<std::size_t>(total_size) != size_) {
            fail(IssueCode::top_level_size_mismatch, 0U,
                 "RES_XML_TYPE size does not equal the complete input size");
        }
        if (size_ % 4U != 0U) {
            fail(IssueCode::chunk_alignment_invalid, 0U,
                 "top-level chunk is not 4-byte aligned");
        }
        if (!result_.issues.empty()) {
            return std::move(result_);
        }

        bool saw_string_pool = false;
        bool saw_resource_map = false;
        bool saw_xml_node = false;
        std::size_t offset = kChunkHeaderSize;

        while (offset < size_) {
            if (size_ - offset < kChunkHeaderSize) {
                fail(IssueCode::chunk_header_truncated, offset,
                     "trailing bytes cannot form a child chunk header");
                return std::move(result_);
            }
            if (offset % 4U != 0U) {
                fail(IssueCode::chunk_alignment_invalid, offset,
                     "child chunk start is not 4-byte aligned");
                return std::move(result_);
            }

            std::uint16_t child_type = 0U;
            std::uint16_t child_header_size = 0U;
            std::uint32_t child_size = 0U;
            if (!read_u16(offset, child_type) ||
                !read_u16(offset + 2U, child_header_size) ||
                !read_u32(offset + 4U, child_size)) {
                fail(IssueCode::chunk_header_truncated, offset,
                     "child chunk header is truncated");
                return std::move(result_);
            }
            if (!validate_chunk_header(offset, child_header_size, child_size)) {
                return std::move(result_);
            }

            const std::size_t child_size_size_t =
                static_cast<std::size_t>(child_size);
            const std::size_t child_header_size_size_t =
                static_cast<std::size_t>(child_header_size);

            switch (child_type) {
                case kResStringPoolType:
                    if (saw_string_pool) {
                        fail(IssueCode::duplicate_string_pool, offset,
                             "multiple RES_STRING_POOL_TYPE chunks");
                        return std::move(result_);
                    }
                    if (saw_xml_node) {
                        fail(IssueCode::chunk_layout_mismatch, offset,
                             "string pool appears after XML nodes");
                        return std::move(result_);
                    }
                    if (!parse_string_pool(offset, child_header_size_size_t,
                                           child_size_size_t)) {
                        return std::move(result_);
                    }
                    saw_string_pool = true;
                    break;

                case kResXmlResourceMapType:
                    if (saw_resource_map) {
                        fail(IssueCode::resource_map_invalid, offset,
                             "duplicate RES_XML_RESOURCE_MAP_TYPE chunk");
                        return std::move(result_);
                    }
                    if (!saw_string_pool) {
                        fail(IssueCode::resource_map_before_string_pool, offset,
                             "resource map appears before the string pool");
                        return std::move(result_);
                    }
                    if (saw_xml_node) {
                        fail(IssueCode::resource_map_after_xml_nodes, offset,
                             "resource map appears after XML nodes");
                        return std::move(result_);
                    }
                    if (!parse_resource_map(offset, child_header_size_size_t,
                                            child_size_size_t)) {
                        return std::move(result_);
                    }
                    saw_resource_map = true;
                    break;

                case kResXmlStartNamespaceType:
                case kResXmlEndNamespaceType:
                case kResXmlStartElementType:
                case kResXmlEndElementType:
                case kResXmlCdataType:
                    if (!saw_string_pool) {
                        fail(IssueCode::missing_string_pool, offset,
                             "XML node appears without a string pool");
                        return std::move(result_);
                    }
                    saw_xml_node = true;
                    if (!parse_xml_node(child_type, offset,
                                        child_header_size_size_t,
                                        child_size_size_t)) {
                        return std::move(result_);
                    }
                    break;

                default:
                    fail(IssueCode::unknown_chunk_type, offset,
                         "unsupported AXML child chunk type");
                    return std::move(result_);
            }

            if (!checked_add(offset, child_size_size_t, offset)) {
                fail(IssueCode::chunk_arithmetic_overflow, offset,
                     "child chunk offset addition overflowed");
                return std::move(result_);
            }
            if (offset > size_) {
                fail(IssueCode::chunk_layout_mismatch, offset,
                     "child chunks exceed the parent chunk");
                return std::move(result_);
            }
        }

        if (!saw_string_pool) {
            fail(IssueCode::missing_string_pool, size_,
                 "RES_XML_TYPE does not contain a string pool");
        }
        if (!root_seen_) {
            fail(IssueCode::missing_root, size_, "manifest has no root element");
        }
        if (!elements_.empty()) {
            fail(IssueCode::xml_unclosed_element, elements_.back().offset,
                 "element remains open at end of document");
        }
        if (!namespaces_.empty()) {
            fail(IssueCode::xml_unclosed_namespace, namespaces_.back().offset,
                 "namespace remains open at end of document");
        }
        return std::move(result_);
    }

private:
    struct NamespaceFrame {
        std::string prefix;
        std::string uri;
        std::size_t offset;
    };

    struct ElementFrame {
        std::string namespace_uri;
        std::string name;
        std::size_t offset;
    };

    struct AttributeData {
        AttributeView view;
        std::uint32_t name_index;
        std::uint32_t namespace_index;
        std::uint32_t raw_index;
        bool has_raw;
        bool typed_is_string;
        std::string typed_string;
    };

    void fail(IssueCode code, std::size_t offset, std::string message) {
        result_.issues.push_back(
            Issue{code, offset, std::move(message)});
    }

    bool read_u8(std::size_t offset, std::uint8_t& value) const {
        if (offset >= size_) {
            return false;
        }
        value = data_[offset];
        return true;
    }

    bool read_u16(std::size_t offset, std::uint16_t& value) const {
        if (offset > size_ || size_ - offset < 2U) {
            return false;
        }
        value = static_cast<std::uint16_t>(data_[offset]) |
                static_cast<std::uint16_t>(
                    static_cast<std::uint16_t>(data_[offset + 1U]) << 8U);
        return true;
    }

    bool read_u32(std::size_t offset, std::uint32_t& value) const {
        if (offset > size_ || size_ - offset < 4U) {
            return false;
        }
        value = static_cast<std::uint32_t>(data_[offset]) |
                (static_cast<std::uint32_t>(data_[offset + 1U]) << 8U) |
                (static_cast<std::uint32_t>(data_[offset + 2U]) << 16U) |
                (static_cast<std::uint32_t>(data_[offset + 3U]) << 24U);
        return true;
    }

    bool validate_chunk_header(std::size_t offset, std::uint16_t header_size,
                               std::uint32_t chunk_size) {
        const std::size_t header = static_cast<std::size_t>(header_size);
        const std::size_t chunk = static_cast<std::size_t>(chunk_size);
        if (header < kChunkHeaderSize) {
            fail(IssueCode::chunk_header_size_invalid, offset,
                 "chunk headerSize is smaller than 8");
            return false;
        }
        if (chunk < header) {
            fail(IssueCode::chunk_size_invalid, offset,
                 "chunk size is smaller than headerSize");
            return false;
        }
        if (header % 4U != 0U || chunk % 4U != 0U) {
            fail(IssueCode::chunk_alignment_invalid, offset,
                 "chunk headerSize and size must be 4-byte aligned");
            return false;
        }
        std::size_t end = 0U;
        if (!checked_add(offset, chunk, end)) {
            fail(IssueCode::chunk_arithmetic_overflow, offset,
                 "chunk size addition overflowed");
            return false;
        }
        if (end > size_) {
            fail(IssueCode::chunk_layout_mismatch, offset,
                 "chunk extends past its parent chunk");
            return false;
        }
        return true;
    }

    bool check_zero_extension(std::size_t offset, std::size_t begin,
                              std::size_t end, const char* what) {
        if (begin > end) {
            fail(IssueCode::chunk_arithmetic_overflow, offset,
                 "invalid extension header bounds");
            return false;
        }
        for (std::size_t current = begin; current < end; ++current) {
            if (data_[current] != 0U) {
                fail(IssueCode::extension_header_nonzero, offset,
                     std::string(what) +
                         " has non-zero bytes in its extension header");
                return false;
            }
        }
        return true;
    }

    bool decode_utf8_length(std::size_t& position, std::size_t limit,
                            std::size_t& value) {
        if (position >= limit) {
            fail(IssueCode::string_pool_invalid_utf8, position,
                 "truncated UTF-8 length prefix");
            return false;
        }
        const std::uint8_t first = data_[position];
        ++position;
        if ((first & 0x80U) == 0U) {
            value = static_cast<std::size_t>(first);
            return true;
        }
        if (position >= limit) {
            fail(IssueCode::string_pool_invalid_utf8, position,
                 "truncated two-byte UTF-8 length prefix");
            return false;
        }
        const std::uint8_t second = data_[position];
        ++position;
        value = (static_cast<std::size_t>(first & 0x7FU) << 8U) |
                static_cast<std::size_t>(second);
        return true;
    }

    static bool is_utf8_continuation(std::uint8_t value) {
        return (value & 0xC0U) == 0x80U;
    }

    bool decode_utf8_string(std::size_t start, std::size_t limit,
                            std::string& output, std::size_t& next) {
        std::size_t position = start;
        std::size_t utf16_length = 0U;
        std::size_t byte_length = 0U;
        if (!decode_utf8_length(position, limit, utf16_length) ||
            !decode_utf8_length(position, limit, byte_length)) {
            return false;
        }
        if (byte_length > limit - position) {
            fail(IssueCode::string_pool_invalid_utf8, start,
                 "UTF-8 byte length extends past the string pool");
            return false;
        }
        const std::size_t bytes_end = position + byte_length;
        if (bytes_end >= limit) {
            fail(IssueCode::string_pool_missing_nul, start,
                 "UTF-8 string is missing its NUL terminator");
            return false;
        }
        if (data_[bytes_end] != 0U) {
            fail(IssueCode::string_pool_missing_nul, start,
                 "UTF-8 string is not NUL terminated at its declared length");
            return false;
        }

        std::size_t cursor = position;
        std::size_t units = 0U;
        while (cursor < bytes_end) {
            const std::uint8_t first = data_[cursor];
            if (first == 0U) {
                fail(IssueCode::string_pool_invalid_utf8, cursor,
                     "embedded NUL in UTF-8 string");
                return false;
            }
            if (first <= 0x7FU) {
                ++cursor;
                ++units;
                continue;
            }

            std::size_t sequence_length = 0U;
            std::uint32_t code_point = 0U;
            if (first >= 0xC2U && first <= 0xDFU) {
                sequence_length = 2U;
                code_point = static_cast<std::uint32_t>(first & 0x1FU);
            } else if (first >= 0xE0U && first <= 0xEFU) {
                sequence_length = 3U;
                code_point = static_cast<std::uint32_t>(first & 0x0FU);
            } else if (first >= 0xF0U && first <= 0xF4U) {
                sequence_length = 4U;
                code_point = static_cast<std::uint32_t>(first & 0x07U);
            } else {
                fail(IssueCode::string_pool_invalid_utf8, cursor,
                     "invalid UTF-8 leading byte");
                return false;
            }
            if (bytes_end - cursor < sequence_length) {
                fail(IssueCode::string_pool_invalid_utf8, cursor,
                     "truncated UTF-8 multibyte sequence");
                return false;
            }
            for (std::size_t index = 1U; index < sequence_length; ++index) {
                const std::uint8_t continuation = data_[cursor + index];
                if (!is_utf8_continuation(continuation)) {
                    fail(IssueCode::string_pool_invalid_utf8, cursor + index,
                         "invalid UTF-8 continuation byte");
                    return false;
                }
                code_point =
                    (code_point << 6U) |
                    static_cast<std::uint32_t>(continuation & 0x3FU);
            }
            if ((sequence_length == 3U && code_point < 0x800U) ||
                (sequence_length == 4U && code_point < 0x10000U) ||
                (code_point >= 0xD800U && code_point <= 0xDFFFU) ||
                code_point > 0x10FFFFU) {
                fail(IssueCode::string_pool_invalid_utf8, cursor,
                     "non-canonical or surrogate UTF-8 code point");
                return false;
            }
            cursor += sequence_length;
            units += (code_point >= 0x10000U) ? 2U : 1U;
        }
        if (units != utf16_length) {
            fail(IssueCode::string_pool_invalid_utf8, start,
                 "UTF-8 character length " +
                     std::to_string(utf16_length) +
                     " does not match encoded text length " +
                     std::to_string(units));
            return false;
        }
        output.assign(reinterpret_cast<const char*>(data_ + position),
                      byte_length);
        next = bytes_end + 1U;
        return true;
    }

    static void append_utf8(std::uint32_t code_point, std::string& output) {
        if (code_point <= 0x7FU) {
            output.push_back(static_cast<char>(code_point));
        } else if (code_point <= 0x7FFU) {
            output.push_back(
                static_cast<char>(0xC0U | (code_point >> 6U)));
            output.push_back(
                static_cast<char>(0x80U | (code_point & 0x3FU)));
        } else if (code_point <= 0xFFFFU) {
            output.push_back(
                static_cast<char>(0xE0U | (code_point >> 12U)));
            output.push_back(static_cast<char>(
                0x80U | ((code_point >> 6U) & 0x3FU)));
            output.push_back(
                static_cast<char>(0x80U | (code_point & 0x3FU)));
        } else {
            output.push_back(
                static_cast<char>(0xF0U | (code_point >> 18U)));
            output.push_back(static_cast<char>(
                0x80U | ((code_point >> 12U) & 0x3FU)));
            output.push_back(static_cast<char>(
                0x80U | ((code_point >> 6U) & 0x3FU)));
            output.push_back(
                static_cast<char>(0x80U | (code_point & 0x3FU)));
        }
    }

    bool decode_utf16_string(std::size_t start, std::size_t limit,
                             std::string& output, std::size_t& next) {
        if (start % 2U != 0U || start > limit || limit - start < 2U) {
            fail(IssueCode::string_pool_invalid_utf16, start,
                 "invalid UTF-16 string offset or truncated length");
            return false;
        }
        std::size_t position = start;
        std::uint16_t first_length = 0U;
        if (!read_u16(position, first_length)) {
            fail(IssueCode::string_pool_invalid_utf16, start,
                 "truncated UTF-16 length");
            return false;
        }
        position += 2U;
        std::size_t code_units = static_cast<std::size_t>(first_length);
        if ((first_length & 0x8000U) != 0U) {
            if (position > limit || limit - position < 2U) {
                fail(IssueCode::string_pool_invalid_utf16, start,
                     "truncated two-unit UTF-16 length");
                return false;
            }
            std::uint16_t second_length = 0U;
            if (!read_u16(position, second_length)) {
                fail(IssueCode::string_pool_invalid_utf16, start,
                     "truncated two-unit UTF-16 length");
                return false;
            }
            position += 2U;
            code_units =
                (static_cast<std::size_t>(first_length & 0x7FFFU) << 16U) |
                static_cast<std::size_t>(second_length);
        }
        if (code_units > (limit - position) / 2U) {
            fail(IssueCode::string_pool_invalid_utf16, start,
                 "UTF-16 string length extends past the string pool");
            return false;
        }
        const std::size_t units_end = position + code_units * 2U;
        if (units_end > limit || limit - units_end < 2U) {
            fail(IssueCode::string_pool_missing_nul, start,
                 "UTF-16 string is missing its NUL terminator");
            return false;
        }
        std::uint16_t terminator = 0U;
        if (!read_u16(units_end, terminator) || terminator != 0U) {
            fail(IssueCode::string_pool_missing_nul, start,
                 "UTF-16 string is not NUL terminated");
            return false;
        }

        std::string decoded;
        std::size_t cursor = position;
        while (cursor < units_end) {
            std::uint16_t unit = 0U;
            if (!read_u16(cursor, unit)) {
                fail(IssueCode::string_pool_invalid_utf16, cursor,
                     "truncated UTF-16 code unit");
                return false;
            }
            cursor += 2U;
            if (unit == 0U) {
                fail(IssueCode::string_pool_invalid_utf16, cursor - 2U,
                     "embedded NUL in UTF-16 string");
                return false;
            }
            std::uint32_t code_point = static_cast<std::uint32_t>(unit);
            if (unit >= 0xD800U && unit <= 0xDBFFU) {
                if (cursor >= units_end) {
                    fail(IssueCode::string_pool_invalid_utf16, cursor - 2U,
                         "unpaired UTF-16 high surrogate");
                    return false;
                }
                std::uint16_t low = 0U;
                if (!read_u16(cursor, low) || low < 0xDC00U || low > 0xDFFFU) {
                    fail(IssueCode::string_pool_invalid_utf16, cursor,
                         "invalid UTF-16 surrogate pair");
                    return false;
                }
                cursor += 2U;
                code_point =
                    0x10000U +
                    ((static_cast<std::uint32_t>(unit) - 0xD800U) << 10U) +
                    (static_cast<std::uint32_t>(low) - 0xDC00U);
            } else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
                fail(IssueCode::string_pool_invalid_utf16, cursor - 2U,
                     "unpaired UTF-16 low surrogate");
                return false;
            }
            append_utf8(code_point, decoded);
        }
        output = std::move(decoded);
        next = units_end + 2U;
        return true;
    }

    bool parse_string_pool(std::size_t offset, std::size_t header_size,
                           std::size_t chunk_size) {
        constexpr std::size_t kStringPoolHeader = 28U;
        if (header_size < kStringPoolHeader) {
            fail(IssueCode::string_pool_header_size_invalid, offset,
                 "string pool header is too small");
            return false;
        }
        if (!check_zero_extension(offset, offset + kStringPoolHeader,
                                  offset + header_size, "string pool")) {
            return false;
        }

        std::uint32_t string_count_raw = 0U;
        std::uint32_t style_count_raw = 0U;
        std::uint32_t flags = 0U;
        std::uint32_t strings_start_raw = 0U;
        std::uint32_t styles_start_raw = 0U;
        if (!read_u32(offset + 8U, string_count_raw) ||
            !read_u32(offset + 12U, style_count_raw) ||
            !read_u32(offset + 16U, flags) ||
            !read_u32(offset + 20U, strings_start_raw) ||
            !read_u32(offset + 24U, styles_start_raw)) {
            fail(IssueCode::string_pool_header_size_invalid, offset,
                 "string pool header is truncated");
            return false;
        }

        const std::size_t string_count =
            static_cast<std::size_t>(string_count_raw);
        const std::size_t style_count =
            static_cast<std::size_t>(style_count_raw);
        const std::size_t strings_start =
            static_cast<std::size_t>(strings_start_raw);
        const std::size_t styles_start =
            static_cast<std::size_t>(styles_start_raw);

        std::size_t string_offsets_bytes = 0U;
        std::size_t style_offsets_bytes = 0U;
        if (!checked_mul(string_count, 4U, string_offsets_bytes) ||
            !checked_mul(style_count, 4U, style_offsets_bytes)) {
            fail(IssueCode::string_pool_table_out_of_bounds, offset,
                 "string/style offset table size overflow");
            return false;
        }
        std::size_t string_offsets_end = 0U;
        std::size_t style_offsets_end = 0U;
        if (!checked_add(string_offsets_bytes, header_size,
                         string_offsets_end) ||
            !checked_add(string_offsets_end, style_offsets_bytes,
                         style_offsets_end) ||
            string_offsets_end > chunk_size || style_offsets_end > chunk_size) {
            fail(IssueCode::string_pool_table_out_of_bounds, offset,
                 "string/style offset table exceeds the string pool chunk");
            return false;
        }
        if (strings_start < style_offsets_end || strings_start > chunk_size) {
            fail(IssueCode::string_pool_table_out_of_bounds, offset,
                 "stringsStart does not leave room for both offset tables");
            return false;
        }
        if (style_offsets_end < strings_start &&
            !check_zero_extension(offset, offset + style_offsets_end,
                                  offset + strings_start,
                                  "string pool offset table padding")) {
            return false;
        }

        std::size_t strings_end = chunk_size;
        if (style_count != 0U) {
            if (style_count > string_count) {
                fail(IssueCode::style_span_out_of_bounds, offset,
                     "styleCount is larger than stringCount");
                return false;
            }
            if (styles_start < strings_start || styles_start > chunk_size ||
                styles_start % 4U != 0U) {
                fail(IssueCode::style_span_out_of_bounds, offset,
                     "stylesStart is invalid");
                return false;
            }
            strings_end = styles_start;
        } else if (styles_start != 0U) {
            fail(IssueCode::style_span_out_of_bounds, offset,
                 "stylesStart must be zero when styleCount is zero");
            return false;
        }

        const bool utf8 = (flags & kUtf8Flag) != 0U;
        std::size_t strings_data_start = 0U;
        std::size_t strings_data_end = 0U;
        if (!checked_add(offset, strings_start, strings_data_start) ||
            !checked_add(offset, strings_end, strings_data_end)) {
            fail(IssueCode::chunk_arithmetic_overflow, offset,
                 "string data bounds overflow");
            return false;
        }
        strings_.clear();
        strings_.reserve(string_count);
        for (std::size_t index = 0U; index < string_count; ++index) {
            std::uint32_t relative = 0U;
            if (!read_u32(offset + header_size + index * 4U, relative)) {
                fail(IssueCode::string_pool_offset_invalid, offset,
                     "cannot read a string offset");
                return false;
            }
            std::size_t absolute = 0U;
            if (!checked_add(strings_data_start,
                             static_cast<std::size_t>(relative), absolute) ||
                absolute >= strings_data_end) {
                fail(IssueCode::string_pool_offset_invalid,
                     offset + header_size + index * 4U,
                     "string offset is outside the string data region");
                return false;
            }
            std::string decoded;
            std::size_t next = 0U;
            const bool decoded_ok =
                utf8 ? decode_utf8_string(absolute, strings_data_end, decoded,
                                          next)
                     : decode_utf16_string(absolute, strings_data_end, decoded,
                                           next);
            if (!decoded_ok) {
                return false;
            }
            if (next > strings_data_end) {
                fail(IssueCode::string_pool_offset_invalid, absolute,
                     "decoded string exceeds the string data region");
                return false;
            }
            strings_.push_back(std::move(decoded));
        }

        if (style_count != 0U) {
            for (std::size_t index = 0U; index < style_count; ++index) {
                std::uint32_t relative = 0U;
                if (!read_u32(offset + string_offsets_end + index * 4U,
                              relative)) {
                    fail(IssueCode::style_span_out_of_bounds, offset,
                         "cannot read a style offset");
                    return false;
                }
                if (relative == kNoIndex) {
                    continue;
                }
                std::size_t span_offset = 0U;
                if (!checked_add(styles_start,
                                 static_cast<std::size_t>(relative),
                                 span_offset) ||
                    span_offset < styles_start || span_offset > chunk_size ||
                    chunk_size - span_offset < 4U) {
                    fail(IssueCode::style_span_out_of_bounds, offset,
                         "style span offset is outside the style data");
                    return false;
                }
                std::size_t cursor = span_offset;
                bool terminated = false;
                while (chunk_size - cursor >= 4U) {
                    std::uint32_t span_name = 0U;
                    if (!read_u32(offset + cursor, span_name)) {
                        break;
                    }
                    cursor += 4U;
                    if (span_name == kNoIndex) {
                        terminated = true;
                        break;
                    }
                    if (chunk_size - cursor < 8U) {
                        break;
                    }
                    std::uint32_t first_char = 0U;
                    std::uint32_t last_char = 0U;
                    if (!read_u32(offset + cursor, first_char) ||
                        !read_u32(offset + cursor + 4U, last_char)) {
                        break;
                    }
                    cursor += 8U;
                    if (static_cast<std::size_t>(span_name) >= string_count ||
                        first_char > last_char) {
                        fail(IssueCode::style_span_out_of_bounds,
                             offset + cursor, "invalid style span");
                        return false;
                    }
                }
                if (!terminated) {
                    fail(IssueCode::style_span_out_of_bounds, offset,
                         "style span list has no 0xFFFFFFFF terminator");
                    return false;
                }
            }
        }
        return true;
    }

    bool parse_resource_map(std::size_t offset, std::size_t header_size,
                            std::size_t chunk_size) {
        if (header_size < kChunkHeaderSize ||
            !check_zero_extension(offset, offset + kChunkHeaderSize,
                                  offset + header_size, "resource map")) {
            return false;
        }
        if ((chunk_size - header_size) % 4U != 0U) {
            fail(IssueCode::resource_map_invalid, offset,
                 "resource map body is not a multiple of four bytes");
            return false;
        }
        const std::size_t entry_count = (chunk_size - header_size) / 4U;
        if (entry_count > strings_.size()) {
            fail(IssueCode::resource_map_too_large, offset,
                 "resource map has more entries than the string pool");
            return false;
        }
        resource_ids_.assign(strings_.size(), 0U);
        for (std::size_t index = 0U; index < entry_count; ++index) {
            std::uint32_t value = 0U;
            if (!read_u32(offset + header_size + index * 4U, value)) {
                fail(IssueCode::resource_map_invalid, offset,
                     "resource map entry is truncated");
                return false;
            }
            resource_ids_[index] = value;
        }
        return true;
    }

    bool valid_optional_string(std::uint32_t index) const {
        return index == kNoIndex ||
               static_cast<std::size_t>(index) < strings_.size();
    }

    bool valid_required_string(std::uint32_t index) const {
        return static_cast<std::size_t>(index) < strings_.size();
    }

    std::string string_at(std::uint32_t index) const {
        if (index == kNoIndex ||
            static_cast<std::size_t>(index) >= strings_.size()) {
            return {};
        }
        return strings_[static_cast<std::size_t>(index)];
    }

    std::uint32_t resource_id_for_name_index(std::uint32_t index) const {
        const std::size_t position = static_cast<std::size_t>(index);
        if (position >= resource_ids_.size()) {
            return 0U;
        }
        return resource_ids_[position];
    }

    bool validate_node_header(std::size_t offset, std::size_t header_size,
                              std::size_t chunk_size,
                              std::size_t extension_size,
                              const char* what) {
        const std::size_t extension_end = kXmlNodeBaseHeaderSize + extension_size;
        if (header_size != kXmlNodeBaseHeaderSize) {
            if (header_size > extension_end &&
                !check_zero_extension(offset, offset + extension_end,
                                      offset + header_size, what)) {
                return false;
            }
            fail(IssueCode::xml_node_header_size_invalid, offset,
                 std::string(what) + " headerSize must be exactly 16");
            return false;
        }
        if (chunk_size < extension_end) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 std::string(what) + " is too small for its extension");
            return false;
        }
        return true;
    }

    bool parse_xml_node(std::uint16_t type, std::size_t offset,
                        std::size_t header_size, std::size_t chunk_size) {
        switch (type) {
            case kResXmlStartNamespaceType:
            case kResXmlEndNamespaceType:
                return parse_namespace_node(type, offset, header_size,
                                            chunk_size);
            case kResXmlStartElementType:
                return parse_start_element(offset, header_size, chunk_size);
            case kResXmlEndElementType:
                return parse_end_element(offset, header_size, chunk_size);
            case kResXmlCdataType:
                return parse_cdata(offset, header_size, chunk_size);
            default:
                fail(IssueCode::unknown_chunk_type, offset,
                     "unsupported XML node type");
                return false;
        }
    }

    bool parse_namespace_node(std::uint16_t type, std::size_t offset,
                              std::size_t header_size,
                              std::size_t chunk_size) {
        constexpr std::size_t kNamespaceExtension = 8U;
        if (!validate_node_header(offset, header_size, chunk_size,
                                  kNamespaceExtension,
                                  type == kResXmlStartNamespaceType
                                      ? "START_NAMESPACE"
                                      : "END_NAMESPACE")) {
            return false;
        }
        std::uint32_t prefix_index = 0U;
        std::uint32_t uri_index = 0U;
        if (!read_u32(offset + 16U, prefix_index) ||
            !read_u32(offset + 20U, uri_index)) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 "namespace node is truncated");
            return false;
        }
        if (!valid_optional_string(prefix_index) ||
            !valid_optional_string(uri_index)) {
            fail(IssueCode::xml_string_index_invalid, offset,
                 "namespace string index is out of bounds");
            return false;
        }
        const std::string prefix = string_at(prefix_index);
        const std::string uri = string_at(uri_index);
        if (!check_zero_tail(offset, kXmlNodeBaseHeaderSize + kNamespaceExtension,
                             chunk_size, "namespace node")) {
            return false;
        }

        if (type == kResXmlStartNamespaceType) {
            if (root_closed_) {
                fail(IssueCode::xml_multiple_roots, offset,
                     "namespace declaration appears after the root closed");
                return false;
            }
            namespaces_.push_back(NamespaceFrame{prefix, uri, offset});
            return true;
        }

        if (namespaces_.empty()) {
            fail(IssueCode::xml_namespace_underflow, offset,
                 "END_NAMESPACE without a matching START_NAMESPACE");
            return false;
        }
        const NamespaceFrame& top = namespaces_.back();
        if (top.prefix != prefix || top.uri != uri) {
            fail(IssueCode::xml_namespace_mismatch, offset,
                 "END_NAMESPACE does not match the open namespace");
            return false;
        }
        namespaces_.pop_back();
        return true;
    }

    bool parse_start_element(std::size_t offset, std::size_t header_size,
                             std::size_t chunk_size) {
        constexpr std::size_t kElementExtension = 20U;
        if (!validate_node_header(offset, header_size, chunk_size,
                                  kElementExtension, "START_ELEMENT")) {
            return false;
        }
        std::uint32_t namespace_index = 0U;
        std::uint32_t name_index = 0U;
        std::uint16_t attribute_start = 0U;
        std::uint16_t attribute_size = 0U;
        std::uint16_t attribute_count = 0U;
        std::uint16_t id_index = 0U;
        std::uint16_t class_index = 0U;
        std::uint16_t style_index = 0U;
        if (!read_u32(offset + 16U, namespace_index) ||
            !read_u32(offset + 20U, name_index) ||
            !read_u16(offset + 24U, attribute_start) ||
            !read_u16(offset + 26U, attribute_size) ||
            !read_u16(offset + 28U, attribute_count) ||
            !read_u16(offset + 30U, id_index) ||
            !read_u16(offset + 32U, class_index) ||
            !read_u16(offset + 34U, style_index)) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 "START_ELEMENT extension is truncated");
            return false;
        }
        if (!valid_optional_string(namespace_index) ||
            !valid_required_string(name_index)) {
            fail(IssueCode::xml_string_index_invalid, offset,
                 "START_ELEMENT name or namespace index is invalid");
            return false;
        }
        if (attribute_size != 20U) {
            fail(IssueCode::xml_attribute_size_invalid, offset,
                 "START_ELEMENT attributeSize must be 20");
            return false;
        }
        if (id_index > attribute_count || class_index > attribute_count ||
            style_index > attribute_count) {
            fail(IssueCode::xml_attribute_table_out_of_bounds, offset,
                 "attribute id/class/style index exceeds attributeCount");
            return false;
        }
        if (attribute_start < kElementExtension) {
            fail(IssueCode::xml_attribute_table_out_of_bounds, offset,
                 "attributeStart overlaps the START_ELEMENT extension");
            return false;
        }

        const std::size_t count = static_cast<std::size_t>(attribute_count);
        std::size_t attributes_bytes = 0U;
        if (!checked_mul(count, 20U, attributes_bytes)) {
            fail(IssueCode::chunk_arithmetic_overflow, offset,
                 "attribute table byte count overflow");
            return false;
        }

        std::size_t attributes_offset = 0U;
        std::size_t attributes_end = 0U;
        if (!checked_add(kXmlNodeBaseHeaderSize,
                         static_cast<std::size_t>(attribute_start),
                         attributes_offset) ||
            !checked_add(attributes_offset, attributes_bytes,
                         attributes_end) ||
            attributes_offset <
                kXmlNodeBaseHeaderSize + kElementExtension ||
            attributes_offset < header_size ||
            attributes_end > chunk_size) {
            fail(IssueCode::xml_attribute_table_out_of_bounds, offset,
                 "attribute table is outside the START_ELEMENT chunk");
            return false;
        }
        const std::size_t metadata_end =
            std::max(header_size,
                     kXmlNodeBaseHeaderSize + kElementExtension);
        if (metadata_end < attributes_offset &&
            !check_zero_extension(offset, offset + metadata_end,
                                  offset + attributes_offset,
                                  "START_ELEMENT attribute gap")) {
            return false;
        }
        if (!check_zero_tail(offset, attributes_end, chunk_size,
                             "START_ELEMENT")) {
            return false;
        }

        std::vector<AttributeData> attributes;
        attributes.reserve(count);
        std::set<std::string> attribute_names;
        std::set<std::uint32_t> framework_resource_ids;

        for (std::size_t index = 0U; index < count; ++index) {
            const std::size_t attribute_relative =
                attributes_offset + index * 20U;
            std::size_t attribute_offset = 0U;
            if (!checked_add(offset, attribute_relative, attribute_offset)) {
                fail(IssueCode::chunk_arithmetic_overflow, offset,
                     "attribute record offset overflow");
                return false;
            }
            std::uint32_t attribute_namespace = 0U;
            std::uint32_t attribute_name = 0U;
            std::uint32_t raw_value = 0U;
            std::uint16_t value_size = 0U;
            std::uint8_t value_res0 = 0U;
            std::uint8_t value_type = 0U;
            std::uint32_t value_data = 0U;
            if (!read_u32(attribute_offset, attribute_namespace) ||
                !read_u32(attribute_offset + 4U, attribute_name) ||
                !read_u32(attribute_offset + 8U, raw_value) ||
                !read_u16(attribute_offset + 12U, value_size) ||
                !read_u8(attribute_offset + 14U, value_res0) ||
                !read_u8(attribute_offset + 15U, value_type) ||
                !read_u32(attribute_offset + 16U, value_data)) {
                fail(IssueCode::xml_attribute_table_out_of_bounds,
                     attribute_offset, "attribute record is truncated");
                return false;
            }
            if (!valid_optional_string(attribute_namespace) ||
                !valid_required_string(attribute_name) ||
                !valid_optional_string(raw_value)) {
                fail(IssueCode::xml_string_index_invalid, attribute_offset,
                     "attribute string index is out of bounds");
                return false;
            }
            if (value_size != 8U || value_res0 != 0U) {
                fail(IssueCode::xml_attribute_value_invalid,
                     attribute_offset,
                     "Res_value size must be 8 and its reserved byte zero");
                return false;
            }
            if (value_type == kTypeString &&
                !valid_required_string(value_data)) {
                fail(IssueCode::xml_string_index_invalid, attribute_offset,
                     "typed string value index is out of bounds");
                return false;
            }

            AttributeData data;
            data.namespace_index = attribute_namespace;
            data.name_index = attribute_name;
            data.raw_index = raw_value;
            data.has_raw = raw_value != kNoIndex;
            data.typed_is_string = value_type == kTypeString;
            data.view.namespace_uri = string_at(attribute_namespace);
            data.view.name = string_at(attribute_name);
            data.view.raw_value = string_at(raw_value);
            data.view.resource_id =
                resource_id_for_name_index(attribute_name);
            data.view.value_type = value_type;
            data.view.value_data = value_data;
            if (data.typed_is_string) {
                data.typed_string = string_at(value_data);
            }

            const std::string name_key =
                data.view.namespace_uri + '\0' + data.view.name;
            if (!attribute_names.insert(name_key).second) {
                fail(IssueCode::duplicate_attribute_name, attribute_offset,
                     "duplicate attribute name on the same element");
            }
            if (data.view.resource_id != 0U &&
                !framework_resource_ids.insert(data.view.resource_id).second) {
                fail(IssueCode::duplicate_resource_id, attribute_offset,
                     "duplicate Android resource ID on the same element");
            }

            check_attribute_identity(offset, attribute_offset, data);
            check_attribute_value(attribute_offset, data);
            attributes.push_back(std::move(data));
        }

        const std::string element_namespace = string_at(namespace_index);
        const std::string element_name = string_at(name_index);

        if (elements_.empty()) {
            if (root_closed_) {
                fail(IssueCode::xml_multiple_roots, offset,
                     "second root element after the manifest root closed");
                if (element_name == "uses-permission") {
                    fail(IssueCode::hidden_permission, offset,
                         "uses-permission appears after the root closed");
                }
                return false;
            }
            root_seen_ = true;
            if (element_name != "manifest") {
                fail(IssueCode::root_not_manifest, offset,
                     "document root is not <manifest>");
            }
        }

        if (element_name == "uses-permission") {
            const bool legal_position =
                elements_.size() == 1U && elements_.back().name == "manifest";
            if (!legal_position) {
                fail(IssueCode::hidden_permission, offset,
                     "uses-permission is outside the <manifest> root");
            } else {
                std::string permission_name;
                for (const AttributeData& attribute : attributes) {
                    const bool is_name_attribute =
                        attribute.view.resource_id == kAndroidAttrName ||
                        (attribute.view.namespace_uri == kAndroidNamespace &&
                         attribute.view.name == "name");
                    if (!is_name_attribute) {
                        continue;
                    }
                    if (attribute.has_raw &&
                        !attribute.view.raw_value.empty()) {
                        permission_name = attribute.view.raw_value;
                    } else if (attribute.typed_is_string) {
                        permission_name = attribute.typed_string;
                    }
                    break;
                }
                if (permission_name.empty()) {
                    fail(IssueCode::missing_permission_name, offset,
                         "uses-permission has no non-empty name attribute");
                } else {
                    result_.permissions.push_back(std::move(permission_name));
                }
            }
        }

        ElementView view;
        view.namespace_uri = element_namespace;
        view.name = element_name;
        view.attributes.reserve(attributes.size());
        for (AttributeData& attribute : attributes) {
            view.attributes.push_back(std::move(attribute.view));
        }
        result_.elements.push_back(std::move(view));
        elements_.push_back(
            ElementFrame{element_namespace, element_name, offset});
        return true;
    }

    void check_attribute_identity(std::size_t element_offset,
                                  std::size_t attribute_offset,
                                  const AttributeData& attribute) {
        const std::uint32_t mapped_id = attribute.view.resource_id;
        const char* expected_name = canonical_framework_attribute(mapped_id);
        if (expected_name != nullptr &&
            (attribute.view.name != expected_name ||
             attribute.view.namespace_uri != kAndroidNamespace)) {
            fail(IssueCode::resource_id_name_mismatch, attribute_offset,
                 "attribute namespace/name disagrees with its framework "
                 "RES_XML_RESOURCE_MAP ID");
            return;
        }

        if (attribute.view.namespace_uri == kAndroidNamespace &&
            is_known_framework_attribute_name(attribute.view.name)) {
            std::uint32_t expected_id = 0U;
            if (attribute.view.name == "name") {
                expected_id = kAndroidAttrName;
            } else if (attribute.view.name == "debuggable") {
                expected_id = kAndroidAttrDebuggable;
            } else if (attribute.view.name == "exported") {
                expected_id = kAndroidAttrExported;
            } else if (attribute.view.name == "allowBackup") {
                expected_id = kAndroidAttrAllowBackup;
            }
            if (mapped_id != expected_id) {
                fail(IssueCode::resource_id_name_mismatch, attribute_offset,
                     "Android framework attribute name is bound to the "
                     "wrong resource ID");
            }
        }
        (void)element_offset;
    }

    void check_attribute_value(std::size_t attribute_offset,
                               const AttributeData& attribute) {
        if (attribute.has_raw && attribute.typed_is_string &&
            attribute.view.raw_value != attribute.typed_string) {
            fail(IssueCode::attribute_value_conflict, attribute_offset,
                 "rawValue and typed string value disagree");
        }

        if (!is_sensitive_boolean_attribute(attribute.view.resource_id,
                                            attribute.view.namespace_uri,
                                            attribute.view.name) ||
            !attribute.has_raw) {
            return;
        }

        const std::string raw = trim_ascii(attribute.view.raw_value);
        bool raw_boolean = false;
        if (!parse_boolean_text(raw, raw_boolean)) {
            return;
        }
        const std::uint8_t type = attribute.view.value_type;
        if (type == kTypeIntBoolean || type == kTypeIntDec ||
            type == kTypeIntHex) {
            const bool typed_boolean = attribute.view.value_data != 0U;
            if (typed_boolean != raw_boolean) {
                fail(IssueCode::attribute_value_conflict, attribute_offset,
                     "rawValue boolean disagrees with Res_value integer");
            }
            return;
        }
        if (attribute.typed_is_string) {
            bool typed_boolean = false;
            if (parse_boolean_text(attribute.typed_string, typed_boolean) &&
                typed_boolean != raw_boolean) {
                fail(IssueCode::attribute_value_conflict, attribute_offset,
                     "rawValue boolean disagrees with typed string value");
            }
        }
    }

    bool parse_end_element(std::size_t offset, std::size_t header_size,
                           std::size_t chunk_size) {
        constexpr std::size_t kEndElementExtension = 8U;
        if (!validate_node_header(offset, header_size, chunk_size,
                                  kEndElementExtension, "END_ELEMENT")) {
            return false;
        }
        std::uint32_t namespace_index = 0U;
        std::uint32_t name_index = 0U;
        if (!read_u32(offset + 16U, namespace_index) ||
            !read_u32(offset + 20U, name_index)) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 "END_ELEMENT extension is truncated");
            return false;
        }
        if (!valid_optional_string(namespace_index) ||
            !valid_required_string(name_index)) {
            fail(IssueCode::xml_string_index_invalid, offset,
                 "END_ELEMENT name or namespace index is invalid");
            return false;
        }
        if (!check_zero_tail(offset,
                             kXmlNodeBaseHeaderSize + kEndElementExtension,
                             chunk_size, "END_ELEMENT")) {
            return false;
        }
        if (elements_.empty()) {
            fail(IssueCode::xml_element_underflow, offset,
                 "END_ELEMENT without a matching START_ELEMENT");
            return false;
        }
        const ElementFrame& top = elements_.back();
        const std::string namespace_uri = string_at(namespace_index);
        const std::string name = string_at(name_index);
        if (top.namespace_uri != namespace_uri || top.name != name) {
            fail(IssueCode::xml_element_mismatch, offset,
                 "END_ELEMENT name or namespace does not match the open "
                 "element");
            return false;
        }
        const bool was_root = elements_.size() == 1U;
        elements_.pop_back();
        if (was_root) {
            root_closed_ = true;
        }
        return true;
    }

    bool parse_cdata(std::size_t offset, std::size_t header_size,
                     std::size_t chunk_size) {
        constexpr std::size_t kCdataExtension = 4U;
        if (!validate_node_header(offset, header_size, chunk_size,
                                  kCdataExtension, "CDATA")) {
            return false;
        }
        std::uint32_t data_index = 0U;
        if (!read_u32(offset + 16U, data_index)) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 "CDATA extension is truncated");
            return false;
        }
        if (!valid_optional_string(data_index)) {
            fail(IssueCode::xml_string_index_invalid, offset,
                 "CDATA string index is out of bounds");
            return false;
        }
        if (!check_zero_tail(offset,
                             kXmlNodeBaseHeaderSize + kCdataExtension,
                             chunk_size, "CDATA")) {
            return false;
        }
        if (elements_.empty()) {
            fail(IssueCode::xml_cdata_outside_element, offset,
                 "CDATA appears outside any element");
            return false;
        }
        return true;
    }

    bool check_zero_tail(std::size_t offset, std::size_t begin,
                         std::size_t chunk_size, const char* what) {
        if (begin > chunk_size) {
            fail(IssueCode::xml_node_extension_invalid, offset,
                 std::string(what) + " extension exceeds the chunk");
            return false;
        }
        return check_zero_extension(offset, offset + begin,
                                    offset + chunk_size, what);
    }

    const std::uint8_t* data_;
    std::size_t size_;
    AuditResult result_;
    std::vector<std::string> strings_;
    std::vector<std::uint32_t> resource_ids_;
    std::vector<NamespaceFrame> namespaces_;
    std::vector<ElementFrame> elements_;
    bool root_seen_ = false;
    bool root_closed_ = false;
};

}  // namespace

const char* to_string(IssueCode code) noexcept {
    switch (code) {
        case IssueCode::input_too_small:
            return "input_too_small";
        case IssueCode::top_level_type_mismatch:
            return "top_level_type_mismatch";
        case IssueCode::top_level_header_size_mismatch:
            return "top_level_header_size_mismatch";
        case IssueCode::top_level_size_mismatch:
            return "top_level_size_mismatch";
        case IssueCode::chunk_header_truncated:
            return "chunk_header_truncated";
        case IssueCode::chunk_header_size_invalid:
            return "chunk_header_size_invalid";
        case IssueCode::chunk_size_invalid:
            return "chunk_size_invalid";
        case IssueCode::chunk_alignment_invalid:
            return "chunk_alignment_invalid";
        case IssueCode::chunk_arithmetic_overflow:
            return "chunk_arithmetic_overflow";
        case IssueCode::chunk_layout_mismatch:
            return "chunk_layout_mismatch";
        case IssueCode::unknown_chunk_type:
            return "unknown_chunk_type";
        case IssueCode::duplicate_string_pool:
            return "duplicate_string_pool";
        case IssueCode::missing_string_pool:
            return "missing_string_pool";
        case IssueCode::string_pool_header_size_invalid:
            return "string_pool_header_size_invalid";
        case IssueCode::string_pool_table_out_of_bounds:
            return "string_pool_table_out_of_bounds";
        case IssueCode::string_pool_offset_invalid:
            return "string_pool_offset_invalid";
        case IssueCode::string_pool_missing_nul:
            return "string_pool_missing_nul";
        case IssueCode::string_pool_invalid_utf8:
            return "string_pool_invalid_utf8";
        case IssueCode::string_pool_invalid_utf16:
            return "string_pool_invalid_utf16";
        case IssueCode::style_span_out_of_bounds:
            return "style_span_out_of_bounds";
        case IssueCode::resource_map_invalid:
            return "resource_map_invalid";
        case IssueCode::resource_map_before_string_pool:
            return "resource_map_before_string_pool";
        case IssueCode::resource_map_after_xml_nodes:
            return "resource_map_after_xml_nodes";
        case IssueCode::resource_map_too_large:
            return "resource_map_too_large";
        case IssueCode::xml_node_header_size_invalid:
            return "xml_node_header_size_invalid";
        case IssueCode::xml_node_extension_invalid:
            return "xml_node_extension_invalid";
        case IssueCode::xml_attribute_table_out_of_bounds:
            return "xml_attribute_table_out_of_bounds";
        case IssueCode::xml_attribute_size_invalid:
            return "xml_attribute_size_invalid";
        case IssueCode::xml_attribute_value_invalid:
            return "xml_attribute_value_invalid";
        case IssueCode::xml_string_index_invalid:
            return "xml_string_index_invalid";
        case IssueCode::xml_namespace_underflow:
            return "xml_namespace_underflow";
        case IssueCode::xml_namespace_mismatch:
            return "xml_namespace_mismatch";
        case IssueCode::xml_element_underflow:
            return "xml_element_underflow";
        case IssueCode::xml_element_mismatch:
            return "xml_element_mismatch";
        case IssueCode::xml_unclosed_element:
            return "xml_unclosed_element";
        case IssueCode::xml_unclosed_namespace:
            return "xml_unclosed_namespace";
        case IssueCode::xml_multiple_roots:
            return "xml_multiple_roots";
        case IssueCode::xml_cdata_outside_element:
            return "xml_cdata_outside_element";
        case IssueCode::root_not_manifest:
            return "root_not_manifest";
        case IssueCode::missing_root:
            return "missing_root";
        case IssueCode::duplicate_attribute_name:
            return "duplicate_attribute_name";
        case IssueCode::duplicate_resource_id:
            return "duplicate_resource_id";
        case IssueCode::attribute_value_conflict:
            return "attribute_value_conflict";
        case IssueCode::resource_id_name_mismatch:
            return "resource_id_name_mismatch";
        case IssueCode::hidden_permission:
            return "hidden_permission";
        case IssueCode::missing_permission_name:
            return "missing_permission_name";
        case IssueCode::extension_header_nonzero:
            return "extension_header_nonzero";
    }
    return "unknown_issue";
}

bool AuditResult::has(IssueCode code) const noexcept {
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

AuditResult audit_android_manifest(const std::uint8_t* data,
                                   std::size_t size) {
    Parser parser(data, size);
    return parser.run();
}

AuditResult audit_android_manifest(const std::vector<std::uint8_t>& data) {
    return audit_android_manifest(data.data(), data.size());
}

}  // namespace axml_audit
