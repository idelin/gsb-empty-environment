#pragma once

#include "acme/result.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace acme {

// Minimal ordered JSON value. Objects preserve insertion order for ordinary
// serialization; canonicalDump() sorts member names recursively, which is the
// form used by RFC 7638 JWK thumbprints.
class Json {
public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  using Array = std::vector<Json>;
  using Object = std::vector<std::pair<std::string, Json>>;

  Json();  // null
  Json(bool value);
  Json(int value);
  Json(int64_t value);
  Json(uint64_t value);
  Json(double value);
  Json(const char* value);
  Json(std::string value);
  Json(Array values);
  Json(Object members);

  static Json object();
  static Json array();

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isBool() const { return type_ == Type::Bool; }
  bool isNumber() const { return type_ == Type::Number; }
  bool isString() const { return type_ == Type::String; }
  bool isArray() const { return type_ == Type::Array; }
  bool isObject() const { return type_ == Type::Object; }

  bool asBool(bool fallback = false) const;
  int64_t asInt(int64_t fallback = 0) const;
  double asDouble(double fallback = 0.0) const;
  const std::string& asString() const;  // throws std::bad_variant_access-like? no: returns empty static on mismatch
  std::string asStringOr(const std::string& fallback) const;

  const Array& asArray() const;
  Array& asArray();
  const Object& asObject() const;
  Object& asObject();

  bool contains(const std::string& key) const;
  const Json* find(const std::string& key) const;
  Json* find(const std::string& key);

  // Object mutation helpers (no-op-ish on non-objects where sensible).
  Json& set(const std::string& key, Json value);
  Json& operator[](const std::string& key);  // creates an object member
  void push(Json value);

  // Compact RFC 8259 serialization with minimal escaping.
  std::string dump() const;

  // Canonicalization: object members sorted by key byte order, no whitespace.
  std::string canonicalDump() const;

  // Strict parser: rejects trailing garbage and reports a Failure on error.
  static Result<Json> parse(const std::string& text);

private:
  void writeTo(std::string& out, bool canonical) const;

  Type type_ = Type::Null;
  bool bool_ = false;
  bool integer_ = true;
  int64_t int_ = 0;
  double number_ = 0.0;
  std::string string_;
  Array array_;
  Object object_;
};

}  // namespace acme
