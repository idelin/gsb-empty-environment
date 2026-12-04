#pragma once

#include "eap_noob/eap_noob.hpp"

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eap_noob::json {

class JsonValue {
public:
    enum class Type { Null, Boolean, Number, String, Array, Object };

    JsonValue() : type_(Type::Null) {}

    static JsonValue makeBoolean(bool value, std::string raw);
    static JsonValue makeNumber(std::int64_t value, std::string raw);
    static JsonValue makeString(std::string value, std::string raw);
    static JsonValue makeNull(std::string raw);
    static JsonValue makeArray(std::string raw, std::vector<JsonValue> values);
    static JsonValue makeObject(
        std::string raw, std::vector<std::pair<std::string, JsonValue>> members);

    Type type() const noexcept { return type_; }
    bool isNull() const noexcept { return type_ == Type::Null; }
    bool isBoolean() const noexcept { return type_ == Type::Boolean; }
    bool isNumber() const noexcept { return type_ == Type::Number; }
    bool isString() const noexcept { return type_ == Type::String; }
    bool isArray() const noexcept { return type_ == Type::Array; }
    bool isObject() const noexcept { return type_ == Type::Object; }

    bool boolean() const noexcept { return boolean_; }
    std::int64_t integer() const noexcept { return integer_; }
    bool isInteger() const noexcept;
    const std::string& string() const noexcept { return decoded_; }
    const std::string& raw() const noexcept { return raw_; }
    const std::vector<JsonValue>& array() const noexcept { return array_; }
    const std::vector<std::pair<std::string, JsonValue>>& object() const noexcept {
        return object_;
    }

    const JsonValue* find(std::string_view key) const;
    bool contains(std::string_view key) const { return find(key) != nullptr; }
    std::size_t count(std::string_view key) const;

private:
    Type type_;
    bool boolean_ = false;
    std::int64_t integer_ = 0;
    std::string decoded_;
    std::string raw_;
    std::vector<JsonValue> array_;
    std::vector<std::pair<std::string, JsonValue>> object_;
};

class JsonDocument {
public:
    JsonDocument() = default;
    static Result<JsonDocument> parse(std::string_view text,
                                      std::size_t max_depth = 64);

    const JsonValue& root() const noexcept { return root_; }

private:
    explicit JsonDocument(JsonValue root) : root_(std::move(root)) {}
    JsonValue root_;
};

std::string quoteJsonString(std::string_view value);
std::string compactJson(const JsonValue& value);

}  // namespace eap_noob::json
