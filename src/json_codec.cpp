#include "eap_noob/json.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace eap_noob::json {

JsonValue JsonValue::makeBoolean(bool value, std::string raw) {
    JsonValue result;
    result.type_ = Type::Boolean;
    result.boolean_ = value;
    result.raw_ = std::move(raw);
    return result;
}

JsonValue JsonValue::makeNumber(std::int64_t value, std::string raw) {
    JsonValue result;
    result.type_ = Type::Number;
    result.integer_ = value;
    result.raw_ = std::move(raw);
    return result;
}

JsonValue JsonValue::makeString(std::string value, std::string raw) {
    JsonValue result;
    result.type_ = Type::String;
    result.decoded_ = std::move(value);
    result.raw_ = std::move(raw);
    return result;
}

JsonValue JsonValue::makeNull(std::string raw) {
    JsonValue result;
    result.type_ = Type::Null;
    result.raw_ = std::move(raw);
    return result;
}

JsonValue JsonValue::makeArray(std::string raw, std::vector<JsonValue> values) {
    JsonValue result;
    result.type_ = Type::Array;
    result.raw_ = std::move(raw);
    result.array_ = std::move(values);
    return result;
}

JsonValue JsonValue::makeObject(
    std::string raw,
    std::vector<std::pair<std::string, JsonValue>> members) {
    JsonValue result;
    result.type_ = Type::Object;
    result.raw_ = std::move(raw);
    result.object_ = std::move(members);
    return result;
}

bool JsonValue::isInteger() const noexcept {
    if (type_ != Type::Number) return false;
    return raw_.find_first_of(".eE") == std::string::npos;
}

const JsonValue* JsonValue::find(std::string_view key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& member : object_) {
        if (member.first == key) return &member.second;
    }
    return nullptr;
}

std::size_t JsonValue::count(std::string_view key) const {
    if (type_ != Type::Object) return 0;
    std::size_t result = 0;
    for (const auto& member : object_) {
        if (member.first == key) ++result;
    }
    return result;
}

std::string quoteJsonString(std::string_view value) {
    std::string result;
    result.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[7];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    result += buffer;
                } else {
                    result.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    result.push_back('"');
    return result;
}

std::string compactJson(const JsonValue& value) {
    switch (value.type()) {
        case JsonValue::Type::Null: return "null";
        case JsonValue::Type::Boolean: return value.boolean() ? "true" : "false";
        case JsonValue::Type::Number: return value.raw();
        case JsonValue::Type::String: return quoteJsonString(value.string());
        case JsonValue::Type::Array: {
            std::string result = "[";
            for (std::size_t i = 0; i < value.array().size(); ++i) {
                if (i) result.push_back(',');
                result += compactJson(value.array()[i]);
            }
            result.push_back(']');
            return result;
        }
        case JsonValue::Type::Object: {
            std::string result = "{";
            for (std::size_t i = 0; i < value.object().size(); ++i) {
                if (i) result.push_back(',');
                result += quoteJsonString(value.object()[i].first);
                result.push_back(':');
                result += compactJson(value.object()[i].second);
            }
            result.push_back('}');
            return result;
        }
    }
    return "null";
}

namespace {

struct ParseFailure : std::runtime_error {
    ErrorCode code;
    explicit ParseFailure(ErrorCode error, const std::string& message)
        : std::runtime_error(message), code(error) {}
};

class Parser {
public:
    Parser(std::string_view text, std::size_t max_depth)
        : text_(text), max_depth_(max_depth) {}

    JsonValue parse() {
        skipWhitespace();
        JsonValue root = parseValue();
        skipWhitespace();
        if (position_ != text_.size()) {
            fail(ErrorCode::InvalidJson, "trailing data after JSON value");
        }
        return root;
    }

private:
    std::string_view text_;
    std::size_t position_ = 0;
    std::size_t depth_ = 0;
    std::size_t max_depth_;

    [[noreturn]] void fail(ErrorCode code, const std::string& message) {
        throw ParseFailure(code, message + " at byte " +
                                std::to_string(position_));
    }

    char peek() const {
        return position_ < text_.size() ? text_[position_] : '\0';
    }

    char consume() {
        if (position_ >= text_.size()) {
            fail(ErrorCode::InvalidJson, "unexpected end of JSON input");
        }
        return text_[position_++];
    }

    void expect(char expected) {
        if (consume() != expected) {
            fail(ErrorCode::InvalidJson,
                 std::string("expected '") + expected + "'");
        }
    }

    void skipWhitespace() {
        while (position_ < text_.size()) {
            char ch = text_[position_];
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                ++position_;
            } else {
                break;
            }
        }
    }

    static bool isHex(char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
               (ch >= 'A' && ch <= 'F');
    }

    std::uint32_t parseHex4() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            char ch = consume();
            if (!isHex(ch)) fail(ErrorCode::InvalidJson, "invalid Unicode escape");
            value <<= 4;
            if (ch >= '0' && ch <= '9') value += static_cast<std::uint32_t>(ch - '0');
            if (ch >= 'a' && ch <= 'f') value += static_cast<std::uint32_t>(ch - 'a' + 10);
            if (ch >= 'A' && ch <= 'F') value += static_cast<std::uint32_t>(ch - 'A' + 10);
        }
        return value;
    }

    static void appendUtf8(std::string& output, std::uint32_t codepoint) {
        if (codepoint <= 0x7F) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FF) {
            output.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else if (codepoint <= 0xFFFF) {
            output.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else {
            output.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
    }

    JsonValue parseString() {
        const std::size_t start = position_;
        expect('"');
        std::string decoded;
        while (position_ < text_.size()) {
            unsigned char ch = static_cast<unsigned char>(consume());
            if (ch == '"') {
                return JsonValue::makeString(
                    std::move(decoded),
                    std::string(text_.substr(start, position_ - start)));
            }
            if (ch < 0x20) {
                fail(ErrorCode::InvalidJson, "unescaped control character in string");
            }
            if (ch != '\\') {
                decoded.push_back(static_cast<char>(ch));
                continue;
            }

            char escape = consume();
            switch (escape) {
                case '"': decoded.push_back('"'); break;
                case '\\': decoded.push_back('\\'); break;
                case '/': decoded.push_back('/'); break;
                case 'b': decoded.push_back('\b'); break;
                case 'f': decoded.push_back('\f'); break;
                case 'n': decoded.push_back('\n'); break;
                case 'r': decoded.push_back('\r'); break;
                case 't': decoded.push_back('\t'); break;
                case 'u': {
                    std::uint32_t codepoint = parseHex4();
                    if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
                        if (position_ + 1 >= text_.size() || text_[position_] != '\\' ||
                            text_[position_ + 1] != 'u') {
                            fail(ErrorCode::InvalidJson, "missing low surrogate");
                        }
                        position_ += 2;
                        std::uint32_t low = parseHex4();
                        if (low < 0xDC00 || low > 0xDFFF) {
                            fail(ErrorCode::InvalidJson, "invalid low surrogate");
                        }
                        codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                                    (low - 0xDC00);
                    } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
                        fail(ErrorCode::InvalidJson, "unexpected low surrogate");
                    }
                    appendUtf8(decoded, codepoint);
                    break;
                }
                default:
                    fail(ErrorCode::InvalidJson, "invalid JSON string escape");
            }
        }
        fail(ErrorCode::InvalidJson, "unterminated JSON string");
    }

    JsonValue parseNumber() {
        const std::size_t start = position_;
        if (peek() == '-') consume();
        if (peek() == '0') {
            consume();
        } else if (peek() >= '1' && peek() <= '9') {
            while (peek() >= '0' && peek() <= '9') consume();
        } else {
            fail(ErrorCode::InvalidJson, "invalid JSON number");
        }

        if (peek() == '.') {
            consume();
            if (!(peek() >= '0' && peek() <= '9')) {
                fail(ErrorCode::InvalidJson, "invalid JSON fractional number");
            }
            while (peek() >= '0' && peek() <= '9') consume();
        }
        if (peek() == 'e' || peek() == 'E') {
            consume();
            if (peek() == '+' || peek() == '-') consume();
            if (!(peek() >= '0' && peek() <= '9')) {
                fail(ErrorCode::InvalidJson, "invalid JSON exponent");
            }
            while (peek() >= '0' && peek() <= '9') consume();
        }

        std::string raw(text_.substr(start, position_ - start));
        std::int64_t integer = 0;
        if (raw.find_first_of(".eE") == std::string::npos) {
            bool negative = raw[0] == '-';
            std::uint64_t magnitude = 0;
            for (std::size_t i = negative ? 1 : 0; i < raw.size(); ++i) {
                magnitude = magnitude * 10 +
                            static_cast<std::uint64_t>(raw[i] - '0');
                if (magnitude > static_cast<std::uint64_t>(
                        negative ? INT64_MAX + 1ULL : INT64_MAX)) {
                    fail(ErrorCode::InvalidField, "integer is out of range");
                }
            }
            if (negative) {
                integer = static_cast<std::int64_t>(-static_cast<std::int64_t>(magnitude));
                if (magnitude == INT64_MAX + 1ULL) integer = INT64_MIN;
            } else {
                integer = static_cast<std::int64_t>(magnitude);
            }
        }
        return JsonValue::makeNumber(integer, std::move(raw));
    }

    JsonValue parseLiteral(const char* literal, bool boolean_value) {
        const std::size_t start = position_;
        for (const char* p = literal; *p; ++p) {
            if (consume() != *p) fail(ErrorCode::InvalidJson, "invalid JSON literal");
        }
        return JsonValue::makeBoolean(boolean_value,
                                     std::string(text_.substr(start, position_ - start)));
    }

    JsonValue parseNull() {
        const std::size_t start = position_;
        for (const char* p = "null"; *p; ++p) {
            if (consume() != *p) fail(ErrorCode::InvalidJson, "invalid JSON literal");
        }
        return JsonValue::makeNull(std::string(text_.substr(start, position_ - start)));
    }

    JsonValue parseArray() {
        const std::size_t start = position_;
        ++depth_;
        if (depth_ > max_depth_) fail(ErrorCode::LimitExceeded, "JSON nesting too deep");
        expect('[');
        std::vector<JsonValue> values;
        skipWhitespace();
        if (peek() == ']') {
            consume();
            --depth_;
            return JsonValue::makeArray(
                std::string(text_.substr(start, position_ - start)), std::move(values));
        }
        while (true) {
            skipWhitespace();
            values.push_back(parseValue());
            skipWhitespace();
            char separator = consume();
            if (separator == ',') {
                continue;
            }
            if (separator == ']') {
                --depth_;
                return JsonValue::makeArray(
                    std::string(text_.substr(start, position_ - start)), std::move(values));
            }
            fail(ErrorCode::InvalidJson, "expected ',' or ']' in JSON array");
        }
    }

    JsonValue parseObject() {
        const std::size_t start = position_;
        ++depth_;
        if (depth_ > max_depth_) fail(ErrorCode::LimitExceeded, "JSON nesting too deep");
        expect('{');
        std::vector<std::pair<std::string, JsonValue>> members;
        skipWhitespace();
        if (peek() == '}') {
            consume();
            --depth_;
            return JsonValue::makeObject(
                std::string(text_.substr(start, position_ - start)), std::move(members));
        }
        while (true) {
            skipWhitespace();
            if (peek() != '"') fail(ErrorCode::InvalidJson, "expected object key string");
            JsonValue key = parseString();
            skipWhitespace();
            expect(':');
            JsonValue value = parseValue();
            if (key.isString() &&
                std::any_of(members.begin(), members.end(),
                            [&](const auto& member) { return member.first == key.string(); })) {
                fail(ErrorCode::DuplicateField,
                     "duplicate JSON object field: " + key.string());
            }
            members.emplace_back(key.string(), std::move(value));
            skipWhitespace();
            char separator = consume();
            if (separator == ',') continue;
            if (separator == '}') {
                --depth_;
                return JsonValue::makeObject(
                    std::string(text_.substr(start, position_ - start)), std::move(members));
            }
            fail(ErrorCode::InvalidJson, "expected ',' or '}' in JSON object");
        }
    }

    JsonValue parseValue() {
        skipWhitespace();
        char ch = peek();
        switch (ch) {
            case '{': return parseObject();
            case '[': return parseArray();
            case '"': return parseString();
            case 't': return parseLiteral("true", true);
            case 'f': return parseLiteral("false", false);
            case 'n': return parseNull();
            case '-':
            case '0':
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7':
            case '8':
            case '9': return parseNumber();
            case '\0': fail(ErrorCode::InvalidJson, "unexpected end of JSON input");
            default: fail(ErrorCode::InvalidJson, "unexpected JSON token");
        }
    }
};

}  // namespace

Result<JsonDocument> JsonDocument::parse(std::string_view text,
                                         std::size_t max_depth) {
    Result<JsonDocument> result;
    try {
        Parser parser(text, max_depth);
        JsonValue root = parser.parse();
        result.value = JsonDocument(std::move(root));
        result.status = Status::success();
    } catch (const ParseFailure& failure) {
        result.status = Status::failure(failure.code, failure.what());
    } catch (const std::exception& exception) {
        result.status = Status::failure(ErrorCode::InvalidJson, exception.what());
    }
    return result;
}

}  // namespace eap_noob::json
