// SPDX-License-Identifier: MIT
//
// Minimal ordered JSON DOM used by the GNAP wire codec. It is intentionally
// small (no third-party dependencies) and supports the subset of JSON used by
// RFC 9635 messages: objects, arrays, strings, booleans and integers/floats.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gnap::json {

enum class Type { Null, Bool, Number, String, Array, Object };

class Value {
public:
  using ObjectMembers = std::vector<std::pair<std::string, Value>>;

  Type type = Type::Null;

  static Value null();
  static Value boolean(bool v);
  static Value integer(std::int64_t v);
  static Value number(double v);
  static Value string(std::string v);
  static Value array();
  static Value object();

  bool isNull() const { return type == Type::Null; }
  bool isBool() const { return type == Type::Bool; }
  bool isNumber() const { return type == Type::Number; }
  /// True for JSON integers (as opposed to floating-point numbers).
  bool isIntegerNumber() const { return integer_; }
  bool isString() const { return type == Type::String; }
  bool isArray() const { return type == Type::Array; }
  bool isObject() const { return type == Type::Object; }

  bool boolValue(bool fallback = false) const;
  std::int64_t intValue(std::int64_t fallback = 0) const;
  double numberValue(double fallback = 0.0) const;
  const std::string& stringValue() const;
  std::string asString(const std::string& fallback = "") const;

  const std::vector<Value>& arrayItems() const { return items_; }
  std::vector<Value>& arrayItems() { return items_; }
  const ObjectMembers& objectMembers() const { return members_; }

  void push(Value v);
  void set(const std::string& key, Value v);
  bool has(const std::string& key) const;
  const Value* find(const std::string& key) const;
  Value* find(const std::string& key);
  const Value* at(std::size_t index) const;

  /// Serialize as compact JSON.
  std::string dump() const;
  /// Serialize pretty-printed with @p indent spaces per level.
  std::string dumpPretty(int indent = 2) const;

  /// Parse a JSON document. On failure returns false and fills @p error.
  static bool parse(const std::string& text, Value& out, std::string& error);

private:
  bool bool_ = false;
  bool integer_ = false;
  std::int64_t int_ = 0;
  double double_ = 0.0;
  std::string string_;
  std::vector<Value> items_;
  ObjectMembers members_;
};

/// Parse helper that returns a Value (null on failure, error in @p error).
Value parseOrNull(const std::string& text, std::string* error = nullptr);

/// Percent-decoding for query strings (application/x-www-form-urlencoded style
/// plus `+` as space). Used by the interaction callback parser.
std::string percentDecode(const std::string& s);
std::string percentEncode(const std::string& s);

/// Parse a query string into ordered key/value pairs.
std::vector<std::pair<std::string, std::string>> parseQuery(
    const std::string& query);

}  // namespace gnap::json
