#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace arinc653::json {

// Minimal, dependency-free JSON value model used by the configuration loader
// and by the machine-readable report renderer.
class Value {
public:
    enum class Type {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    using Array = std::vector<Value>;
    using Object = std::vector<std::pair<std::string, Value>>;

    Value() : type_(Type::Null) {}

    static Value makeNull();
    static Value makeBool(bool value);
    static Value makeNumber(double value, std::string raw = {});
    static Value makeString(std::string value);
    static Value makeArray();
    static Value makeObject();

    Type type() const noexcept { return type_; }
    bool isNull() const noexcept { return type_ == Type::Null; }
    bool isBool() const noexcept { return type_ == Type::Bool; }
    bool isNumber() const noexcept { return type_ == Type::Number; }
    bool isString() const noexcept { return type_ == Type::String; }
    bool isArray() const noexcept { return type_ == Type::Array; }
    bool isObject() const noexcept { return type_ == Type::Object; }

    Value& pushBack(Value value);
    Value& set(const std::string& key, Value value);

    const Value* find(const std::string& key) const;
    Value* find(const std::string& key);

    bool asBool(bool fallback = false) const;
    double asNumber(double fallback = 0.0) const;
    long long asInt(long long fallback = 0) const;
    std::uint64_t asUInt(std::uint64_t fallback = 0) const;
    const std::string& asString() const;

    const Array& asArray() const;
    Array& asArrayMutable();
    const Object& asObject() const;

    // Compact (indent == 0) or pretty-printed (indent > 0) serialization.
    std::string dump(int indent = 0) const;

private:
    Type type_;
    bool bool_value_ = false;
    double number_value_ = 0.0;
    std::string number_raw_;
    std::string string_value_;
    Array array_value_;
    Object object_value_;
};

class ParseError : public std::runtime_error {
public:
    ParseError(std::string message, std::size_t offset, int line, int column);

    std::size_t offset() const noexcept { return offset_; }
    int line() const noexcept { return line_; }
    int column() const noexcept { return column_; }

private:
    std::size_t offset_;
    int line_;
    int column_;
};

// Parses a complete JSON document. Throws ParseError on malformed input.
Value parse(const std::string& text);

} // namespace arinc653::json
