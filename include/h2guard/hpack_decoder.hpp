#pragma once

#include "h2guard/huffman_table.hpp"
#include "h2guard/types.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <string>
#include <vector>

namespace h2guard {

class HuffmanDecoder {
private:
    struct Node {
        int child[2] = {-1, -1};
        int symbol = -1;
    };

    static const std::vector<Node>& tree() {
        static const std::vector<Node> built = build_tree();
        return built;
    }

    static std::vector<Node> build_tree() {
        std::vector<Node> nodes;
        nodes.emplace_back();

        auto insert_code = [&](std::uint32_t code, int length, int symbol) {
            int node = 0;
            for (int bit = length - 1; bit >= 0; --bit) {
                const int value = static_cast<int>(
                    (code >> static_cast<unsigned>(bit)) & 1U);
                const int next = nodes[static_cast<std::size_t>(node)].child[value];
                if (next < 0) {
                    const int created = static_cast<int>(nodes.size());
                    nodes[static_cast<std::size_t>(node)].child[value] = created;
                    nodes.emplace_back();
                    node = created;
                } else {
                    node = next;
                }
            }
            nodes[static_cast<std::size_t>(node)].symbol = symbol;
        };

        for (int symbol = 0; symbol < 256; ++symbol) {
            insert_code(detail::kHuffmanCodes[static_cast<std::size_t>(symbol)],
                        static_cast<int>(detail::kHuffmanCodeLengths[static_cast<std::size_t>(symbol)]),
                        symbol);
        }
        insert_code(detail::kHuffmanEosCode, detail::kHuffmanEosLength, 256);
        return nodes;
    }

public:
    Result decode(const std::uint8_t* data,
                  std::size_t length,
                  std::string& output,
                  std::size_t max_output = std::numeric_limits<std::size_t>::max()) const {
        const std::vector<Node>& nodes = tree();
        int node = 0;
        int pending_bits = 0;
        std::uint32_t pending_value = 0;

        for (std::size_t index = 0; index < length; ++index) {
            const unsigned byte = static_cast<unsigned>(data[index]);
            for (int bit_index = 7; bit_index >= 0; --bit_index) {
                const int bit = static_cast<int>((byte >> bit_index) & 1U);
                const int next = nodes[static_cast<std::size_t>(node)].child[bit];
                if (next < 0) {
                    return Result(ErrorCode::HuffmanDecodeError,
                                  "invalid Huffman prefix");
                }
                node = next;
                ++pending_bits;
                pending_value = (pending_value << 1) | static_cast<std::uint32_t>(bit);

                const int symbol = nodes[static_cast<std::size_t>(node)].symbol;
                if (symbol >= 0) {
                    if (symbol == 256) {
                        return Result(ErrorCode::HuffmanEosSymbol,
                                      "Huffman EOS symbol is not permitted in a literal");
                    }
                    if (output.size() >= max_output) {
                        return Result(ErrorCode::HeaderStringTooLong,
                                      "Huffman decoded string exceeds configured limit");
                    }
                    output.push_back(static_cast<char>(static_cast<std::uint8_t>(symbol)));
                    node = 0;
                    pending_bits = 0;
                    pending_value = 0;
                }
            }
        }

        if (node != 0) {
            if (pending_bits > 7) {
                return Result(ErrorCode::HuffmanInvalidPadding,
                              "Huffman padding is longer than seven bits");
            }
            const std::uint32_t mask =
                (1U << static_cast<unsigned>(pending_bits)) - 1U;
            if (pending_value != mask) {
                return Result(ErrorCode::HuffmanInvalidPadding,
                              "Huffman padding must consist only of one bits");
            }
        }
        return Result::success();
    }
};

inline const std::array<HeaderField, 61>& static_hpack_table() {
    static const std::array<HeaderField, 61> table = {{
        {":authority", ""},
        {":method", "GET"},
        {":method", "POST"},
        {":path", "/"},
        {":path", "/index.html"},
        {":scheme", "http"},
        {":scheme", "https"},
        {":status", "200"},
        {":status", "204"},
        {":status", "206"},
        {":status", "304"},
        {":status", "400"},
        {":status", "404"},
        {":status", "500"},
        {"accept-charset", ""},
        {"accept-encoding", "gzip, deflate"},
        {"accept-language", ""},
        {"accept-ranges", ""},
        {"accept", ""},
        {"access-control-allow-origin", ""},
        {"age", ""},
        {"allow", ""},
        {"authorization", ""},
        {"cache-control", ""},
        {"content-disposition", ""},
        {"content-encoding", ""},
        {"content-language", ""},
        {"content-length", ""},
        {"content-location", ""},
        {"content-range", ""},
        {"content-type", ""},
        {"cookie", ""},
        {"date", ""},
        {"etag", ""},
        {"expect", ""},
        {"expires", ""},
        {"from", ""},
        {"host", ""},
        {"if-match", ""},
        {"if-modified-since", ""},
        {"if-none-match", ""},
        {"if-range", ""},
        {"if-unmodified-since", ""},
        {"last-modified", ""},
        {"link", ""},
        {"location", ""},
        {"max-forwards", ""},
        {"proxy-authenticate", ""},
        {"proxy-authorization", ""},
        {"range", ""},
        {"referer", ""},
        {"refresh", ""},
        {"retry-after", ""},
        {"server", ""},
        {"set-cookie", ""},
        {"strict-transport-security", ""},
        {"transfer-encoding", ""},
        {"user-agent", ""},
        {"vary", ""},
        {"via", ""},
        {"www-authenticate", ""}
    }};
    return table;
}

struct DynamicEntry {
    HeaderField field;
    std::uint64_t size = 0;
};

class HpackDecoder {
private:
    struct Cursor {
        const std::uint8_t* data = nullptr;
        std::size_t size = 0;
        std::size_t position = 0;

        std::size_t remaining() const noexcept { return size - position; }
    };

    Limits limits_;
    HuffmanDecoder huffman_;
    std::deque<DynamicEntry> dynamic_;
    std::uint64_t dynamic_size_ = 0;
    std::uint32_t max_dynamic_size_ = 4096;
    std::uint32_t negotiated_size_limit_ = 4096;
    bool at_block_start_ = true;
    std::uint64_t wire_bytes_ = 0;
    std::uint64_t decoded_bytes_ = 0;
    std::uint32_t field_count_ = 0;

    static Result read_varint(Cursor& cursor, int prefix_bits, std::uint64_t& value) {
        if (cursor.position >= cursor.size) {
            return Result(ErrorCode::HpackTruncated, "truncated HPACK integer");
        }
        const std::uint8_t first = cursor.data[cursor.position++];
        const std::uint32_t prefix_mask = (1U << static_cast<unsigned>(prefix_bits)) - 1U;
        const std::uint64_t prefix_max = static_cast<std::uint64_t>(prefix_mask);
        value = static_cast<std::uint64_t>(first & static_cast<std::uint8_t>(prefix_mask));

        if (value < prefix_max) {
            return Result::success();
        }

        unsigned shift = 0;
        while (true) {
            if (cursor.position >= cursor.size) {
                return Result(ErrorCode::HpackTruncated, "truncated HPACK integer continuation");
            }
            const std::uint8_t byte = cursor.data[cursor.position++];
            const std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7FU);
            if (shift >= 64U) {
                return Result(ErrorCode::VarintOverflow, "HPACK integer is too large");
            }
            if (shift != 0U && payload != 0 &&
                (payload >> static_cast<unsigned>(64 - static_cast<int>(shift))) != 0) {
                return Result(ErrorCode::VarintOverflow, "HPACK integer overflows uint64");
            }
            const std::uint64_t addition = payload << shift;
            if (addition < payload || value > std::numeric_limits<std::uint64_t>::max() - addition) {
                return Result(ErrorCode::VarintOverflow, "HPACK integer overflows uint64");
            }
            value += addition;
            if ((byte & 0x80U) == 0) {
                return Result::success();
            }
            shift += 7U;
        }
    }

    Result read_string(Cursor& cursor, std::string& value, std::uint32_t max_bytes) {
        if (cursor.position >= cursor.size) {
            return Result(ErrorCode::HpackTruncated, "truncated HPACK string");
        }
        const bool huffman = (cursor.data[cursor.position] & 0x80U) != 0;
        std::uint64_t encoded_length = 0;
        Result integer_result = read_varint(cursor, 7, encoded_length);
        if (!integer_result.ok()) {
            return integer_result;
        }
        if (encoded_length > static_cast<std::uint64_t>(max_bytes) ||
            encoded_length > cursor.remaining()) {
            return Result(ErrorCode::HeaderStringTooLong, "HPACK string exceeds length limit");
        }
        const std::size_t length = static_cast<std::size_t>(encoded_length);
        const std::uint8_t* bytes = cursor.data + cursor.position;
        cursor.position += length;

        if (huffman) {
            const std::size_t output_limit = std::min<std::size_t>(
                static_cast<std::size_t>(max_bytes),
                static_cast<std::size_t>(limits_.max_decoded_header_bytes));
            return huffman_.decode(bytes, length, value, output_limit);
        }
        value.assign(reinterpret_cast<const char*>(bytes), length);
        return Result::success();
    }

    Result lookup_table(std::uint64_t index, HeaderField& field) const {
        if (index == 0) {
            return Result(ErrorCode::HpackInvalidIndex, "HPACK index zero is invalid");
        }
        if (index <= 61U) {
            field = static_hpack_table()[static_cast<std::size_t>(index - 1U)];
            return Result::success();
        }
        const std::uint64_t dynamic_index = index - 61U;
        if (dynamic_index > dynamic_.size()) {
            return Result(ErrorCode::HpackInvalidIndex, "HPACK dynamic table index out of range");
        }
        field = dynamic_[static_cast<std::size_t>(dynamic_index - 1U)].field;
        return Result::success();
    }

    void evict_dynamic() {
        while (dynamic_size_ > static_cast<std::uint64_t>(max_dynamic_size_) &&
               !dynamic_.empty()) {
            dynamic_size_ -= dynamic_.back().size;
            dynamic_.pop_back();
        }
    }

    void add_dynamic(const HeaderField& field) {
        const std::uint64_t entry_size =
            static_cast<std::uint64_t>(field.name.size()) +
            static_cast<std::uint64_t>(field.value.size()) + 32U;
        dynamic_.push_front(DynamicEntry{field, entry_size});
        dynamic_size_ += entry_size;
        evict_dynamic();
    }

    Result append_field(const HeaderField& field, std::vector<HeaderField>& output) {
        if (field_count_ >= limits_.max_headers_per_block) {
            return Result(ErrorCode::HeaderCountExceeded, "too many header fields");
        }
        ++field_count_;
        decoded_bytes_ += static_cast<std::uint64_t>(field.name.size() + field.value.size());
        output.push_back(field);
        return Result::success();
    }

    Result check_block_bounds() const {
        if (decoded_bytes_ > limits_.max_decoded_header_bytes) {
            return Result(ErrorCode::HeaderBlockDecodedSizeExceeded,
                           "decoded header block exceeds absolute byte limit");
        }
        if (wire_bytes_ != 0 &&
            decoded_bytes_ >
                static_cast<std::uint64_t>(limits_.max_header_expansion_ratio) * wire_bytes_) {
            return Result(ErrorCode::HeaderExpansionRatio,
                          "header block expansion ratio exceeds configured limit");
        }
        return Result::success();
    }

public:
    explicit HpackDecoder(Limits limits = Limits{})
        : limits_(limits),
          max_dynamic_size_(limits.initial_header_table_size),
          negotiated_size_limit_(limits.initial_header_table_size) {}

    Result apply_negotiated_table_size(std::uint32_t value) {
        if (value > limits_.max_header_table_size) {
            return Result(ErrorCode::SettingsTableSizeExceeded,
                          "SETTINGS_HEADER_TABLE_SIZE exceeds local security limit");
        }
        negotiated_size_limit_ = value;
        max_dynamic_size_ = value;
        evict_dynamic();
        return Result::success();
    }

    std::uint32_t dynamic_table_size() const noexcept {
        return static_cast<std::uint32_t>(dynamic_size_);
    }

    std::size_t dynamic_entry_count() const noexcept { return dynamic_.size(); }

    Result decode_block(const std::uint8_t* data,
                       std::size_t length,
                       std::vector<HeaderField>& output) {
        output.clear();
        at_block_start_ = true;
        wire_bytes_ = static_cast<std::uint64_t>(length);
        decoded_bytes_ = 0;
        field_count_ = 0;

        Cursor cursor{data, length, 0};
        while (cursor.remaining() != 0) {
            const std::uint8_t marker = cursor.data[cursor.position];

            if ((marker & 0x80U) != 0) {
                std::uint64_t index = 0;
                Result integer = read_varint(cursor, 7, index);
                if (!integer.ok()) return integer;
                HeaderField field;
                Result lookup = lookup_table(index, field);
                if (!lookup.ok()) return lookup;
                Result appended = append_field(field, output);
                if (!appended.ok()) return appended;
                at_block_start_ = false;
            } else if ((marker & 0xC0U) == 0x40U) {
                std::uint64_t name_index = 0;
                Result integer = read_varint(cursor, 6, name_index);
                if (!integer.ok()) return integer;
                HeaderField field;
                if (name_index != 0) {
                    Result lookup = lookup_table(name_index, field);
                    if (!lookup.ok()) return lookup;
                } else {
                    Result name = read_string(cursor, field.name, limits_.max_header_name_bytes);
                    if (!name.ok()) return name;
                }
                Result value = read_string(cursor, field.value, limits_.max_header_value_bytes);
                if (!value.ok()) return value;
                Result appended = append_field(field, output);
                if (!appended.ok()) return appended;
                add_dynamic(field);
                at_block_start_ = false;
            } else if ((marker & 0xF0U) == 0x10U || (marker & 0xF0U) == 0x00U) {
                std::uint64_t name_index = 0;
                Result integer = read_varint(cursor, 4, name_index);
                if (!integer.ok()) return integer;
                HeaderField field;
                if (name_index != 0) {
                    Result lookup = lookup_table(name_index, field);
                    if (!lookup.ok()) return lookup;
                } else {
                    Result name = read_string(cursor, field.name, limits_.max_header_name_bytes);
                    if (!name.ok()) return name;
                }
                Result value = read_string(cursor, field.value, limits_.max_header_value_bytes);
                if (!value.ok()) return value;
                Result appended = append_field(field, output);
                if (!appended.ok()) return appended;
                at_block_start_ = false;
            } else if ((marker & 0xE0U) == 0x20U) {
                if (!at_block_start_) {
                    return Result(ErrorCode::DynamicTableUpdatePosition,
                                   "dynamic table size update is not at the start of the block");
                }
                std::uint64_t new_size = 0;
                Result integer = read_varint(cursor, 5, new_size);
                if (!integer.ok()) return integer;
                if (new_size > static_cast<std::uint64_t>(negotiated_size_limit_) ||
                    new_size > static_cast<std::uint64_t>(limits_.max_header_table_size)) {
                    return Result(ErrorCode::DynamicTableSizeExceeded,
                                  "dynamic table size update exceeds SETTINGS_HEADER_TABLE_SIZE");
                }
                max_dynamic_size_ = static_cast<std::uint32_t>(new_size);
                evict_dynamic();
            } else {
                return Result(ErrorCode::HpackDecodeError, "invalid HPACK representation marker");
            }
        }

        return check_block_bounds();
    }
};

} // namespace h2guard
