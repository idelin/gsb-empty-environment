#include "parser_internal.hpp"

#include "bit_reader.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace bufr::detail {

namespace {

struct RawToken {
    std::uint32_t code;
    std::uint16_t wire;
    std::uint64_t offset;
    std::uint8_t f;
    std::uint8_t x;
    std::uint8_t y;
};

struct Node {
    enum class Kind { Element, Operator, Sequence, Replication };

    Kind kind = Kind::Element;
    std::uint32_t code = 0;
    std::uint16_t wire = 0;
    std::uint64_t offset = 0;
    std::uint8_t x = 0;
    std::uint8_t y = 0;
    const TableBEntry* element = nullptr;
    std::vector<Node> children;
    bool delayed = false;
    std::unique_ptr<Node> factor;
};

struct OpState {
    int width_delta = 0;
    int scale_delta = 0;
    std::int64_t reference = 0;
    bool reference_active = false;
};

struct Attributes {
    std::uint32_t width;
    std::int32_t scale;
    std::int64_t reference;
};

std::uint16_t read_u16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_u24(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[2]);
}

std::uint64_t bit_mask(unsigned bits) noexcept {
    return bits == 64 ? std::numeric_limits<std::uint64_t>::max()
                      : (std::uint64_t(1) << bits) - 1;
}

double scale_multiplier(std::int32_t scale) {
    if (scale == 0) return 1.0;
    if (scale > 0 && scale <= 18) {
        double factor = 1.0;
        for (std::int32_t i = 0; i < scale; ++i) factor *= 0.1;
        return factor;
    }
    if (scale < 0 && scale >= -18) {
        double factor = 1.0;
        for (std::int32_t i = 0; i < -scale; ++i) factor *= 10.0;
        return factor;
    }
    return std::pow(10.0, static_cast<double>(-scale));
}

double decoded_value(std::uint64_t raw, std::int64_t reference, std::int32_t scale) {
    const __int128 scaled = static_cast<__int128>(raw) + static_cast<__int128>(reference);
    return static_cast<double>(scaled) * scale_multiplier(scale);
}

std::int64_t decode_sign_magnitude(std::uint64_t encoded, unsigned bits) {
    const std::uint64_t sign_bit = std::uint64_t(1) << (bits - 1);
    if ((encoded & sign_bit) != 0) {
        return -static_cast<std::int64_t>(encoded - sign_bit);
    }
    return static_cast<std::int64_t>(encoded);
}

[[noreturn]] void throw_error(ErrorCode code, std::uint64_t offset, std::string message,
                             std::uint64_t expected_offset = 0) {
    throw DecodeError{code, offset, expected_offset, std::move(message)};
}

std::vector<RawToken> tokens_from_codes(const std::vector<std::uint32_t>& codes,
                                       std::uint64_t offset) {
    std::vector<RawToken> tokens;
    tokens.reserve(codes.size());
    for (std::uint32_t code : codes) {
        const std::uint16_t wire = descriptor_wire(code);
        tokens.push_back(RawToken{code, wire, offset,
                                  static_cast<std::uint8_t>(wire >> 14),
                                  static_cast<std::uint8_t>((wire >> 8) & 0x3F),
                                  static_cast<std::uint8_t>(wire & 0xFF)});
    }
    return tokens;
}

class TemplateBuilder {
public:
    TemplateBuilder(TableRegistry& tables, const std::vector<RawToken>& tokens,
                    std::uint32_t& node_count, std::uint32_t limit, unsigned depth)
        : tables_(tables), tokens_(tokens), node_count_(node_count),
          limit_(limit), depth_(depth) {}

    std::vector<Node> build_all() {
        std::vector<Node> nodes;
        while (position_ < tokens_.size()) {
            nodes.push_back(parse_one());
        }
        return nodes;
    }

private:
    Node parse_one() {
        if (position_ >= tokens_.size()) {
            throw_error(ErrorCode::InvalidDescriptor, 0, "Descriptor stream ended early");
        }
        const RawToken token = tokens_[position_++];
        if (++node_count_ > limit_) {
            throw_error(ErrorCode::TemplateLimitExceeded, token.offset,
                         "Descriptor expansion exceeds configured node limit");
        }
        if (depth_ > 128) {
            throw_error(ErrorCode::InvalidDescriptor, token.offset,
                         "Descriptor sequence nesting is too deep");
        }

        Node node;
        node.code = token.code;
        node.wire = token.wire;
        node.offset = token.offset;
        node.x = token.x;
        node.y = token.y;

        if (token.f == 0) {
            const TableBEntry* entry = tables_.find_table_b(token.code);
            if (entry == nullptr) {
                throw_error(ErrorCode::UndefinedDescriptor, token.offset,
                            "Undefined Table B descriptor " + std::to_string(token.code));
            }
            node.kind = Node::Kind::Element;
            node.element = entry;
            return node;
        }

        if (token.f == 2) {
            node.kind = Node::Kind::Operator;
            if (token.x != 1 && token.x != 2 && token.x != 3) {
                throw_error(ErrorCode::UnsupportedOperator, token.offset,
                            "Unsupported Table C operator " + std::to_string(token.code));
            }
            return node;
        }

        if (token.f == 3) {
            const std::vector<std::uint32_t>* children = tables_.find_table_d(token.code);
            if (children == nullptr) {
                throw_error(ErrorCode::UndefinedDescriptor, token.offset,
                            "Undefined Table D sequence " + std::to_string(token.code));
            }
            node.kind = Node::Kind::Sequence;
            std::vector<RawToken> child_tokens = tokens_from_codes(*children, token.offset);
            TemplateBuilder child_builder(tables_, child_tokens, node_count_, limit_, depth_ + 1);
            node.children = child_builder.build_all();
            return node;
        }

        node.kind = Node::Kind::Replication;
        if (token.y == 0) {
            node.delayed = true;
            if (position_ >= tokens_.size()) {
                throw_error(ErrorCode::InvalidDescriptor, token.offset + 2,
                            "Delayed replication lacks its Class 31 factor descriptor");
            }
            const RawToken factor_token = tokens_[position_++];
            if (factor_token.f != 0 || factor_token.x != 31 ||
                tables_.find_table_b(factor_token.code) == nullptr) {
                throw_error(ErrorCode::UndefinedDescriptor, factor_token.offset,
                            "Delayed replication factor must be a defined Class 31 Table B descriptor");
            }
            if (++node_count_ > limit_) {
                throw_error(ErrorCode::TemplateLimitExceeded, factor_token.offset,
                             "Descriptor expansion exceeds configured node limit");
            }
            node.factor = std::make_unique<Node>();
            node.factor->code = factor_token.code;
            node.factor->wire = factor_token.wire;
            node.factor->offset = factor_token.offset;
            node.factor->x = factor_token.x;
            node.factor->y = factor_token.y;
            node.factor->kind = Node::Kind::Element;
            node.factor->element = tables_.find_table_b(factor_token.code);
        }

        for (std::uint8_t index = 0; index < token.x; ++index) {
            if (position_ >= tokens_.size()) {
                throw_error(ErrorCode::InvalidDescriptor, token.offset + 2,
                            "Replication block contains fewer than X descriptors");
            }
            node.children.push_back(parse_one());
        }
        return node;
    }

    TableRegistry& tables_;
    const std::vector<RawToken>& tokens_;
    std::uint32_t& node_count_;
    std::uint32_t limit_;
    unsigned depth_;
    std::size_t position_ = 0;
};

Attributes make_attributes(const TableBEntry& entry, const OpState& op,
                           std::uint64_t operator_offset) {
    const std::int64_t width = static_cast<std::int64_t>(entry.width_bits) + op.width_delta;
    if (width <= 0 || width > 64) {
        throw_error(ErrorCode::InvalidOperator, operator_offset,
                    "Operator produces an unsupported field width");
    }
    return Attributes{static_cast<std::uint32_t>(width),
                      static_cast<std::int32_t>(entry.scale + op.scale_delta),
                      op.reference_active ? op.reference : entry.reference};
}

std::uint64_t reader_error_offset(const BitReader& reader, std::uint64_t data_bit_base) {
    return (data_bit_base + reader.bit_position()) / 8;
}

class UncompressedDecoder {
public:
    UncompressedDecoder(BitReader& reader, EventSink& sink, std::uint32_t subset_count,
                        std::uint64_t data_bit_base)
        : reader_(reader), sink_(sink), subset_count_(subset_count),
          data_bit_base_(data_bit_base) {}

    void run(const std::vector<Node>& roots) {
        for (std::uint32_t subset = 0; subset < subset_count_; ++subset) {
            OpState state;
            for (const Node& node : roots) {
                process(node, subset, state);
            }
        }
    }

private:
    void process(const Node& node, std::uint32_t subset, OpState& state) {
        switch (node.kind) {
        case Node::Kind::Element:
            read_element(node, subset, state);
            return;
        case Node::Kind::Operator:
            apply_operator(node, subset, state);
            return;
        case Node::Kind::Sequence:
            for (const Node& child : node.children) process(child, subset, state);
            return;
        case Node::Kind::Replication:
            process_replication(node, subset, state);
            return;
        }
    }

    void process_replication(const Node& node, std::uint32_t subset, OpState& state) {
        std::uint32_t repetitions = node.y;
        if (node.delayed) {
            const std::uint64_t factor = read_element(*node.factor, subset, state);
            const std::uint32_t factor_width = node.factor->element->width_bits;
            if (factor == bit_mask(factor_width)) {
                throw_error(ErrorCode::InvalidReplicationCount, node.factor->offset,
                            "Delayed replication factor is the all-ones missing marker");
            }
            repetitions = static_cast<std::uint32_t>(factor);
        }
        for (std::uint32_t repetition = 0; repetition < repetitions; ++repetition) {
            for (const Node& child : node.children) process(child, subset, state);
        }
    }

    void apply_operator(const Node& node, std::uint32_t subset, OpState& state) {
        if (node.x == 1) {
            if (node.y == 0) state.width_delta = 0;
            else state.width_delta += static_cast<int>(node.y) - 128;
            return;
        }
        if (node.x == 2) {
            if (node.y == 0) state.scale_delta = 0;
            else state.scale_delta += static_cast<int>(node.y) - 128;
            return;
        }

        if (node.y == 0) {
            state.reference_active = false;
            return;
        }

        const unsigned width = node.y;
        const std::uint64_t start_bit = reader_.bit_position();
        std::uint64_t encoded = 0;
        if (!reader_.read_bits(width, encoded)) {
            throw_error(ErrorCode::TruncatedData,
                        reader_error_offset(reader_, data_bit_base_),
                        "Truncated dynamic reference value");
        }
        const std::int64_t reference = decode_sign_magnitude(encoded, width);
        state.reference_active = true;
        state.reference = reference;

        Field field;
        field.subset = subset;
        field.occurrence = occurrence_++;
        field.descriptor = node.code;
        field.name = "Dynamic reference value";
        field.unit = "reference";
        field.width_bits = width;
        field.raw = encoded;
        field.value = static_cast<double>(reference);
        field.bit_offset = data_bit_base_ + start_bit;
        sink_.field(field);
    }

    std::uint64_t read_element(const Node& node, std::uint32_t subset, OpState& state) {
        const TableBEntry& entry = *node.element;
        const Attributes attributes = make_attributes(entry, state, node.offset);
        const std::uint64_t start_bit = reader_.bit_position();
        std::uint64_t raw = 0;
        if (!reader_.read_bits(attributes.width, raw)) {
            throw_error(ErrorCode::TruncatedData,
                        reader_error_offset(reader_, data_bit_base_),
                        "Truncated field for descriptor " + std::to_string(node.code));
        }

        Field field;
        field.subset = subset;
        field.occurrence = occurrence_++;
        field.descriptor = node.code;
        field.name = entry.name;
        field.unit = entry.unit;
        field.scale = attributes.scale;
        field.reference = attributes.reference;
        field.width_bits = attributes.width;
        field.raw = raw;
        field.compressed = false;
        field.bit_offset = data_bit_base_ + start_bit;
        field.missing = raw == bit_mask(attributes.width);
        if (!field.missing) {
            field.value = decoded_value(raw, attributes.reference, attributes.scale);
        } else {
            field.value = std::numeric_limits<double>::quiet_NaN();
        }
        sink_.field(field);
        return raw;
    }

    BitReader& reader_;
    EventSink& sink_;
    std::uint32_t subset_count_;
    std::uint64_t data_bit_base_;
    std::uint32_t occurrence_ = 0;
};

struct CompressedGroup {
    std::uint64_t minimum = 0;
    unsigned increment_bits = 0;
    std::vector<std::uint64_t> increments;
    std::uint64_t start_bit = 0;
};

class CompressedDecoder {
public:
    CompressedDecoder(BitReader& reader, EventSink& sink, std::uint32_t subset_count,
                      std::uint64_t data_bit_base)
        : reader_(reader), sink_(sink), subset_count_(subset_count),
          data_bit_base_(data_bit_base), reference_values_(subset_count, 0),
          reference_active_(subset_count, false) {}

    void run(const std::vector<Node>& roots) {
        for (const Node& root : roots) process(root);
    }

private:
    void process(const Node& node) {
        switch (node.kind) {
        case Node::Kind::Element:
            decode_element_column(node);
            return;
        case Node::Kind::Operator:
            apply_operator(node);
            return;
        case Node::Kind::Sequence:
            for (const Node& child : node.children) process(child);
            return;
        case Node::Kind::Replication:
            process_replication(node);
            return;
        }
    }

    CompressedGroup read_group(unsigned width) {
        CompressedGroup group;
        group.start_bit = reader_.bit_position();
        if (!reader_.read_bits(width, group.minimum)) {
            throw_error(ErrorCode::TruncatedData,
                        reader_error_offset(reader_, data_bit_base_),
                        "Truncated compressed minimum value");
        }
        std::uint64_t count_bits = 0;
        if (!reader_.read_bits(6, count_bits)) {
            throw_error(ErrorCode::TruncatedData,
                        reader_error_offset(reader_, data_bit_base_),
                        "Truncated compressed increment width");
        }
        group.increment_bits = static_cast<unsigned>(count_bits);
        group.increments.resize(subset_count_);
        if (group.increment_bits > 0) {
            for (std::uint32_t subset = 0; subset < subset_count_; ++subset) {
                if (!reader_.read_bits(group.increment_bits, group.increments[subset])) {
                    throw_error(ErrorCode::TruncatedData,
                                reader_error_offset(reader_, data_bit_base_),
                                "Truncated compressed increment");
                }
            }
        }
        return group;
    }

    std::vector<std::uint64_t> decode_element_column(const Node& node, bool factor = false) {
        const TableBEntry& entry = *node.element;
        const std::int64_t width_signed = static_cast<std::int64_t>(entry.width_bits) +
                                          state_.width_delta;
        if (width_signed <= 0 || width_signed > 64) {
            throw_error(ErrorCode::InvalidOperator, node.offset,
                         "Operator produces an unsupported compressed field width");
        }
        const auto width = static_cast<unsigned>(width_signed);
        const std::int32_t scale = static_cast<std::int32_t>(entry.scale + state_.scale_delta);
        const CompressedGroup group = read_group(width);
        std::vector<std::uint64_t> decoded_raw(subset_count_);

        for (std::uint32_t subset = 0; subset < subset_count_; ++subset) {
            std::uint64_t raw = group.minimum;
            bool missing = group.minimum == bit_mask(width);
            if (group.increment_bits != 0) {
                const std::uint64_t increment = group.increments[subset];
                if (increment == bit_mask(group.increment_bits)) {
                    missing = true;
                    raw = bit_mask(width);
                } else {
                    raw = group.minimum + increment;
                    if (raw > bit_mask(width)) {
                        throw_error(ErrorCode::InvalidDescriptor, node.offset,
                                    "Compressed difference exceeds field width");
                    }
                    missing = false;
                }
            }
            decoded_raw[subset] = raw;

            const std::int64_t reference = reference_active_[subset]
                                                ? reference_values_[subset]
                                                : entry.reference;
            Field field;
            field.subset = subset;
            field.occurrence = occurrence_++;
            field.descriptor = node.code;
            field.name = entry.name;
            field.unit = entry.unit;
            field.scale = scale;
            field.reference = reference;
            field.width_bits = width;
            field.raw = raw;
            field.missing = missing;
            field.compressed = true;
            field.bit_offset = data_bit_base_ + group.start_bit;
            if (!missing) field.value = decoded_value(raw, reference, scale);
            else field.value = std::numeric_limits<double>::quiet_NaN();
            sink_.field(field);
        }
        return decoded_raw;
    }

    void apply_operator(const Node& node) {
        if (node.x == 1) {
            if (node.y == 0) state_.width_delta = 0;
            else state_.width_delta += static_cast<int>(node.y) - 128;
            return;
        }
        if (node.x == 2) {
            if (node.y == 0) state_.scale_delta = 0;
            else state_.scale_delta += static_cast<int>(node.y) - 128;
            return;
        }
        if (node.y == 0) {
            std::fill(reference_active_.begin(), reference_active_.end(), false);
            return;
        }

        const unsigned width = node.y;
        const CompressedGroup group = read_group(width);
        for (std::uint32_t subset = 0; subset < subset_count_; ++subset) {
            std::uint64_t encoded = group.minimum;
            if (group.increment_bits != 0 &&
                group.increments[subset] != bit_mask(group.increment_bits)) {
                encoded = group.minimum + group.increments[subset];
            }
            const std::int64_t reference = decode_sign_magnitude(encoded, width);
            reference_values_[subset] = reference;
            reference_active_[subset] = true;

            Field field;
            field.subset = subset;
            field.occurrence = occurrence_++;
            field.descriptor = node.code;
            field.name = "Dynamic reference value";
            field.unit = "reference";
            field.width_bits = width;
            field.raw = encoded;
            field.value = static_cast<double>(reference);
            field.compressed = true;
            field.bit_offset = data_bit_base_ + group.start_bit;
            sink_.field(field);
        }
    }

    void process_replication(const Node& node) {
        std::uint32_t repetitions = node.y;
        if (node.delayed) {
            const std::vector<std::uint64_t> factors =
                decode_element_column(*node.factor, true);
            repetitions = static_cast<std::uint32_t>(factors[0]);
            for (std::uint32_t subset = 1; subset < subset_count_; ++subset) {
                if (factors[subset] != factors[0]) {
                    throw_error(ErrorCode::CompressedReplicationMismatch, node.offset,
                                "Compressed BUFR requires one delayed replication factor across all subsets");
                }
            }
            if (repetitions > 1000000U) {
                throw_error(ErrorCode::TemplateLimitExceeded, node.factor->offset,
                            "Delayed replication count exceeds safety limit");
            }
        }
        for (std::uint32_t repetition = 0; repetition < repetitions; ++repetition) {
            for (const Node& child : node.children) process(child);
        }
    }

    BitReader& reader_;
    EventSink& sink_;
    std::uint32_t subset_count_;
    std::uint64_t data_bit_base_;
    OpState state_;
    std::vector<std::int64_t> reference_values_;
    std::vector<bool> reference_active_;
    std::uint32_t occurrence_ = 0;
};

} // namespace

std::uint32_t descriptor_code(std::uint8_t first, std::uint8_t second) noexcept {
    return static_cast<std::uint32_t>(first >> 6) * 100000U +
           static_cast<std::uint32_t>(first & 0x3FU) * 1000U + second;
}

std::uint16_t descriptor_wire(std::uint32_t code) noexcept {
    const std::uint32_t f = code / 100000U;
    const std::uint32_t x = (code / 1000U) % 100U;
    const std::uint32_t y = code % 1000U;
    return static_cast<std::uint16_t>((f << 14) | (x << 8) | y);
}

DecodeOutcome decode_message(std::span<const std::uint8_t> message,
                            std::uint64_t base_offset,
                            TableRegistry& tables,
                            EventSink& sink,
                            const DecodeOptions& options) {
    try {
        const std::uint8_t* data = message.data();
        const std::size_t length = message.size();

        if (length < 8 || std::memcmp(data, "BUFR", 4) != 0) {
            throw_error(ErrorCode::BadMagic, base_offset, "Missing BUFR start marker");
        }
        const std::uint32_t declared_total = read_u24(data + 4);
        const std::uint8_t edition = data[7];
        if (edition != 4) {
            throw_error(ErrorCode::UnsupportedEdition, base_offset + 7,
                        "Only BUFR edition 4 is supported; found edition " +
                            std::to_string(edition));
        }
        if (declared_total < 46U || declared_total != length) {
            throw_error(ErrorCode::LengthMismatch, base_offset + 4,
                        "Section 0 total length does not match the supplied message length",
                        base_offset + length);
        }
        if (static_cast<std::uint64_t>(declared_total) > options.max_message_bytes) {
            throw_error(ErrorCode::MessageTooLarge, base_offset + 4,
                        "Declared message exceeds configured memory limit");
        }

        MessageInfo info;
        info.marker_offset = base_offset;
        info.edition = edition;
        info.total_length = declared_total;
        info.sections.push_back(SectionInfo{0, base_offset, 8});

        std::size_t position = 8;

        if (position + 3 > length) {
            throw_error(ErrorCode::TruncatedStream, base_offset + position,
                         "Truncated Section 1 length field");
        }
        const std::uint64_t section1_offset = base_offset + position;
        const std::uint32_t section1_length = read_u24(data + position);
        if (section1_length < 4U || position + section1_length > length) {
            throw_error(ErrorCode::InvalidSectionLength, section1_offset,
                        "Invalid Section 1 length");
        }
        info.sections.push_back(SectionInfo{1, section1_offset, section1_length});

        Identification& id = info.identification;
        const std::size_t s1 = position;
        auto s1_byte = [&](std::size_t octet_zero_based) -> std::uint8_t {
            return octet_zero_based < section1_length ? data[s1 + octet_zero_based] : 0;
        };
        id.master_table = s1_byte(3);
        id.centre = static_cast<std::uint16_t>((s1_byte(4) << 8) | s1_byte(5));
        id.subcentre = static_cast<std::uint16_t>((s1_byte(6) << 8) | s1_byte(7));
        id.update_sequence = s1_byte(8);
        id.optional_section_flag = s1_byte(9);
        id.data_category = s1_byte(10);
        id.data_subcategory = s1_byte(11);
        id.local_data_subcategory = s1_byte(12);
        id.master_table_version = s1_byte(13);
        id.local_table_version = s1_byte(14);
        id.year = static_cast<std::uint16_t>((s1_byte(15) << 8) | s1_byte(16));
        id.month = s1_byte(17);
        id.day = s1_byte(18);
        id.hour = s1_byte(19);
        id.minute = s1_byte(20);
        id.second = s1_byte(21);
        if (section1_length > 22U) {
            id.trailing_bytes.assign(data + s1 + 22, data + s1 + section1_length);
        }
        position += section1_length;

        bool has_optional = id.optional_section_flag != 0;
        std::uint32_t optional_length = 0;
        if (has_optional) {
            if (position + 3 > length) {
                throw_error(ErrorCode::TruncatedStream, base_offset + position,
                             "Truncated Section 2 length field");
            }
            const std::uint64_t offset2 = base_offset + position;
            optional_length = read_u24(data + position);
            if (optional_length < 3U || position + optional_length > length) {
                throw_error(ErrorCode::InvalidSectionLength, offset2,
                            "Invalid optional Section 2 length");
            }
            info.sections.push_back(SectionInfo{2, offset2, optional_length});
            position += optional_length;
        }

        if (position + 7 > length) {
            throw_error(ErrorCode::TruncatedStream, base_offset + position,
                         "Truncated Section 3 header");
        }
        const std::uint64_t section3_offset = base_offset + position;
        const std::uint32_t section3_length = read_u24(data + position);
        if (section3_length < 7U || ((section3_length - 7U) % 2U) != 0U ||
            position + section3_length > length) {
            throw_error(ErrorCode::InvalidSectionLength, section3_offset,
                        "Invalid Section 3 length or descriptor alignment");
        }
        info.subset_count = read_u16(data + position + 4);
        info.flags = data[position + 6];
        info.observed = (info.flags & 0x80U) != 0;
        info.compressed = (info.flags & 0x40U) != 0;
        info.sections.push_back(SectionInfo{3, section3_offset, section3_length});

        const std::size_t descriptor_start = position + 7;
        const std::size_t descriptor_count = (section3_length - 7U) / 2U;
        std::vector<RawToken> tokens;
        tokens.reserve(descriptor_count);
        for (std::size_t index = 0; index < descriptor_count; ++index) {
            const std::size_t rel = descriptor_start + index * 2;
            const std::uint8_t first = data[rel];
            const std::uint8_t second = data[rel + 1];
            const std::uint16_t wire = read_u16(data + rel);
            const std::uint32_t code = descriptor_code(first, second);
            const std::uint64_t offset = base_offset + rel;
            tokens.push_back(RawToken{code, wire, offset,
                                      static_cast<std::uint8_t>(wire >> 14),
                                      static_cast<std::uint8_t>((wire >> 8) & 0x3F),
                                      second});
            info.root_descriptors.push_back(
                DescriptorInfo{code, wire, offset,
                               static_cast<std::uint8_t>(wire >> 14),
                               static_cast<std::uint8_t>((wire >> 8) & 0x3F), second});
        }
        position += section3_length;

        std::uint32_t node_count = 0;
        TemplateBuilder builder(tables, tokens, node_count, options.max_template_nodes, 0);
        std::vector<Node> roots = builder.build_all();

        if (position + 4 > length) {
            throw_error(ErrorCode::TruncatedStream, base_offset + position,
                         "Truncated Section 4 header");
        }
        const std::uint64_t section4_offset = base_offset + position;
        const std::uint32_t section4_length = read_u24(data + position);
        if (section4_length < 4U || position + section4_length > length) {
            throw_error(ErrorCode::InvalidSectionLength, section4_offset,
                        "Invalid Section 4 length");
        }
        info.sections.push_back(SectionInfo{4, section4_offset, section4_length});

        const std::size_t data_relative = position + 4;
        const std::size_t data_size = section4_length - 4U;
        position += section4_length;

        if (position + 4 > length || std::memcmp(data + position, "7777", 4) != 0) {
            throw_error(ErrorCode::BadTailMarker, base_offset + position,
                         "Expected BUFR end marker 7777 at offset " +
                             std::to_string(base_offset + position),
                         base_offset + position);
        }
        info.sections.push_back(SectionInfo{5, base_offset + position, 4});
        position += 4;

        const std::uint64_t summed_length = 8ULL + section1_length +
                                            (has_optional ? static_cast<std::uint64_t>(optional_length) : 0ULL) +
                                            section3_length + section4_length + 4ULL;
        if (summed_length != declared_total || position != length) {
            throw_error(ErrorCode::LengthMismatch, base_offset + 4,
                        "Sum of section lengths is " + std::to_string(summed_length) +
                            " but Section 0 total length is " + std::to_string(declared_total),
                        base_offset + length);
        }

        sink.message_start(info);

        const bool zero_subsets = info.subset_count == 0;
        if (!zero_subsets) {
            BitReader reader(data + data_relative, data_size);
            const std::uint64_t data_bit_base = (base_offset + data_relative) * 8ULL;
            if (info.compressed) {
                CompressedDecoder decoder(reader, sink, info.subset_count, data_bit_base);
                decoder.run(roots);
            } else {
                UncompressedDecoder decoder(reader, sink, info.subset_count, data_bit_base);
                decoder.run(roots);
            }
            if (!reader.ok()) {
                throw_error(ErrorCode::TruncatedData,
                            reader_error_offset(reader, data_bit_base),
                            "Section 4 bit stream ended before decoding completed");
            }
        }

        sink.message_end(info);
        return DecodeOutcome{{}, zero_subsets};
    } catch (const DecodeError& error) {
        return DecodeOutcome{error, false};
    } catch (const std::exception& exception) {
        return DecodeOutcome{DecodeError{ErrorCode::InternalError, base_offset, 0,
                                         exception.what()}, false};
    }
}

} // namespace bufr::detail
