#pragma once

#include "arrow_ipc/stream_parser.hpp"

#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <cstdint>

namespace gsb::arrow_ipc::detail {

class FlatBufferError : public std::runtime_error {
public:
  explicit FlatBufferError(ParseError error)
      : std::runtime_error(error.to_string()), error_(std::move(error)) {}
  const ParseError& error() const noexcept { return error_; }

private:
  ParseError error_;
};

[[noreturn]] inline void throw_parse(ErrorCode code, std::uint64_t offset,
                                     std::string message) {
  throw FlatBufferError(ParseError{code, offset, std::move(message)});
}

inline std::uint16_t load_le16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t load_le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t load_le64(const std::uint8_t* p) noexcept {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

class FlatBufferReader {
public:
  FlatBufferReader(std::span<const std::byte> bytes, std::uint64_t base_offset)
      : bytes_(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()),
        base_offset_(base_offset) {}

  [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
  [[nodiscard]] std::uint64_t base_offset() const noexcept { return base_offset_; }

  [[nodiscard]] std::uint64_t absolute(std::size_t local_offset) const noexcept {
    return base_offset_ + static_cast<std::uint64_t>(local_offset);
  }

  void check_range(std::size_t offset, std::size_t length, ErrorCode code,
                   std::string_view context) const {
    if (offset > bytes_.size() || length > bytes_.size() - offset) {
      const std::size_t missing_local =
          std::min(offset, bytes_.size());
      throw_parse(code, absolute(missing_local),
                  std::string(context) + " is out of FlatBuffer bounds");
    }
  }

  [[nodiscard]] std::uint8_t read_u8(std::size_t pos) const {
    check_range(pos, 1, ErrorCode::bad_flatbuffer, "u8 field");
    return bytes_[pos];
  }

  [[nodiscard]] std::int16_t read_i16(std::size_t pos) const {
    check_range(pos, 2, ErrorCode::bad_flatbuffer, "i16 field");
    const std::uint16_t raw = load_le16(bytes_.data() + pos);
    return static_cast<std::int16_t>(raw);
  }

  [[nodiscard]] std::uint16_t read_u16(std::size_t pos) const {
    check_range(pos, 2, ErrorCode::bad_flatbuffer, "u16 field");
    return load_le16(bytes_.data() + pos);
  }

  [[nodiscard]] std::int32_t read_i32(std::size_t pos) const {
    check_range(pos, 4, ErrorCode::bad_flatbuffer, "i32 field");
    return static_cast<std::int32_t>(load_le32(bytes_.data() + pos));
  }

  [[nodiscard]] std::uint32_t read_u32(std::size_t pos) const {
    check_range(pos, 4, ErrorCode::bad_flatbuffer, "u32 field");
    return load_le32(bytes_.data() + pos);
  }

  [[nodiscard]] std::int64_t read_i64(std::size_t pos) const {
    check_range(pos, 8, ErrorCode::bad_flatbuffer, "i64 field");
    return static_cast<std::int64_t>(load_le64(bytes_.data() + pos));
  }

  [[nodiscard]] std::uint64_t read_u64(std::size_t pos) const {
    check_range(pos, 8, ErrorCode::bad_flatbuffer, "u64 field");
    return load_le64(bytes_.data() + pos);
  }

  struct Table {
    std::size_t position = 0;
    std::size_t vtable = 0;
    std::uint16_t vtable_length = 0;
    std::uint16_t object_length = 0;
  };

  [[nodiscard]] Table read_table(std::size_t position) const {
    check_range(position, 4, ErrorCode::bad_flatbuffer, "table header");
    const std::int32_t vtable_relative = read_i32(position);
    const std::int64_t vtable_signed =
        static_cast<std::int64_t>(position) - vtable_relative;
    if (vtable_signed < 0 ||
        static_cast<std::size_t>(vtable_signed) + 4 > bytes_.size()) {
      throw_parse(ErrorCode::bad_flatbuffer, absolute(position),
                  "table vtable offset is invalid");
    }
    const std::size_t vtable_pos = static_cast<std::size_t>(vtable_signed);
    const std::uint16_t vlen = read_u16(vtable_pos);
    const std::uint16_t olen = read_u16(vtable_pos + 2);
    if (vlen < 4 || vtable_pos + vlen > bytes_.size() || olen < 4 ||
        position + olen > bytes_.size()) {
      throw_parse(ErrorCode::bad_flatbuffer, absolute(vtable_pos),
                  "table vtable or object length is invalid");
    }
    return Table{position, vtable_pos, vlen, olen};
  }

  [[nodiscard]] std::size_t root_table() const {
    const std::uint32_t root_offset = read_u32(0);
    if (root_offset == 0 || static_cast<std::uint64_t>(root_offset) + 4 > size()) {
      throw_parse(ErrorCode::bad_flatbuffer, absolute(0),
                  "FlatBuffer root offset is invalid");
    }
    return root_offset;
  }

  [[nodiscard]] bool field_location(const Table& table, std::uint16_t slot,
                                    std::size_t& location) const {
    const std::size_t entry = table.vtable + 4 +
                              static_cast<std::size_t>(slot) * 2;
    if (entry + 2 > table.vtable + table.vtable_length) {
      return false;
    }
    const std::uint16_t field_offset = read_u16(entry);
    if (field_offset == 0) {
      return false;
    }
    if (field_offset >= table.object_length ||
        table.position + field_offset > size()) {
      throw_parse(ErrorCode::bad_flatbuffer,
                  absolute(table.position + field_offset),
                  "vtable field offset is outside table object");
    }
    location = table.position + field_offset;
    return true;
  }

  [[nodiscard]] std::size_t offset_target(std::size_t field_location) const {
    const std::uint32_t relative = read_u32(field_location);
    const std::uint64_t target =
        static_cast<std::uint64_t>(field_location) + relative;
    if (target > size()) {
      throw_parse(ErrorCode::bad_flatbuffer, absolute(field_location),
                  "FlatBuffer offset points outside metadata");
    }
    return static_cast<std::size_t>(target);
  }

  [[nodiscard]] std::string read_string(std::size_t field_location) const {
    const std::size_t string_pos = offset_target(field_location);
    const std::uint32_t length = read_u32(string_pos);
    check_range(string_pos + 4, length, ErrorCode::bad_flatbuffer, "string data");
    return std::string(
        reinterpret_cast<const char*>(bytes_.data() + string_pos + 4), length);
  }

  struct Vector {
    std::size_t position = 0;
    std::uint32_t length = 0;
    [[nodiscard]] std::size_t data_position() const noexcept { return position + 4; }
  };

  [[nodiscard]] Vector read_vector(std::size_t field_location) const {
    const std::size_t vector_pos = offset_target(field_location);
    const std::uint32_t length = read_u32(vector_pos);
    return Vector{vector_pos, length};
  }

  [[nodiscard]] std::size_t struct_vector_data(const Vector& vector,
                                               std::size_t stride) const {
    const std::size_t data = vector.data_position();
    if (vector.length != 0 &&
        (vector.length > (size() - data) / stride)) {
      throw_parse(ErrorCode::bad_flatbuffer, absolute(data),
                  "struct vector is truncated");
    }
    return data;
  }

  [[nodiscard]] std::size_t table_vector_element(const Vector& vector,
                                                 std::uint32_t index) const {
    if (index >= vector.length) {
      throw_parse(ErrorCode::bad_flatbuffer,
                  absolute(vector.data_position()), "table vector index out of range");
    }
    const std::size_t element_location = vector.data_position() +
                                          static_cast<std::size_t>(index) * 4;
    return offset_target(element_location);
  }

  [[nodiscard]] std::uint8_t u8_field(const Table& table, std::uint16_t slot,
                                      std::uint8_t default_value) const {
    std::size_t location = 0;
    if (!field_location(table, slot, location)) return default_value;
    return read_u8(location);
  }

  [[nodiscard]] std::int16_t i16_field(const Table& table, std::uint16_t slot,
                                       std::int16_t default_value) const {
    std::size_t location = 0;
    if (!field_location(table, slot, location)) return default_value;
    return read_i16(location);
  }

  [[nodiscard]] std::int32_t i32_field(const Table& table, std::uint16_t slot,
                                       std::int32_t default_value) const {
    std::size_t location = 0;
    if (!field_location(table, slot, location)) return default_value;
    return read_i32(location);
  }

  [[nodiscard]] std::int64_t i64_field(const Table& table, std::uint16_t slot,
                                        std::int64_t default_value) const {
    std::size_t location = 0;
    if (!field_location(table, slot, location)) return default_value;
    return read_i64(location);
  }

  [[nodiscard]] bool bool_field(const Table& table, std::uint16_t slot,
                                bool default_value) const {
    return u8_field(table, slot, default_value ? 1 : 0) != 0;
  }

  [[nodiscard]] std::size_t required_offset_field(const Table& table,
                                                  std::uint16_t slot,
                                                  ErrorCode code,
                                                  std::string_view what) const {
    std::size_t location = 0;
    if (!field_location(table, slot, location)) {
      throw_parse(code, absolute(table.position),
                  std::string(what) + " offset field is missing");
    }
    return offset_target(location);
  }

private:
  std::span<const std::uint8_t> bytes_;
  std::uint64_t base_offset_;
};

}  // namespace gsb::arrow_ipc::detail
