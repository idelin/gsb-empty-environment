#pragma once

#include "stdf4/stdf4.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace stdf4::fast {

struct BytesView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    bool empty() const noexcept { return size == 0; }
};

struct BitView {
    std::uint64_t bit_count = 0;
    BytesView packed;
};

struct NibbleView {
    std::uint16_t count = 0;
    BytesView packed;

    std::uint8_t nibble_at(std::size_t index) const noexcept {
        const std::uint8_t byte = packed.data[index / 2];
        return (index % 2 == 0) ? static_cast<std::uint8_t>(byte & 0x0F)
                                : static_cast<std::uint8_t>((byte >> 4) & 0x0F);
    }
};

struct ArrayView {
    DataType element_type = DataType::Unknown;
    std::uint16_t count = 0;
    std::uint8_t element_width = 0;
    Endian endian = Endian::Little;
    BytesView raw;

    std::uint64_t uint_at(std::size_t index) const noexcept;
    std::int64_t int_at(std::size_t index) const noexcept;
    double real_at(std::size_t index) const noexcept;
};

struct FieldView {
    std::uint64_t offset = 0;
    std::uint32_t encoded_size = 0;
    std::uint32_t field_index = 0;
    std::uint16_t record_type = 0;
    std::uint16_t record_subtype = 0;
    std::string_view name;
    DataType type = DataType::Unknown;

    std::uint64_t uinteger = 0;
    std::int64_t sinteger = 0;
    double real = 0.0;
    std::string_view text;
    BytesView bytes;
    BitView bits;
    NibbleView nibbles;
    ArrayView array;

    std::uint8_t variant_code = 0;
};

struct RecordView {
    RecordHeader header;
    std::string_view name;
    Endian endian = Endian::Little;
    std::uint8_t head_num = 255;
    std::uint8_t site_num = 255;
    std::uint8_t site_group = 255;
    bool has_head_num = false;
    bool has_site_num = false;
    bool has_site_group = false;
    std::uint32_t field_count = 0;
};

class Handler {
public:
    virtual ~Handler();

    virtual void on_record(const RecordView& record) { (void)record; }
    virtual void on_field(const FieldView& field) { (void)field; }
};

class Parser {
public:
    Parser(Handler& handler, Options options = {});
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

}  // namespace stdf4::fast
