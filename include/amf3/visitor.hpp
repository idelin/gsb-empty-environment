#pragma once

#include "amf3/error.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace amf3 {

/// Offset context attached to every value event: the absolute offset of the
/// value's marker byte (or the first byte of the construct for unmarked keys).
struct EventMeta {
  std::uint64_t offset = 0;
  /// Assigned shared-object-table index for inline complex definitions
  /// (date/xml/byte-array and container begin events carry it via their info).
  std::uint32_t object_index = kNoIndex;
};

struct IntegerEvent {
  std::int32_t signed_value;  ///< sign-extended 29-bit value (primary)
  std::uint32_t u29;          ///< raw unsigned U29 payload
};

struct ArrayInfo {
  std::uint32_t object_index = kNoIndex;  ///< index in the shared object table
  std::uint32_t dense_count = 0;         ///< trailing dense element count
};

struct ObjectInfo {
  std::uint32_t object_index = kNoIndex;
  std::uint32_t trait_index = kNoIndex;       ///< traits table index
  bool trait_was_reference = false;             ///< true when traits were referenced
  bool dynamic = false;
  bool externalizable = false;
  std::uint32_t class_name_index = kNoIndex;    ///< string table index (kNoIndex if "")
  std::string_view class_name;                  ///< resolved view (valid during callback)
  std::span<const std::uint32_t> member_name_indices;
  std::span<const std::string_view> member_names;  ///< resolved views, valid during callback
};

struct VectorInfo {
  std::uint8_t marker = 0;              ///< 0x0D..0x10
  std::uint32_t object_index = kNoIndex;
  std::uint32_t count = 0;
  std::uint8_t fixed = 0;               ///< vector-fixed-flag
  std::string_view type_name;           ///< only for Vector<Object>
  std::uint32_t type_name_index = kNoIndex;
};

struct DictionaryInfo {
  std::uint32_t object_index = kNoIndex;
  std::uint32_t count = 0;
  bool weak_keys = false;
};

/// Streaming event sink. All string_view / span arguments are valid only for the
/// duration of the callback. Implementations that need to retain data must copy
/// it. Large byte arrays are delivered as zero or more byte_array_chunk events
/// between begin/end and are never materialized by the decoder.
class Visitor {
public:
  virtual ~Visitor() = default;

  virtual void message_begin(std::uint32_t message_index, std::uint64_t offset) {
    (void)message_index;
    (void)offset;
  }
  virtual void message_end(std::uint32_t message_index, std::uint64_t end_offset) {
    (void)message_index;
    (void)end_offset;
  }

  // Scalar values.
  virtual void value_undefined(EventMeta meta) { (void)meta; }
  virtual void value_null(EventMeta meta) { (void)meta; }
  virtual void value_bool(bool value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void value_integer(IntegerEvent value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void value_double(double value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void value_date(double epoch_millis, EventMeta meta) {
    (void)epoch_millis;
    (void)meta;
  }

  // AMF3 string marker (0x06). When is_reference is true the text is the
  // resolved table entry and string_index is the referenced index.
  virtual void value_string(std::string_view text, std::uint32_t string_index,
                            bool is_reference, EventMeta meta) {
    (void)text;
    (void)string_index;
    (void)is_reference;
    (void)meta;
  }

  // XML (0x0B) and legacy XMLDocument (0x07): object-table framed UTF-8 text.
  virtual void value_xml(std::string_view text, std::uint32_t object_index,
                         std::uint8_t marker, EventMeta meta) {
    (void)text;
    (void)object_index;
    (void)marker;
    (void)meta;
  }

  // Streaming byte array (0x0C).
  virtual void byte_array_begin(std::uint64_t length, std::uint32_t object_index,
                                EventMeta meta) {
    (void)length;
    (void)object_index;
    (void)meta;
  }
  virtual void byte_array_chunk(std::span<const std::uint8_t> chunk) { (void)chunk; }
  virtual void byte_array_end() {}

  // Any complex value sent by reference (object/array/date/bytes/xml/vector/dict).
  virtual void object_reference(TableId table, std::uint32_t index, EventMeta meta) {
    (void)table;
    (void)index;
    (void)meta;
  }

  // Sparse associative array (0x09): sparse key/value pairs first (each key is
  // delivered via array_sparse_key followed by the child value events), then
  // dense_count value events.
  virtual void array_begin(ArrayInfo info, EventMeta meta) {
    (void)info;
    (void)meta;
  }
  virtual void array_sparse_key(std::string_view key, std::uint32_t string_index,
                                EventMeta meta) {
    (void)key;
    (void)string_index;
    (void)meta;
  }
  virtual void array_end(EventMeta meta) { (void)meta; }

  // Object (0x0A). Sealed member values arrive in member_names order as ordinary
  // value events; dynamic properties arrive as object_dynamic_key + value pairs,
  // terminated by an empty key which the decoder consumes internally.
  virtual void object_begin(ObjectInfo info, EventMeta meta) {
    (void)info;
    (void)meta;
  }
  virtual void object_dynamic_key(std::string_view key, std::uint32_t string_index,
                                  EventMeta meta) {
    (void)key;
    (void)string_index;
    (void)meta;
  }
  virtual void object_end(EventMeta meta) { (void)meta; }

  // Typed vectors (0x0D..0x10). Scalar elements use the dedicated events;
  // Vector<Object> elements are full AMF3 value events.
  virtual void vector_begin(VectorInfo info, EventMeta meta) {
    (void)info;
    (void)meta;
  }
  virtual void vector_int_element(std::int32_t value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void vector_uint_element(std::uint32_t value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void vector_double_element(double value, EventMeta meta) {
    (void)value;
    (void)meta;
  }
  virtual void vector_end(EventMeta meta) { (void)meta; }

  // Dictionary (0x11): count key/value pairs delivered as alternating value events.
  virtual void dictionary_begin(DictionaryInfo info, EventMeta meta) {
    (void)info;
    (void)meta;
  }
  virtual void dictionary_end(EventMeta meta) { (void)meta; }
};

}  // namespace amf3
