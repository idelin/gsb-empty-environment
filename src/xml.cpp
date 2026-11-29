#include "internal.hpp"

#include <cctype>

namespace msixaudit {
namespace detail {

namespace {

bool starts_with(const std::string& text, std::size_t offset, const char* token) {
    const std::size_t token_length = std::char_traits<char>::length(token);
    return token_length <= text.size() - offset &&
           text.compare(offset, token_length, token) == 0;
}

bool starts_with_case_insensitive(const std::string& text, std::size_t offset,
                                  const char* token) {
    const std::size_t token_length = std::char_traits<char>::length(token);
    if (token_length > text.size() - offset) {
        return false;
    }
    for (std::size_t index = 0; index < token_length; ++index) {
        const unsigned char left =
            static_cast<unsigned char>(text[offset + index]);
        const unsigned char right = static_cast<unsigned char>(token[index]);
        if (std::tolower(left) != std::tolower(right)) {
            return false;
        }
    }
    return true;
}

bool is_space(char character) {
    return character == ' ' || character == '\t' || character == '\r' ||
           character == '\n';
}

bool is_name_character(char character) {
    const unsigned char byte = static_cast<unsigned char>(character);
    if (byte >= 0x80U) {
        return true;
    }
    return std::isalnum(byte) != 0 || character == '_' || character == '-' ||
           character == '.' || character == ':';
}

std::string local_name(const std::string& qualified) {
    const std::size_t colon = qualified.rfind(':');
    if (colon == std::string::npos) {
        return qualified;
    }
    return qualified.substr(colon + 1U);
}

void append_utf8(std::string& output, std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
        output.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
        output.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
        output.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
        output.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
}

bool parse_character_reference(const std::string& text, std::size_t& offset,
                               std::string& output) {
    const std::size_t semicolon = text.find(';', offset);
    if (semicolon == std::string::npos || semicolon - offset > 12U) {
        return false;
    }
    std::uint32_t value = 0;
    std::size_t index = offset + 1U;
    bool hex = false;
    if (index < semicolon && (text[index] == 'x' || text[index] == 'X')) {
        hex = true;
        ++index;
    }
    if (index == semicolon) {
        return false;
    }
    const unsigned base = hex ? 16U : 10U;
    for (; index < semicolon; ++index) {
        const unsigned char character = static_cast<unsigned char>(text[index]);
        unsigned digit = 0;
        if (character >= '0' && character <= '9') {
            digit = character - '0';
        } else if (hex && character >= 'a' && character <= 'f') {
            digit = character - 'a' + 10U;
        } else if (hex && character >= 'A' && character <= 'F') {
            digit = character - 'A' + 10U;
        } else {
            return false;
        }
        value = value * base + digit;
        if (value > 0x10FFFFU) {
            return false;
        }
    }
    if (value == 0U || (value >= 0xD800U && value <= 0xDFFFU)) {
        return false;
    }
    append_utf8(output, value);
    offset = semicolon + 1U;
    return true;
}

class XmlParser {
public:
    explicit XmlParser(const std::string& text) : text_(text) {}

    bool parse(XmlElement& root, std::string& error) {
        if (starts_with(text_, 0, "\xEF\xBB\xBF")) {
            position_ = 3U;
        }
        if (!skip_misc(error)) {
            return false;
        }
        if (!parse_element(root, 0U, error)) {
            return false;
        }
        if (!skip_misc(error)) {
            return false;
        }
        if (position_ != text_.size()) {
            error = "unexpected content after document root";
            return false;
        }
        return true;
    }

private:
    void skip_whitespace() {
        while (position_ < text_.size() && is_space(text_[position_])) {
            ++position_;
        }
    }

    bool skip_comment(std::string& error) {
        const std::size_t end = text_.find("-->", position_ + 4U);
        if (end == std::string::npos) {
            error = "unterminated XML comment";
            return false;
        }
        position_ = end + 3U;
        return true;
    }

    bool skip_processing_instruction(std::string& error) {
        const std::size_t end = text_.find("?>", position_ + 2U);
        if (end == std::string::npos) {
            error = "unterminated XML processing instruction";
            return false;
        }
        position_ = end + 2U;
        return true;
    }

    bool reject_declaration(std::string& error) {
        if (starts_with_case_insensitive(text_, position_, "<!DOCTYPE") ||
            starts_with_case_insensitive(text_, position_, "<!ENTITY")) {
            error = "DTD and entity declarations are forbidden";
        } else {
            error = "markup declarations are forbidden";
        }
        return false;
    }

    bool skip_misc(std::string& error) {
        for (;;) {
            skip_whitespace();
            if (starts_with(text_, position_, "<!--")) {
                if (!skip_comment(error)) {
                    return false;
                }
            } else if (starts_with(text_, position_, "<?")) {
                if (!skip_processing_instruction(error)) {
                    return false;
                }
            } else if (starts_with(text_, position_, "<!")) {
                return reject_declaration(error);
            } else {
                return true;
            }
        }
    }

    bool parse_name(std::string& name, std::string& error) {
        const std::size_t start = position_;
        while (position_ < text_.size() &&
               is_name_character(text_[position_])) {
            ++position_;
        }
        if (position_ == start) {
            error = "expected XML name";
            return false;
        }
        name = text_.substr(start, position_ - start);
        return true;
    }

    bool parse_quoted_value(std::string& value, std::string& error) {
        if (position_ >= text_.size() ||
            (text_[position_] != '"' && text_[position_] != '\'')) {
            error = "expected quoted XML attribute value";
            return false;
        }
        const char quote = text_[position_];
        ++position_;
        const std::size_t start = position_;
        while (position_ < text_.size() && text_[position_] != quote) {
            if (text_[position_] == '<') {
                error = "'<' is not allowed in an attribute value";
                return false;
            }
            ++position_;
        }
        if (position_ == text_.size()) {
            error = "unterminated XML attribute value";
            return false;
        }
        const std::string raw = text_.substr(start, position_ - start);
        ++position_;
        if (!decode_xml_entities(raw, value)) {
            error = "invalid or unsupported XML entity reference";
            return false;
        }
        return true;
    }

    bool parse_element(XmlElement& element, unsigned depth, std::string& error) {
        if (depth > 64U) {
            error = "XML nesting depth exceeded";
            return false;
        }
        if (position_ >= text_.size() || text_[position_] != '<') {
            error = "expected XML element";
            return false;
        }
        ++position_;
        std::string qualified;
        if (!parse_name(qualified, error)) {
            return false;
        }
        element.name = local_name(qualified);
        bool self_closing = false;

        for (;;) {
            skip_whitespace();
            if (position_ >= text_.size()) {
                error = "unterminated XML start tag";
                return false;
            }
            if (text_[position_] == '>') {
                ++position_;
                break;
            }
            if (starts_with(text_, position_, "/>")) {
                position_ += 2U;
                self_closing = true;
                break;
            }
            XmlAttribute attribute;
            std::string attribute_qualified;
            if (!parse_name(attribute_qualified, error)) {
                return false;
            }
            attribute.name = local_name(attribute_qualified);
            skip_whitespace();
            if (position_ >= text_.size() || text_[position_] != '=') {
                error = "expected '=' after XML attribute name";
                return false;
            }
            ++position_;
            skip_whitespace();
            if (!parse_quoted_value(attribute.value, error)) {
                return false;
            }
            for (const XmlAttribute& existing : element.attributes) {
                if (existing.name == attribute.name) {
                    error = "duplicate XML attribute: " + attribute.name;
                    return false;
                }
            }
            element.attributes.push_back(std::move(attribute));
        }

        if (self_closing) {
            return true;
        }

        for (;;) {
            const std::size_t text_start = position_;
            while (position_ < text_.size() && text_[position_] != '<') {
                if (!is_space(text_[position_])) {
                    error = "non-whitespace text is not allowed in AppxBlockMap.xml";
                    return false;
                }
                ++position_;
            }
            (void)text_start;
            if (position_ >= text_.size()) {
                error = "unterminated XML element";
                return false;
            }
            if (starts_with(text_, position_, "<!--")) {
                if (!skip_comment(error)) {
                    return false;
                }
                continue;
            }
            if (starts_with(text_, position_, "<?")) {
                if (!skip_processing_instruction(error)) {
                    return false;
                }
                continue;
            }
            if (starts_with(text_, position_, "<!")) {
                return reject_declaration(error);
            }
            if (starts_with(text_, position_, "</")) {
                position_ += 2U;
                std::string closing;
                if (!parse_name(closing, error)) {
                    return false;
                }
                skip_whitespace();
                if (position_ >= text_.size() || text_[position_] != '>') {
                    error = "malformed XML end tag";
                    return false;
                }
                ++position_;
                if (local_name(closing) != element.name) {
                    error = "mismatched XML end tag: " + closing;
                    return false;
                }
                return true;
            }
            XmlElement child;
            if (!parse_element(child, depth + 1U, error)) {
                return false;
            }
            element.children.push_back(std::move(child));
        }
    }

    const std::string& text_;
    std::size_t position_ = 0;
};

}  // namespace

bool decode_xml_entities(const std::string& input, std::string& output) {
    output.clear();
    output.reserve(input.size());
    for (std::size_t index = 0; index < input.size();) {
        if (input[index] != '&') {
            output.push_back(input[index]);
            ++index;
            continue;
        }
        if (starts_with(input, index, "&amp;")) {
            output.push_back('&');
            index += 5U;
        } else if (starts_with(input, index, "&lt;")) {
            output.push_back('<');
            index += 4U;
        } else if (starts_with(input, index, "&gt;")) {
            output.push_back('>');
            index += 4U;
        } else if (starts_with(input, index, "&quot;")) {
            output.push_back('"');
            index += 6U;
        } else if (starts_with(input, index, "&apos;")) {
            output.push_back('\'');
            index += 6U;
        } else if (index + 1U < input.size() && input[index + 1U] == '#') {
            if (!parse_character_reference(input, index, output)) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

bool parse_xml(ByteView xml, XmlElement& root, std::string& error) {
    error.clear();
    if (xml.data == nullptr && xml.size != 0U) {
        error = "null XML buffer";
        return false;
    }
    std::string text;
    if (xml.size != 0U) {
        text.assign(reinterpret_cast<const char*>(xml.data), xml.size);
    }
    if (text.find('\0') != std::string::npos) {
        error = "NUL byte in XML document";
        return false;
    }
    const std::string lowered = ascii_lower(text);
    if (lowered.find("<!doctype") != std::string::npos ||
        lowered.find("<!entity") != std::string::npos) {
        error = "DTD and entity declarations are forbidden";
        return false;
    }
    XmlParser parser(text);
    return parser.parse(root, error);
}

}  // namespace detail
}  // namespace msixaudit
