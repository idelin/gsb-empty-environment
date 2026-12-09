#include "stdf4/stdf4.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace stdf4 {

const char* endian_name(Endian endian) {
    return endian == Endian::Big ? "big" : "little";
}

const char* error_category(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "ok";
        case ErrorCode::InvalidFirstRecord: return "invalid_first_record";
        case ErrorCode::UnknownByteOrder: return "unknown_processor_byte_order";
        case ErrorCode::RecordLengthMismatch: return "record_length_mismatch";
        case ErrorCode::InvalidVariantType: return "invalid_variant_type_code";
        case ErrorCode::TruncatedStream: return "truncated_stream";
        case ErrorCode::InvalidRecordHeader: return "invalid_record_header";
        case ErrorCode::InvalidFieldEncoding: return "invalid_field_encoding";
        case ErrorCode::ParserState: return "parser_state";
    }
    return "unknown_error";
}

const char* data_type_name(DataType type) {
    switch (type) {
        case DataType::Unknown: return "unknown";
        case DataType::ZeroBytes: return "B0";
        case DataType::U1: return "U*1";
        case DataType::U2: return "U*2";
        case DataType::U4: return "U*4";
        case DataType::U8: return "U*8";
        case DataType::I1: return "I*1";
        case DataType::I2: return "I*2";
        case DataType::I4: return "I*4";
        case DataType::I8: return "I*8";
        case DataType::R4: return "R*4";
        case DataType::R8: return "R*8";
        case DataType::Binary: return "B*n";
        case DataType::FixedChar: return "C*f";
        case DataType::VariableChar: return "C*n";
        case DataType::LongVariableChar: return "S*n";
        case DataType::VariableBytes: return "B*n";
        case DataType::BitFieldD: return "D*n";
        case DataType::Nibble: return "N*1";
        case DataType::NibbleArray: return "N*n[]";
        case DataType::U1Array: return "U*1[]";
        case DataType::U2Array: return "U*2[]";
        case DataType::U4Array: return "U*4[]";
        case DataType::U8Array: return "U*8[]";
        case DataType::I1Array: return "I*1[]";
        case DataType::I2Array: return "I*2[]";
        case DataType::I4Array: return "I*4[]";
        case DataType::I8Array: return "I*8[]";
        case DataType::R4Array: return "R*4[]";
        case DataType::R8Array: return "R*8[]";
        case DataType::StringArray: return "C*n[]";
        case DataType::VariantArray: return "V*n";
    }
    return "unknown";
}

EventListener::~EventListener() = default;

const FieldEvent* find_field(const Record& record, const std::string& name) {
    for (const FieldEvent& field : record.fields) {
        if (field.name == name) {
            return &field;
        }
    }
    return nullptr;
}

std::uint64_t field_as_uint(const FieldEvent& field) {
    switch (field.type) {
        case DataType::U1:
        case DataType::U2:
        case DataType::U4:
        case DataType::U8:
        case DataType::Nibble:
            return field.value.uinteger;
        case DataType::Binary:
            return field.value.bytes.empty() ? 0 : field.value.bytes.front();
        case DataType::I1:
        case DataType::I2:
        case DataType::I4:
        case DataType::I8:
            return static_cast<std::uint64_t>(field.value.sinteger);
        default:
            return field.value.uinteger;
    }
}

std::int64_t field_as_int(const FieldEvent& field) {
    switch (field.type) {
        case DataType::I1:
        case DataType::I2:
        case DataType::I4:
        case DataType::I8:
            return field.value.sinteger;
        case DataType::U1:
        case DataType::U2:
        case DataType::U4:
        case DataType::U8:
            return static_cast<std::int64_t>(field.value.uinteger);
        default:
            return field.value.sinteger;
    }
}

double field_as_real(const FieldEvent& field) {
    if (field.type == DataType::R4 || field.type == DataType::R8) {
        return field.value.real;
    }
    if (field.type == DataType::I1 || field.type == DataType::I2 ||
        field.type == DataType::I4 || field.type == DataType::I8) {
        return static_cast<double>(field.value.sinteger);
    }
    return static_cast<double>(field.value.uinteger);
}

namespace {

std::uint16_t load_u16(const std::uint8_t* p, Endian endian) {
    if (endian == Endian::Big) {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
    }
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t load_u32(const std::uint8_t* p, Endian endian) {
    if (endian == Endian::Big) {
        return (static_cast<std::uint32_t>(p[0]) << 24) |
               (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
    }
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_u64(const std::uint8_t* p, Endian endian) {
    std::uint64_t value = 0;
    if (endian == Endian::Big) {
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | p[i];
        }
    } else {
        for (int i = 7; i >= 0; --i) {
            value = (value << 8) | p[i];
        }
    }
    return value;
}

std::string record_name(std::uint8_t type, std::uint8_t subtype) {
    const std::uint32_t key = (static_cast<std::uint32_t>(type) << 8) | subtype;
    switch (key) {
        case 0x000A: return "FAR";
        case 0x0014: return "ATR";
        case 0x001E: return "VUR";
        case 0x010A: return "MIR";
        case 0x0114: return "MRR";
        case 0x011E: return "PCR";
        case 0x0128: return "HBR";
        case 0x0132: return "SBR";
        case 0x0146: return "RDR";
        case 0x0150: return "SDR";
        case 0x020A: return "WIR";
        case 0x0214: return "WRR";
        case 0x021E: return "WCR";
        case 0x050A: return "PIR";
        case 0x0514: return "PRR";
        case 0x0A1E: return "TSR";
        case 0x0A28: return "TDR";
        case 0x0F0A: return "PTR";
        case 0x0F0F: return "MPR";
        case 0x0F14: return "FTR";
        case 0x0F1E: return "BPS";
        case 0x0F28: return "EPS";
        case 0x143C: return "PMR";
        case 0x143E: return "PGR";
        case 0x143F: return "PLR";
        case 0x320A: return "GDR";
        case 0x321E: return "DTR";
        default: return "UNKNOWN";
    }
}

class BodyReader {
public:
    BodyReader(const std::vector<std::uint8_t>& body, std::uint64_t body_offset,
               Endian endian, ParseError& error)
        : body_(body), body_offset_(body_offset), endian_(endian), error_(error) {}

    std::size_t pos() const noexcept { return pos_; }
    std::size_t size() const noexcept { return body_.size(); }
    std::uint64_t base_offset() const noexcept { return body_offset_; }
    std::uint64_t current_offset() const noexcept { return body_offset_ + pos_; }
    Endian endian() const noexcept { return endian_; }

    bool fail(ErrorCode code, std::uint64_t offset, std::string message) {
        if (!error_) {
            error_ = ParseError{code, offset, error_category(code), std::move(message)};
        }
        return false;
    }

    bool need(std::size_t count) {
        if (count > body_.size() - pos_) {
            return fail(ErrorCode::RecordLengthMismatch, current_offset(),
                        "field extends beyond declared REC_LEN");
        }
        return true;
    }

    bool read_u8(std::uint8_t& value) {
        if (!need(1)) return false;
        value = body_[pos_++];
        return true;
    }

    bool read_u16(std::uint16_t& value) {
        if (!need(2)) return false;
        value = load_u16(body_.data() + pos_, endian_);
        pos_ += 2;
        return true;
    }

    bool read_u32(std::uint32_t& value) {
        if (!need(4)) return false;
        value = load_u32(body_.data() + pos_, endian_);
        pos_ += 4;
        return true;
    }

    bool read_u64(std::uint64_t& value) {
        if (!need(8)) return false;
        value = load_u64(body_.data() + pos_, endian_);
        pos_ += 8;
        return true;
    }

    bool read_i8(std::int8_t& value) {
        std::uint8_t raw;
        if (!read_u8(raw)) return false;
        value = static_cast<std::int8_t>(raw);
        return true;
    }

    bool read_i16(std::int16_t& value) {
        std::uint16_t raw;
        if (!read_u16(raw)) return false;
        value = static_cast<std::int16_t>(raw);
        return true;
    }

    bool read_i32(std::int32_t& value) {
        std::uint32_t raw;
        if (!read_u32(raw)) return false;
        value = static_cast<std::int32_t>(raw);
        return true;
    }

    bool read_i64(std::int64_t& value) {
        std::uint64_t raw;
        if (!read_u64(raw)) return false;
        value = static_cast<std::int64_t>(raw);
        return true;
    }

    bool read_r4(double& value) {
        std::uint32_t bits;
        if (!read_u32(bits)) return false;
        float single;
        std::memcpy(&single, &bits, sizeof(single));
        value = static_cast<double>(single);
        return true;
    }

    bool read_r8(double& value) {
        std::uint64_t bits;
        if (!read_u64(bits)) return false;
        double real;
        std::memcpy(&real, &bits, sizeof(real));
        value = real;
        return true;
    }

    bool read_bytes(std::size_t count, std::vector<std::uint8_t>& output) {
        if (!need(count)) return false;
        output.assign(body_.begin() + static_cast<std::ptrdiff_t>(pos_),
                      body_.begin() + static_cast<std::ptrdiff_t>(pos_ + count));
        pos_ += count;
        return true;
    }

private:
    const std::vector<std::uint8_t>& body_;
    std::uint64_t body_offset_;
    Endian endian_;
    std::size_t pos_ = 0;
    ParseError& error_;
};

void add_field(Record& record, std::string name, DataType type,
               std::uint64_t offset, std::uint32_t encoded_size, FieldValue value) {
    FieldEvent field;
    field.offset = offset;
    field.encoded_size = encoded_size;
    field.field_index = static_cast<std::uint32_t>(record.fields.size());
    field.record_type = record.header.type;
    field.record_subtype = record.header.subtype;
    field.name = std::move(name);
    field.type = type;
    field.value = std::move(value);
    record.fields.push_back(std::move(field));
}

bool emit_u(Record& record, BodyReader& reader, const char* name, DataType type, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    if (width == 1) {
        std::uint8_t raw;
        if (!reader.read_u8(raw)) return false;
        value.uinteger = raw;
    } else if (width == 2) {
        std::uint16_t raw;
        if (!reader.read_u16(raw)) return false;
        value.uinteger = raw;
    } else if (width == 4) {
        std::uint32_t raw;
        if (!reader.read_u32(raw)) return false;
        value.uinteger = raw;
    } else {
        std::uint64_t raw;
        if (!reader.read_u64(raw)) return false;
        value.uinteger = raw;
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_i(Record& record, BodyReader& reader, const char* name, DataType type, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    if (width == 1) {
        std::int8_t raw;
        if (!reader.read_i8(raw)) return false;
        value.sinteger = raw;
    } else if (width == 2) {
        std::int16_t raw;
        if (!reader.read_i16(raw)) return false;
        value.sinteger = raw;
    } else if (width == 4) {
        std::int32_t raw;
        if (!reader.read_i32(raw)) return false;
        value.sinteger = raw;
    } else {
        std::int64_t raw;
        if (!reader.read_i64(raw)) return false;
        value.sinteger = raw;
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_r(Record& record, BodyReader& reader, const char* name, DataType type, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    if (width == 4) {
        if (!reader.read_r4(value.real)) return false;
    } else {
        if (!reader.read_r8(value.real)) return false;
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_fixed_bytes(Record& record, BodyReader& reader, const char* name, std::size_t width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::vector<std::uint8_t> raw;
    if (!reader.read_bytes(width, raw)) return false;
    FieldValue value;
    value.type = DataType::Binary;
    value.bytes = std::move(raw);
    add_field(record, name, DataType::Binary, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_fixed_char(Record& record, BodyReader& reader, const char* name, std::size_t width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::vector<std::uint8_t> raw;
    if (!reader.read_bytes(width, raw)) return false;
    FieldValue value;
    value.type = DataType::FixedChar;
    value.text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
    add_field(record, name, DataType::FixedChar, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_variable_char(Record& record, BodyReader& reader, const char* name) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::uint8_t length;
    if (!reader.read_u8(length)) return false;
    std::vector<std::uint8_t> raw;
    if (length != 0 && !reader.read_bytes(length, raw)) return false;
    FieldValue value;
    value.type = DataType::VariableChar;
    value.text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
    add_field(record, name, DataType::VariableChar, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

[[maybe_unused]] bool emit_long_variable_char(Record& record, BodyReader& reader, const char* name) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::uint16_t length;
    if (!reader.read_u16(length)) return false;
    std::vector<std::uint8_t> raw;
    if (length != 0 && !reader.read_bytes(length, raw)) return false;
    FieldValue value;
    value.type = DataType::LongVariableChar;
    value.text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
    add_field(record, name, DataType::LongVariableChar, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_variable_bytes(Record& record, BodyReader& reader, const char* name) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::uint8_t length;
    if (!reader.read_u8(length)) return false;
    std::vector<std::uint8_t> raw;
    if (length != 0 && !reader.read_bytes(length, raw)) return false;
    FieldValue value;
    value.type = DataType::VariableBytes;
    value.bytes = std::move(raw);
    add_field(record, name, DataType::VariableBytes, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

[[maybe_unused]] bool emit_bit_field_d(Record& record, BodyReader& reader, const char* name) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::uint16_t bit_count;
    if (!reader.read_u16(bit_count)) return false;
    const std::size_t byte_count = (static_cast<std::size_t>(bit_count) + 7u) / 8u;
    BitField bits;
    bits.bit_count = bit_count;
    if (byte_count != 0 && !reader.read_bytes(byte_count, bits.packed)) return false;
    FieldValue value;
    value.type = DataType::BitFieldD;
    value.bits = std::move(bits);
    add_field(record, name, DataType::BitFieldD, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_nibble_array(Record& record, BodyReader& reader, const char* name, std::uint16_t count) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    const std::size_t packed_count = (static_cast<std::size_t>(count) + 1u) / 2u;
    std::vector<std::uint8_t> packed;
    if (packed_count != 0 && !reader.read_bytes(packed_count, packed)) return false;
    NibbleArray nibbles;
    nibbles.nibbles.resize(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::uint8_t byte = packed[i / 2];
        nibbles.nibbles[i] = (i % 2 == 0) ? static_cast<std::uint8_t>(byte & 0x0F)
                                          : static_cast<std::uint8_t>((byte >> 4) & 0x0F);
    }
    FieldValue value;
    value.type = DataType::NibbleArray;
    value.nibbles = std::move(nibbles);
    add_field(record, name, DataType::NibbleArray, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

[[maybe_unused]] bool emit_u_array(Record& record, BodyReader& reader, const char* name,
                  DataType type, std::uint16_t count, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    value.integers.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        if (width == 1) {
            std::uint8_t raw;
            if (!reader.read_u8(raw)) return false;
            value.integers.push_back(raw);
        } else if (width == 2) {
            std::uint16_t raw;
            if (!reader.read_u16(raw)) return false;
            value.integers.push_back(raw);
        } else if (width == 4) {
            std::uint32_t raw;
            if (!reader.read_u32(raw)) return false;
            value.integers.push_back(raw);
        } else {
            std::uint64_t raw;
            if (!reader.read_u64(raw)) return false;
            value.integers.push_back(raw);
        }
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

[[maybe_unused]] bool emit_i_array(Record& record, BodyReader& reader, const char* name,
                  DataType type, std::uint16_t count, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    value.signed_integers.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        if (width == 1) {
            std::int8_t raw;
            if (!reader.read_i8(raw)) return false;
            value.signed_integers.push_back(raw);
        } else if (width == 2) {
            std::int16_t raw;
            if (!reader.read_i16(raw)) return false;
            value.signed_integers.push_back(raw);
        } else if (width == 4) {
            std::int32_t raw;
            if (!reader.read_i32(raw)) return false;
            value.signed_integers.push_back(raw);
        } else {
            std::int64_t raw;
            if (!reader.read_i64(raw)) return false;
            value.signed_integers.push_back(raw);
        }
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool emit_r_array(Record& record, BodyReader& reader, const char* name,
                  DataType type, std::uint16_t count, int width) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue value;
    value.type = type;
    value.reals.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        double real;
        if (width == 4) {
            if (!reader.read_r4(real)) return false;
        } else {
            if (!reader.read_r8(real)) return false;
        }
        value.reals.push_back(real);
    }
    add_field(record, name, type, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool is_known_variant_code(std::uint8_t code) {
    return code <= 8 || (code >= 10 && code <= 13);
}

bool emit_direct_dn(BodyReader& reader, BitField& bits);
bool decode_variant_scalar_u(BodyReader& reader, FieldValue& value, int width);
bool decode_variant_scalar_i(BodyReader& reader, FieldValue& value, int width);

bool emit_variant_array(Record& record, BodyReader& reader, std::uint16_t count) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    FieldValue array_value;
    array_value.type = DataType::VariantArray;
    array_value.variants.reserve(count);

    for (std::uint16_t i = 0; i < count; ++i) {
        const std::uint64_t code_offset = reader.current_offset();
        std::uint8_t code;
        if (!reader.read_u8(code)) return false;
        if (!is_known_variant_code(code)) {
            return reader.fail(ErrorCode::InvalidVariantType, code_offset,
                              "unknown STDF V*n/GDR type code");
        }

        VariantElement element;
        element.type_code = code;
        element.code_offset = code_offset;
        element.value_offset = reader.current_offset();
        FieldValue value;

        switch (code) {
            case 0:
                value.type = DataType::ZeroBytes;
                break;
            case 1:
                value.type = DataType::U1;
                if (!decode_variant_scalar_u(reader, value, 1)) return false;
                break;
            case 2:
                value.type = DataType::U2;
                if (!decode_variant_scalar_u(reader, value, 2)) return false;
                break;
            case 3:
                value.type = DataType::U4;
                if (!decode_variant_scalar_u(reader, value, 4)) return false;
                break;
            case 4:
                value.type = DataType::I1;
                if (!decode_variant_scalar_i(reader, value, 1)) return false;
                break;
            case 5:
                value.type = DataType::I2;
                if (!decode_variant_scalar_i(reader, value, 2)) return false;
                break;
            case 6:
                value.type = DataType::I4;
                if (!decode_variant_scalar_i(reader, value, 4)) return false;
                break;
            case 7:
                value.type = DataType::R4;
                if (!reader.read_r4(value.real)) return false;
                break;
            case 8:
                value.type = DataType::R8;
                if (!reader.read_r8(value.real)) return false;
                break;
            case 10: {
                value.type = DataType::VariableChar;
                std::uint8_t length;
                if (!reader.read_u8(length)) return false;
                std::vector<std::uint8_t> raw;
                if (length != 0 && !reader.read_bytes(length, raw)) return false;
                value.text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
                break;
            }
            case 11: {
                value.type = DataType::VariableBytes;
                std::uint8_t length;
                if (!reader.read_u8(length)) return false;
                if (length != 0 && !reader.read_bytes(length, value.bytes)) return false;
                break;
            }
            case 12:
                value.type = DataType::BitFieldD;
                if (!emit_direct_dn(reader, value.bits)) return false;
                break;
            case 13: {
                value.type = DataType::Nibble;
                std::uint8_t raw;
                if (!reader.read_u8(raw)) return false;
                value.uinteger = static_cast<std::uint64_t>(raw & 0x0F);
                value.bytes.push_back(raw);
                break;
            }
        }

        element.value = std::move(value);
        element.encoded_size = static_cast<std::uint32_t>(
            reader.current_offset() - element.code_offset);
        array_value.variants.push_back(std::move(element));
    }

    add_field(record, "GEN_DATA", DataType::VariantArray, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(array_value));
    return true;
}

bool emit_direct_dn(BodyReader& reader, BitField& bits) {
    std::uint16_t bit_count;
    if (!reader.read_u16(bit_count)) return false;
    bits.bit_count = bit_count;
    const std::size_t byte_count = (static_cast<std::size_t>(bit_count) + 7u) / 8u;
    if (byte_count != 0 && !reader.read_bytes(byte_count, bits.packed)) return false;
    return true;
}

bool decode_variant_scalar_u(BodyReader& reader, FieldValue& value, int width) {
    if (width == 1) {
        std::uint8_t raw;
        if (!reader.read_u8(raw)) return false;
        value.uinteger = raw;
    } else if (width == 2) {
        std::uint16_t raw;
        if (!reader.read_u16(raw)) return false;
        value.uinteger = raw;
    } else {
        std::uint32_t raw;
        if (!reader.read_u32(raw)) return false;
        value.uinteger = raw;
    }
    return true;
}

bool decode_variant_scalar_i(BodyReader& reader, FieldValue& value, int width) {
    if (width == 1) {
        std::int8_t raw;
        if (!reader.read_i8(raw)) return false;
        value.sinteger = raw;
    } else if (width == 2) {
        std::int16_t raw;
        if (!reader.read_i16(raw)) return false;
        value.sinteger = raw;
    } else {
        std::int32_t raw;
        if (!reader.read_i32(raw)) return false;
        value.sinteger = raw;
    }
    return true;
}

bool decode_far(Record& record, BodyReader& reader, const Options& options) {
    if (!emit_u(record, reader, "CPU_TYPE", DataType::U1, 1)) return false;
    if (!emit_u(record, reader, "STDF_VER", DataType::U1, 1)) return false;
    if (options.require_stdf_v4) {
        const FieldEvent* version = find_field(record, "STDF_VER");
        if (version != nullptr && version->value.uinteger != 4) {
            return reader.fail(ErrorCode::InvalidFirstRecord,
                               record.header.body_offset + 1,
                               "first FAR record must identify STDF version 4");
        }
    }
    return true;
}

bool decode_atr(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "MOD_TIM", DataType::U4, 4) &&
           emit_variable_char(record, reader, "CMD_LINE");
}

bool decode_vur(Record& record, BodyReader& reader) {
    return emit_variable_char(record, reader, "UPD_NAM");
}

bool decode_mir(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "SETUP_T", DataType::U4, 4) &&
           emit_u(record, reader, "START_T", DataType::U4, 4) &&
           emit_u(record, reader, "STAT_NUM", DataType::U1, 1) &&
           emit_fixed_char(record, reader, "MODE_COD", 1) &&
           emit_fixed_char(record, reader, "RTST_COD", 1) &&
           emit_fixed_char(record, reader, "PROT_COD", 1) &&
           emit_u(record, reader, "BURN_TIM", DataType::U2, 2) &&
           emit_fixed_char(record, reader, "CMOD_COD", 1) &&
           emit_variable_char(record, reader, "LOT_ID") &&
           emit_variable_char(record, reader, "PART_TYP") &&
           emit_variable_char(record, reader, "NODE_NAM") &&
           emit_variable_char(record, reader, "TSTR_TYP") &&
           emit_variable_char(record, reader, "JOB_NAM") &&
           emit_variable_char(record, reader, "JOB_REV") &&
           emit_variable_char(record, reader, "SBLOT_ID") &&
           emit_variable_char(record, reader, "OPER_NAM") &&
           emit_variable_char(record, reader, "EXEC_TYP") &&
           emit_variable_char(record, reader, "EXEC_VER") &&
           emit_variable_char(record, reader, "TEST_COD") &&
           emit_r(record, reader, "TST_TEMP", DataType::R4, 4) &&
           emit_variable_char(record, reader, "USER_TXT") &&
           emit_variable_char(record, reader, "AUX_FILE") &&
           emit_variable_char(record, reader, "PKG_TYP") &&
           emit_variable_char(record, reader, "FAMLY_ID") &&
           emit_variable_char(record, reader, "DATE_COD") &&
           emit_variable_char(record, reader, "FACIL_ID") &&
           emit_variable_char(record, reader, "FLOOR_ID") &&
           emit_variable_char(record, reader, "PROC_ID") &&
           emit_variable_char(record, reader, "OPER_FRQ") &&
           emit_variable_char(record, reader, "SPEC_NAM") &&
           emit_variable_char(record, reader, "SPEC_VER") &&
           emit_variable_char(record, reader, "FLOW_ID") &&
           emit_variable_char(record, reader, "SETUP_ID") &&
           emit_variable_char(record, reader, "DSRC_ID") &&
           emit_variable_char(record, reader, "DUT_REV");
}

bool decode_mrr(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "FINISH_T", DataType::U4, 4) &&
           emit_fixed_char(record, reader, "DISP_COD", 1) &&
           emit_variable_char(record, reader, "USR_DESC") &&
           emit_variable_char(record, reader, "EXC_DESC");
}

bool decode_bin_record(Record& record, BodyReader& reader, bool hardware) {
    const char* bin_name = hardware ? "HBIN_NUM" : "SBIN_NUM";
    const char* count_name = hardware ? "HBIN_CNT" : "SBIN_CNT";
    const char* flag_name = hardware ? "HBIN_PF" : "SBIN_PF";
    const char* text_name = hardware ? "HBIN_NAM" : "SBIN_NAM";
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_NUM", DataType::U1, 1) &&
           emit_u(record, reader, bin_name, DataType::U2, 2) &&
           emit_u(record, reader, count_name, DataType::U4, 4) &&
           emit_fixed_char(record, reader, flag_name, 1) &&
           emit_variable_char(record, reader, text_name);
}

bool decode_wir(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_GRP", DataType::U1, 1) &&
           emit_u(record, reader, "START_T", DataType::U4, 4) &&
           emit_variable_char(record, reader, "WAFER_ID");
}

bool decode_wrr(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_GRP", DataType::U1, 1) &&
           emit_u(record, reader, "FINISH_T", DataType::U4, 4) &&
           emit_u(record, reader, "PART_CNT", DataType::U4, 4) &&
           emit_u(record, reader, "RTST_CNT", DataType::U4, 4) &&
           emit_u(record, reader, "ABRT_CNT", DataType::U4, 4) &&
           emit_u(record, reader, "GOOD_CNT", DataType::U4, 4) &&
           emit_u(record, reader, "FUNC_CNT", DataType::U4, 4) &&
           emit_variable_char(record, reader, "WAFER_ID") &&
           emit_variable_char(record, reader, "FABWF_ID") &&
           emit_variable_char(record, reader, "FRAME_ID") &&
           emit_variable_char(record, reader, "MASK_ID") &&
           emit_variable_char(record, reader, "USR_DESC") &&
           emit_variable_char(record, reader, "EXC_DESC");
}

bool decode_pir(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_NUM", DataType::U1, 1);
}

bool decode_prr(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_NUM", DataType::U1, 1) &&
           emit_fixed_bytes(record, reader, "PART_FLG", 1) &&
           emit_u(record, reader, "NUM_TEST", DataType::U2, 2) &&
           emit_u(record, reader, "HARD_BIN", DataType::U2, 2) &&
           emit_u(record, reader, "SOFT_BIN", DataType::U2, 2) &&
           emit_i(record, reader, "X_COORD", DataType::I2, 2) &&
           emit_i(record, reader, "Y_COORD", DataType::I2, 2) &&
           emit_u(record, reader, "TEST_T", DataType::U4, 4) &&
           emit_variable_char(record, reader, "PART_ID") &&
           emit_variable_char(record, reader, "PART_TXT") &&
           emit_variable_bytes(record, reader, "PART_FIX");
}

bool decode_ptr(Record& record, BodyReader& reader) {
    return emit_u(record, reader, "HEAD_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "SITE_NUM", DataType::U1, 1) &&
           emit_u(record, reader, "TEST_NUM", DataType::U4, 4) &&
           emit_fixed_bytes(record, reader, "TEST_FLG", 1) &&
           emit_fixed_bytes(record, reader, "PARM_FLG", 1) &&
           emit_r(record, reader, "RESULT", DataType::R4, 4) &&
           emit_variable_char(record, reader, "TEST_TXT") &&
           emit_variable_char(record, reader, "ALARM_ID") &&
           emit_fixed_bytes(record, reader, "OPT_FLAG", 1) &&
           emit_i(record, reader, "RES_SCAL", DataType::I1, 1) &&
           emit_i(record, reader, "LLM_SCAL", DataType::I1, 1) &&
           emit_i(record, reader, "HLM_SCAL", DataType::I1, 1) &&
           emit_r(record, reader, "LO_LIMIT", DataType::R4, 4) &&
           emit_r(record, reader, "HI_LIMIT", DataType::R4, 4) &&
           emit_variable_char(record, reader, "UNITS") &&
           emit_variable_char(record, reader, "C_RESFMT") &&
           emit_variable_char(record, reader, "C_LLMFMT") &&
           emit_variable_char(record, reader, "C_HLMFMT") &&
           emit_r(record, reader, "LO_SPEC", DataType::R4, 4) &&
           emit_r(record, reader, "HI_SPEC", DataType::R4, 4);
}

bool decode_mpr(Record& record, BodyReader& reader) {
    std::uint16_t return_status_count = 0;
    std::uint16_t result_count = 0;
    if (!emit_u(record, reader, "TEST_NUM", DataType::U4, 4)) return false;
    if (!emit_u(record, reader, "HEAD_NUM", DataType::U1, 1)) return false;
    if (!emit_u(record, reader, "SITE_NUM", DataType::U1, 1)) return false;
    if (!emit_fixed_bytes(record, reader, "TEST_FLG", 1)) return false;
    if (!emit_fixed_bytes(record, reader, "PARM_FLG", 1)) return false;
    if (!emit_u(record, reader, "RTN_ICNT", DataType::U2, 2)) return false;
    const FieldEvent* status_count_field = find_field(record, "RTN_ICNT");
    return_status_count = static_cast<std::uint16_t>(field_as_uint(*status_count_field));
    if (!emit_u(record, reader, "RSLT_CNT", DataType::U2, 2)) return false;
    const FieldEvent* result_count_field = find_field(record, "RSLT_CNT");
    result_count = static_cast<std::uint16_t>(field_as_uint(*result_count_field));
    if (!emit_nibble_array(record, reader, "RTN_STAT", return_status_count)) return false;
    if (!emit_r_array(record, reader, "RTN_RSLT", DataType::R4Array, result_count, 4)) return false;
    return emit_variable_char(record, reader, "TEST_TXT") &&
           emit_variable_char(record, reader, "ALARM_ID") &&
           emit_fixed_bytes(record, reader, "OPT_FLAG", 1) &&
           emit_i(record, reader, "RES_SCAL", DataType::I1, 1) &&
           emit_i(record, reader, "LLM_SCAL", DataType::I1, 1) &&
           emit_i(record, reader, "HLM_SCAL", DataType::I1, 1) &&
           emit_r(record, reader, "LO_LIMIT", DataType::R4, 4) &&
           emit_r(record, reader, "HI_LIMIT", DataType::R4, 4) &&
           emit_r(record, reader, "START_IN", DataType::R4, 4) &&
           emit_r(record, reader, "INCR_IN", DataType::R4, 4) &&
           emit_i(record, reader, "RTN_SCL", DataType::I1, 1) &&
           emit_variable_char(record, reader, "UNITS") &&
           emit_variable_char(record, reader, "C_RESFMT") &&
           emit_variable_char(record, reader, "C_LLMFMT") &&
           emit_variable_char(record, reader, "C_HLMFMT") &&
           emit_r(record, reader, "LO_SPEC", DataType::R4, 4) &&
           emit_r(record, reader, "HI_SPEC", DataType::R4, 4);
}

bool decode_gdr(Record& record, BodyReader& reader) {
    if (!emit_u(record, reader, "FLD_CNT", DataType::U2, 2)) return false;
    const FieldEvent* count = find_field(record, "FLD_CNT");
    const std::uint16_t field_count = static_cast<std::uint16_t>(field_as_uint(*count));
    return emit_variant_array(record, reader, field_count);
}

bool decode_dtr(Record& record, BodyReader& reader) {
    return emit_variable_char(record, reader, "TEXT_DAT");
}

bool decode_raw(Record& record, BodyReader& reader) {
    const std::size_t start = reader.pos();
    const std::uint64_t offset = reader.current_offset();
    std::vector<std::uint8_t> raw;
    if (!reader.read_bytes(reader.size(), raw)) return false;
    FieldValue value;
    value.type = DataType::Binary;
    value.bytes = std::move(raw);
    add_field(record, "RAW_BODY", DataType::Binary, offset,
              static_cast<std::uint32_t>(reader.pos() - start), std::move(value));
    return true;
}

bool decode_record(const std::vector<std::uint8_t>& body, Record& record,
                  ParseError& error, const Options& options) {
    BodyReader reader(body, record.header.body_offset, record.endian, error);
    bool decoded = true;
    const std::uint32_t record_key =
        (static_cast<std::uint32_t>(record.header.type) << 8) | record.header.subtype;
    switch (record_key) {
        case 0x000A: decoded = decode_far(record, reader, options); break;
        case 0x0014: decoded = decode_atr(record, reader); break;
        case 0x001E: decoded = decode_vur(record, reader); break;
        case 0x010A: decoded = decode_mir(record, reader); break;
        case 0x0114: decoded = decode_mrr(record, reader); break;
        case 0x0128: decoded = decode_bin_record(record, reader, true); break;
        case 0x0132: decoded = decode_bin_record(record, reader, false); break;
        case 0x020A: decoded = decode_wir(record, reader); break;
        case 0x0214: decoded = decode_wrr(record, reader); break;
        case 0x050A: decoded = decode_pir(record, reader); break;
        case 0x0514: decoded = decode_prr(record, reader); break;
        case 0x0F0A: decoded = decode_ptr(record, reader); break;
        case 0x0F0F: decoded = decode_mpr(record, reader); break;
        case 0x320A: decoded = decode_gdr(record, reader); break;
        case 0x321E: decoded = decode_dtr(record, reader); break;
        default: decoded = decode_raw(record, reader); break;
    }
    if (!decoded) return false;
    if (reader.pos() != reader.size()) {
        return reader.fail(ErrorCode::RecordLengthMismatch, reader.current_offset(),
                           "decoded field length does not match REC_LEN");
    }
    return true;
}

void annotate_station(Record& record) {
    for (const FieldEvent& field : record.fields) {
        if (field.name == "HEAD_NUM") {
            record.head_num = static_cast<std::uint8_t>(field_as_uint(field));
            record.has_head_num = true;
        } else if (field.name == "SITE_NUM") {
            record.site_num = static_cast<std::uint8_t>(field_as_uint(field));
            record.has_site_num = true;
        } else if (field.name == "SITE_GRP") {
            record.site_group = static_cast<std::uint8_t>(field_as_uint(field));
            record.has_site_group = true;
        }
    }
}

}  // namespace

struct Parser::Impl {
    enum class Stage { Header, FirstBootstrap, Body };

    EventListener& listener;
    Options options;
    ParseError error;
    bool failed = false;
    bool finished = false;
    std::uint64_t bytes_accepted_count = 0;
    std::uint64_t records_emitted_count = 0;
    Endian endian = Endian::Little;
    bool endian_known = false;
    Stage stage = Stage::Header;
    std::array<std::uint8_t, 4> header{};
    std::size_t header_have = 0;
    std::uint64_t header_offset = 0;
    std::uint16_t body_length = 0;
    std::uint64_t body_offset = 0;
    std::vector<std::uint8_t> body;
    std::size_t body_have = 0;

    Impl(EventListener& listener_ref, Options options_value)
        : listener(listener_ref), options(options_value) {}

    bool set_error(ErrorCode code, std::uint64_t offset, std::string message) {
        failed = true;
        if (!error) {
            error = ParseError{code, offset, error_category(code), std::move(message)};
        }
        return false;
    }

    void reset_header() {
        stage = Stage::Header;
        header_have = 0;
        header.fill(0);
        header_offset = 0;
        body_length = 0;
        body_offset = 0;
        body_have = 0;
        body.clear();
    }

    void start_normal_body() {
        body_length = load_u16(header.data(), endian);
        body_offset = header_offset + 4;
        body.assign(body_length, 0);
        body_have = 0;
        stage = Stage::Body;
    }

    bool bootstrap_first_cpu(std::uint8_t cpu_type, std::uint64_t cpu_offset) {
        if (header[2] != 0) {
            return set_error(ErrorCode::InvalidFirstRecord, header_offset + 2,
                             "first STDF record must be FAR with REC_TYP=0");
        }
        if (header[3] != 10) {
            return set_error(ErrorCode::InvalidFirstRecord, header_offset + 3,
                             "first STDF record must be FAR with REC_SUB=10");
        }
        Endian detected;
        switch (cpu_type) {
            case 0:  // DEC PDP-11/VAX
            case 2:  // Intel x86
                detected = Endian::Little;
                break;
            case 1:  // Sun SPARC / Motorola big-endian legacy
                detected = Endian::Big;
                break;
            default:
                return set_error(ErrorCode::UnknownByteOrder, cpu_offset,
                                 "unsupported FAR CPU_TYPE; only 0 (little), 1 (big), 2 (little) are accepted");
        }
        endian = detected;
        endian_known = true;
        start_normal_body();
        return true;
    }

    FeedStatus feed(const void* data, std::size_t size) {
        if (failed) return FeedStatus::Error;
        if (finished) {
            set_error(ErrorCode::ParserState, bytes_accepted_count,
                      "feed() called after finish()");
            return FeedStatus::Error;
        }
        if (size == 0 || data == nullptr) return FeedStatus::Ok;

        const std::uint8_t* pointer = static_cast<const std::uint8_t*>(data);
        std::size_t remaining = size;
        std::uint64_t at = bytes_accepted_count;
        bytes_accepted_count += size;

        while (remaining > 0 && !failed) {
            if (stage == Stage::Header) {
                if (header_have == 0) header_offset = at;
                const std::size_t need = 4 - header_have;
                const std::size_t take = std::min(remaining, need);
                std::memcpy(header.data() + header_have, pointer, take);
                header_have += take;
                pointer += take;
                remaining -= take;
                at += take;
                if (header_have < 4) break;
                if (!endian_known) {
                    stage = Stage::FirstBootstrap;
                } else {
                    start_normal_body();
                }
                continue;
            }

            if (stage == Stage::FirstBootstrap) {
                const std::uint64_t cpu_offset = header_offset + 4;
                if (!bootstrap_first_cpu(pointer[0], cpu_offset)) {
                    return FeedStatus::Error;
                }
                continue;
            }

            if (stage == Stage::Body) {
                if (body_have == body_length) {
                    if (!process_completed_record()) return FeedStatus::Error;
                    reset_header();
                    continue;
                }
                const std::size_t need = body_length - body_have;
                const std::size_t take = std::min(remaining, need);
                std::memcpy(body.data() + body_have, pointer, take);
                body_have += take;
                pointer += take;
                remaining -= take;
                at += take;
                if (body_have == body_length) {
                    if (!process_completed_record()) return FeedStatus::Error;
                    reset_header();
                }
            }
        }
        return failed ? FeedStatus::Error : FeedStatus::Ok;
    }

    bool process_completed_record() {
        Record record;
        record.header.offset = header_offset;
        record.header.body_offset = body_offset;
        record.header.end_offset = body_offset + body_length;
        record.header.length = body_length;
        record.header.type = header[2];
        record.header.subtype = header[3];
        record.name = record_name(header[2], header[3]);
        record.endian = endian;

        if (!decode_record(body, record, error, options)) {
            failed = true;
            return false;
        }
        annotate_station(record);
        if (options.emit_field_events) {
            for (const FieldEvent& field : record.fields) {
                listener.on_field(field);
            }
        }
        listener.on_record(record);
        ++records_emitted_count;
        return true;
    }

    FeedStatus finish() {
        if (failed) return FeedStatus::Error;
        if (finished) return FeedStatus::Ok;
        finished = true;

        if (stage == Stage::Header) {
            if (header_have == 0 && records_emitted_count > 0) {
                return FeedStatus::Ok;
            }
            set_error(ErrorCode::TruncatedStream, header_offset + header_have,
                      "truncated STDF record header");
            return FeedStatus::Error;
        }
        if (stage == Stage::FirstBootstrap) {
            if (header[2] != 0) {
                set_error(ErrorCode::InvalidFirstRecord, header_offset + 2,
                          "first STDF record must be FAR with REC_TYP=0");
                return FeedStatus::Error;
            }
            if (header[3] != 10) {
                set_error(ErrorCode::InvalidFirstRecord, header_offset + 3,
                          "first STDF record must be FAR with REC_SUB=10");
                return FeedStatus::Error;
            }
            set_error(ErrorCode::TruncatedStream, header_offset + 4,
                      "truncated FAR record: missing CPU_TYPE");
            return FeedStatus::Error;
        }
        if (stage == Stage::Body && body_have < body_length) {
            set_error(ErrorCode::TruncatedStream, body_offset + body_have,
                      "truncated STDF record body");
            return FeedStatus::Error;
        }
        return FeedStatus::Ok;
    }
};

Parser::Parser(EventListener& listener, Options options)
    : impl_(std::make_unique<Impl>(listener, options)) {}

Parser::~Parser() = default;

FeedStatus Parser::feed(const void* data, std::size_t size) {
    return impl_->feed(data, size);
}

FeedStatus Parser::finish() {
    return impl_->finish();
}

const ParseError& Parser::error() const noexcept { return impl_->error; }

bool Parser::has_error() const noexcept { return impl_->failed; }

std::uint64_t Parser::bytes_accepted() const noexcept { return impl_->bytes_accepted_count; }

std::uint64_t Parser::records_emitted() const noexcept { return impl_->records_emitted_count; }

Endian Parser::endian() const noexcept { return impl_->endian; }

bool Parser::endian_known() const noexcept { return impl_->endian_known; }

std::size_t Parser::buffered_bytes() const noexcept {
    return impl_->header_have + impl_->body_have;
}

FileOutcome parse_file(const std::string& path, EventListener& listener,
                       Options options, std::size_t chunk_size) {
    FileOutcome outcome;
    if (chunk_size == 0) chunk_size = 1u << 20;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        outcome.error = ParseError{ErrorCode::InvalidRecordHeader, 0,
                                   error_category(ErrorCode::InvalidRecordHeader),
                                   "cannot open STDF file: " + path};
        return outcome;
    }

    Parser parser(listener, options);
    std::vector<char> buffer(chunk_size);
    while (input.good()) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            outcome.bytes += static_cast<std::uint64_t>(got);
            if (parser.feed(buffer.data(), static_cast<std::size_t>(got)) == FeedStatus::Error) {
                outcome.status = FeedStatus::Error;
                outcome.error = parser.error();
                outcome.records = parser.records_emitted();
                return outcome;
            }
        }
        if (input.bad()) {
            outcome.error = ParseError{ErrorCode::ParserState, outcome.bytes,
                                       error_category(ErrorCode::ParserState),
                                       "file read failed"};
            return outcome;
        }
    }

    outcome.status = parser.finish();
    outcome.error = parser.error();
    outcome.records = parser.records_emitted();
    return outcome;
}

}  // namespace stdf4
