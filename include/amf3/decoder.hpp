#pragma once

#include "amf3/cursor.hpp"
#include "amf3/tables.hpp"
#include "amf3/value.hpp"
#include "amf3/visitor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace amf3 {

// ---------------------------------------------------------------------------
// Internal recursive-descent AMF3 parser.
// ---------------------------------------------------------------------------

class Parser {
public:
  Parser(Cursor& cursor, Visitor& visitor, const Options& options,
         MessageState& state)
      : cur_(cursor), vis_(visitor), opt_(options), st_(state) {}

  void parse_root() { parse_value(); }

  const MessageState& state() const noexcept { return st_; }

private:
  struct ReadStringResult {
    std::string_view text;
    std::uint32_t index = kNoIndex;
    bool is_reference = false;
    std::uint64_t header_offset = 0;
  };

  [[noreturn]] void raise(ErrorCode code, std::uint64_t offset,
                          std::string message,
                          TableId table = TableId::Object,
                          std::uint32_t index = kNoIndex,
                          std::uint8_t marker_byte = 0,
                          std::string class_name = {}) {
    Diagnostic diag;
    diag.code = code;
    diag.offset = offset;
    diag.detail_offset = offset;
    diag.table = table;
    diag.index = index;
    diag.marker = marker_byte;
    diag.class_name = std::move(class_name);
    diag.message = std::move(message);
    throw ParseError(std::move(diag));
  }

  void check_object_ref(std::uint32_t index, std::uint64_t header_offset,
                        std::uint8_t marker_byte) {
    if (!st_.objects.contains(index)) {
      raise(ErrorCode::ReferenceOutOfRange, header_offset,
            "object reference index " + std::to_string(index) +
                " is out of range (object table size " +
                std::to_string(st_.objects.size()) + ")",
            TableId::Object, index, marker_byte);
    }
  }

  void check_string_ref(std::uint32_t index, std::uint64_t header_offset) {
    if (!st_.strings.contains(index)) {
      raise(ErrorCode::ReferenceOutOfRange, header_offset,
            "string reference index " + std::to_string(index) +
                " is out of range (string table size " +
                std::to_string(st_.strings.size()) + ")",
            TableId::String, index);
    }
  }

  void check_traits_ref(std::uint32_t index, std::uint64_t header_offset) {
    if (!st_.traits.contains(index)) {
      raise(ErrorCode::ReferenceOutOfRange, header_offset,
            "trait reference index " + std::to_string(index) +
                " is out of range (traits table size " +
                std::to_string(st_.traits.size()) + ")",
            TableId::Traits, index);
    }
  }

  void enter_container(std::uint64_t marker_offset) {
    if (st_.nesting_depth >= opt_.max_nesting_depth) {
      raise(ErrorCode::NestingLimitExceeded, marker_offset,
            "AMF3 nesting depth exceeds limit " +
                std::to_string(opt_.max_nesting_depth));
    }
    ++st_.nesting_depth;
  }

  void leave_container() noexcept { --st_.nesting_depth; }

  /// Read a string-encoding U29 header followed by UTF-8 bytes. Used for the
  /// String marker, unmarked array keys, object member names/class names and
  /// the Vector<Object> type name.
  ReadStringResult read_string() {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();

    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_string_ref(index, header_offset);
      return {st_.strings.at(index), index, true, header_offset};
    }

    const std::uint64_t length = header >> 1;
    if (length > opt_.max_string_bytes) {
      raise(ErrorCode::PayloadLengthLimit, header_offset,
            "string length " + std::to_string(length) +
                " exceeds configured maximum " +
                std::to_string(opt_.max_string_bytes),
            TableId::String);
    }

    const std::uint64_t payload_offset = cur_.offset();
    std::string text = cur_.read_bytes(static_cast<std::size_t>(length));

    if (opt_.strict_utf8) {
      std::size_t bad = 0;
      const auto bytes = std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
      if (!validate_utf8(bytes, &bad)) {
        raise(ErrorCode::InvalidUtf8, payload_offset + bad,
              "invalid UTF-8 sequence at string payload offset " +
                  std::to_string(bad) + " (stream offset " +
                  std::to_string(payload_offset + bad) + ")",
              TableId::String);
      }
    }

    std::uint32_t index = kNoIndex;
    if (!text.empty()) {
      index = st_.strings.intern(std::move(text));
      return {st_.strings.at(index), index, false, header_offset};
    }
    static const std::string kEmpty;
    return {std::string_view(kEmpty), kNoIndex, false, header_offset};
  }

  void parse_value() {
    const std::uint64_t marker_offset = cur_.offset();
    const std::uint8_t marker_byte = cur_.u8();
    const EventMeta meta{marker_offset, kNoIndex};

    switch (static_cast<Marker>(marker_byte)) {
      case Marker::Undefined:
        vis_.value_undefined(meta);
        return;
      case Marker::Null:
        vis_.value_null(meta);
        return;
      case Marker::False:
        vis_.value_bool(false, meta);
        return;
      case Marker::True:
        vis_.value_bool(true, meta);
        return;
      case Marker::Integer: {
        const std::uint32_t raw = cur_.u29();
        vis_.value_integer(IntegerEvent{sign_extend_i29(raw), raw}, meta);
        return;
      }
      case Marker::Double: {
        const double value = cur_.be_f64();
        vis_.value_double(value, meta);
        return;
      }
      case Marker::String:
        parse_string_value(marker_offset);
        return;
      case Marker::Date:
        parse_date(marker_offset);
        return;
      case Marker::Xml:
        parse_xml_like(marker_offset, Marker::Xml);
        return;
      case Marker::XmlDocument:
        parse_xml_like(marker_offset, Marker::XmlDocument);
        return;
      case Marker::ByteArray:
        parse_byte_array(marker_offset);
        return;
      case Marker::Array:
        parse_array(marker_offset);
        return;
      case Marker::Object:
        parse_object(marker_offset);
        return;
      case Marker::VectorInt:
      case Marker::VectorUInt:
      case Marker::VectorDouble:
      case Marker::VectorObject:
        parse_vector(marker_offset, marker_byte);
        return;
      case Marker::Dictionary:
        parse_dictionary(marker_offset);
        return;
      default:
        raise(ErrorCode::IllegalMarker, marker_offset,
              "illegal AMF3 marker byte 0x" + hex2(marker_byte) +
                  " at offset " + std::to_string(marker_offset),
              TableId::Object, kNoIndex, marker_byte);
    }
  }

  static std::string hex2(std::uint8_t byte) {
    static const char digits[] = "0123456789abcdef";
    return std::string{digits[byte >> 4], digits[byte & 0x0F]};
  }

  void parse_string_value(std::uint64_t marker_offset) {
    const ReadStringResult string_value = read_string();
    vis_.value_string(string_value.text, string_value.index,
                      string_value.is_reference, EventMeta{marker_offset});
  }

  void parse_date(std::uint64_t marker_offset) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, Marker::Date);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }
    const double epoch_millis = cur_.be_f64();
    const std::uint32_t object_index = st_.objects.append(Marker::Date, marker_offset);
    EventMeta meta{marker_offset, object_index};
    vis_.value_date(epoch_millis, meta);
  }

  void parse_xml_like(std::uint64_t marker_offset, Marker marker) {
    const std::uint8_t marker_byte = static_cast<std::uint8_t>(marker);
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, marker_byte);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }
    const std::uint64_t length = header >> 1;
    if (length > opt_.max_string_bytes) {
      raise(ErrorCode::PayloadLengthLimit, header_offset,
            "XML payload length exceeds configured maximum");
    }
    const std::uint64_t payload_offset = cur_.offset();
    std::string text = cur_.read_bytes(static_cast<std::size_t>(length));
    if (opt_.strict_utf8) {
      std::size_t bad = 0;
      const auto bytes = std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
      if (!validate_utf8(bytes, &bad)) {
        raise(ErrorCode::InvalidUtf8, payload_offset + bad,
              "invalid UTF-8 in XML payload at stream offset " +
                  std::to_string(payload_offset + bad));
      }
    }
    const std::uint32_t object_index = st_.objects.append(marker_byte, marker_offset);
    vis_.value_xml(text, object_index, marker_byte,
                  EventMeta{marker_offset, object_index});
  }

  void parse_byte_array(std::uint64_t marker_offset) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, Marker::ByteArray);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }
    const std::uint64_t length = header >> 1;
    if (length > kMaxPayloadLength) {
      raise(ErrorCode::PayloadLengthLimit, header_offset,
            "byte array length " + std::to_string(length) +
                " exceeds U29 payload maximum");
    }
    const std::uint32_t object_index =
        st_.objects.append(Marker::ByteArray, marker_offset);
    const EventMeta meta{marker_offset, object_index};
    vis_.byte_array_begin(length, object_index, meta);
    cur_.read_payload(length, [&](std::span<const std::uint8_t> chunk) {
      vis_.byte_array_chunk(chunk);
    });
    vis_.byte_array_end();
  }

  void parse_array(std::uint64_t marker_offset) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, Marker::Array);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }

    const std::uint32_t dense_count = header >> 1;
    const std::uint32_t object_index = st_.objects.append(Marker::Array, marker_offset);
    enter_container(marker_offset);

    vis_.array_begin(ArrayInfo{object_index, dense_count},
                     EventMeta{marker_offset, object_index});

    // Sparse associative part: string-key/value pairs terminated by an empty key.
    while (true) {
      const ReadStringResult key = read_string();
      if (key.text.empty()) break;
      vis_.array_sparse_key(key.text, key.index,
                             EventMeta{key.header_offset});
      parse_value();
    }

    // Dense part: exactly dense_count values.
    for (std::uint32_t i = 0; i < dense_count; ++i) parse_value();

    vis_.array_end(EventMeta{marker_offset, object_index});
    leave_container();
  }

  void parse_object(std::uint64_t marker_offset) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t info = cur_.u29();

    // bit0 = 0: object instance reference, index = info >> 1.
    if ((info & 1u) == 0) {
      const std::uint32_t index = info >> 1;
      check_object_ref(index, header_offset, Marker::Object);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }

    // Inline object instance. Remaining bits (raw U29 LSB-first):
    //   bit1: trait literal (1) vs trait reference (0, index = info >> 2)
    //   bit2: externalizable
    //   bit3: dynamic
    //   bit4..28: sealed member count = info >> 4
    const bool trait_inline = ((info >> 1) & 1u) != 0;
    const bool header_externalizable = ((info >> 2) & 1u) != 0;
    const bool header_dynamic = ((info >> 3) & 1u) != 0;
    const std::uint32_t header_member_count = info >> 4;

    const std::uint32_t object_index = st_.objects.append(Marker::Object, marker_offset);
    enter_container(marker_offset);

    // Keep a local snapshot of the resolved traits. A pointer/reference into
    // the traits vector must not survive nested value parsing, because an
    // inner object may append traits and force vector reallocation.
    std::uint32_t trait_index = kNoIndex;
    TraitsInfo snapshot;

    if (!trait_inline) {
      const std::uint32_t referenced_trait = info >> 2;
      check_traits_ref(referenced_trait, header_offset);
      trait_index = referenced_trait;
      snapshot = st_.traits.at(trait_index);
    } else {
      const ReadStringResult class_name = read_string();
      TraitsInfo new_traits;
      new_traits.class_name_index = class_name.index;
      new_traits.dynamic = header_dynamic;
      new_traits.externalizable = header_externalizable;
      for (std::uint32_t i = 0; i < header_member_count; ++i) {
        const ReadStringResult member = read_string();
        new_traits.member_name_indices.push_back(member.index);
      }
      trait_index = st_.traits.append(std::move(new_traits));
      snapshot = st_.traits.at(trait_index);
    }

    std::string class_name_copy;
    if (snapshot.class_name_index != kNoIndex) {
      class_name_copy = st_.strings.at(snapshot.class_name_index);
    }
    std::string_view class_view(class_name_copy);

    // Name views are only consumed synchronously by object_begin below.
    std::vector<std::string_view> member_views;
    member_views.reserve(std::min<std::size_t>(snapshot.member_name_indices.size(), 64));
    for (std::uint32_t name_index : snapshot.member_name_indices) {
      member_views.push_back(st_.strings.at(name_index));
    }

    const std::size_t sealed_count = snapshot.member_name_indices.size();
    const bool is_dynamic = snapshot.dynamic;
    const bool is_externalizable = snapshot.externalizable;

    ObjectInfo object_info;
    object_info.object_index = object_index;
    object_info.trait_index = trait_index;
    object_info.trait_was_reference = !trait_inline;
    object_info.dynamic = is_dynamic;
    object_info.externalizable = is_externalizable;
    object_info.class_name_index = snapshot.class_name_index;
    object_info.class_name = class_view;
    object_info.member_name_indices = snapshot.member_name_indices;
    object_info.member_names = member_views;

    const EventMeta meta{marker_offset, object_index};
    vis_.object_begin(object_info, meta);

    // Explicit interception of undeclared externalizable objects.
    if (is_externalizable) {
      auto handler_it = opt_.externalizable.find(class_name_copy);
      if (handler_it == opt_.externalizable.end() || !handler_it->second) {
        raise(ErrorCode::ExternalizableUndeclared, marker_offset,
              "externalizable object with class '" + class_name_copy +
                  "' is not declared in the externalizable handler registry "
                  "(trait index " + std::to_string(trait_index) + ")",
              TableId::Traits, trait_index, Marker::Object, class_name_copy);
      }
      handler_it->second->read_external(cur_, class_view);
      vis_.object_end(meta);
      leave_container();
      return;
    }

    // Sealed properties, in trait declaration order.
    for (std::size_t i = 0; i < sealed_count; ++i) {
      parse_value();
    }

    // Dynamic properties: string-key/value pairs terminated by an empty key.
    if (is_dynamic) {
      while (true) {
        const ReadStringResult key = read_string();
        if (key.text.empty()) break;
        vis_.object_dynamic_key(key.text, key.index, EventMeta{key.header_offset});
        parse_value();
      }
    }

    vis_.object_end(meta);
    leave_container();
  }

  void parse_vector(std::uint64_t marker_offset, std::uint8_t marker_byte) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, marker_byte);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }

    const std::uint32_t count = header >> 1;
    const std::uint8_t fixed_flag = cur_.u8();
    const std::uint32_t object_index = st_.objects.append(marker_byte, marker_offset);
    enter_container(marker_offset);

    VectorInfo info;
    info.marker = marker_byte;
    info.object_index = object_index;
    info.count = count;
    info.fixed = fixed_flag;

    std::string type_name;
    if (marker_byte == Marker::VectorObject) {
      const ReadStringResult type = read_string();
      info.type_name = type.text;
      info.type_name_index = type.index;
    }

    const EventMeta meta{marker_offset, object_index};
    vis_.vector_begin(info, meta);

    switch (marker_byte) {
      case Marker::VectorInt:
        for (std::uint32_t i = 0; i < count; ++i) {
          const std::uint64_t element_offset = cur_.offset();
          const std::int32_t value = cur_.be_i32();
          vis_.vector_int_element(value, EventMeta{element_offset});
        }
        break;
      case Marker::VectorUInt:
        for (std::uint32_t i = 0; i < count; ++i) {
          const std::uint64_t element_offset = cur_.offset();
          const std::uint32_t value = cur_.be_u32();
          vis_.vector_uint_element(value, EventMeta{element_offset});
        }
        break;
      case Marker::VectorDouble:
        for (std::uint32_t i = 0; i < count; ++i) {
          const std::uint64_t element_offset = cur_.offset();
          const double value = cur_.be_f64();
          vis_.vector_double_element(value, EventMeta{element_offset});
        }
        break;
      case Marker::VectorObject:
        for (std::uint32_t i = 0; i < count; ++i) parse_value();
        break;
      default:
        break;
    }

    vis_.vector_end(meta);
    leave_container();
  }

  void parse_dictionary(std::uint64_t marker_offset) {
    const std::uint64_t header_offset = cur_.offset();
    const std::uint32_t header = cur_.u29();
    if ((header & 1u) == 0) {
      const std::uint32_t index = header >> 1;
      check_object_ref(index, header_offset, Marker::Dictionary);
      vis_.object_reference(TableId::Object, index, EventMeta{marker_offset});
      return;
    }

    const std::uint32_t count = header >> 1;
    const std::uint8_t weak_byte = cur_.u8();
    const bool weak_keys = weak_byte != 0;
    const std::uint32_t object_index =
        st_.objects.append(Marker::Dictionary, marker_offset);
    enter_container(marker_offset);

    vis_.dictionary_begin(DictionaryInfo{object_index, count, weak_keys},
                           EventMeta{marker_offset, object_index});
    for (std::uint32_t i = 0; i < count; ++i) {
      parse_value();  // key (any AMF3 value, possibly an object)
      parse_value();  // value
    }
    vis_.dictionary_end(EventMeta{marker_offset, object_index});
    leave_container();
  }

  Cursor& cur_;
  Visitor& vis_;
  const Options& opt_;
  MessageState& st_;
};

// ---------------------------------------------------------------------------
// DOM builder visitor.
// ---------------------------------------------------------------------------

class DomVisitor : public Visitor {
public:
  std::vector<Message> messages;
  Value root;
  std::vector<Value> object_refs;

  void message_begin(std::uint32_t message_index, std::uint64_t offset) override {
    (void)message_index;
    current_start_ = offset;
    root = Value();
    stack_.clear();
    object_refs.clear();
    current_byte_array_ = Value();
  }

  void message_end(std::uint32_t message_index, std::uint64_t end_offset) override {
    Message message;
    message.index = message_index;
    message.root = root;
    message.start_offset = current_start_;
    message.end_offset = end_offset;
    messages.push_back(std::move(message));
  }

  void value_undefined(EventMeta meta) override {
    attach(Value::make(ValueType::Undefined, meta.offset));
  }
  void value_null(EventMeta meta) override {
    attach(Value::make(ValueType::Null, meta.offset));
  }
  void value_bool(bool value, EventMeta meta) override {
    Value v = Value::make(ValueType::Bool, meta.offset);
    v->payload = value;
    attach(v);
  }
  void value_integer(IntegerEvent value, EventMeta meta) override {
    Value v = Value::make(ValueType::Integer, meta.offset);
    v->payload = IntegerData{value.signed_value, value.u29};
    attach(v);
  }
  void value_double(double value, EventMeta meta) override {
    Value v = Value::make(ValueType::Double, meta.offset);
    v->payload = value;
    attach(v);
  }
  void value_date(double epoch_millis, EventMeta meta) override {
    Value v = Value::make(ValueType::Date, meta.offset);
    v->payload = epoch_millis;
    register_object(meta.object_index, v);
    attach(v);
  }
  void value_string(std::string_view text, std::uint32_t, bool,
                    EventMeta meta) override {
    Value v = Value::make(ValueType::String, meta.offset);
    v->payload = std::string(text);
    attach(v);
  }
  void value_xml(std::string_view text, std::uint32_t object_index,
                 std::uint8_t marker, EventMeta meta) override {
    const ValueType type = (marker == static_cast<std::uint8_t>(Marker::XmlDocument))
                               ? ValueType::XmlDocument
                               : ValueType::Xml;
    Value v = Value::make(type, meta.offset);
    v->payload = std::string(text);
    register_object(object_index, v);
    attach(v);
  }

  void byte_array_begin(std::uint64_t length, std::uint32_t object_index,
                        EventMeta meta) override {
    Value v = Value::make(ValueType::ByteArray, meta.offset);
    v->payload = ByteArrayData{};
    v.as_byte_array().bytes.reserve(
        static_cast<std::size_t>(std::min<std::uint64_t>(length, 1u << 20)));
    register_object(object_index, v);
    current_byte_array_ = v;
    attach(v);
  }
  void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
    if (current_byte_array_.valid()) {
      auto& bytes = current_byte_array_.as_byte_array().bytes;
      bytes.insert(bytes.end(), chunk.data(), chunk.data() + chunk.size());
    }
  }
  void byte_array_end() override { current_byte_array_ = Value(); }

  void object_reference(TableId table, std::uint32_t index,
                        EventMeta meta) override {
    (void)table;
    if (index >= object_refs.size() || !object_refs[index].valid()) {
      throw ParseError(make_diagnostic(
          ErrorCode::ReferenceOutOfRange, meta.offset,
          "DOM builder missing object table entry " + std::to_string(index)));
    }
    attach(object_refs[index]);
  }

  void array_begin(ArrayInfo info, EventMeta meta) override {
    Value v = Value::make(ValueType::Array, meta.offset);
    v->payload = ArrayData{};
    v.as_array().dense_count_declared = info.dense_count;
    register_object(info.object_index, v);
    attach(v);
    push_frame(Frame::Array, v);
  }
  void array_sparse_key(std::string_view key, std::uint32_t,
                        EventMeta) override {
    Frame& frame = stack_.back();
    frame.pending_key = std::string(key);
    frame.has_key = true;
  }
  void array_end(EventMeta) override { pop_frame(); }

  void object_begin(ObjectInfo info, EventMeta meta) override {
    Value v = Value::make(ValueType::Object, meta.offset);
    v->payload = ObjectData{};
    ObjectData& object = v.as_object();
    object.class_name = std::string(info.class_name);
    object.dynamic = info.dynamic;
    object.externalizable = info.externalizable;
    object.trait_index = info.trait_index;
    object.sealed_names.assign(info.member_names.begin(), info.member_names.end());
    register_object(info.object_index, v);
    attach(v);
    push_frame(Frame::Object, v);
  }
  void object_dynamic_key(std::string_view key, std::uint32_t, EventMeta) override {
    Frame& frame = stack_.back();
    frame.pending_key = std::string(key);
    frame.has_key = true;
  }
  void object_end(EventMeta) override { pop_frame(); }

  void vector_begin(VectorInfo info, EventMeta meta) override {
    Value v = Value::make(ValueType::Vector, meta.offset);
    v->payload = VectorData{};
    VectorData& vector = v.as_vector();
    vector.marker = info.marker;
    vector.fixed = info.fixed != 0;
    vector.type_name = std::string(info.type_name);
    register_object(info.object_index, v);
    attach(v);
    Frame::Kind kind = Frame::VectorObject;
    if (info.marker == Marker::VectorInt) kind = Frame::VectorInt;
    else if (info.marker == Marker::VectorUInt) kind = Frame::VectorUInt;
    else if (info.marker == Marker::VectorDouble) kind = Frame::VectorDouble;
    push_frame(kind, v);
  }
  void vector_int_element(std::int32_t value, EventMeta) override {
    stack_.back().container.as_vector().int_values.push_back(value);
  }
  void vector_uint_element(std::uint32_t value, EventMeta) override {
    stack_.back().container.as_vector().uint_values.push_back(value);
  }
  void vector_double_element(double value, EventMeta) override {
    stack_.back().container.as_vector().double_values.push_back(value);
  }
  void vector_end(EventMeta) override { pop_frame(); }

  void dictionary_begin(DictionaryInfo info, EventMeta meta) override {
    Value v = Value::make(ValueType::Dictionary, meta.offset);
    v->payload = DictionaryData{};
    v.as_dictionary().weak_keys = info.weak_keys;
    register_object(info.object_index, v);
    attach(v);
    push_frame(Frame::Dictionary, v);
  }
  void dictionary_end(EventMeta) override { pop_frame(); }

private:
  struct Frame {
    enum Kind { Array, Object, VectorObject, VectorInt, VectorUInt,
                VectorDouble, Dictionary } kind;
    Value container;
    std::string pending_key;
    bool has_key = false;
    Value dict_pending_key;
    bool has_dict_key = false;
  };

  void register_object(std::uint32_t index, const Value& value) {
    if (index == kNoIndex) return;
    if (object_refs.size() <= index) object_refs.resize(index + 1);
    object_refs[index] = value;
  }

  void push_frame(Frame::Kind kind, const Value& container) {
    Frame frame;
    frame.kind = kind;
    frame.container = container;
    stack_.push_back(std::move(frame));
  }

  void pop_frame() { stack_.pop_back(); }

  void attach(const Value& value) {
    if (stack_.empty()) {
      root = value;
      return;
    }
    Frame& frame = stack_.back();
    switch (frame.kind) {
      case Frame::Array: {
        ArrayData& array = frame.container.as_array();
        if (frame.has_key) {
          array.sparse.push_back({frame.pending_key, value});
          frame.has_key = false;
          frame.pending_key.clear();
        } else {
          array.dense.push_back(value);
        }
        break;
      }
      case Frame::Object: {
        ObjectData& object = frame.container.as_object();
        if (frame.has_key) {
          object.dynamic_properties.push_back({frame.pending_key, value});
          frame.has_key = false;
          frame.pending_key.clear();
        } else {
          object.sealed_values.push_back(value);
        }
        break;
      }
      case Frame::VectorObject:
        frame.container.as_vector().object_values.push_back(value);
        break;
      case Frame::VectorInt:
      case Frame::VectorUInt:
      case Frame::VectorDouble:
        break;  // scalar elements arrive through dedicated events
      case Frame::Dictionary: {
        DictionaryData& dictionary = frame.container.as_dictionary();
        if (!frame.has_dict_key) {
          frame.dict_pending_key = value;
          frame.has_dict_key = true;
        } else {
          dictionary.entries.push_back({frame.dict_pending_key, value});
          frame.has_dict_key = false;
          frame.dict_pending_key = Value();
        }
        break;
      }
    }
  }

  std::vector<Frame> stack_;
  Value current_byte_array_;
  std::uint64_t current_start_ = 0;
};

/// Visitor that discards all events (used by recovery probes).
class NullVisitor : public Visitor {};

// ---------------------------------------------------------------------------
// Streaming session over a chunk source: decodes concatenated top-level
// messages, resetting all three reference tables between messages.
// ---------------------------------------------------------------------------

struct StreamOutcome {
  bool ok = false;
  bool empty = false;
  std::optional<Diagnostic> error;
  std::uint32_t message_count = 0;
  std::uint64_t bytes_consumed = 0;
};

inline StreamOutcome decode_source(IChunkSource& source, Visitor& visitor,
                                  const Options& options = Options{}) {
  Cursor cursor(source);
  StreamOutcome outcome;
  std::uint32_t message_index = 0;
  bool saw_byte = false;

  while (true) {
    if (cursor.at_eof()) {
      outcome.bytes_consumed = cursor.offset();
      if (!saw_byte && message_index == 0) {
        outcome.empty = true;
        outcome.ok = false;
        outcome.error = make_diagnostic(
            ErrorCode::EmptyStream, 0,
            "empty AMF3 stream: no bytes available (distinct from empty string)");
      } else {
        outcome.ok = true;
      }
      return outcome;
    }
    saw_byte = true;

    const std::uint64_t message_start = cursor.offset();
    MessageState state;
    visitor.message_begin(message_index, message_start);
    try {
      Parser parser(cursor, visitor, options, state);
      parser.parse_root();
    } catch (const ParseError& error) {
      outcome.error = error.diagnostic();
      outcome.bytes_consumed = cursor.offset();
      return outcome;
    }
    visitor.message_end(message_index, cursor.offset());
    ++message_index;
    outcome.message_count = message_index;
  }
}

// ---------------------------------------------------------------------------
// One-shot DOM decoding for a contiguous buffer.
// ---------------------------------------------------------------------------

inline DecodeResult decode_buffer_resilient(
    std::span<const std::uint8_t> data, const Options& options);
inline DecodeResult decode_chunk_spans_resilient(
    std::span<const std::span<const std::uint8_t>> chunks,
    const Options& options);

inline DecodeResult decode_buffer(std::span<const std::uint8_t> data,
                                 const Options& options = Options{}) {
  if (options.recover) return decode_buffer_resilient(data, options);
  DecodeResult result;
  if (data.empty()) {
    result.error = make_diagnostic(ErrorCode::EmptyStream, 0,
                                  "empty AMF3 stream: 0 input bytes");
    result.diagnostics.push_back(*result.error);
    return result;
  }
  DomVisitor visitor;
  SpanSource source(data);
  const StreamOutcome outcome = decode_source(source, visitor, options);
  result.messages = std::move(visitor.messages);
  result.bytes_consumed = outcome.bytes_consumed;
  if (!outcome.ok && outcome.error.has_value()) {
    result.error = outcome.error;
    result.diagnostics.push_back(*outcome.error);
  }
  return result;
}

// ---------------------------------------------------------------------------
// Arbitrary chunked input. Every chunk boundary is transparent; decoding a
// chunk sequence is byte-for-byte equivalent to decoding the concatenation.
// ---------------------------------------------------------------------------

template <typename T>
inline std::span<const std::uint8_t> amf3_as_byte_span(const T& chunk) {
  if constexpr (std::is_same_v<std::decay_t<T>, std::span<const std::uint8_t>> ||
                std::is_same_v<std::decay_t<T>, std::span<std::uint8_t>>) {
    return std::span<const std::uint8_t>(chunk.data(), chunk.size());
  } else if constexpr (std::is_same_v<std::decay_t<T>, std::vector<std::uint8_t>>) {
    return std::span<const std::uint8_t>(chunk.data(), chunk.size());
  } else if constexpr (std::is_same_v<std::decay_t<T>, std::string>) {
    return std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size());
  } else {
    return std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size());
  }
}

inline DecodeResult decode_chunk_spans(
    std::span<const std::span<const std::uint8_t>> chunks,
    const Options& options = Options{}) {
  if (options.recover) return decode_chunk_spans_resilient(chunks, options);
  DecodeResult result;
  bool all_empty = true;
  for (const auto& chunk : chunks) {
    if (!chunk.empty()) all_empty = false;
  }
  if (all_empty) {
    result.error = make_diagnostic(ErrorCode::EmptyStream, 0,
                                  "empty AMF3 stream: all chunks are empty");
    result.diagnostics.push_back(*result.error);
    return result;
  }
  DomVisitor visitor;
  ChunkSpanSource source(chunks);
  const StreamOutcome outcome = decode_source(source, visitor, options);
  result.messages = std::move(visitor.messages);
  result.bytes_consumed = outcome.bytes_consumed;
  if (!outcome.ok && outcome.error.has_value()) {
    result.error = outcome.error;
    result.diagnostics.push_back(*outcome.error);
  }
  return result;
}

template <typename ChunkRange>
inline DecodeResult decode_chunks(const ChunkRange& chunks,
                                 const Options& options = Options{}) {
  std::vector<std::span<const std::uint8_t>> spans;
  spans.reserve(std::size(chunks));
  for (const auto& chunk : chunks) spans.push_back(amf3_as_byte_span(chunk));
  return decode_chunk_spans(spans, options);
}

// ---------------------------------------------------------------------------
// Resilient decoding with precise diagnostics and marker-boundary recovery.
// ---------------------------------------------------------------------------

class LogicalView {
public:
  virtual ~LogicalView() = default;
  [[nodiscard]] virtual std::uint64_t size() const = 0;
  [[nodiscard]] virtual std::uint8_t at(std::uint64_t offset) const = 0;
  [[nodiscard]] virtual std::unique_ptr<IChunkSource> source_from(
      std::uint64_t start) const = 0;
};

class SpanLogicalView final : public LogicalView {
public:
  explicit SpanLogicalView(std::span<const std::uint8_t> data) : data_(data) {}
  [[nodiscard]] std::uint64_t size() const override { return data_.size(); }
  [[nodiscard]] std::uint8_t at(std::uint64_t offset) const override {
    return data_[static_cast<std::size_t>(offset)];
  }
  [[nodiscard]] std::unique_ptr<IChunkSource> source_from(
      std::uint64_t start) const override {
    return std::make_unique<SpanSource>(
        data_.subspan(static_cast<std::size_t>(start)));
  }

private:
  std::span<const std::uint8_t> data_;
};

class ChunkedRangeSource final : public IChunkSource {
public:
  ChunkedRangeSource(const std::vector<std::span<const std::uint8_t>>& chunks,
                    const std::vector<std::uint64_t>& prefix, std::uint64_t start)
      : chunks_(chunks), prefix_(prefix) {
    auto it = std::upper_bound(prefix_.begin(), prefix_.end(), start);
    chunk_index_ = static_cast<std::size_t>(it - prefix_.begin()) - 1;
    offset_in_chunk_ = static_cast<std::size_t>(start - prefix_[chunk_index_]);
  }

  std::span<const std::uint8_t> next_chunk() override {
    while (chunk_index_ < chunks_.size() &&
           chunks_[chunk_index_].size() <= offset_in_chunk_) {
      ++chunk_index_;
      offset_in_chunk_ = 0;
    }
    if (chunk_index_ >= chunks_.size()) return {};
    const auto& chunk = chunks_[chunk_index_++];
    const std::size_t skip = offset_in_chunk_;
    offset_in_chunk_ = 0;
    return chunk.subspan(skip);
  }

private:
  const std::vector<std::span<const std::uint8_t>>& chunks_;
  const std::vector<std::uint64_t>& prefix_;
  std::size_t chunk_index_ = 0;
  std::size_t offset_in_chunk_ = 0;
};

class ChunkedLogicalView final : public LogicalView {
public:
  explicit ChunkedLogicalView(std::span<const std::span<const std::uint8_t>> chunks) {
    prefix_.push_back(0);
    for (const auto& chunk : chunks) {
      chunks_.push_back(chunk);
      prefix_.push_back(prefix_.back() + chunk.size());
    }
  }

  [[nodiscard]] std::uint64_t size() const override { return prefix_.back(); }
  [[nodiscard]] std::uint8_t at(std::uint64_t offset) const override {
    auto it = std::upper_bound(prefix_.begin(), prefix_.end(), offset);
    const std::size_t chunk = static_cast<std::size_t>(it - prefix_.begin()) - 1;
    return chunks_[chunk][static_cast<std::size_t>(offset - prefix_[chunk])];
  }
  [[nodiscard]] std::unique_ptr<IChunkSource> source_from(
      std::uint64_t start) const override {
    return std::make_unique<ChunkedRangeSource>(chunks_, prefix_, start);
  }

private:
  std::vector<std::span<const std::uint8_t>> chunks_;
  std::vector<std::uint64_t> prefix_;
};

struct ProbeResult {
  bool ok = false;
  std::uint64_t consumed = 0;
  Diagnostic error;
};

inline ProbeResult probe_message(const LogicalView& view, std::uint64_t start,
                                 const Options& options) {
  ProbeResult result;
  std::unique_ptr<IChunkSource> source = view.source_from(start);
  Cursor cursor(*source, start);
  NullVisitor visitor;
  MessageState state;
  try {
    Parser parser(cursor, visitor, options, state);
    parser.parse_root();
  } catch (const ParseError& error) {
    result.error = error.diagnostic();
    return result;
  }
  result.ok = true;
  result.consumed = cursor.offset() - start;
  return result;
}

/// Scan forward from the failed position for the first byte that starts a
/// probe-valid top-level value whose end is EOF or another legal marker.
inline std::optional<std::uint64_t> find_recovery_boundary(
    const LogicalView& view, const Diagnostic& failure,
    const Options& options) {
  const std::uint64_t total = view.size();
  std::uint64_t candidate = std::min(failure.offset, total);
  for (; candidate < total; ++candidate) {
    const std::uint8_t byte = view.at(candidate);
    if (!is_known_marker(byte)) continue;
    const ProbeResult probe = probe_message(view, candidate, options);
    if (!probe.ok || probe.consumed == 0) continue;
    const std::uint64_t end = candidate + probe.consumed;
    if (end > total) continue;
    if (end == total || is_known_marker(view.at(end))) return candidate;
  }
  return std::nullopt;
}

inline DecodeResult resilient_run(const LogicalView& view, const Options& options) {
  DecodeResult result;
  DomVisitor visitor;

  if (view.size() == 0) {
    result.error = make_diagnostic(ErrorCode::EmptyStream, 0,
                                  "empty AMF3 stream: 0 input bytes");
    result.diagnostics.push_back(*result.error);
    return result;
  }

  std::uint64_t position = 0;
  std::uint32_t message_index = 0;

  while (position < view.size()) {
    visitor.message_begin(message_index, position);
    std::unique_ptr<IChunkSource> source = view.source_from(position);
    Cursor cursor(*source, position);
    MessageState state;
    std::optional<ParseError> failure;
    try {
      Parser parser(cursor, visitor, options, state);
      parser.parse_root();
    } catch (const ParseError& error) {
      failure = error;
    }

    if (!failure.has_value()) {
      visitor.message_end(message_index, cursor.offset());
      ++message_index;
      position = cursor.offset();
      result.bytes_consumed = position;
      continue;
    }

    const Diagnostic& diagnostic = failure->diagnostic();
    result.diagnostics.push_back(diagnostic);

    std::optional<std::uint64_t> resume =
        find_recovery_boundary(view, diagnostic, options);
    if (!resume.has_value() || *resume <= position) {
      result.error = diagnostic;
      return result;
    }

    RecoveryRecord record;
    record.error = diagnostic;
    record.scan_start = diagnostic.offset;
    record.resume_offset = *resume;
    record.skipped_bytes = *resume > diagnostic.offset
                               ? *resume - diagnostic.offset
                               : 0;
    result.recoveries.push_back(std::move(record));
    position = *resume;
  }

  result.messages = std::move(visitor.messages);
  return result;
}

inline DecodeResult decode_buffer_resilient(std::span<const std::uint8_t> data,
                                            const Options& options = Options{}) {
  SpanLogicalView view(data);
  return resilient_run(view, options);
}

inline DecodeResult decode_chunk_spans_resilient(
    std::span<const std::span<const std::uint8_t>> chunks,
    const Options& options = Options{}) {
  ChunkedLogicalView view(chunks);
  return resilient_run(view, options);
}

template <typename ChunkRange>
inline DecodeResult decode_chunks_resilient(const ChunkRange& chunks,
                                           const Options& options = Options{}) {
  std::vector<std::span<const std::uint8_t>> spans;
  spans.reserve(std::size(chunks));
  for (const auto& chunk : chunks) spans.push_back(amf3_as_byte_span(chunk));
  return decode_chunk_spans_resilient(spans, options);
}

}  // namespace amf3
