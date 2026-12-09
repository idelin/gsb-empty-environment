#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace stdf4 {

enum class Endian : std::uint8_t {
    Little = 0,
    Big = 1,
};

const char* endian_name(Endian endian);

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidFirstRecord,
    UnknownByteOrder,
    RecordLengthMismatch,
    InvalidVariantType,
    TruncatedStream,
    InvalidRecordHeader,
    InvalidFieldEncoding,
    ParserState,
};

const char* error_category(ErrorCode code);

struct ParseError {
    ErrorCode code = ErrorCode::Ok;
    std::uint64_t offset = 0;
    std::string category;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::Ok; }
};

enum class DataType : std::uint8_t {
    Unknown = 0,
    ZeroBytes,
    U1, U2, U4, U8,
    I1, I2, I4, I8,
    R4, R8,
    Binary,
    FixedChar,
    VariableChar,
    LongVariableChar,
    VariableBytes,
    BitFieldD,
    Nibble,
    NibbleArray,
    U1Array, U2Array, U4Array, U8Array,
    I1Array, I2Array, I4Array, I8Array,
    R4Array, R8Array,
    StringArray,
    VariantArray,
};

const char* data_type_name(DataType type);

struct BitField {
    std::uint64_t bit_count = 0;
    std::vector<std::uint8_t> packed;
};

struct NibbleArray {
    std::vector<std::uint8_t> nibbles;
};

struct VariantElement;

struct FieldValue {
    DataType type = DataType::Unknown;
    bool boolean = false;
    std::uint64_t uinteger = 0;
    std::int64_t sinteger = 0;
    double real = 0.0;
    std::string text;
    std::vector<std::uint8_t> bytes;
    BitField bits;
    NibbleArray nibbles;
    std::vector<std::uint64_t> integers;
    std::vector<std::int64_t> signed_integers;
    std::vector<double> reals;
    std::vector<std::string> strings;
    std::vector<VariantElement> variants;
};

struct VariantElement {
    std::uint8_t type_code = 0;
    std::uint64_t code_offset = 0;
    std::uint64_t value_offset = 0;
    std::uint32_t encoded_size = 0;
    FieldValue value;
};

struct FieldEvent {
    std::uint64_t offset = 0;
    std::uint32_t encoded_size = 0;
    std::uint32_t field_index = 0;
    std::uint16_t record_type = 0;
    std::uint16_t record_subtype = 0;
    std::string name;
    DataType type = DataType::Unknown;
    FieldValue value;
};

struct RecordHeader {
    std::uint64_t offset = 0;
    std::uint64_t body_offset = 0;
    std::uint64_t end_offset = 0;
    std::uint16_t length = 0;
    std::uint8_t type = 0;
    std::uint8_t subtype = 0;
};

struct Record {
    RecordHeader header;
    std::string name;
    Endian endian = Endian::Little;
    std::uint8_t head_num = 255;
    std::uint8_t site_num = 255;
    std::uint8_t site_group = 255;
    bool has_head_num = false;
    bool has_site_num = false;
    bool has_site_group = false;
    std::vector<FieldEvent> fields;
};

class EventListener {
public:
    virtual ~EventListener();

    virtual void on_field(const FieldEvent& field) { (void)field; }
    virtual void on_record(const Record& record) { (void)record; }
};

struct Options {
    bool emit_field_events = true;
    bool require_stdf_v4 = true;
};

enum class FeedStatus : std::uint8_t {
    Ok = 0,
    Error = 1,
};

class Parser {
public:
    Parser(EventListener& listener, Options options = {});
    ~Parser();
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    FeedStatus feed(const void* data, std::size_t size);
    FeedStatus finish();

    const ParseError& error() const noexcept;
    bool has_error() const noexcept;
    std::uint64_t bytes_accepted() const noexcept;
    std::uint64_t records_emitted() const noexcept;
    Endian endian() const noexcept;
    bool endian_known() const noexcept;
    std::size_t buffered_bytes() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct FileOutcome {
    FeedStatus status = FeedStatus::Error;
    ParseError error;
    std::uint64_t bytes = 0;
    std::uint64_t records = 0;
};

FileOutcome parse_file(const std::string& path,
                      EventListener& listener,
                      Options options = {},
                      std::size_t chunk_size = 1u << 20);

const FieldEvent* find_field(const Record& record, const std::string& name);
std::uint64_t field_as_uint(const FieldEvent& field);
std::int64_t field_as_int(const FieldEvent& field);
double field_as_real(const FieldEvent& field);

}  // namespace stdf4
