#include "luks2_guard/json.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>

namespace luks2guard::json {

JsonError::JsonError(std::string message, std::size_t position)
    : std::runtime_error(message + " (at byte " + std::to_string(position) + ")"),
      position_(position) {}

const Value* Value::find(const std::string& key) const noexcept {
    if (type != Type::Object) {
        return nullptr;
    }
    for (const auto& member : object) {
        if (member.first == key) {
            return &member.second;
        }
    }
    return nullptr;
}

const Value& Value::at(const std::string& key) const {
    const Value* found = find(key);
    if (found == nullptr) {
        throw JsonError("missing object key '" + key + "'", 0);
    }
    return *found;
}

const Value* member(const Value& object, const std::string& key) noexcept {
    return object.find(key);
}

const std::string& readString(const Value& value, const std::string& context) {
    if (value.type != Type::String) {
        throw JsonError(context + ": expected a JSON string", 0);
    }
    return value.string;
}

std::uint64_t readU64(const Value& value, const std::string& context) {
    if (value.type == Type::Number) {
        if (!value.is_integer) {
            throw JsonError(context + ": expected an integer", 0);
        }
        if (value.negative) {
            throw JsonError(context + ": expected a non-negative integer", 0);
        }
        return value.u64;
    }
    if (value.type == Type::String) {
        const std::string& text = value.string;
        if (text.empty()) {
            throw JsonError(context + ": empty integer string", 0);
        }
        std::uint64_t result = 0;
        for (char ch : text) {
            if (ch < '0' || ch > '9') {
                throw JsonError(context + ": string is not a decimal integer", 0);
            }
            const unsigned int digit = static_cast<unsigned int>(ch - '0');
            if (result > (UINT64_MAX - static_cast<std::uint64_t>(digit)) / 10U) {
                throw JsonError(context + ": integer overflow", 0);
            }
            result = result * 10U + static_cast<std::uint64_t>(digit);
        }
        return result;
    }
    throw JsonError(context + ": expected a JSON integer or decimal string", 0);
}

namespace {

class Parser {
public:
    Parser(const char* data, std::size_t length, std::size_t max_depth)
        : current_(data), begin_(data), end_(data + length), max_depth_(max_depth) {}

    Value parseRoot() {
        skipWhitespace();
        Value root = parseValue(0);
        skipWhitespace();
        if (current_ != end_) {
            throw error("trailing characters after JSON value");
        }
        return root;
    }

private:
    [[noreturn]] void fail(const std::string& message) {
        throw JsonError(message, position());
    }

    JsonError error(const std::string& message) const {
        return JsonError(message, position());
    }

    std::size_t position() const {
        return static_cast<std::size_t>(current_ - begin_);
    }

    bool atEnd() const noexcept { return current_ >= end_; }

    char peek() const {
        if (atEnd()) {
            throw error("unexpected end of JSON input");
        }
        return *current_;
    }

    char consume() {
        if (atEnd()) {
            throw error("unexpected end of JSON input");
        }
        return *current_++;
    }

    void consumeExact(char expected) {
        const char actual = consume();
        if (actual != expected) {
            throw error(std::string("expected '") + expected + "' but found '" + actual + "'");
        }
    }

    void consumeLiteral(const char* literal) {
        while (*literal != '\0') {
            const char actual = consume();
            if (actual != *literal) {
                throw error(std::string("expected literal '") + literal + "'");
            }
            ++literal;
        }
    }

    void skipWhitespace() {
        while (!atEnd()) {
            const char ch = *current_;
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                ++current_;
            } else {
                break;
            }
        }
    }

    Value parseValue(std::size_t depth) {
        skipWhitespace();
        if (atEnd()) {
            fail("unexpected end of JSON input");
        }
        const char ch = *current_;
        if (ch == '{') {
            return parseObject(depth);
        }
        if (ch == '[') {
            return parseArray(depth);
        }
        if (ch == '"') {
            Value value;
            value.type = Type::String;
            value.string = parseString();
            return value;
        }
        if (ch == 't') {
            consumeLiteral("true");
            Value value;
            value.type = Type::Boolean;
            value.boolean = true;
            return value;
        }
        if (ch == 'f') {
            consumeLiteral("false");
            Value value;
            value.type = Type::Boolean;
            value.boolean = false;
            return value;
        }
        if (ch == 'n') {
            consumeLiteral("null");
            return Value{};
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            return parseNumber();
        }
        fail(std::string("unexpected character '") + ch + "'");
    }

    Value parseObject(std::size_t depth) {
        if (depth > max_depth_) {
            fail("JSON nesting depth exceeds the configured limit");
        }
        consumeExact('{');
        Value object;
        object.type = Type::Object;
        skipWhitespace();
        if (!atEnd() && peek() == '}') {
            consume();
            return object;
        }
        while (true) {
            skipWhitespace();
            if (atEnd() || peek() != '"') {
                fail("expected a string object key");
            }
            std::string key = parseString();
            skipWhitespace();
            consumeExact(':');
            Value child = parseValue(depth + 1U);
            for (const auto& member : object.object) {
                if (member.first == key) {
                    throw JsonError("duplicate JSON object key '" + key + "'", position());
                }
            }
            object.object.emplace_back(std::move(key), std::move(child));
            skipWhitespace();
            const char separator = consume();
            if (separator == '}') {
                break;
            }
            if (separator != ',') {
                throw error("expected ',' or '}' between object members");
            }
        }
        return object;
    }

    Value parseArray(std::size_t depth) {
        if (depth > max_depth_) {
            fail("JSON nesting depth exceeds the configured limit");
        }
        consumeExact('[');
        Value array;
        array.type = Type::Array;
        skipWhitespace();
        if (!atEnd() && peek() == ']') {
            consume();
            return array;
        }
        while (true) {
            array.array.push_back(parseValue(depth + 1U));
            skipWhitespace();
            const char separator = consume();
            if (separator == ']') {
                break;
            }
            if (separator != ',') {
                throw error("expected ',' or ']' between array elements");
            }
        }
        return array;
    }

    std::string parseString() {
        consumeExact('"');
        std::string result;
        while (true) {
            if (atEnd()) {
                fail("unterminated JSON string");
            }
            const unsigned char raw = static_cast<unsigned char>(*current_);
            ++current_;
            if (raw == '"') {
                break;
            }
            if (raw < 0x20U) {
                fail("control character inside JSON string");
            }
            if (raw != '\\') {
                result.push_back(static_cast<char>(raw));
                continue;
            }
            if (atEnd()) {
                fail("unterminated JSON escape");
            }
            const char escape = consume();
            switch (escape) {
                case '"': result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case '/': result.push_back('/'); break;
                case 'b': result.push_back('\b'); break;
                case 'f': result.push_back('\f'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                case 'u': {
                    std::uint32_t codepoint = parseHex4();
                    if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
                        if (atEnd() || *current_ != '\\') {
                            fail("high surrogate without low surrogate");
                        }
                        consume();
                        if (atEnd() || *current_ != 'u') {
                            fail("invalid surrogate escape");
                        }
                        consume();
                        const std::uint32_t low = parseHex4();
                        if (low < 0xDC00U || low > 0xDFFFU) {
                            fail("invalid low surrogate");
                        }
                        codepoint = 0x10000U + ((codepoint - 0xD800U) << 10) + (low - 0xDC00U);
                    } else if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
                        fail("unexpected low surrogate");
                    }
                    appendUtf8(result, codepoint);
                    break;
                }
                default:
                    throw error(std::string("invalid JSON escape '\\") + escape + "'");
            }
        }
        return result;
    }

    std::uint32_t parseHex4() {
        std::uint32_t value = 0;
        for (unsigned int i = 0; i < 4U; ++i) {
            const char ch = consume();
            unsigned int digit;
            if (ch >= '0' && ch <= '9') {
                digit = static_cast<unsigned int>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                digit = static_cast<unsigned int>(ch - 'a') + 10U;
            } else if (ch >= 'A' && ch <= 'F') {
                digit = static_cast<unsigned int>(ch - 'A') + 10U;
            } else {
                fail("invalid hexadecimal digit in \\u escape");
            }
            value = (value << 4) | digit;
        }
        return value;
    }

    static void appendUtf8(std::string& output, std::uint32_t codepoint) {
        if (codepoint < 0x80U) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint < 0x800U) {
            output.push_back(static_cast<char>(0xC0U | (codepoint >> 6)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        } else if (codepoint < 0x10000U) {
            output.push_back(static_cast<char>(0xE0U | (codepoint >> 12)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        } else {
            output.push_back(static_cast<char>(0xF0U | (codepoint >> 18)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        }
    }

    Value parseNumber() {
        const std::size_t start = position();
        bool integer_token = true;

        if (!atEnd() && peek() == '-') {
            consume();
        }
        if (atEnd()) {
            fail("invalid JSON number");
        }
        if (peek() == '0') {
            consume();
            if (!atEnd() && *current_ >= '0' && *current_ <= '9') {
                fail("invalid JSON number: leading zero is not allowed");
            }
        } else if (peek() >= '1' && peek() <= '9') {
            while (!atEnd() && *current_ >= '0' && *current_ <= '9') {
                consume();
            }
        } else {
            fail("invalid JSON number digit");
        }

        if (!atEnd() && peek() == '.') {
            integer_token = false;
            consume();
            if (atEnd() || peek() < '0' || peek() > '9') {
                fail("JSON number fraction requires digits");
            }
            while (!atEnd() && *current_ >= '0' && *current_ <= '9') {
                consume();
            }
        }

        if (!atEnd() && (peek() == 'e' || peek() == 'E')) {
            integer_token = false;
            consume();
            if (!atEnd() && (peek() == '+' || peek() == '-')) {
                consume();
            }
            if (atEnd() || peek() < '0' || peek() > '9') {
                fail("JSON number exponent requires digits");
            }
            while (!atEnd() && *current_ >= '0' && *current_ <= '9') {
                consume();
            }
        }

        const std::string token(begin_ + start, current_);
        Value value;
        value.type = Type::Number;
        value.number = std::strtod(token.c_str(), nullptr);

        if (integer_token) {
            const bool negative = !token.empty() && token[0] == '-';
            std::uint64_t magnitude = 0;
            bool overflow = false;
            const std::size_t first_digit = negative ? 1U : 0U;
            for (std::size_t i = first_digit; i < token.size(); ++i) {
                const unsigned int digit =
                    static_cast<unsigned int>(token[i] - '0');
                if (magnitude > (UINT64_MAX - static_cast<std::uint64_t>(digit)) / 10U) {
                    overflow = true;
                }
                magnitude = magnitude * 10U + static_cast<std::uint64_t>(digit);
            }
            if (!overflow) {
                value.is_integer = true;
                value.negative = negative;
                value.u64 = magnitude;
            }
        }
        return value;
    }

    const char* current_;
    const char* const begin_;
    const char* const end_;
    std::size_t max_depth_;
};

} // namespace

Value parse(const char* data, std::size_t length, std::size_t max_depth) {
    if (data == nullptr) {
        throw JsonError("null JSON input", 0);
    }
    Parser parser(data, length, max_depth);
    return parser.parseRoot();
}

Value parse(const std::string& text, std::size_t max_depth) {
    return parse(text.data(), text.size(), max_depth);
}

} // namespace luks2guard::json
