#pragma once

#include "amf3/amf3.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <ostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace amf3 {

/// Deterministic JSON-style quoting for valid UTF-8 text (control chars escaped;
/// valid UTF-8 bytes are passed through).
inline std::string quote_utf8(std::string_view text) {
  std::string out;
  out.push_back('"');
  for (std::size_t i = 0; i < text.size();) {
    const unsigned char byte = static_cast<unsigned char>(text[i]);
    if (byte == '"') {
      out += "\\\"";
      ++i;
    } else if (byte == '\\') {
      out += "\\\\";
      ++i;
    } else if (byte == '\n') {
      out += "\\n";
      ++i;
    } else if (byte == '\r') {
      out += "\\r";
      ++i;
    } else if (byte == '\t') {
      out += "\\t";
      ++i;
    } else if (byte < 0x20) {
      static const char hex[] = "0123456789abcdef";
      out += "\\u00";
      out.push_back(hex[byte >> 4]);
      out.push_back(hex[byte & 0x0F]);
      ++i;
    } else if (byte < 0x80) {
      out.push_back(static_cast<char>(byte));
      ++i;
    } else {
      std::size_t len = 2;
      if ((byte & 0xE0) == 0xC0) len = 2;
      else if ((byte & 0xF0) == 0xE0) len = 3;
      else if ((byte & 0xF8) == 0xF0) len = 4;
      else len = 1;
      for (std::size_t j = 0; j < len && i + j < text.size(); ++j) {
        out.push_back(text[i + j]);
      }
      i += len;
    }
  }
  out.push_back('"');
  return out;
}

/// FNV-1a 64-bit rolling checksum.
class Fnv1a64 {
public:
  void update(std::span<const std::uint8_t> bytes) noexcept {
    for (std::uint8_t byte : bytes) {
      hash_ ^= static_cast<std::uint64_t>(byte);
      hash_ *= 0x100000001b3ull;
    }
  }
  [[nodiscard]] std::uint64_t value() const noexcept { return hash_; }
  void reset() noexcept { hash_ = 0xcbf29ce484222325ull; }
  [[nodiscard]] std::string hex() const {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(hash_));
    return buffer;
  }

private:
  std::uint64_t hash_ = 0xcbf29ce484222325ull;
};

// ---------------------------------------------------------------------------
// Streaming human-readable trace visitor (cycle-safe: references are printed
// as reference events, never recursively walked).
// ---------------------------------------------------------------------------

class TraceVisitor : public Visitor {
public:
  explicit TraceVisitor(std::ostream& out, bool show_offsets = true)
      : out_(out), show_offsets_(show_offsets) {}

  void message_begin(std::uint32_t index, std::uint64_t offset) override {
    indent_ = 0;
    out_ << "MESSAGE #" << index << " start=" << hex_offset(offset) << '\n';
    ++indent_;
  }
  void message_end(std::uint32_t index, std::uint64_t end_offset) override {
    --indent_;
    out_ << indent(indent_) << "END MESSAGE #" << index
         << " end=" << hex_offset(end_offset) << '\n';
  }

  void value_undefined(EventMeta meta) override {
    line(meta.offset) << "UNDEFINED\n";
  }
  void value_null(EventMeta meta) override {
    line(meta.offset) << "NULL\n";
  }
  void value_bool(bool value, EventMeta meta) override {
    line(meta.offset) << "BOOL " << (value ? "true" : "false") << '\n';
  }
  void value_integer(IntegerEvent value, EventMeta meta) override {
    line(meta.offset) << "INTEGER i29=" << value.signed_value
                      << " u29=" << value.u29 << '\n';
  }
  void value_double(double value, EventMeta meta) override {
    line(meta.offset) << "DOUBLE " << format_double(value) << '\n';
  }
  void value_date(double epoch_millis, EventMeta meta) override {
    line(meta.offset) << "DATE epoch_ms=" << format_double(epoch_millis) << '\n';
  }
  void value_string(std::string_view text, std::uint32_t index,
                    bool is_reference, EventMeta meta) override {
    line(meta.offset) << "STRING " << quote_utf8(text);
    if (index != kNoIndex) {
      out_ << (is_reference ? " ref#" : " string#") << index;
    }
    out_ << '\n';
  }
  void value_xml(std::string_view text, std::uint32_t object_index,
                 std::uint8_t marker, EventMeta meta) override {
    line(meta.offset)
        << (marker == static_cast<std::uint8_t>(Marker::XmlDocument)
                ? "XMLDOC "
                : "XML ")
        << quote_utf8(text) << " object#" << object_index << '\n';
  }

  void byte_array_begin(std::uint64_t length, std::uint32_t object_index,
                        EventMeta meta) override {
    byte_length_ = length;
    byte_object_index_ = object_index;
    byte_offset_ = meta.offset;
    byte_hash_.reset();
  }
  void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
    byte_hash_.update(chunk);
  }
  void byte_array_end() override {
    line(byte_offset_) << "BYTEARRAY len=" << byte_length_
                       << " object#" << byte_object_index_
                       << " fnv1a=" << byte_hash_.hex() << '\n';
  }

  void object_reference(TableId table, std::uint32_t index,
                        EventMeta meta) override {
    line(meta.offset) << "REFERENCE " << table_name(table) << "#" << index
                      << '\n';
  }

  void array_begin(ArrayInfo info, EventMeta meta) override {
    line(meta.offset) << "ARRAY object#" << info.object_index << " dense="
                      << info.dense_count << '\n';
    ++indent_;
  }
  void array_sparse_key(std::string_view key, std::uint32_t index,
                        EventMeta meta) override {
    line(meta.offset) << "KEY " << quote_utf8(key);
    if (index != kNoIndex) out_ << " string#" << index;
    out_ << '\n';
  }
  void array_end(EventMeta meta) override {
    --indent_;
    line(meta.offset) << "END ARRAY\n";
  }

  void object_begin(ObjectInfo info, EventMeta meta) override {
    line(meta.offset) << "OBJECT object#" << info.object_index << " trait#"
                      << info.trait_index << (info.trait_was_reference ? "(ref)" : "")
                      << " class=" << quote_utf8(info.class_name)
                      << " dynamic=" << (info.dynamic ? 1 : 0)
                      << " externalizable=" << (info.externalizable ? 1 : 0)
                      << " sealed=" << info.member_names.size() << '\n';
    ++indent_;
    for (std::size_t i = 0; i < info.member_names.size(); ++i) {
      out_ << indent(indent_) << "SEALED[" << i << "] "
           << quote_utf8(info.member_names[i]) << '\n';
    }
  }
  void object_dynamic_key(std::string_view key, std::uint32_t index,
                          EventMeta meta) override {
    line(meta.offset) << "DYNAMIC KEY " << quote_utf8(key);
    if (index != kNoIndex) out_ << " string#" << index;
    out_ << '\n';
  }
  void object_end(EventMeta meta) override {
    --indent_;
    line(meta.offset) << "END OBJECT\n";
  }

  void vector_begin(VectorInfo info, EventMeta meta) override {
    const char* kind = "?";
    switch (info.marker) {
      case Marker::VectorInt: kind = "VECTOR_INT"; break;
      case Marker::VectorUInt: kind = "VECTOR_UINT"; break;
      case Marker::VectorDouble: kind = "VECTOR_DOUBLE"; break;
      case Marker::VectorObject: kind = "VECTOR_OBJECT"; break;
    }
    line(meta.offset) << kind << " object#" << info.object_index << " count="
                      << info.count << " fixed=" << static_cast<int>(info.fixed);
    if (info.marker == Marker::VectorObject) {
      out_ << " type=" << quote_utf8(info.type_name);
    }
    out_ << '\n';
    ++indent_;
  }
  void vector_int_element(std::int32_t value, EventMeta meta) override {
    line(meta.offset) << "VECINT " << value << '\n';
  }
  void vector_uint_element(std::uint32_t value, EventMeta meta) override {
    line(meta.offset) << "VECUINT " << value << '\n';
  }
  void vector_double_element(double value, EventMeta meta) override {
    line(meta.offset) << "VECDOUBLE " << format_double(value) << '\n';
  }
  void vector_end(EventMeta meta) override {
    --indent_;
    line(meta.offset) << "END VECTOR\n";
  }

  void dictionary_begin(DictionaryInfo info, EventMeta meta) override {
    line(meta.offset) << "DICTIONARY object#" << info.object_index
                      << " entries=" << info.count
                      << " weak_keys=" << (info.weak_keys ? 1 : 0) << '\n';
    ++indent_;
  }
  void dictionary_end(EventMeta meta) override {
    --indent_;
    line(meta.offset) << "END DICTIONARY\n";
  }

  static const char* table_name(TableId table) {
    switch (table) {
      case TableId::String: return "string";
      case TableId::Object: return "object";
      case TableId::Traits: return "traits";
    }
    return "?";
  }

private:
  static std::string hex_offset(std::uint64_t offset) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%010llx",
                  static_cast<unsigned long long>(offset));
    return buffer;
  }
  static std::string indent(int depth) { return std::string(static_cast<std::size_t>(depth) * 2, ' '); }
  static std::string format_double(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-Infinity" : "Infinity";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
  }

  std::ostream& line(std::uint64_t offset) {
    out_ << indent(indent_);
    if (show_offsets_) out_ << '[' << hex_offset(offset) << "] ";
    return out_;
  }

  std::ostream& out_;
  bool show_offsets_;
  int indent_ = 0;
  std::uint64_t byte_length_ = 0;
  std::uint32_t byte_object_index_ = kNoIndex;
  std::uint64_t byte_offset_ = 0;
  Fnv1a64 byte_hash_;
};

// ---------------------------------------------------------------------------
// Statistics visitor for throughput/memory audits.
// ---------------------------------------------------------------------------

class StatsVisitor : public Visitor {
public:
  std::uint64_t messages = 0;
  std::uint64_t values = 0;
  std::uint64_t integers = 0;
  std::uint64_t doubles = 0;
  std::uint64_t strings = 0;
  std::uint64_t string_bytes = 0;
  std::uint64_t byte_arrays = 0;
  std::uint64_t byte_array_bytes = 0;
  std::uint64_t containers = 0;
  std::uint64_t references = 0;
  Fnv1a64 payload_hash;

  void message_end(std::uint32_t, std::uint64_t) override { ++messages; }
  void value_integer(IntegerEvent, EventMeta) override { ++values; ++integers; }
  void value_double(double, EventMeta) override { ++values; ++doubles; }
  void value_date(double, EventMeta) override { ++values; ++doubles; }
  void value_bool(bool, EventMeta) override { ++values; }
  void value_null(EventMeta) override { ++values; }
  void value_undefined(EventMeta) override { ++values; }
  void value_string(std::string_view text, std::uint32_t, bool,
                    EventMeta) override {
    ++values;
    ++strings;
    string_bytes += text.size();
    payload_hash.update(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  }
  void value_xml(std::string_view text, std::uint32_t, std::uint8_t,
                 EventMeta) override {
    ++values;
    ++strings;
    string_bytes += text.size();
  }
  void byte_array_begin(std::uint64_t length, std::uint32_t, EventMeta) override {
    ++byte_arrays;
    byte_array_bytes += length;
  }
  void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
    payload_hash.update(chunk);
  }
  void object_reference(TableId, std::uint32_t, EventMeta) override { ++references; }
  void array_begin(ArrayInfo, EventMeta) override { ++containers; }
  void object_begin(ObjectInfo, EventMeta) override { ++containers; }
  void vector_begin(VectorInfo, EventMeta) override { ++containers; }
  void dictionary_begin(DictionaryInfo, EventMeta) override { ++containers; }
  void vector_int_element(std::int32_t, EventMeta) override { ++values; }
  void vector_uint_element(std::uint32_t, EventMeta) override { ++values; }
  void vector_double_element(double, EventMeta) override { ++values; ++doubles; }

  void write_report(std::ostream& out) const {
    out << "messages=" << messages << '\n';
    out << "values=" << values << '\n';
    out << "integers=" << integers << '\n';
    out << "doubles=" << doubles << '\n';
    out << "strings=" << strings << " string_bytes=" << string_bytes << '\n';
    out << "byte_arrays=" << byte_arrays
        << " byte_array_bytes=" << byte_array_bytes << '\n';
    out << "containers=" << containers << " references=" << references << '\n';
    out << "payload_fnv1a64=" << payload_hash.hex() << '\n';
  }
};

}  // namespace amf3
