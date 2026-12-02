#include "u2f/client_data.hpp"

#include <cstdint>
#include <vector>

namespace u2f {

namespace {

enum class JsonType { Null, Boolean, Number, String, Array, Object };

struct JsonValue {
    JsonType type = JsonType::Null;
    bool boolean = false;
    std::string number;
    std::string string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    bool parse(JsonValue& root) {
        skip_whitespace();
        if (!parse_value(root)) {
            return false;
        }
        skip_whitespace();
        return position_ == input_.size();
    }

private:
    bool eof() const { return position_ >= input_.size(); }
    char peek() const { return input_[position_]; }
    char consume() { return input_[position_++]; }

    void skip_whitespace() {
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++position_;
            } else {
                break;
            }
        }
    }

    bool consume_literal(std::string_view literal) {
        if (input_.compare(position_, literal.size(), literal) != 0) {
            return false;
        }
        position_ += literal.size();
        return true;
    }

    static void append_utf8(std::string& output, uint32_t codepoint) {
        if (codepoint <= 0x7Fu) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FFu) {
            output.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
            output.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        } else if (codepoint <= 0xFFFFu) {
            output.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
            output.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
            output.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        } else {
            output.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
            output.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
            output.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
            output.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        }
    }

    bool parse_hex4(uint32_t& value) {
        if (position_ + 4 > input_.size()) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[position_++];
            uint32_t digit = 0;
            if (c >= '0' && c <= '9') {
                digit = static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                digit = static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
            value = (value << 4) | digit;
        }
        return true;
    }

    bool parse_string(std::string& output) {
        if (eof() || consume() != '"') {
            return false;
        }
        while (!eof()) {
            const char c = consume();
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return false; // unescaped control character
            }
            if (c != '\\') {
                output.push_back(c);
                continue;
            }
            if (eof()) {
                return false;
            }
            const char escape = consume();
            switch (escape) {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u': {
                uint32_t codepoint = 0;
                if (!parse_hex4(codepoint)) {
                    return false;
                }
                if (codepoint >= 0xD800u && codepoint <= 0xDBFFu) {
                    // High surrogate; must be followed by \uXXXX low surrogate.
                    if (position_ + 2 > input_.size() || input_[position_] != '\\' ||
                        input_[position_ + 1] != 'u') {
                        return false;
                    }
                    position_ += 2;
                    uint32_t low = 0;
                    if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                        return false;
                    }
                    codepoint = 0x10000u + ((codepoint - 0xD800u) << 10) + (low - 0xDC00u);
                } else if (codepoint >= 0xDC00u && codepoint <= 0xDFFFu) {
                    return false; // lone low surrogate
                }
                append_utf8(output, codepoint);
                break;
            }
            default:
                return false;
            }
        }
        return false; // unterminated string
    }

    bool parse_number(JsonValue& value) {
        const std::size_t start = position_;
        if (!eof() && peek() == '-') {
            ++position_;
        }
        if (eof()) {
            return false;
        }
        if (peek() == '0') {
            ++position_;
        } else if (peek() >= '1' && peek() <= '9') {
            while (!eof() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        } else {
            return false;
        }
        if (!eof() && peek() == '.') {
            ++position_;
            if (eof() || peek() < '0' || peek() > '9') {
                return false;
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        }
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            ++position_;
            if (!eof() && (peek() == '+' || peek() == '-')) {
                ++position_;
            }
            if (eof() || peek() < '0' || peek() > '9') {
                return false;
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        }
        value.type = JsonType::Number;
        value.number.assign(input_.data() + start, position_ - start);
        return true;
    }

    bool parse_array(JsonValue& value) {
        value.type = JsonType::Array;
        ++position_; // '['
        skip_whitespace();
        if (!eof() && peek() == ']') {
            ++position_;
            return true;
        }
        while (true) {
            JsonValue element;
            if (!parse_value(element)) {
                return false;
            }
            value.array.push_back(std::move(element));
            skip_whitespace();
            if (eof()) {
                return false;
            }
            if (peek() == ',') {
                ++position_;
                skip_whitespace();
                continue;
            }
            if (peek() == ']') {
                ++position_;
                return true;
            }
            return false;
        }
    }

    bool parse_object(JsonValue& value) {
        value.type = JsonType::Object;
        ++position_; // '{'
        skip_whitespace();
        if (!eof() && peek() == '}') {
            ++position_;
            return true;
        }
        while (true) {
            skip_whitespace();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (eof() || consume() != ':') {
                return false;
            }
            skip_whitespace();
            JsonValue member;
            if (!parse_value(member)) {
                return false;
            }
            for (const auto& existing : value.object) {
                if (existing.first == key) {
                    return false; // duplicate object key
                }
            }
            value.object.emplace_back(std::move(key), std::move(member));
            skip_whitespace();
            if (eof()) {
                return false;
            }
            if (peek() == ',') {
                ++position_;
                continue;
            }
            if (peek() == '}') {
                ++position_;
                return true;
            }
            return false;
        }
    }

    bool parse_value(JsonValue& value) {
        skip_whitespace();
        if (eof()) {
            return false;
        }
        switch (peek()) {
        case '{':
            return parse_object(value);
        case '[':
            return parse_array(value);
        case '"':
            value.type = JsonType::String;
            return parse_string(value.string);
        case 't':
            if (!consume_literal("true")) {
                return false;
            }
            value.type = JsonType::Boolean;
            value.boolean = true;
            return true;
        case 'f':
            if (!consume_literal("false")) {
                return false;
            }
            value.type = JsonType::Boolean;
            value.boolean = false;
            return true;
        case 'n':
            if (!consume_literal("null")) {
                return false;
            }
            value.type = JsonType::Null;
            return true;
        default:
            if (peek() == '-' || (peek() >= '0' && peek() <= '9')) {
                return parse_number(value);
            }
            return false;
        }
    }

    std::string_view input_;
    std::size_t position_ = 0;
};

const JsonValue* find_string_field(const JsonValue& object, std::string_view key) {
    if (object.type != JsonType::Object) {
        return nullptr;
    }
    for (const auto& member : object.object) {
        if (member.first == key) {
            return member.second.type == JsonType::String ? &member.second : nullptr;
        }
    }
    return nullptr;
}

} // namespace

bool parse_client_data(std::string_view json, ClientData& out, Error& error) {
    JsonParser parser(json);
    JsonValue root;
    if (!parser.parse(root) || root.type != JsonType::Object) {
        error = Error::JsonParseError;
        return false;
    }

    const JsonValue* typ = find_string_field(root, "typ");
    const JsonValue* challenge = find_string_field(root, "challenge");
    const JsonValue* origin = find_string_field(root, "origin");
    if (typ == nullptr || challenge == nullptr || origin == nullptr) {
        error = Error::ClientDataMissingField;
        return false;
    }

    out.typ = typ->string;
    out.challenge = challenge->string;
    out.origin = origin->string;
    error = Error::Ok;
    return true;
}

} // namespace u2f
