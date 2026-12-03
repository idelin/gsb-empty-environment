#include "arinc653/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace arinc653::json {

namespace {

std::string escapeString(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 2);
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                out += buffer;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

void dumpValue(const Value& value, int indent, int depth, std::string& out) {
    const std::string pad(static_cast<std::size_t>(depth * indent), ' ');
    const std::string childPad(static_cast<std::size_t>((depth + 1) * indent), ' ');

    switch (value.type()) {
    case Value::Type::Null:
        out += "null";
        break;
    case Value::Type::Bool:
        out += value.asBool() ? "true" : "false";
        break;
    case Value::Type::Number: {
        double number = value.asNumber();
        if (std::isfinite(number) && number == static_cast<long long>(number) &&
            std::fabs(number) < 9.0e15) {
            out += std::to_string(static_cast<long long>(number));
        } else {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.17g", number);
            out += buffer;
        }
        break;
    }
    case Value::Type::String:
        out.push_back('"');
        out += escapeString(value.asString());
        out.push_back('"');
        break;
    case Value::Type::Array: {
        const auto& array = value.asArray();
        if (array.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        if (indent > 0) out.push_back('\n');
        for (std::size_t i = 0; i < array.size(); ++i) {
            if (indent > 0) out += childPad;
            dumpValue(array[i], indent, depth + 1, out);
            if (i + 1 != array.size()) out.push_back(',');
            if (indent > 0) out.push_back('\n');
        }
        if (indent > 0) out += pad;
        out.push_back(']');
        break;
    }
    case Value::Type::Object: {
        const auto& object = value.asObject();
        if (object.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        if (indent > 0) out.push_back('\n');
        for (std::size_t i = 0; i < object.size(); ++i) {
            if (indent > 0) out += childPad;
            out.push_back('"');
            out += escapeString(object[i].first);
            out += "\":";
            if (indent > 0) out.push_back(' ');
            dumpValue(object[i].second, indent, depth + 1, out);
            if (i + 1 != object.size()) out.push_back(',');
            if (indent > 0) out.push_back('\n');
        }
        if (indent > 0) out += pad;
        out.push_back('}');
        break;
    }
    }
}

class Parser {
public:
    explicit Parser(std::string text) : text_(std::move(text)) {}

    Value parseDocument() {
        skipWhitespace();
        Value root = parseValue();
        skipWhitespace();
        if (pos_ != text_.size()) {
            fail("unexpected trailing content");
        }
        return root;
    }

private:
    std::string text_;
    std::size_t pos_ = 0;

    [[noreturn]] void fail(const std::string& message) {
        int line = 1;
        int column = 1;
        for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
            if (text_[i] == '\n') {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        throw ParseError(message, pos_, line, column);
    }

    char peek() const {
        if (pos_ >= text_.size()) return '\0';
        return text_[pos_];
    }

    char consume() {
        if (pos_ >= text_.size()) fail("unexpected end of input");
        return text_[pos_++];
    }

    void expect(char expected) {
        if (peek() != expected) {
            fail(std::string("expected '") + expected + "'");
        }
        ++pos_;
    }

    void skipWhitespace() {
        while (pos_ < text_.size()) {
            char ch = text_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    Value parseValue() {
        skipWhitespace();
        char ch = peek();
        switch (ch) {
        case '{': return parseObject();
        case '[': return parseArray();
        case '"': return Value::makeString(parseString());
        case 't': case 'f': return parseBool();
        case 'n': return parseNull();
        default:
            if (ch == '-' || (ch >= '0' && ch <= '9')) return parseNumber();
            fail("unexpected character");
        }
    }

    Value parseObject() {
        expect('{');
        Value object = Value::makeObject();
        skipWhitespace();
        if (peek() == '}') {
            ++pos_;
            return object;
        }
        while (true) {
            skipWhitespace();
            if (peek() != '"') fail("expected object key string");
            std::string key = parseString();
            skipWhitespace();
            expect(':');
            Value value = parseValue();
            object.set(key, std::move(value));
            skipWhitespace();
            char separator = consume();
            if (separator == ',') continue;
            if (separator == '}') break;
            fail("expected ',' or '}' in object");
        }
        return object;
    }

    Value parseArray() {
        expect('[');
        Value array = Value::makeArray();
        skipWhitespace();
        if (peek() == ']') {
            ++pos_;
            return array;
        }
        while (true) {
            array.pushBack(parseValue());
            skipWhitespace();
            char separator = consume();
            if (separator == ',') continue;
            if (separator == ']') break;
            fail("expected ',' or ']' in array");
        }
        return array;
    }

    std::string parseString() {
        expect('"');
        std::string result;
        while (true) {
            if (pos_ >= text_.size()) fail("unterminated string");
            char ch = text_[pos_++];
            if (ch == '"') break;
            if (ch == '\\') {
                char escaped = consume();
                switch (escaped) {
                case '"': result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case '/': result.push_back('/'); break;
                case 'b': result.push_back('\b'); break;
                case 'f': result.push_back('\f'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                case 'u': {
                    unsigned codeUnit = parseHex4();
                    if (codeUnit >= 0xD800 && codeUnit <= 0xDBFF) {
                        if (peek() != '\\') fail("expected low surrogate");
                        ++pos_;
                        if (consume() != 'u') fail("expected \\u low surrogate");
                        unsigned low = parseHex4();
                        if (low < 0xDC00 || low > 0xDFFF) fail("invalid low surrogate");
                        unsigned codepoint = 0x10000 + ((codeUnit - 0xD800) << 10) + (low - 0xDC00);
                        appendUtf8(result, codepoint);
                    } else {
                        appendUtf8(result, codeUnit);
                    }
                    break;
                }
                default: fail("invalid string escape");
                }
            } else if (static_cast<unsigned char>(ch) < 0x20) {
                fail("unescaped control character in string");
            } else {
                result.push_back(ch);
            }
        }
        return result;
    }

    unsigned parseHex4() {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            char ch = consume();
            value <<= 4;
            if (ch >= '0' && ch <= '9') value += static_cast<unsigned>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') value += static_cast<unsigned>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') value += static_cast<unsigned>(ch - 'A' + 10);
            else fail("invalid unicode escape");
        }
        return value;
    }

    static void appendUtf8(std::string& out, unsigned codepoint) {
        if (codepoint < 0x80) {
            out.push_back(static_cast<char>(codepoint));
        } else if (codepoint < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else if (codepoint < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
    }

    Value parseBool() {
        if (text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            return Value::makeBool(true);
        }
        if (text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            return Value::makeBool(false);
        }
        fail("invalid literal");
    }

    Value parseNull() {
        if (text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            return Value::makeNull();
        }
        fail("invalid literal");
    }

    Value parseNumber() {
        std::size_t start = pos_;
        if (peek() == '-') ++pos_;
        if (peek() == '0') {
            ++pos_;
            if (peek() >= '0' && peek() <= '9') fail("leading zero in number");
        } else if (peek() >= '1' && peek() <= '9') {
            while (peek() >= '0' && peek() <= '9') ++pos_;
        } else {
            fail("invalid number");
        }
        if (peek() == '.') {
            ++pos_;
            if (!(peek() >= '0' && peek() <= '9')) fail("expected digits after decimal point");
            while (peek() >= '0' && peek() <= '9') ++pos_;
        }
        if (peek() == 'e' || peek() == 'E') {
            ++pos_;
            if (peek() == '+' || peek() == '-') ++pos_;
            if (!(peek() >= '0' && peek() <= '9')) fail("expected exponent digits");
            while (peek() >= '0' && peek() <= '9') ++pos_;
        }
        std::string raw = text_.substr(start, pos_ - start);
        double number = std::strtod(raw.c_str(), nullptr);
        return Value::makeNumber(number, std::move(raw));
    }
};

} // namespace

ParseError::ParseError(std::string message, std::size_t offset, int line, int column)
    : std::runtime_error(message), offset_(offset), line_(line), column_(column) {}

Value Value::makeNull() { return Value(); }

Value Value::makeBool(bool value) {
    Value v;
    v.type_ = Type::Bool;
    v.bool_value_ = value;
    return v;
}

Value Value::makeNumber(double value, std::string raw) {
    Value v;
    v.type_ = Type::Number;
    v.number_value_ = value;
    v.number_raw_ = std::move(raw);
    return v;
}

Value Value::makeString(std::string value) {
    Value v;
    v.type_ = Type::String;
    v.string_value_ = std::move(value);
    return v;
}

Value Value::makeArray() {
    Value v;
    v.type_ = Type::Array;
    return v;
}

Value Value::makeObject() {
    Value v;
    v.type_ = Type::Object;
    return v;
}

Value& Value::pushBack(Value value) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_value_.clear();
    }
    array_value_.push_back(std::move(value));
    return *this;
}

Value& Value::set(const std::string& key, Value value) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_value_.clear();
    }
    for (auto& entry : object_value_) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return *this;
        }
    }
    object_value_.emplace_back(key, std::move(value));
    return *this;
}

const Value* Value::find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    const Value* result = nullptr;
    for (const auto& entry : object_value_) {
        if (entry.first == key) result = &entry.second; // last wins
    }
    return result;
}

Value* Value::find(const std::string& key) {
    return const_cast<Value*>(static_cast<const Value*>(this)->find(key));
}

bool Value::asBool(bool fallback) const {
    return type_ == Type::Bool ? bool_value_ : fallback;
}

double Value::asNumber(double fallback) const {
    return type_ == Type::Number ? number_value_ : fallback;
}

long long Value::asInt(long long fallback) const {
    if (type_ != Type::Number) return fallback;
    return static_cast<long long>(number_value_);
}

std::uint64_t Value::asUInt(std::uint64_t fallback) const {
    if (type_ != Type::Number) return fallback;
    if (number_value_ >= 0) return static_cast<std::uint64_t>(number_value_);
    return fallback;
}

const std::string& Value::asString() const {
    if (type_ != Type::String) {
        throw std::runtime_error("json::Value is not a string");
    }
    return string_value_;
}

const Value::Array& Value::asArray() const {
    if (type_ != Type::Array) throw std::runtime_error("json::Value is not an array");
    return array_value_;
}

Value::Array& Value::asArrayMutable() {
    if (type_ != Type::Array) throw std::runtime_error("json::Value is not an array");
    return array_value_;
}

const Value::Object& Value::asObject() const {
    if (type_ != Type::Object) throw std::runtime_error("json::Value is not an object");
    return object_value_;
}

std::string Value::dump(int indent) const {
    std::string out;
    dumpValue(*this, indent, 0, out);
    return out;
}

Value parse(const std::string& text) {
    Parser parser(text);
    return parser.parseDocument();
}

} // namespace arinc653::json
