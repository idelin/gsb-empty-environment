#pragma once

#include "amf3/error.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace amf3 {

enum class ValueType : std::uint8_t {
  Undefined,
  Null,
  Bool,
  Integer,
  Double,
  String,
  Date,
  ByteArray,
  Array,
  Object,
  Vector,
  Dictionary,
  Xml,
  XmlDocument,
};

struct IntegerData {
  std::int32_t signed_value = 0;
  std::uint32_t u29 = 0;
};

struct ByteArrayData {
  std::vector<std::uint8_t> bytes;
};

struct Node;
struct ArrayData;
struct ObjectData;
struct VectorData;
struct DictionaryData;

/// Shared handle to an immutable-ish node. Reference values copy the handle,
/// so AMF3 object identity (and cyclic graphs inside one message) is preserved.
class Value {
public:
  Value();
  explicit Value(std::shared_ptr<Node> node);

  static Value make(ValueType type, std::uint64_t offset = 0);

  [[nodiscard]] bool valid() const noexcept;
  [[nodiscard]] ValueType type() const;
  [[nodiscard]] std::uint64_t offset() const;
  [[nodiscard]] std::shared_ptr<Node> node() const;
  Node& operator*();
  const Node& operator*() const;
  Node* operator->();
  const Node* operator->() const;
  [[nodiscard]] bool is(ValueType expected) const noexcept;

  [[nodiscard]] bool as_bool() const;
  [[nodiscard]] const IntegerData& as_integer() const;
  [[nodiscard]] double as_double() const;
  [[nodiscard]] const std::string& as_string() const;
  [[nodiscard]] double as_date_millis() const;
  [[nodiscard]] const ByteArrayData& as_byte_array() const;
  [[nodiscard]] ByteArrayData& as_byte_array();
  [[nodiscard]] const ArrayData& as_array() const;
  [[nodiscard]] ArrayData& as_array();
  [[nodiscard]] const ObjectData& as_object() const;
  [[nodiscard]] ObjectData& as_object();
  [[nodiscard]] const VectorData& as_vector() const;
  [[nodiscard]] VectorData& as_vector();
  [[nodiscard]] const DictionaryData& as_dictionary() const;
  [[nodiscard]] DictionaryData& as_dictionary();

private:
  std::shared_ptr<Node> node_;
};

struct ArrayData {
  struct SparseEntry {
    std::string key;
    Value value;
  };
  std::vector<SparseEntry> sparse;
  std::vector<Value> dense;
  std::uint32_t dense_count_declared = 0;
};

struct ObjectData {
  std::string class_name;  // empty for anonymous
  bool dynamic = false;
  bool externalizable = false;
  std::uint32_t trait_index = kNoIndex;
  std::vector<std::string> sealed_names;
  std::vector<Value> sealed_values;
  std::vector<std::pair<std::string, Value>> dynamic_properties;
};

struct VectorData {
  std::uint8_t marker = static_cast<std::uint8_t>(Marker::VectorInt);  // 0x0D..0x10
  bool fixed = false;
  std::string type_name;                    // Vector<Object> element class
  std::vector<std::int32_t> int_values;
  std::vector<std::uint32_t> uint_values;
  std::vector<double> double_values;
  std::vector<Value> object_values;
};

struct DictionaryData {
  struct Entry {
    Value key;
    Value value;
  };
  std::vector<Entry> entries;
  bool weak_keys = false;
};

struct Node {
  ValueType type = ValueType::Null;
  std::uint64_t offset = 0;
  std::variant<std::monostate,
               bool,
               IntegerData,
               double,
               std::string,
               ByteArrayData,
               ArrayData,
               ObjectData,
               VectorData,
               DictionaryData>
      payload;
};

inline Value::Value() = default;
inline Value::Value(std::shared_ptr<Node> node) : node_(std::move(node)) {}

inline Value Value::make(ValueType type, std::uint64_t offset) {
  auto node = std::make_shared<Node>();
  node->type = type;
  node->offset = offset;
  return Value(std::move(node));
}

inline bool Value::valid() const noexcept { return node_ != nullptr; }
inline ValueType Value::type() const {
  return node_ ? node_->type : ValueType::Null;
}
inline std::uint64_t Value::offset() const { return node_ ? node_->offset : 0; }
inline std::shared_ptr<Node> Value::node() const { return node_; }
inline Node& Value::operator*() { return *node_; }
inline const Node& Value::operator*() const { return *node_; }
inline Node* Value::operator->() { return node_.get(); }
inline const Node* Value::operator->() const { return node_.get(); }
inline bool Value::is(ValueType expected) const noexcept { return type() == expected; }

inline bool Value::as_bool() const { return std::get<bool>(node_->payload); }
inline const IntegerData& Value::as_integer() const {
  return std::get<IntegerData>(node_->payload);
}
inline double Value::as_double() const { return std::get<double>(node_->payload); }
inline const std::string& Value::as_string() const {
  return std::get<std::string>(node_->payload);
}
inline double Value::as_date_millis() const {
  return std::get<double>(node_->payload);
}
inline const ByteArrayData& Value::as_byte_array() const {
  return std::get<ByteArrayData>(node_->payload);
}
inline ByteArrayData& Value::as_byte_array() {
  return std::get<ByteArrayData>(node_->payload);
}
inline const ArrayData& Value::as_array() const {
  return std::get<ArrayData>(node_->payload);
}
inline ArrayData& Value::as_array() { return std::get<ArrayData>(node_->payload); }
inline const ObjectData& Value::as_object() const {
  return std::get<ObjectData>(node_->payload);
}
inline ObjectData& Value::as_object() {
  return std::get<ObjectData>(node_->payload);
}
inline const VectorData& Value::as_vector() const {
  return std::get<VectorData>(node_->payload);
}
inline VectorData& Value::as_vector() { return std::get<VectorData>(node_->payload); }
inline const DictionaryData& Value::as_dictionary() const {
  return std::get<DictionaryData>(node_->payload);
}
inline DictionaryData& Value::as_dictionary() {
  return std::get<DictionaryData>(node_->payload);
}

struct Message {
  std::uint32_t index = 0;
  Value root;
  std::uint64_t start_offset = 0;
  std::uint64_t end_offset = 0;
};

struct DecodeResult {
  std::vector<Message> messages;
  std::optional<Diagnostic> error;           // first failure in strict mode
  std::vector<Diagnostic> diagnostics;       // every reported diagnostic
  std::vector<RecoveryRecord> recoveries;     // resync actions in recover mode
  std::uint64_t bytes_consumed = 0;

  [[nodiscard]] bool ok() const noexcept {
    return !error.has_value() && diagnostics.empty();
  }

  [[nodiscard]] std::size_t message_count() const noexcept {
    return messages.size();
  }
};

}  // namespace amf3
