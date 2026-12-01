#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace luks2guard::json {

// Maximum nesting depth (contained objects/arrays) accepted by the strict
// parser. LUKS2 metadata is at most a few levels deep; anything deeper is
// treated as a hostile input.
inline constexpr std::size_t kDefaultMaxDepth = 32;

class JsonError : public std::runtime_error {
public:
    JsonError(std::string message, std::size_t position);

    std::size_t position() const noexcept { return position_; }

private:
    std::size_t position_;
};

enum class Type {
    Null,
    Boolean,
    Number,
    String,
    Array,
    Object
};

// A small immutable-ish DOM value. Object members preserve source order and
// duplicate keys are rejected while parsing, so an Object never contains two
// members with the same key.
class Value {
public:
    Type type = Type::Null;

    bool boolean = false;

    // Decoded UTF-8 string content for Type::String.
    std::string string;

    // Numeric payload. Integer tokens that fit in uint64_t are exposed via
    // u64/negative; every number is additionally available as double.
    bool is_integer = false;
    bool negative = false;
    std::uint64_t u64 = 0;
    double number = 0.0;

    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object;

    bool is(Type expected) const noexcept { return type == expected; }

    // Returns nullptr when the key is absent.
    const Value* find(const std::string& key) const noexcept;

    // Throws JsonError when the key is absent or the value is not an object.
    const Value& at(const std::string& key) const;
};

// Strict RFC 8259-style parser. Rejects duplicate object keys, depth beyond
// max_depth, trailing garbage, invalid escapes/numbers and control characters
// inside strings. Throws JsonError on any malformed input.
Value parse(const char* data, std::size_t length,
            std::size_t max_depth = kDefaultMaxDepth);
Value parse(const std::string& text, std::size_t max_depth = kDefaultMaxDepth);

// Reads a non-negative 64-bit integer from a JSON number or from a JSON string
// containing a plain decimal integer (the latter appears in some LUKS2
// serializations). Throws JsonError with `context` in the message on mismatch.
std::uint64_t readU64(const Value& value, const std::string& context);

// Reads a string value; throws JsonError when the value is not a string.
const std::string& readString(const Value& value, const std::string& context);

// Returns the named object member or nullptr when absent/not an object.
const Value* member(const Value& object, const std::string& key) noexcept;

} // namespace luks2guard::json
