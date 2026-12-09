#include "aper/encoder.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace aper {
namespace {

uint64_t bits_needed(uint64_t range) {
    if (range <= 1) return 0;
    uint64_t bits = 0;
    uint64_t v = range - 1;
    while (v) {
        ++bits;
        v >>= 1;
    }
    return bits;
}

struct Writer {
    std::vector<uint8_t> bytes;
    uint64_t pos = 0;

    void write_bits(uint32_t count, uint64_t value) {
        if (count > 64) throw std::invalid_argument("bit count too large");
        for (uint32_t i = 0; i < count; ++i) {
            const bool bit =
                ((value >> (count - 1 - i)) & 1u) != 0;
            if ((pos & 7u) == 0) bytes.push_back(0);
            if (bit)
                bytes.back() |= static_cast<uint8_t>(1u << (7u - (pos & 7u)));
            ++pos;
        }
    }

    void write_byte(uint8_t value) {
        if ((pos & 7u) != 0) throw std::invalid_argument("unaligned byte write");
        bytes.push_back(value);
        pos += 8;
    }

    void write_bytes(const std::vector<uint8_t>& data) {
        if ((pos & 7u) != 0) throw std::invalid_argument("unaligned bytes write");
        bytes.insert(bytes.end(), data.begin(), data.end());
        pos += static_cast<uint64_t>(data.size()) * 8u;
    }

    void align_zero() {
        const uint32_t pad = static_cast<uint32_t>((8u - (pos & 7u)) & 7u);
        if (pad) write_bits(pad, 0);
    }
};

void write_small_length(Writer& w, uint64_t n) {
    if (n >= 16384) throw std::invalid_argument("small length too large");
    if (n < 128) {
        w.write_byte(static_cast<uint8_t>(n));
    } else {
        w.write_byte(static_cast<uint8_t>(0x80u | (n >> 8)));
        w.write_byte(static_cast<uint8_t>(n & 0xFFu));
    }
}

void write_constrained(Writer& w, uint64_t lower, uint64_t upper,
                       uint64_t value) {
    if (value < lower || value > upper)
        throw std::invalid_argument("value outside constraint");
    const uint64_t range = upper - lower + 1;
    if (range == 1) return;
    const uint64_t raw = value - lower;
    if (range <= 255) {
        w.write_bits(static_cast<uint32_t>(bits_needed(range)), raw);
    } else {
        w.align_zero();
        const uint32_t width = range <= 256 ? 8u : 16u;
        w.write_bits(width, raw);
    }
}

void write_normally_small(Writer& w, uint64_t value, uint64_t lower) {
    if (value < lower) throw std::invalid_argument("normally-small underflow");
    const uint64_t adjusted = value - lower;
    if (adjusted <= 63) {
        w.write_bits(1, 0);
        w.write_bits(6, adjusted);
        return;
    }
    w.write_bits(1, 1);
    w.align_zero();
    if (adjusted >= 16384)
        throw std::invalid_argument("normally-small value too large");
    write_small_length(w, adjusted);
}

void write_general_length_prefix(Writer& w, uint64_t n) {
    w.align_zero();
    while (n >= 16384) {
        uint64_t k = n / 16384;
        if (k > 4) k = 4;
        w.write_byte(static_cast<uint8_t>(0xC0u | k));
        n -= k * 16384;
    }
    write_small_length(w, n);
}

std::vector<uint8_t> unsigned_octets(uint64_t value, bool force_one);

std::vector<uint8_t> integer_octets(int64_t value) {
    if (value >= 0) {
        auto bytes = unsigned_octets(static_cast<uint64_t>(value), true);
        if ((bytes.front() & 0x80u) != 0) bytes.insert(bytes.begin(), 0);
        return bytes;
    }
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = static_cast<uint8_t>((value >> (56 - i * 8)) & 0xFF);
    size_t start = 0;
    while (start < 7 && raw[start] == 0xFF && (raw[start + 1] & 0x80u) != 0)
        ++start;
    return std::vector<uint8_t>(raw + start, raw + 8);
}

std::vector<uint8_t> unsigned_octets(uint64_t value, bool force_one) {
    std::vector<uint8_t> out;
    uint64_t v = value;
    if (v == 0 && force_one) return {0};
    do {
        out.insert(out.begin(), static_cast<uint8_t>(v & 0xFFu));
        v >>= 8;
    } while (v);
    return out;
}

const Field* find_field(const Value& value, const std::string& name) {
    for (const Field& field : value.fields) {
        if (field.name == name && field.present) return &field;
    }
    return nullptr;
}

void encode_value(const Type& type, const Value& value, Writer& w,
                  uint32_t depth, uint32_t max_depth);

void encode_open_type(const Type& inner, const Value& value, Writer& w,
                      uint32_t depth, uint32_t max_depth) {
    if (depth > max_depth) throw std::invalid_argument("nesting too deep");
    Writer inner_writer;
    encode_value(inner, value, inner_writer, depth, max_depth);
    inner_writer.align_zero();
    const uint64_t n = inner_writer.bytes.size();
    uint64_t left = n;
    uint64_t consumed = 0;
    w.align_zero();
    while (left >= 16384) {
        uint64_t k = left / 16384;
        if (k > 4) k = 4;
        w.write_byte(static_cast<uint8_t>(0xC0u | k));
        const uint64_t chunk = k * 16384;
        for (uint64_t i = 0; i < chunk; ++i)
            w.write_byte(inner_writer.bytes[static_cast<size_t>(consumed + i)]);
        consumed += chunk;
        left -= chunk;
    }
    write_small_length(w, left);
    for (uint64_t i = 0; i < left; ++i)
        w.write_byte(inner_writer.bytes[static_cast<size_t>(consumed + i)]);
}

void encode_length_and_bytes(Writer& w, const std::vector<uint8_t>& data) {
    uint64_t left = data.size();
    uint64_t consumed = 0;
    w.align_zero();
    while (left >= 16384) {
        uint64_t k = left / 16384;
        if (k > 4) k = 4;
        w.write_byte(static_cast<uint8_t>(0xC0u | k));
        const uint64_t chunk = k * 16384;
        for (uint64_t i = 0; i < chunk; ++i)
            w.write_byte(data[static_cast<size_t>(consumed + i)]);
        consumed += chunk;
        left -= chunk;
    }
    write_small_length(w, left);
    for (uint64_t i = 0; i < left; ++i)
        w.write_byte(data[static_cast<size_t>(consumed + i)]);
}

void encode_octets(const Type& type, const Value& value, Writer& w,
                   uint32_t depth, uint32_t max_depth) {
    if (!value.octet_string)
        throw std::invalid_argument("OCTET STRING value missing");
    const auto& data = value.octet_string->data;
    const uint64_t n = data.size();
    bool extension = false;
    if (type.size_extensible) {
        extension = !(type.has_size_upper && n <= type.size_upper &&
                      (!type.has_size_lower || n >= type.size_lower));
        w.write_bits(1, extension ? 1 : 0);
    }
    if (extension) {
        encode_length_and_bytes(w, data);
        return;
    }
    if (type.fixed_size) {
        if (n != type.size_lower)
            throw std::invalid_argument("fixed OCTET STRING size mismatch");
    } else if (type.has_size_upper && type.size_upper < 65536) {
        const uint64_t lb = type.has_size_lower ? type.size_lower : 0;
        write_constrained(w, lb, type.size_upper, n);
    } else {
        encode_length_and_bytes(w, data);
        return;
    }
    if (!(type.fixed_size && n <= 2)) w.align_zero();
    for (uint8_t byte : data) w.write_byte(byte);
    (void)depth;
    (void)max_depth;
}

void encode_bits(const Type& type, const Value& value, Writer& w,
                 uint32_t depth, uint32_t max_depth) {
    if (!value.bit_string)
        throw std::invalid_argument("BIT STRING value missing");
    const auto& bits = *value.bit_string;
    bool extension = false;
    if (type.size_extensible) {
        extension = !(type.has_size_upper && bits.bit_length <= type.size_upper &&
                      (!type.has_size_lower ||
                       bits.bit_length >= type.size_lower));
        w.write_bits(1, extension ? 1 : 0);
    }
    if (extension) {
        uint64_t left = bits.bit_length;
        uint64_t at = 0;
        w.align_zero();
        while (left >= 16384) {
            uint64_t k = left / 16384;
            if (k > 4) k = 4;
            w.write_byte(static_cast<uint8_t>(0xC0u | k));
            const uint64_t chunk = k * 16384;
            for (uint64_t i = 0; i < chunk; ++i)
                w.write_bits(1, bits.bit(at + i) ? 1 : 0);
            at += chunk;
            left -= chunk;
        }
        write_small_length(w, left);
        for (uint64_t i = 0; i < left; ++i)
            w.write_bits(1, bits.bit(at + i) ? 1 : 0);
        w.align_zero();
        return;
    }
    const bool fixed_short = type.fixed_size && bits.bit_length < 16;
    bool chunked_general = false;
    if (type.fixed_size) {
        if (bits.bit_length != type.size_lower)
            throw std::invalid_argument("fixed BIT STRING size mismatch");
        if (!fixed_short) w.align_zero();
    } else if (type.has_size_upper && type.size_upper < 65536) {
        const uint64_t lb = type.has_size_lower ? type.size_lower : 0;
        write_constrained(w, lb, type.size_upper, bits.bit_length);
        w.align_zero();
    } else {
        chunked_general = true;
        uint64_t left = bits.bit_length;
        uint64_t at = 0;
        w.align_zero();
        while (left >= 16384) {
            uint64_t k = left / 16384;
            if (k > 4) k = 4;
            w.write_byte(static_cast<uint8_t>(0xC0u | k));
            const uint64_t chunk = k * 16384;
            for (uint64_t i = 0; i < chunk; ++i)
                w.write_bits(1, bits.bit(at + i) ? 1 : 0);
            at += chunk;
            left -= chunk;
        }
        write_small_length(w, left);
        for (uint64_t i = 0; i < left; ++i)
            w.write_bits(1, bits.bit(at + i) ? 1 : 0);
    }
    if (!chunked_general) {
        for (uint64_t i = 0; i < bits.bit_length; ++i)
            w.write_bits(1, bits.bit(i) ? 1 : 0);
    }
    if (!fixed_short) w.align_zero();
    (void)depth;
    (void)max_depth;
}

void encode_integer(const Type& type, const Value& value, Writer& w,
                    uint32_t depth, uint32_t max_depth) {
    const int64_t number = value.integer;
    bool extension = false;
    if (type.extensible) {
        if (type.has_lower && type.has_upper)
            extension = number < type.lower || number > type.upper;
        else if (type.has_lower)
            extension = number < type.lower;
        w.write_bits(1, extension ? 1 : 0);
    }
    if (extension) {
        const auto octets = integer_octets(number);
        write_general_length_prefix(w, octets.size());
        for (uint8_t byte : octets) w.write_byte(byte);
        return;
    }
    if (type.has_lower && type.has_upper) {
        const unsigned __int128 span =
            static_cast<unsigned __int128>(
                static_cast<__int128>(type.upper) -
                static_cast<__int128>(type.lower)) +
            1;
        if (span <= 65536) {
            const uint64_t range = static_cast<uint64_t>(span);
            const uint64_t offset =
                static_cast<uint64_t>(number - type.lower);
            write_constrained(w, 0, range - 1, offset);
        } else {
            const uint64_t offset =
                static_cast<uint64_t>(number - type.lower);
            const auto octets = unsigned_octets(offset, true);
            write_general_length_prefix(w, octets.size());
            for (uint8_t byte : octets) w.write_byte(byte);
        }
    } else if (type.has_lower) {
        const uint64_t offset = static_cast<uint64_t>(number - type.lower);
        const auto octets = integer_octets(static_cast<int64_t>(offset));
        write_general_length_prefix(w, octets.size());
        for (uint8_t byte : octets) w.write_byte(byte);
    } else {
        const auto octets = integer_octets(number);
        write_general_length_prefix(w, octets.size());
        for (uint8_t byte : octets) w.write_byte(byte);
    }
    (void)depth;
    (void)max_depth;
}

void encode_sequence(const Type& type, const Value& value, Writer& w,
                     uint32_t depth, uint32_t max_depth) {
    bool any_extension = false;
    for (const Component& c : type.extension_additions) {
        if (find_field(value, c.name)) {
            any_extension = true;
            break;
        }
    }
    bool ext_bit = false;
    if (type.sequence_extensible) {
        ext_bit = any_extension;
        w.write_bits(1, ext_bit ? 1 : 0);
    }
    for (const Component& c : type.components) {
        if (!c.optional) continue;
        const Field* f = find_field(value, c.name);
        w.write_bits(1, f ? 1 : 0);
    }
    for (const Component& c : type.components) {
        const Field* f = find_field(value, c.name);
        if (!f) {
            if (c.optional) continue;
            throw std::invalid_argument("mandatory field missing");
        }
        encode_value(*c.type, f->value, w, depth + 1, max_depth);
    }
    if (ext_bit) {
        const uint64_t count = type.extension_additions.size();
        write_normally_small(w, count, 1);
        for (const Component& c : type.extension_additions)
            w.write_bits(1, find_field(value, c.name) ? 1 : 0);
        for (const Component& c : type.extension_additions) {
            const Field* f = find_field(value, c.name);
            if (f) encode_open_type(*c.type, f->value, w, depth + 1, max_depth);
        }
    }
}

void encode_choice(const Type& type, const Value& value, Writer& w,
                   uint32_t depth, uint32_t max_depth) {
    const Value* selected = value.selected.get();
    if (!selected) throw std::invalid_argument("CHOICE has no selection");
    uint64_t index = value.selected_index;
    const bool is_ext = index >= type.alternatives.size();
    if (type.choice_extensible) w.write_bits(1, is_ext ? 1 : 0);
    if (!is_ext) {
        if (type.alternatives.empty())
            throw std::invalid_argument("empty CHOICE");
        write_constrained(w, 0, type.alternatives.size() - 1, index);
        encode_value(*type.alternatives[static_cast<size_t>(index)].type,
                     *selected, w, depth + 1, max_depth);
    } else {
        const uint64_t ext_index = index - type.alternatives.size();
        write_normally_small(w, ext_index, 0);
        if (ext_index >= type.extension_alternatives.size())
            throw std::invalid_argument("unknown extension alternative");
        encode_open_type(
            *type.extension_alternatives[static_cast<size_t>(ext_index)].type,
            *selected, w, depth + 1, max_depth);
    }
}

void encode_enumerated(const Type& type, const Value& value, Writer& w,
                       uint32_t depth, uint32_t max_depth) {
    const uint64_t index = value.enum_index;
    const bool is_ext = index >= type.enum_names.size();
    if (type.extensible) w.write_bits(1, is_ext ? 1 : 0);
    if (!is_ext) {
        if (type.enum_names.empty())
            throw std::invalid_argument("empty ENUMERATED");
        write_constrained(w, 0, type.enum_names.size() - 1, index);
    } else {
        write_normally_small(w, index - type.enum_names.size(), 0);
    }
    (void)depth;
    (void)max_depth;
}

void encode_sequence_of(const Type& type, const Value& value, Writer& w,
                        uint32_t depth, uint32_t max_depth) {
    if (!type.element) throw std::invalid_argument("SEQUENCE OF has no element");
    const uint64_t n = value.elements.size();
    bool extension = false;
    if (type.size_extensible) {
        extension = !(type.has_size_upper && n <= type.size_upper &&
                      (!type.has_size_lower || n >= type.size_lower));
        w.write_bits(1, extension ? 1 : 0);
    }
    bool chunked_general = false;
    if (extension) {
        chunked_general = true;
        // General length with chunks of elements.
        uint64_t left = n;
        uint64_t at = 0;
        w.align_zero();
        while (left >= 16384) {
            uint64_t k = left / 16384;
            if (k > 4) k = 4;
            w.write_byte(static_cast<uint8_t>(0xC0u | k));
            const uint64_t chunk = k * 16384;
            for (uint64_t i = 0; i < chunk; ++i)
                encode_value(*type.element, value.elements[static_cast<size_t>(at + i)],
                             w, depth + 1, max_depth);
            at += chunk;
            left -= chunk;
        }
        write_small_length(w, left);
        for (uint64_t i = 0; i < left; ++i)
            encode_value(*type.element, value.elements[static_cast<size_t>(at + i)],
                         w, depth + 1, max_depth);
        return;
    }
    if (type.fixed_size) {
        if (n != type.size_lower)
            throw std::invalid_argument("SEQUENCE OF fixed count mismatch");
    } else if (type.has_size_upper && type.size_upper < 65536) {
        const uint64_t lb = type.has_size_lower ? type.size_lower : 0;
        write_constrained(w, lb, type.size_upper, n);
    } else {
        chunked_general = true;
        uint64_t left = n;
        uint64_t at = 0;
        w.align_zero();
        while (left >= 16384) {
            uint64_t k = left / 16384;
            if (k > 4) k = 4;
            w.write_byte(static_cast<uint8_t>(0xC0u | k));
            const uint64_t chunk = k * 16384;
            for (uint64_t i = 0; i < chunk; ++i)
                encode_value(*type.element, value.elements[static_cast<size_t>(at + i)],
                             w, depth + 1, max_depth);
            at += chunk;
            left -= chunk;
        }
        write_small_length(w, left);
        for (uint64_t i = 0; i < left; ++i)
            encode_value(*type.element, value.elements[static_cast<size_t>(at + i)],
                         w, depth + 1, max_depth);
    }
    if (!chunked_general) {
        for (uint64_t i = 0; i < n; ++i)
            encode_value(*type.element,
                         value.elements[static_cast<size_t>(i)], w,
                         depth + 1, max_depth);
    }
}

void encode_value(const Type& type, const Value& value, Writer& w,
                  uint32_t depth, uint32_t max_depth) {
    if (depth > max_depth) throw std::invalid_argument("nesting too deep");
    switch (type.kind) {
        case TypeKind::Boolean:
            w.write_bits(1, value.boolean_value ? 1 : 0);
            break;
        case TypeKind::Null:
            break;
        case TypeKind::Integer:
            encode_integer(type, value, w, depth, max_depth);
            break;
        case TypeKind::Enumerated:
            encode_enumerated(type, value, w, depth, max_depth);
            break;
        case TypeKind::BitString:
            encode_bits(type, value, w, depth, max_depth);
            break;
        case TypeKind::OctetString:
            encode_octets(type, value, w, depth, max_depth);
            break;
        case TypeKind::Sequence:
            encode_sequence(type, value, w, depth, max_depth);
            break;
        case TypeKind::Choice:
            encode_choice(type, value, w, depth, max_depth);
            break;
        case TypeKind::SequenceOf:
            encode_sequence_of(type, value, w, depth, max_depth);
            break;
        case TypeKind::OpenType: {
            if (!value.open_type)
                throw std::invalid_argument("open type value missing");
            encode_length_and_bytes(w, value.open_type->data);
            break;
        }
    }
}

}  // namespace

Encoder::Encoder(TypePtr root, EncoderOptions options)
    : root_(std::move(root)), options_(std::move(options)) {}

std::vector<uint8_t> Encoder::encode(const Value& value) const {
    if (!root_) throw std::invalid_argument("encoder has no root type");
    Writer writer;
    encode_value(*root_, value, writer, 1, options_.max_depth);
    writer.align_zero();
    return writer.bytes;
}

}  // namespace aper
