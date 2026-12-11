#include "step21/parser.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace step21 {
namespace {

enum class TokenKind : std::uint8_t {
    Identifier,
    Reference,
    ValueName,
    ExternalName,
    Integer,
    Real,
    String,
    Binary,
    Enumeration,
    Null,
    Derived,
    LParen,
    RParen,
    Comma,
    Equals,
    Semicolon
};

struct Token {
    TokenKind kind = TokenKind::Identifier;
    std::uint32_t text_offset = 0;
    std::uint32_t text_size = 0;
    Location begin;
    Location end;
};

enum class LexState : std::uint8_t {
    Normal,
    Slash,
    Comment,
    CommentStar,
    Identifier,
    Reference,
    ValueName,
    ExternalName,
    Number,
    Sign,
    Dot,
    Enumeration,
    String,
    StringQuote,
    Binary
};

enum class ParserState : std::uint8_t {
    Start,
    ExpectHeader,
    InHeader,
    InData,
    InAnchor,
    InReference,
    AfterHeader,
    AfterDocument
};

bool ascii_space(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool ascii_alpha(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool ascii_digit(unsigned char c) noexcept {
    return c >= '0' && c <= '9';
}

bool ascii_alnum(unsigned char c) noexcept {
    return ascii_alpha(c) || ascii_digit(c);
}

unsigned char ascii_upper(unsigned char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        return static_cast<unsigned char>(c - ('a' - 'A'));
    }
    return c;
}

bool identifier_equal(std::string_view value, std::string_view expected, bool case_insensitive) noexcept {
    if (value.size() != expected.size()) {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        auto lhs = static_cast<unsigned char>(value[i]);
        auto rhs = static_cast<unsigned char>(expected[i]);
        if (case_insensitive) {
            lhs = ascii_upper(lhs);
            rhs = ascii_upper(rhs);
        }
        if (lhs != rhs) {
            return false;
        }
    }
    return true;
}

Location advance_location(Location location, std::string_view bytes) noexcept {
    bool previous_was_cr = false;
    for (const char raw : bytes) {
        const auto c = static_cast<unsigned char>(raw);
        ++location.byte;
        if (c == '\n') {
            if (!previous_was_cr) {
                ++location.line;
            }
            location.column = 1;
            previous_was_cr = false;
        } else if (c == '\r') {
            ++location.line;
            location.column = 1;
            previous_was_cr = true;
        } else {
            ++location.column;
            previous_was_cr = false;
        }
    }
    return location;
}

int hex_digit(unsigned char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<int>(c - '0');
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<int>(c - 'A') + 10;
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<int>(c - 'a') + 10;
    }
    return -1;
}

bool append_utf8(std::string* output, std::uint32_t code_point) {
    if (code_point > 0x10FFFFu || (code_point >= 0xD800u && code_point <= 0xDFFFu)) {
        return false;
    }
    if (output == nullptr) {
        return true;
    }
    if (code_point <= 0x7Fu) {
        output->push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFu) {
        output->push_back(static_cast<char>(0xC0u | (code_point >> 6u)));
        output->push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else if (code_point <= 0xFFFFu) {
        output->push_back(static_cast<char>(0xE0u | (code_point >> 12u)));
        output->push_back(static_cast<char>(0x80u | ((code_point >> 6u) & 0x3Fu)));
        output->push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else {
        output->push_back(static_cast<char>(0xF0u | (code_point >> 18u)));
        output->push_back(static_cast<char>(0x80u | ((code_point >> 12u) & 0x3Fu)));
        output->push_back(static_cast<char>(0x80u | ((code_point >> 6u) & 0x3Fu)));
        output->push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    }
    return true;
}

struct DecodeFailure {
    ErrorCode code = ErrorCode::InvalidEscape;
    std::size_t offset = 0;
    std::string message;
};

std::optional<std::uint32_t> parse_hex(std::string_view value) {
    std::uint32_t result = 0;
    for (const char raw : value) {
        const int digit = hex_digit(static_cast<unsigned char>(raw));
        if (digit < 0) {
            return std::nullopt;
        }
        result = static_cast<std::uint32_t>((result << 4u) | static_cast<unsigned int>(digit));
    }
    return result;
}

std::optional<DecodeFailure> decode_step_string(std::string_view raw, std::string* output) {
    if (raw.find('\\') == std::string_view::npos && raw.find('\'') == std::string_view::npos) {
        if (output != nullptr) {
            output->assign(raw.data(), raw.size());
        }
        return std::nullopt;
    }
    if (output != nullptr) {
        output->clear();
        output->reserve(raw.size());
    }

    std::size_t i = 0;
    while (i < raw.size()) {
        const auto c = static_cast<unsigned char>(raw[i]);
        if (c == '\'') {
            if (i + 1 >= raw.size() || raw[i + 1] != '\'') {
                return DecodeFailure{ErrorCode::InvalidStatement, i, "unpaired apostrophe in string token"};
            }
            if (output != nullptr) {
                output->push_back('\'');
            }
            i += 2;
            continue;
        }
        if (c != '\\') {
            if (output != nullptr) {
                output->push_back(static_cast<char>(c));
            }
            ++i;
            continue;
        }

        if (i + 1 >= raw.size()) {
            return DecodeFailure{ErrorCode::InvalidEscape, i, "trailing reverse solidus in string"};
        }

        const auto directive = static_cast<unsigned char>(raw[i + 1]);
        if (directive == '\\') {
            if (output != nullptr) {
                output->push_back('\\');
            }
            i += 2;
            continue;
        }

        if (directive == 'S') {
            if (i + 3 >= raw.size() || raw[i + 2] != '\\') {
                return DecodeFailure{ErrorCode::InvalidEscape, i, "malformed \\S\\ directive"};
            }
            const auto value = static_cast<unsigned char>(raw[i + 3]);
            if (value >= 0x80u) {
                return DecodeFailure{ErrorCode::InvalidEscape, i, "\\S\\ operand is not an ASCII character"};
            }
            if (!append_utf8(output, static_cast<std::uint32_t>(value) + 128u)) {
                return DecodeFailure{ErrorCode::InvalidUnicodeEscape, i, "invalid \\S\\ code point"};
            }
            i += 4;
            continue;
        }

        if (directive == 'X') {
            if (i + 2 >= raw.size()) {
                return DecodeFailure{ErrorCode::InvalidEscape, i, "truncated \\X directive"};
            }
            const auto kind = static_cast<unsigned char>(raw[i + 2]);
            if (kind == '\\') {
                if (i + 4 >= raw.size()) {
                    return DecodeFailure{ErrorCode::InvalidEscape, i, "truncated \\X\\hh directive"};
                }
                const auto value = parse_hex(raw.substr(i + 3, 2));
                if (!value.has_value()) {
                    return DecodeFailure{ErrorCode::InvalidEscape, i + 3, "\\X\\ operand is not hexadecimal"};
                }
                if (!append_utf8(output, *value)) {
                    return DecodeFailure{ErrorCode::InvalidUnicodeEscape, i, "invalid \\X\\ code point"};
                }
                i += 5;
                continue;
            }
            if (kind != '2' && kind != '4') {
                return DecodeFailure{ErrorCode::InvalidEscape, i, "unknown \\X directive"};
            }
            if (i + 3 >= raw.size() || raw[i + 3] != '\\') {
                return DecodeFailure{ErrorCode::InvalidEscape, i, "malformed \\X2\\ or \\X4\\ directive"};
            }

            const std::size_t data_begin = i + 4;
            const auto terminator = raw.find("\\X0\\", data_begin);
            if (terminator == std::string_view::npos) {
                return DecodeFailure{ErrorCode::InvalidUnicodeEscape, i, "missing \\X0\\ terminator"};
            }
            const std::size_t digits_per_code = kind == '2' ? 4u : 8u;
            const std::size_t data_size = terminator - data_begin;
            if (data_size % digits_per_code != 0) {
                return DecodeFailure{ErrorCode::InvalidUnicodeEscape, data_begin + (data_size % digits_per_code),
                                     "Unicode escape has an incomplete code unit"};
            }

            std::size_t cursor = data_begin;
            while (cursor < terminator) {
                const auto code = parse_hex(raw.substr(cursor, digits_per_code));
                if (!code.has_value()) {
                    return DecodeFailure{ErrorCode::InvalidUnicodeEscape, cursor,
                                         "Unicode escape contains a non-hexadecimal digit"};
                }
                std::uint32_t code_point = *code;
                if (kind == '2') {
                    if (code_point >= 0xD800u && code_point <= 0xDBFFu) {
                        if (cursor + digits_per_code >= terminator) {
                            return DecodeFailure{ErrorCode::InvalidUnicodeEscape, cursor,
                                                 "unpaired high surrogate in \\X2\\ escape"};
                        }
                        const auto low = parse_hex(raw.substr(cursor + digits_per_code, digits_per_code));
                        if (!low.has_value() || *low < 0xDC00u || *low > 0xDFFFu) {
                            return DecodeFailure{ErrorCode::InvalidUnicodeEscape, cursor + digits_per_code,
                                                 "invalid low surrogate in \\X2\\ escape"};
                        }
                        code_point = 0x10000u + ((code_point - 0xD800u) << 10u) + (*low - 0xDC00u);
                        cursor += digits_per_code;
                    } else if (code_point >= 0xDC00u && code_point <= 0xDFFFu) {
                        return DecodeFailure{ErrorCode::InvalidUnicodeEscape, cursor,
                                             "unpaired low surrogate in \\X2\\ escape"};
                    }
                }
                if (!append_utf8(output, code_point)) {
                    return DecodeFailure{ErrorCode::InvalidUnicodeEscape, cursor, "invalid Unicode code point"};
                }
                cursor += digits_per_code;
            }
            i = terminator + 4;
            continue;
        }

        return DecodeFailure{ErrorCode::InvalidEscape, i, "unknown string control directive"};
    }
    return std::nullopt;
}

std::optional<DecodeFailure> decode_binary(std::string_view raw, BinaryValue* output) {
    if (output != nullptr) {
        output->bytes.clear();
        output->unused_bits = 0;
        output->bit_count = 0;
        output->bytes.reserve((raw.size() + 1) / 2);
    }

    bool have_padding = false;
    int padding = 0;
    std::uint64_t data_digits = 0;
    int high_nibble = -1;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const auto c = static_cast<unsigned char>(raw[i]);
        if (ascii_space(c)) {
            continue;
        }
        const int digit = hex_digit(c);
        if (digit < 0) {
            return DecodeFailure{ErrorCode::InvalidBinary, i, "binary literal contains a non-hexadecimal digit"};
        }
        if (!have_padding) {
            if (digit > 3) {
                return DecodeFailure{ErrorCode::InvalidBinary, i,
                                     "binary padding count must be 0, 1, 2, or 3"};
            }
            padding = digit;
            have_padding = true;
            continue;
        }
        ++data_digits;
        if (output != nullptr) {
            if (high_nibble < 0) {
                high_nibble = digit;
            } else {
                output->bytes.push_back(
                    static_cast<std::uint8_t>((static_cast<unsigned int>(high_nibble) << 4u) |
                                              static_cast<unsigned int>(digit)));
                high_nibble = -1;
            }
        }
    }
    if (!have_padding) {
        return DecodeFailure{ErrorCode::InvalidBinary, 0, "binary literal is empty"};
    }
    if (data_digits == 0 && padding != 0) {
        return DecodeFailure{ErrorCode::InvalidBinary, 0, "empty binary data has a padding count"};
    }
    const auto data_bits = static_cast<std::uint64_t>(data_digits) * 4u;
    if (output != nullptr) {
        output->unused_bits = static_cast<std::uint8_t>(padding);
        output->bit_count =
            data_bits > static_cast<std::uint64_t>(padding)
                ? data_bits - static_cast<std::uint64_t>(padding)
                : 0u;
        if (high_nibble >= 0) {
            output->bytes.push_back(static_cast<std::uint8_t>(static_cast<unsigned int>(high_nibble) << 4u));
        }
    }
    return std::nullopt;
}

struct NumberValidation {
    bool valid = false;
    bool real = false;
    std::size_t bad_offset = 0;
};

NumberValidation validate_number(std::string_view text) noexcept {
    NumberValidation result;
    std::size_t i = 0;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
        ++i;
    }

    bool digits_before = false;
    while (i < text.size() && ascii_digit(static_cast<unsigned char>(text[i]))) {
        digits_before = true;
        ++i;
    }

    bool digits_after = false;
    if (i < text.size() && text[i] == '.') {
        result.real = true;
        ++i;
        while (i < text.size() && ascii_digit(static_cast<unsigned char>(text[i]))) {
            digits_after = true;
            ++i;
        }
    }
    if (!digits_before && !digits_after) {
        result.bad_offset = i;
        return result;
    }

    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        result.real = true;
        ++i;
        if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
            ++i;
        }
        const std::size_t exponent_begin = i;
        while (i < text.size() && ascii_digit(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
        if (i == exponent_begin) {
            result.bad_offset = i;
            return result;
        }
    }

    if (i != text.size()) {
        result.bad_offset = i;
        return result;
    }
    result.valid = true;
    return result;
}

bool parse_positive_id(std::string_view text, std::uint64_t& value) noexcept {
    if (text.empty()) {
        return false;
    }
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || parsed == 0) {
        return false;
    }
    value = parsed;
    return true;
}

} // namespace

struct Parser::Impl {
    EventSink& sink;
    Options options;
    Statistics stats;

    ParserState state = ParserState::Start;
    LexState lex = LexState::Normal;
    Location position;
    bool previous_was_cr = false;

    Location token_begin;
    Location slash_begin;
    Location comment_begin;
    std::string token;
    bool token_overflow = false;
    std::string token_storage;

    std::vector<Token> statement;
    std::size_t parenthesis_depth = 0;
    bool dropping_statement = false;
    bool statement_invalid = false;
    std::uint32_t dropping_line = 1;
    std::size_t materialized_value_count = 0;
    std::size_t raw_materialized_value_count = 0;
    std::size_t raw_statement_start = 0;

    bool saw_nontrivia = false;
    bool finished = false;
    bool empty_input = false;
    bool document_open = false;
    bool document_end_reported = false;

    SectionInfo section;
    DocumentInfo document;

    bool bom_decided = false;
    std::string bom_prefix;

    Impl(EventSink& sink_value, Options options_value)
        : sink(sink_value), options(options_value) {
        if (options.max_nesting_depth == 0) {
            options.max_nesting_depth = 1;
        }
        if (options.max_token_bytes == 0) {
            options.max_token_bytes = 1;
        }
        if (options.max_statement_bytes == 0) {
            options.max_statement_bytes = 1;
        }
        statement.reserve(128);
        token_storage.reserve(4096);
    }

    bool keyword(const Token& token_value, std::string_view expected) const noexcept {
        return token_value.kind == TokenKind::Identifier &&
               identifier_equal(token_text(token_value), expected, options.accept_lowercase_keywords);
    }

    std::string_view token_text(const Token& value) const noexcept {
        return std::string_view(token_storage).substr(value.text_offset, value.text_size);
    }

    bool is_signature(const Token& token_value) const noexcept {
        return keyword(token_value, "ISO-10303-21");
    }

    bool is_end_section(const Token& token_value) const noexcept {
        return keyword(token_value, "ENDSEC");
    }

    bool is_end_file(const Token& token_value) const noexcept {
        return keyword(token_value, "END-ISO-10303-21");
    }

    bool is_section_start(const Token& token_value) const noexcept {
        return keyword(token_value, "DATA") || keyword(token_value, "ANCHOR") ||
               keyword(token_value, "REFERENCE") || keyword(token_value, "HEADER");
    }

    bool is_hard_boundary(const Token& token_value) const noexcept {
        return is_section_start(token_value) || is_end_file(token_value) || is_signature(token_value);
    }

    void report(ErrorCode code, Location location, std::string message,
                Location end_location = {}, bool recovered = true) {
        Diagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.message = std::move(message);
        diagnostic.location = location;
        diagnostic.end_location = end_location;
        diagnostic.recovered = recovered;
        ++stats.diagnostics;
        sink.on_diagnostic(diagnostic);
    }

    void consume(unsigned char c) noexcept {
        ++position.byte;
        if (c == '\n') {
            if (!previous_was_cr) {
                ++position.line;
            }
            position.column = 1;
            previous_was_cr = false;
        } else if (c == '\r') {
            ++position.line;
            position.column = 1;
            previous_was_cr = true;
        } else {
            ++position.column;
            previous_was_cr = false;
        }
    }

    void reset_statement() {
        statement.clear();
        token_storage.clear();
        parenthesis_depth = 0;
        dropping_statement = false;
        statement_invalid = false;
        materialized_value_count = 0;
    }

    void abort_statement(ErrorCode code, Location location, std::string message,
                         bool recovered = true) {
        if (!dropping_statement) {
            report(code, location, std::move(message), location, recovered);
        }
        statement_invalid = true;
        dropping_statement = true;
        dropping_line = location.line;
        statement.clear();
        token_storage.clear();
    }

    void start_token() {
        token_begin = position;
        token.clear();
        token_overflow = false;
        saw_nontrivia = true;
    }

    void append_token(unsigned char c) {
        if (token_overflow) {
            return;
        }
        if (token.size() >= options.max_token_bytes) {
            token_overflow = true;
            std::string().swap(token);
            abort_statement(ErrorCode::TokenTooLarge, token_begin,
                            "lexical token exceeds the configured maximum");
            return;
        }
        token.push_back(static_cast<char>(c));
    }

    void emit(TokenKind kind) {
        if (token_overflow) {
            return;
        }
        Token value;
        value.kind = kind;
        value.text_offset = static_cast<std::uint32_t>(token_storage.size());
        value.text_size = static_cast<std::uint32_t>(token.size());
        token_storage.append(token);
        token.clear();
        value.begin = token_begin;
        value.end = position;
        accept(std::move(value));
    }

    void emit_simple(TokenKind kind, Location begin) {
        Token value;
        value.kind = kind;
        value.begin = begin;
        value.end = position;
        accept(std::move(value));
    }

    void accept(Token value) {
        if (value.kind == TokenKind::Semicolon) {
            if (dropping_statement || statement_invalid) {
                reset_statement();
                return;
            }
            if (statement.empty()) {
                report(ErrorCode::InvalidStatement, value.begin, "empty statement", value.end, true);
                reset_statement();
                return;
            }
            statement.push_back(std::move(value));
            const auto bytes = statement.back().end.byte - statement.front().begin.byte;
            if (bytes > options.max_statement_bytes) {
                report(ErrorCode::StatementTooLarge, statement.front().begin,
                       "statement exceeds the configured maximum", statement.back().end, true);
                reset_statement();
                return;
            }
            dispatch_statement();
            reset_statement();
            return;
        }

        if (dropping_statement) {
            if (token_storage.size() > options.max_statement_bytes) {
                token_storage.clear();
                parenthesis_depth = 0;
                return;
            }
            if (value.kind == TokenKind::LParen) {
                ++parenthesis_depth;
            } else if (value.kind == TokenKind::RParen && parenthesis_depth > 0) {
                --parenthesis_depth;
            }
            const bool section_boundary =
                value.kind == TokenKind::Identifier &&
                (is_end_section(value) || is_hard_boundary(value));
            const bool next_entity =
                value.kind == TokenKind::Reference && value.begin.line > dropping_line;
            if (parenthesis_depth == 0 && (section_boundary || next_entity)) {
                dropping_statement = false;
                statement_invalid = false;
                parenthesis_depth = 0;
                statement.push_back(std::move(value));
            }
            return;
        }
        if (!statement.empty()) {
            const auto bytes = value.end.byte - statement.front().begin.byte;
            if (bytes > options.max_statement_bytes) {
                report(ErrorCode::StatementTooLarge, statement.front().begin,
                       "statement exceeds the configured maximum", value.end, true);
                dropping_statement = true;
                dropping_line = value.begin.line;
                statement.clear();
                token_storage.clear();
                return;
            }
        }

        if (value.kind == TokenKind::LParen) {
            ++parenthesis_depth;
            if (parenthesis_depth > options.max_nesting_depth) {
                abort_statement(ErrorCode::NestingTooDeep, value.begin,
                                "parenthesis nesting exceeds the configured maximum");
                return;
            }
        } else if (value.kind == TokenKind::RParen && parenthesis_depth > 0) {
            --parenthesis_depth;
        }
        statement.push_back(std::move(value));
    }

    void feed(std::string_view chunk) {
        if (finished || chunk.empty()) {
            return;
        }
        stats.bytes_received += chunk.size();

        std::size_t i = 0;
        if (!bom_decided) {
            while (i < chunk.size() && bom_prefix.size() < 3) {
                const auto c = static_cast<unsigned char>(chunk[i]);
                bom_prefix.push_back(static_cast<char>(c));
                ++i;

                bool matches = true;
                if (bom_prefix.size() >= 1 && static_cast<unsigned char>(bom_prefix[0]) != 0xEFu) {
                    matches = false;
                }
                if (bom_prefix.size() >= 2 && static_cast<unsigned char>(bom_prefix[1]) != 0xBBu) {
                    matches = false;
                }
                if (bom_prefix.size() >= 3 && static_cast<unsigned char>(bom_prefix[2]) != 0xBFu) {
                    matches = false;
                }

                if (!matches) {
                    for (const char pending : bom_prefix) {
                        step_byte(static_cast<unsigned char>(pending));
                    }
                    bom_prefix.clear();
                    bom_decided = true;
                    break;
                }
                if (bom_prefix.size() == 3) {
                    if (options.allow_utf8_bom) {
                        for (const char pending : bom_prefix) {
                            consume(static_cast<unsigned char>(pending));
                        }
                    } else {
                        for (const char pending : bom_prefix) {
                            step_byte(static_cast<unsigned char>(pending));
                        }
                    }
                    bom_prefix.clear();
                    bom_decided = true;
                    break;
                }
            }
            if (!bom_decided && i == chunk.size()) {
                return;
            }
        }

        while (i < chunk.size()) {
            if (state == ParserState::InData && lex == LexState::Normal && statement.empty() &&
                !dropping_statement) {
                std::size_t consumed = 0;
                if (try_parse_raw_data_statement(chunk.substr(i), consumed)) {
                    i += consumed;
                    continue;
                }
                feed_lexer_fast(chunk.substr(i));
                return;
            }
            i = fast_consume(chunk, i);
        }
    }

    void feed_lexer_fast(std::string_view chunk) {
        std::size_t i = 0;
        while (i < chunk.size()) {
            i = fast_consume(chunk, i);
        }
    }

    struct RawCursor {
        std::string_view text;
        std::size_t pos = 0;

        [[nodiscard]] bool at_end() const noexcept { return pos >= text.size(); }
        [[nodiscard]] char peek() const noexcept { return text[pos]; }
    };

    bool raw_skip_trivia(RawCursor& cursor) const {
        while (cursor.pos < cursor.text.size()) {
            const auto c = static_cast<unsigned char>(cursor.text[cursor.pos]);
            if (ascii_space(c)) {
                ++cursor.pos;
                continue;
            }
            if (c == '/' && cursor.pos + 1 < cursor.text.size() && cursor.text[cursor.pos + 1] == '*') {
                const auto close = cursor.text.find("*/", cursor.pos + 2);
                if (close == std::string_view::npos) {
                    return false;
                }
                cursor.pos = close + 2;
                continue;
            }
            break;
        }
        return true;
    }

    bool raw_parse_string(RawCursor& cursor, Value* output) const {
        if (cursor.pos - raw_statement_start > options.max_statement_bytes) {
            return false;
        }
        const std::size_t content_begin = cursor.pos + 1;
        cursor.pos = content_begin;
        std::size_t close = std::string_view::npos;
        while (true) {
            const auto quote = cursor.text.find('\'', cursor.pos);
            if (quote == std::string_view::npos) {
                return false;
            }
            if (quote + 1 < cursor.text.size() && cursor.text[quote + 1] == '\'') {
                cursor.pos = quote + 2;
                continue;
            }
            close = quote;
            cursor.pos = quote + 1;
            break;
        }
        const std::string_view raw = cursor.text.substr(content_begin, close - content_begin);
        if (raw.size() > options.max_token_bytes) {
            return false;
        }
        if (output != nullptr) {
            std::string decoded;
            if (decode_step_string(raw, &decoded).has_value()) {
                return false;
            }
            output->kind = ValueKind::String;
            output->text = std::move(decoded);
        } else if (decode_step_string(raw, nullptr).has_value()) {
            return false;
        }
        return true;
    }

    bool raw_parse_binary(RawCursor& cursor, Value* output) const {
        if (cursor.pos - raw_statement_start > options.max_statement_bytes) {
            return false;
        }
        const std::size_t content_begin = cursor.pos + 1;
        const auto close = cursor.text.find('"', content_begin);
        if (close == std::string_view::npos) {
            return false;
        }
        cursor.pos = close + 1;
        const std::string_view raw = cursor.text.substr(content_begin, close - content_begin);
        if (raw.size() > options.max_token_bytes) {
            return false;
        }
        if (output != nullptr) {
            BinaryValue decoded;
            if (decode_binary(raw, &decoded).has_value()) {
                return false;
            }
            output->kind = ValueKind::Binary;
            output->binary = std::move(decoded);
        } else if (decode_binary(raw, nullptr).has_value()) {
            return false;
        }
        return true;
    }

    bool raw_parse_value_list(RawCursor& cursor, char close, std::vector<Value>* output,
                              std::size_t depth) {
        if (depth > options.max_nesting_depth) {
            return false;
        }
        if (!raw_skip_trivia(cursor)) {
            return false;
        }
        if (!cursor.at_end() && cursor.peek() == close) {
            ++cursor.pos;
            return true;
        }
        if (output != nullptr && output->capacity() == 0) {
            output->reserve(8);
        }
        while (true) {
            if (cursor.at_end()) {
                return false;
            }
            if (output != nullptr) {
                if (raw_materialized_value_count >= options.max_values_per_statement) {
                    return false;
                }
                ++raw_materialized_value_count;
                output->emplace_back();
                if (!raw_parse_value(cursor, &output->back(), depth)) {
                    return false;
                }
            } else if (!raw_parse_value(cursor, nullptr, depth)) {
                return false;
            }
            if (!raw_skip_trivia(cursor) || cursor.at_end()) {
                return false;
            }
            if (cursor.peek() == ',') {
                ++cursor.pos;
                if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() == close) {
                    return false;
                }
                continue;
            }
            if (cursor.peek() == close) {
                ++cursor.pos;
                return true;
            }
            return false;
        }
    }

    bool raw_parse_value(RawCursor& cursor, Value* output, std::size_t depth) {
        if (depth > options.max_nesting_depth ||
            cursor.pos - raw_statement_start > options.max_statement_bytes ||
            !raw_skip_trivia(cursor) || cursor.at_end()) {
            return false;
        }
        const char c = cursor.peek();
        if (c == '$') {
            ++cursor.pos;
            if (output != nullptr) {
                output->kind = ValueKind::Null;
            }
            return true;
        }
        if (c == '*') {
            ++cursor.pos;
            if (output != nullptr) {
                output->kind = ValueKind::Derived;
            }
            return true;
        }
        if (c == '\'') {
            return raw_parse_string(cursor, output);
        }
        if (c == '"') {
            return raw_parse_binary(cursor, output);
        }
        if (c == '#') {
            ++cursor.pos;
            const std::size_t digits = cursor.pos;
            while (!cursor.at_end() && ascii_digit(static_cast<unsigned char>(cursor.peek()))) {
                ++cursor.pos;
            }
            if (cursor.pos == digits || (!cursor.at_end() &&
                                         identifier_char(static_cast<unsigned char>(cursor.peek())))) {
                return false;
            }
            std::uint64_t id = 0;
            if (!parse_positive_id(cursor.text.substr(digits, cursor.pos - digits), id)) {
                return false;
            }
            if (output != nullptr) {
                output->kind = ValueKind::Reference;
                output->reference = id;
            }
            return true;
        }
        if (c == '(') {
            ++cursor.pos;
            if (output != nullptr) {
                output->kind = ValueKind::List;
                return raw_parse_value_list(cursor, ')', &output->values, depth + 1);
            }
            return raw_parse_value_list(cursor, ')', nullptr, depth + 1);
        }
        if (c == '.') {
            if (cursor.pos + 1 < cursor.text.size() &&
                ascii_digit(static_cast<unsigned char>(cursor.text[cursor.pos + 1]))) {
                const std::size_t begin = cursor.pos;
                ++cursor.pos;
                while (!cursor.at_end() &&
                       number_char(static_cast<unsigned char>(cursor.peek()))) {
                    ++cursor.pos;
                }
                if (!validate_number(cursor.text.substr(begin, cursor.pos - begin)).valid) {
                    return false;
                }
                if (output != nullptr) {
                    output->kind = ValueKind::Real;
                    output->text = cursor.text.substr(begin, cursor.pos - begin);
                }
                return true;
            }
            ++cursor.pos;
            const std::size_t begin = cursor.pos;
            while (!cursor.at_end()) {
                const auto ch = static_cast<unsigned char>(cursor.peek());
                if (ch == '.') {
                    break;
                }
                if (!(ascii_alnum(ch) || ch == '_')) {
                    return false;
                }
                ++cursor.pos;
            }
            if (cursor.at_end() || cursor.pos == begin) {
                return false;
            }
            ++cursor.pos;
            if (output != nullptr) {
                output->kind = ValueKind::Enumeration;
                output->text = cursor.text.substr(begin, cursor.pos - begin - 1);
            }
            return true;
        }
        if (ascii_digit(static_cast<unsigned char>(c)) || c == '+' || c == '-') {
            const std::size_t begin = cursor.pos;
            while (!cursor.at_end() &&
                   number_char(static_cast<unsigned char>(cursor.peek()))) {
                ++cursor.pos;
            }
            const std::string_view raw = cursor.text.substr(begin, cursor.pos - begin);
            const NumberValidation validation = validate_number(raw);
            if (!validation.valid) {
                return false;
            }
            if (output != nullptr) {
                output->kind = validation.real ? ValueKind::Real : ValueKind::Integer;
                output->text = raw;
            }
            return true;
        }
        if (ascii_alpha(static_cast<unsigned char>(c)) || c == '_') {
            const std::size_t begin = cursor.pos;
            ++cursor.pos;
            while (!cursor.at_end() && identifier_char(static_cast<unsigned char>(cursor.peek()))) {
                ++cursor.pos;
            }
            const std::string_view name = cursor.text.substr(begin, cursor.pos - begin);
            if (name.size() > options.max_token_bytes) {
                return false;
            }
            if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != '(') {
                return false;
            }
            ++cursor.pos;
            if (output != nullptr) {
                output->kind = ValueKind::Typed;
                output->text = name;
                return raw_parse_value_list(cursor, ')', &output->values, depth + 1);
            }
            return raw_parse_value_list(cursor, ')', nullptr, depth + 1);
        }
        return false;
    }

    bool raw_parse_entity(RawCursor& cursor, Entity& entity) {
        if (cursor.at_end() || cursor.peek() != '#') {
            return false;
        }
        entity.location = advance_location(position, cursor.text.substr(0, cursor.pos));
        ++cursor.pos;
        const std::size_t id_begin = cursor.pos;
        while (!cursor.at_end() && ascii_digit(static_cast<unsigned char>(cursor.peek()))) {
            ++cursor.pos;
        }
        if (cursor.pos == id_begin || (!cursor.at_end() &&
                                       identifier_char(static_cast<unsigned char>(cursor.peek())))) {
            return false;
        }
        if (!parse_positive_id(cursor.text.substr(id_begin, cursor.pos - id_begin), entity.id)) {
            return false;
        }
        entity.has_id = true;
        if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != '=') {
            return false;
        }
        ++cursor.pos;
        if (!raw_skip_trivia(cursor) || cursor.at_end()) {
            return false;
        }

        if (ascii_alpha(static_cast<unsigned char>(cursor.peek())) || cursor.peek() == '_') {
            const std::size_t name_begin = cursor.pos;
            ++cursor.pos;
            while (!cursor.at_end() && identifier_char(static_cast<unsigned char>(cursor.peek()))) {
                ++cursor.pos;
            }
            entity.name = cursor.text.substr(name_begin, cursor.pos - name_begin);
            if (entity.name.size() > options.max_token_bytes) {
                return false;
            }
            if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != '(') {
                return false;
            }
            ++cursor.pos;
            if (options.materialize_values) {
                if (!raw_parse_value_list(cursor, ')', &entity.parameters, 1)) {
                    return false;
                }
            } else if (!raw_parse_value_list(cursor, ')', nullptr, 1)) {
                return false;
            }
            return true;
        }

        if (cursor.peek() != '(') {
            return false;
        }
        ++cursor.pos;
        entity.is_complex = true;
        if (options.materialize_values) {
            entity.parts.reserve(4);
        }
        while (true) {
            if (!raw_skip_trivia(cursor) || cursor.at_end()) {
                return false;
            }
            if (cursor.peek() == ')') {
                ++cursor.pos;
                break;
            }
            if (cursor.peek() == ',') {
                ++cursor.pos;
                continue;
            }
            if (!(ascii_alpha(static_cast<unsigned char>(cursor.peek())) || cursor.peek() == '_')) {
                return false;
            }
            EntityPart part;
            part.location = advance_location(position, cursor.text.substr(0, cursor.pos));
            const std::size_t part_begin = cursor.pos;
            ++cursor.pos;
            while (!cursor.at_end() && identifier_char(static_cast<unsigned char>(cursor.peek()))) {
                ++cursor.pos;
            }
            part.name = cursor.text.substr(part_begin, cursor.pos - part_begin);
            if (part.name.size() > options.max_token_bytes) {
                return false;
            }
            if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != '(') {
                return false;
            }
            ++cursor.pos;
            if (options.materialize_values) {
                if (!raw_parse_value_list(cursor, ')', &part.parameters, 1)) {
                    return false;
                }
            } else if (!raw_parse_value_list(cursor, ')', nullptr, 1)) {
                return false;
            }
            entity.parts.push_back(std::move(part));
        }
        return !entity.parts.empty();
    }

    bool try_parse_raw_data_statement(std::string_view available, std::size_t& consumed) {
        RawCursor cursor{available, 0};
        if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != '#') {
            return false;
        }
        raw_statement_start = cursor.pos;

        raw_materialized_value_count = 0;
        Entity entity;
        entity.section = SectionKind::Data;
        if (!raw_parse_entity(cursor, entity)) {
            return false;
        }
        if (!raw_skip_trivia(cursor) || cursor.at_end() || cursor.peek() != ';') {
            return false;
        }
        ++cursor.pos;
        if (cursor.pos - raw_statement_start > options.max_statement_bytes) {
            return false;
        }

        consumed = cursor.pos;
        consume_raw_span(available.substr(0, consumed));
        saw_nontrivia = true;
        ++section.entity_count;
        ++stats.entities;
        sink.on_entity(std::move(entity));
        return true;
    }

    void consume_ascii_span(std::size_t count) noexcept {
        position.byte += count;
        position.column += static_cast<std::uint32_t>(count);
        previous_was_cr = false;
    }

    void consume_raw_span(std::string_view span) noexcept {
        if (span.empty()) {
            return;
        }
        const bool has_newline = std::memchr(span.data(), '\n', span.size()) != nullptr;
        const bool has_cr = std::memchr(span.data(), '\r', span.size()) != nullptr;
        if (!has_newline && !has_cr) {
            consume_ascii_span(span.size());
            return;
        }
        for (const char raw : span) {
            consume(static_cast<unsigned char>(raw));
        }
    }

    void append_token_span(std::string_view span) {
        if (token_overflow || span.empty()) {
            return;
        }
        if (span.size() > options.max_token_bytes ||
            token.size() > options.max_token_bytes - span.size()) {
            token_overflow = true;
            std::string().swap(token);
            abort_statement(ErrorCode::TokenTooLarge, token_begin,
                            "lexical token exceeds the configured maximum");
            return;
        }
        token.append(span.data(), span.size());
    }

    static bool identifier_char(unsigned char c) noexcept {
        return ascii_alnum(c) || c == '_' || c == '-';
    }

    static bool number_char(unsigned char c) noexcept {
        return ascii_digit(c) || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-';
    }

    std::size_t fast_consume(std::string_view chunk, std::size_t i) {
        switch (lex) {
        case LexState::Normal:
            return fast_normal(chunk, i);
        case LexState::Comment:
            return fast_comment(chunk, i);
        case LexState::Identifier:
            return fast_identifier(chunk, i);
        case LexState::Reference:
            return fast_reference(chunk, i);
        case LexState::ValueName:
            return fast_value_name(chunk, i);
        case LexState::ExternalName:
            return fast_external_name(chunk, i);
        case LexState::Number:
            return fast_number(chunk, i);
        case LexState::Enumeration:
            return fast_enumeration(chunk, i);
        case LexState::String:
            return fast_string(chunk, i);
        case LexState::Binary:
            return fast_binary(chunk, i);
        case LexState::Slash:
        case LexState::CommentStar:
        case LexState::Sign:
        case LexState::Dot:
        case LexState::StringQuote:
            step_byte(static_cast<unsigned char>(chunk[i]));
            return i + 1;
        }
        return i + 1;
    }

    std::size_t fast_normal(std::string_view chunk, std::size_t i) {
        const auto c = static_cast<unsigned char>(chunk[i]);
        if (ascii_space(c)) {
            std::size_t end = i + 1;
            while (end < chunk.size() && ascii_space(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            consume_raw_span(chunk.substr(i, end - i));
            return end;
        }

        if (ascii_alpha(c) || c == '_') {
            start_token();
            std::size_t end = i + 1;
            while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            append_token_span(chunk.substr(i, end - i));
            consume_ascii_span(end - i);
            if (end == chunk.size()) {
                lex = LexState::Identifier;
            } else {
                emit(TokenKind::Identifier);
                lex = LexState::Normal;
            }
            return end;
        }

        if (ascii_digit(c)) {
            start_token();
            std::size_t end = i + 1;
            while (end < chunk.size() && number_char(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            append_token_span(chunk.substr(i, end - i));
            consume_ascii_span(end - i);
            if (end == chunk.size()) {
                lex = LexState::Number;
            } else {
                finish_number();
                lex = LexState::Normal;
            }
            return end;
        }

        if (c == '\'') {
            start_token();
            consume_ascii_span(1);
            const std::size_t content = i + 1;
            const void* found = std::memchr(chunk.data() + content, '\'', chunk.size() - content);
            if (found == nullptr) {
                append_token_span(chunk.substr(content));
                consume_raw_span(chunk.substr(content));
                lex = LexState::String;
                return chunk.size();
            }
            const auto quote = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
            append_token_span(chunk.substr(content, quote - content));
            consume_raw_span(chunk.substr(content, quote - content));
            consume_ascii_span(1);
            lex = LexState::StringQuote;
            return quote + 1;
        }

        if (c == '"') {
            start_token();
            consume_ascii_span(1);
            const std::size_t content = i + 1;
            const void* found = std::memchr(chunk.data() + content, '"', chunk.size() - content);
            if (found == nullptr) {
                append_token_span(chunk.substr(content));
                consume_raw_span(chunk.substr(content));
                lex = LexState::Binary;
                return chunk.size();
            }
            const auto quote = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
            append_token_span(chunk.substr(content, quote - content));
            consume_raw_span(chunk.substr(content, quote - content));
            consume_ascii_span(1);
            finish_binary();
            lex = LexState::Normal;
            return quote + 1;
        }

        if (c == '#') {
            start_token();
            consume_ascii_span(1);
            std::size_t end = i + 1;
            while (end < chunk.size() && ascii_digit(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            if (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                    ++end;
                }
                consume_ascii_span(end - (i + 1));
                consume_reference_error();
                lex = LexState::Normal;
                return end;
            }
            append_token_span(chunk.substr(i + 1, end - (i + 1)));
            consume_ascii_span(end - (i + 1));
            if (end == chunk.size()) {
                lex = LexState::Reference;
            } else {
                finish_reference();
                lex = LexState::Normal;
            }
            return end;
        }

        if (c == '@') {
            start_token();
            consume_ascii_span(1);
            std::size_t end = i + 1;
            while (end < chunk.size() && ascii_digit(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            if (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                    ++end;
                }
                consume_ascii_span(end - (i + 1));
                consume_reference_error();
                lex = LexState::Normal;
                return end;
            }
            append_token_span(chunk.substr(i + 1, end - (i + 1)));
            consume_ascii_span(end - (i + 1));
            if (end == chunk.size()) {
                lex = LexState::ValueName;
            } else {
                finish_value_name();
                lex = LexState::Normal;
            }
            return end;
        }

        if (c == '<') {
            start_token();
            consume_ascii_span(1);
            const std::size_t content = i + 1;
            const void* found = std::memchr(chunk.data() + content, '>', chunk.size() - content);
            if (found == nullptr) {
                append_token_span(chunk.substr(content));
                consume_raw_span(chunk.substr(content));
                lex = LexState::ExternalName;
                return chunk.size();
            }
            const auto close = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
            append_token_span(chunk.substr(content, close - content));
            consume_raw_span(chunk.substr(content, close - content));
            consume_ascii_span(1);
            if (token.empty() && !token_overflow) {
                abort_statement(ErrorCode::InvalidLink, token_begin, "external name is empty");
            } else {
                emit(TokenKind::ExternalName);
            }
            lex = LexState::Normal;
            return close + 1;
        }

        step_byte(c);
        return i + 1;
    }

    std::size_t fast_identifier(std::string_view chunk, std::size_t i) {
        std::size_t end = i;
        while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
            ++end;
        }
        append_token_span(chunk.substr(i, end - i));
        consume_ascii_span(end - i);
        if (end == chunk.size()) {
            return end;
        }
        emit(TokenKind::Identifier);
        lex = LexState::Normal;
        return end;
    }

    std::size_t fast_reference(std::string_view chunk, std::size_t i) {
        std::size_t end = i;
        while (end < chunk.size() && ascii_digit(static_cast<unsigned char>(chunk[end]))) {
            ++end;
        }
        if (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
            while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            consume_ascii_span(end - i);
            consume_reference_error();
            lex = LexState::Normal;
            return end;
        }
        append_token_span(chunk.substr(i, end - i));
        consume_ascii_span(end - i);
        if (end == chunk.size()) {
            return end;
        }
        finish_reference();
        lex = LexState::Normal;
        return end;
    }

    std::size_t fast_value_name(std::string_view chunk, std::size_t i) {
        std::size_t end = i;
        while (end < chunk.size() && ascii_digit(static_cast<unsigned char>(chunk[end]))) {
            ++end;
        }
        if (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
            while (end < chunk.size() && identifier_char(static_cast<unsigned char>(chunk[end]))) {
                ++end;
            }
            consume_ascii_span(end - i);
            consume_reference_error();
            lex = LexState::Normal;
            return end;
        }
        append_token_span(chunk.substr(i, end - i));
        consume_ascii_span(end - i);
        if (end == chunk.size()) {
            return end;
        }
        finish_value_name();
        lex = LexState::Normal;
        return end;
    }

    std::size_t fast_external_name(std::string_view chunk, std::size_t i) {
        const void* found = std::memchr(chunk.data() + i, '>', chunk.size() - i);
        if (found == nullptr) {
            append_token_span(chunk.substr(i));
            consume_raw_span(chunk.substr(i));
            return chunk.size();
        }
        const auto close = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
        append_token_span(chunk.substr(i, close - i));
        consume_raw_span(chunk.substr(i, close - i));
        consume_ascii_span(1);
        if (token.empty() && !token_overflow) {
            abort_statement(ErrorCode::InvalidLink, token_begin, "external name is empty");
        } else {
            emit(TokenKind::ExternalName);
        }
        lex = LexState::Normal;
        return close + 1;
    }

    std::size_t fast_number(std::string_view chunk, std::size_t i) {
        std::size_t end = i;
        while (end < chunk.size() && number_char(static_cast<unsigned char>(chunk[end]))) {
            ++end;
        }
        append_token_span(chunk.substr(i, end - i));
        consume_ascii_span(end - i);
        if (end == chunk.size()) {
            return end;
        }
        finish_number();
        lex = LexState::Normal;
        return end;
    }

    std::size_t fast_enumeration(std::string_view chunk, std::size_t i) {
        std::size_t end = i;
        while (end < chunk.size()) {
            const auto c = static_cast<unsigned char>(chunk[end]);
            if (c == '.') {
                append_token_span(chunk.substr(i, end - i));
                consume_ascii_span(end - i + 1);
                emit(TokenKind::Enumeration);
                lex = LexState::Normal;
                return end + 1;
            }
            if (!(ascii_alnum(c) || c == '_')) {
                append_token_span(chunk.substr(i, end - i));
                consume_ascii_span(end - i);
                abort_statement(ErrorCode::InvalidEnumeration, token_begin,
                                "enumeration literal must end with '.'");
                lex = LexState::Normal;
                return end;
            }
            ++end;
        }
        append_token_span(chunk.substr(i, end - i));
        consume_ascii_span(end - i);
        return end;
    }

    std::size_t fast_string(std::string_view chunk, std::size_t i) {
        const void* found = std::memchr(chunk.data() + i, '\'', chunk.size() - i);
        if (found == nullptr) {
            append_token_span(chunk.substr(i));
            consume_raw_span(chunk.substr(i));
            return chunk.size();
        }
        const auto quote = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
        append_token_span(chunk.substr(i, quote - i));
        consume_raw_span(chunk.substr(i, quote - i));
        consume_ascii_span(1);
        lex = LexState::StringQuote;
        return quote + 1;
    }

    std::size_t fast_binary(std::string_view chunk, std::size_t i) {
        const void* found = std::memchr(chunk.data() + i, '"', chunk.size() - i);
        if (found == nullptr) {
            append_token_span(chunk.substr(i));
            consume_raw_span(chunk.substr(i));
            return chunk.size();
        }
        const auto quote = static_cast<std::size_t>(static_cast<const char*>(found) - chunk.data());
        append_token_span(chunk.substr(i, quote - i));
        consume_raw_span(chunk.substr(i, quote - i));
        consume_ascii_span(1);
        finish_binary();
        lex = LexState::Normal;
        return quote + 1;
    }

    std::size_t fast_comment(std::string_view chunk, std::size_t i) {
        const auto close = chunk.find("*/", i);
        if (close == std::string_view::npos) {
            const bool ends_with_star = !chunk.empty() && chunk.back() == '*';
            consume_raw_span(chunk.substr(i));
            lex = ends_with_star ? LexState::CommentStar : LexState::Comment;
            return chunk.size();
        }
        consume_raw_span(chunk.substr(i, close - i + 2));
        lex = LexState::Normal;
        return close + 2;
    }

    void step_byte(unsigned char c) {
        bool consumed = false;
        while (!consumed) {
            switch (lex) {
            case LexState::Normal:
                consumed = step_normal(c);
                break;
            case LexState::Slash:
                consumed = step_slash(c);
                break;
            case LexState::Comment:
                consumed = step_comment(c);
                break;
            case LexState::CommentStar:
                consumed = step_comment_star(c);
                break;
            case LexState::Identifier:
                consumed = step_identifier(c);
                break;
            case LexState::Reference:
                consumed = step_reference(c);
                break;
            case LexState::ValueName:
                consumed = step_value_name(c);
                break;
            case LexState::ExternalName:
                consumed = step_external_name(c);
                break;
            case LexState::Number:
                consumed = step_number(c);
                break;
            case LexState::Sign:
                consumed = step_sign(c);
                break;
            case LexState::Dot:
                consumed = step_dot(c);
                break;
            case LexState::Enumeration:
                consumed = step_enumeration(c);
                break;
            case LexState::String:
                consumed = step_string(c);
                break;
            case LexState::StringQuote:
                consumed = step_string_quote(c);
                break;
            case LexState::Binary:
                consumed = step_binary(c);
                break;
            }
        }
    }

    bool step_normal(unsigned char c) {
        if (ascii_space(c)) {
            consume(c);
            return true;
        }

        switch (c) {
        case '/':
            slash_begin = position;
            lex = LexState::Slash;
            consume(c);
            return true;
        case '\'':
            start_token();
            lex = LexState::String;
            consume(c);
            return true;
        case '"':
            start_token();
            lex = LexState::Binary;
            consume(c);
            return true;
        case '#':
            start_token();
            lex = LexState::Reference;
            consume(c);
            return true;
        case '@':
            start_token();
            lex = LexState::ValueName;
            consume(c);
            return true;
        case '<':
            start_token();
            lex = LexState::ExternalName;
            consume(c);
            return true;
        case '$': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::Null, begin);
            return true;
        }
        case '*': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::Derived, begin);
            return true;
        }
        case '(': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::LParen, begin);
            return true;
        }
        case ')': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::RParen, begin);
            return true;
        }
        case ',': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::Comma, begin);
            return true;
        }
        case '=': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::Equals, begin);
            return true;
        }
        case ';': {
            saw_nontrivia = true;
            const Location begin = position;
            consume(c);
            emit_simple(TokenKind::Semicolon, begin);
            return true;
        }
        default:
            break;
        }

        if (ascii_digit(c)) {
            start_token();
            append_token(c);
            lex = LexState::Number;
            consume(c);
            return true;
        }
        if (c == '+' || c == '-') {
            start_token();
            append_token(c);
            lex = LexState::Sign;
            consume(c);
            return true;
        }
        if (c == '.') {
            start_token();
            lex = LexState::Dot;
            consume(c);
            return true;
        }
        if (ascii_alpha(c) || c == '_') {
            start_token();
            append_token(c);
            lex = LexState::Identifier;
            consume(c);
            return true;
        }

        saw_nontrivia = true;
        abort_statement(ErrorCode::UnexpectedCharacter, position, "unexpected character outside a string");
        consume(c);
        return true;
    }

    bool step_slash(unsigned char c) {
        if (c == '*') {
            comment_begin = slash_begin;
            lex = LexState::Comment;
            consume(c);
            return true;
        }
        abort_statement(ErrorCode::UnexpectedCharacter, slash_begin, "stray '/' outside a comment");
        lex = LexState::Normal;
        return false;
    }

    bool step_comment(unsigned char c) {
        if (c == '*') {
            lex = LexState::CommentStar;
        }
        consume(c);
        return true;
    }

    bool step_comment_star(unsigned char c) {
        if (c == '/') {
            lex = LexState::Normal;
        } else if (c != '*') {
            lex = LexState::Comment;
        }
        consume(c);
        return true;
    }

    bool step_identifier(unsigned char c) {
        if (ascii_alnum(c) || c == '_' || c == '-') {
            append_token(c);
            consume(c);
            return true;
        }
        emit(TokenKind::Identifier);
        lex = LexState::Normal;
        return false;
    }

    bool step_reference(unsigned char c) {
        if (ascii_digit(c)) {
            append_token(c);
            consume(c);
            return true;
        }
        if (ascii_alnum(c) || c == '_' || c == '-') {
            append_token(c);
            consume(c);
            consume_reference_error();
            return true;
        }
        finish_reference();
        lex = LexState::Normal;
        return false;
    }

    void consume_reference_error() {
        if (!token_overflow) {
            token_overflow = true;
            std::string().swap(token);
            abort_statement(ErrorCode::InvalidReference, token_begin,
                            "entity/value reference must contain decimal digits only");
        }
    }

    void finish_reference() {
        if (token_overflow) {
            return;
        }
        std::uint64_t id = 0;
        if (!parse_positive_id(token, id)) {
            abort_statement(ErrorCode::InvalidReference, token_begin,
                            "reference must be a positive decimal integer");
            return;
        }
        emit(TokenKind::Reference);
    }

    bool step_value_name(unsigned char c) {
        if (ascii_digit(c)) {
            append_token(c);
            consume(c);
            return true;
        }
        if (ascii_alnum(c) || c == '_' || c == '-') {
            append_token(c);
            consume(c);
            consume_reference_error();
            return true;
        }
        finish_value_name();
        lex = LexState::Normal;
        return false;
    }

    void finish_value_name() {
        if (token_overflow) {
            return;
        }
        std::uint64_t id = 0;
        if (!parse_positive_id(token, id)) {
            abort_statement(ErrorCode::InvalidLink, token_begin,
                            "value name must be @ followed by a positive decimal integer");
            return;
        }
        emit(TokenKind::ValueName);
    }

    bool step_external_name(unsigned char c) {
        if (c == '>') {
            if (token.empty() && !token_overflow) {
                abort_statement(ErrorCode::InvalidLink, token_begin, "external name is empty");
            } else {
                emit(TokenKind::ExternalName);
            }
            lex = LexState::Normal;
            consume(c);
            return true;
        }
        append_token(c);
        consume(c);
        return true;
    }

    bool step_number(unsigned char c) {
        if (ascii_digit(c) || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
            append_token(c);
            consume(c);
            return true;
        }
        finish_number();
        lex = LexState::Normal;
        return false;
    }

    void finish_number() {
        if (token_overflow) {
            return;
        }
        const NumberValidation validation = validate_number(token);
        if (!validation.valid) {
            const Location location = advance_location(token_begin, token.substr(0, validation.bad_offset));
            abort_statement(ErrorCode::InvalidNumber, location, "malformed numeric literal");
            return;
        }
        emit(validation.real ? TokenKind::Real : TokenKind::Integer);
    }

    bool step_sign(unsigned char c) {
        if (ascii_digit(c)) {
            append_token(c);
            lex = LexState::Number;
            consume(c);
            return true;
        }
        if (c == '.') {
            append_token(c);
            lex = LexState::Dot;
            consume(c);
            return true;
        }
        abort_statement(ErrorCode::InvalidNumber, token_begin, "sign is not followed by a number");
        lex = LexState::Normal;
        return false;
    }

    bool step_dot(unsigned char c) {
        if (ascii_digit(c)) {
            append_token('.');
            append_token(c);
            lex = LexState::Number;
            consume(c);
            return true;
        }
        if (ascii_alpha(c) || c == '_') {
            append_token(c);
            lex = LexState::Enumeration;
            consume(c);
            return true;
        }
        abort_statement(ErrorCode::InvalidEnumeration, token_begin,
                        "'.' must start a number or an enumeration literal");
        lex = LexState::Normal;
        return false;
    }

    bool step_enumeration(unsigned char c) {
        if (c == '.') {
            emit(TokenKind::Enumeration);
            lex = LexState::Normal;
            consume(c);
            return true;
        }
        if (ascii_alnum(c) || c == '_') {
            append_token(c);
            consume(c);
            return true;
        }
        abort_statement(ErrorCode::InvalidEnumeration, token_begin,
                        "enumeration literal must end with '.'");
        lex = LexState::Normal;
        return false;
    }

    bool step_string(unsigned char c) {
        if (c == '\'') {
            lex = LexState::StringQuote;
            consume(c);
            return true;
        }
        append_token(c);
        consume(c);
        return true;
    }

    bool step_string_quote(unsigned char c) {
        if (c == '\'') {
            append_token('\'');
            append_token('\'');
            lex = LexState::String;
            consume(c);
            return true;
        }
        finish_string();
        lex = LexState::Normal;
        return false;
    }

    void finish_string() {
        if (token_overflow) {
            return;
        }
        emit(TokenKind::String);
    }

    bool step_binary(unsigned char c) {
        if (c == '"') {
            finish_binary();
            lex = LexState::Normal;
            consume(c);
            return true;
        }
        append_token(c);
        consume(c);
        return true;
    }

    void finish_binary() {
        if (token_overflow) {
            return;
        }
        emit(TokenKind::Binary);
    }

    struct Failure {
        ErrorCode code = ErrorCode::InvalidStatement;
        std::size_t index = 0;
        std::string message;
        Location override_location;
        bool has_override_location = false;
    };

    struct Outcome {
        bool ok = false;
        std::size_t consumed = 0;
        bool had_semicolon = false;
        Failure failure;
    };

    struct Cursor {
        const std::vector<Token>& tokens;
        std::size_t index = 0;

        [[nodiscard]] bool eof() const noexcept { return index >= tokens.size(); }
        [[nodiscard]] const Token& peek() const { return tokens[index]; }
        [[nodiscard]] bool is(TokenKind kind) const noexcept {
            return !eof() && tokens[index].kind == kind;
        }
        const Token& take() { return tokens[index++]; }
    };

    Failure fail(ErrorCode code, std::size_t index, std::string message) const {
        Failure failure;
        failure.code = code;
        failure.index = index;
        failure.message = std::move(message);
        return failure;
    }

    Failure fail_at(ErrorCode code, std::size_t index, Location location,
                    std::string message) const {
        Failure failure;
        failure.code = code;
        failure.index = index;
        failure.message = std::move(message);
        failure.override_location = location;
        failure.has_override_location = true;
        return failure;
    }

    Outcome failed(Failure failure) const {
        Outcome outcome;
        outcome.failure = std::move(failure);
        return outcome;
    }

    bool consume_terminator(Cursor& cursor) {
        if (cursor.is(TokenKind::Semicolon)) {
            cursor.take();
            return true;
        }
        return false;
    }

    std::optional<Failure> parse_value(Cursor& cursor, Value* out, std::size_t depth) {
        if (cursor.eof()) {
            return fail(ErrorCode::UnexpectedEndOfInput, cursor.index, "expected a parameter value");
        }
        if (depth > options.max_nesting_depth) {
            return fail(ErrorCode::NestingTooDeep, cursor.index,
                        "parameter nesting exceeds the configured maximum");
        }

        const std::size_t index = cursor.index;
        const Token& current = cursor.peek();
        switch (current.kind) {
        case TokenKind::Null:
            cursor.take();
            if (out != nullptr) {
                out->kind = ValueKind::Null;
            }
            return std::nullopt;
        case TokenKind::Derived:
            cursor.take();
            if (out != nullptr) {
                out->kind = ValueKind::Derived;
            }
            return std::nullopt;
        case TokenKind::Reference: {
            std::uint64_t id = 0;
            if (!parse_positive_id(token_text(current), id)) {
                return fail(ErrorCode::InvalidReference, index, "invalid entity reference");
            }
            cursor.take();
            if (out != nullptr) {
                out->kind = ValueKind::Reference;
                out->reference = id;
            }
            return std::nullopt;
        }
        case TokenKind::Integer:
            if (out != nullptr) {
                out->kind = ValueKind::Integer;
                out->text = token_text(current);
            }
            cursor.take();
            return std::nullopt;
        case TokenKind::Real:
            if (out != nullptr) {
                out->kind = ValueKind::Real;
                out->text = token_text(current);
            }
            cursor.take();
            return std::nullopt;
        case TokenKind::String:
            if (out != nullptr) {
                out->kind = ValueKind::String;
                std::string decoded;
                const std::string_view raw = token_text(current);
                const auto decode_failure = decode_step_string(raw, &decoded);
                if (decode_failure.has_value()) {
                    Location location = current.begin;
                    ++location.byte;
                    ++location.column;
                    location = advance_location(location, raw.substr(0, decode_failure->offset));
                    return fail_at(decode_failure->code, index, location, decode_failure->message);
                }
                out->text = std::move(decoded);
            } else {
                const std::string_view raw = token_text(current);
                if (const auto decode_failure = decode_step_string(raw, nullptr)) {
                    Location location = current.begin;
                    ++location.byte;
                    ++location.column;
                    location = advance_location(location, raw.substr(0, decode_failure->offset));
                    return fail_at(decode_failure->code, index, location, decode_failure->message);
                }
            }
            cursor.take();
            return std::nullopt;
        case TokenKind::Binary:
            if (out != nullptr) {
                out->kind = ValueKind::Binary;
                const std::string_view raw = token_text(current);
                if (const auto decode_failure = decode_binary(raw, &out->binary)) {
                    Location location = current.begin;
                    ++location.byte;
                    ++location.column;
                    location = advance_location(location, raw.substr(0, decode_failure->offset));
                    return fail_at(decode_failure->code, index, location, decode_failure->message);
                }
            } else {
                const std::string_view raw = token_text(current);
                if (const auto decode_failure = decode_binary(raw, nullptr)) {
                    Location location = current.begin;
                    ++location.byte;
                    ++location.column;
                    location = advance_location(location, raw.substr(0, decode_failure->offset));
                    return fail_at(decode_failure->code, index, location, decode_failure->message);
                }
            }
            cursor.take();
            return std::nullopt;
        case TokenKind::Enumeration:
            if (out != nullptr) {
                out->kind = ValueKind::Enumeration;
                out->text = token_text(current);
            }
            cursor.take();
            return std::nullopt;
        case TokenKind::LParen:
            if (out != nullptr) {
                out->kind = ValueKind::List;
            }
            cursor.take();
            if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                                out == nullptr ? nullptr : &out->values, depth + 1)) {
                return failure;
            }
            return std::nullopt;
        case TokenKind::Identifier: {
            if (out != nullptr) {
                out->kind = ValueKind::Typed;
                out->text = token_text(current);
            }
            cursor.take();
            if (!cursor.is(TokenKind::LParen)) {
                return fail(ErrorCode::InvalidStatement, cursor.index,
                            "bare identifier is not a parameter value");
            }
            cursor.take();
            if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                                out == nullptr ? nullptr : &out->values, depth + 1)) {
                return failure;
            }
            return std::nullopt;
        }
        default:
            return fail(ErrorCode::InvalidStatement, index, "expected a parameter value");
        }
    }

    std::optional<Failure> parse_value_list(Cursor& cursor, TokenKind close,
                                            std::vector<Value>* output, std::size_t depth) {
        if (cursor.is(close)) {
            cursor.take();
            return std::nullopt;
        }
        if (cursor.eof()) {
            return fail(ErrorCode::UnexpectedEndOfInput, cursor.index, "unterminated parameter list");
        }

        if (output != nullptr) {
            std::size_t estimate = 1;
            int relative_depth = 0;
            for (std::size_t i = cursor.index; i < cursor.tokens.size(); ++i) {
                if (relative_depth == 0 && cursor.tokens[i].kind == TokenKind::Comma) {
                    ++estimate;
                } else if (cursor.tokens[i].kind == TokenKind::LParen) {
                    ++relative_depth;
                } else if (cursor.tokens[i].kind == TokenKind::RParen) {
                    if (relative_depth == 0) {
                        break;
                    }
                    --relative_depth;
                }
            }
            output->reserve(estimate > 1024 ? 1024 : estimate);
        }

        while (true) {
            if (cursor.eof()) {
                return fail(ErrorCode::UnexpectedEndOfInput, cursor.index, "unterminated parameter list");
            }
            if (cursor.is(close)) {
                return fail(ErrorCode::InvalidStatement, cursor.index, "trailing comma in parameter list");
            }
            if (output != nullptr) {
                if (materialized_value_count >= options.max_values_per_statement) {
                    return fail(ErrorCode::ValueLimitExceeded, cursor.index,
                                "materialized value count exceeds the configured maximum");
                }
                ++materialized_value_count;
                output->emplace_back();
                if (auto failure = parse_value(cursor, &output->back(), depth)) {
                    return failure;
                }
            } else if (auto failure = parse_value(cursor, nullptr, depth)) {
                return failure;
            }

            if (cursor.is(TokenKind::Comma)) {
                cursor.take();
                continue;
            }
            if (cursor.is(close)) {
                cursor.take();
                return std::nullopt;
            }
            if (cursor.eof()) {
                return fail(ErrorCode::UnexpectedEndOfInput, cursor.index, "unterminated parameter list");
            }
            return fail(ErrorCode::InvalidStatement, cursor.index,
                        "expected ',' or the end of the parameter list");
        }
    }

    std::optional<Failure> parse_entity(Cursor& cursor, Entity& entity) {
        const std::size_t start = cursor.index;
        if (!cursor.is(TokenKind::Reference)) {
            return fail(ErrorCode::InvalidEntity, start, "data section entity must start with #<id>");
        }
        std::uint64_t id = 0;
        if (!parse_positive_id(token_text(cursor.peek()), id)) {
            return fail(ErrorCode::InvalidReference, start, "invalid entity instance name");
        }
        entity.has_id = true;
        entity.id = id;
        entity.location = cursor.peek().begin;
        cursor.take();

        if (!cursor.is(TokenKind::Equals)) {
            return fail(ErrorCode::InvalidEntity, cursor.index, "expected '=' after entity instance name");
        }
        cursor.take();

        if (cursor.is(TokenKind::Identifier)) {
            entity.name = token_text(cursor.peek());
            cursor.take();
            if (!cursor.is(TokenKind::LParen)) {
                return fail(ErrorCode::InvalidEntity, cursor.index,
                            "expected '(' after entity type name");
            }
            cursor.take();
            if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                                options.materialize_values ? &entity.parameters : nullptr, 1)) {
                return failure;
            }
            return std::nullopt;
        }

        if (cursor.is(TokenKind::LParen)) {
            entity.is_complex = true;
            cursor.take();
            while (!cursor.is(TokenKind::RParen)) {
                if (cursor.eof()) {
                    return fail(ErrorCode::UnexpectedEndOfInput, cursor.index,
                                "unterminated complex entity instance");
                }
                if (cursor.is(TokenKind::Comma)) {
                    cursor.take();
                    continue;
                }
                if (!cursor.is(TokenKind::Identifier)) {
                    return fail(ErrorCode::InvalidEntity, cursor.index,
                                "expected a typed component in complex entity");
                }
                EntityPart part;
                part.name = token_text(cursor.peek());
                part.location = cursor.peek().begin;
                cursor.take();
                if (!cursor.is(TokenKind::LParen)) {
                    return fail(ErrorCode::InvalidEntity, cursor.index,
                                "expected '(' after complex entity component name");
                }
                cursor.take();
                if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                                    options.materialize_values ? &part.parameters : nullptr, 1)) {
                    return failure;
                }
                entity.parts.push_back(std::move(part));
                if (cursor.is(TokenKind::Comma)) {
                    cursor.take();
                } else if (!cursor.is(TokenKind::RParen) && !cursor.is(TokenKind::Identifier)) {
                    return fail(ErrorCode::InvalidEntity, cursor.index,
                                "expected another component or the end of the complex entity");
                }
            }
            cursor.take();
            if (entity.parts.empty()) {
                return fail(ErrorCode::InvalidEntity, start, "complex entity has no components");
            }
            return std::nullopt;
        }

        return fail(ErrorCode::InvalidEntity, cursor.index,
                    "expected a simple or complex entity after '='");
    }

    Outcome parse_signature(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!is_signature(cursor.peek())) {
            return failed(fail(ErrorCode::ExpectedSignature, start,
                               "expected ISO-10303-21; at the start of an exchange file"));
        }
        const Location location = cursor.peek().begin;
        cursor.take();
        if (!cursor.is(TokenKind::Semicolon)) {
            return failed(fail(ErrorCode::ExpectedSignature, cursor.index,
                               "expected ';' after ISO-10303-21"));
        }
        cursor.take();
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = true;

        document = DocumentInfo{};
        document.index = stats.documents;
        document.location = location;
        document.section_count = 0;
        document_open = true;
        document_end_reported = false;
        ++stats.documents;
        state = ParserState::ExpectHeader;
        sink.on_document_begin(document);
        return outcome;
    }

    Outcome parse_header_keyword(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!keyword(cursor.peek(), "HEADER")) {
            return failed(fail(ErrorCode::ExpectedHeader, start, "expected HEADER;"));
        }
        const Location location = cursor.peek().begin;
        cursor.take();
        if (cursor.is(TokenKind::LParen)) {
            return failed(fail(ErrorCode::ExpectedHeader, cursor.index,
                               "HEADER does not take section parameters"));
        }
        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        section = SectionInfo{};
        section.kind = SectionKind::Header;
        section.location = location;
        section.entity_count = 0;
        ++stats.sections;
        ++document.section_count;
        state = ParserState::InHeader;
        sink.on_section_begin(section);
        return outcome;
    }

    Outcome parse_section_keyword(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        SectionKind kind;
        if (keyword(cursor.peek(), "DATA")) {
            kind = SectionKind::Data;
        } else if (keyword(cursor.peek(), "ANCHOR")) {
            kind = SectionKind::Anchor;
        } else if (keyword(cursor.peek(), "REFERENCE")) {
            kind = SectionKind::Reference;
        } else {
            return failed(fail(ErrorCode::UnexpectedToken, start, "expected a data/anchor/reference section"));
        }

        SectionInfo next_section;
        next_section.kind = kind;
        next_section.location = cursor.peek().begin;
        cursor.take();
        if (cursor.is(TokenKind::LParen)) {
            cursor.take();
            if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                                options.materialize_values ? &next_section.parameters : nullptr, 1)) {
                return failed(std::move(*failure));
            }
        }
        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        section = std::move(next_section);
        section.entity_count = 0;
        ++stats.sections;
        ++document.section_count;
        switch (kind) {
        case SectionKind::Header:
            state = ParserState::InHeader;
            break;
        case SectionKind::Data:
            state = ParserState::InData;
            break;
        case SectionKind::Anchor:
            state = ParserState::InAnchor;
            break;
        case SectionKind::Reference:
            state = ParserState::InReference;
            break;
        }
        sink.on_section_begin(section);
        return outcome;
    }

    Outcome parse_end_section(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!is_end_section(cursor.peek())) {
            return failed(fail(ErrorCode::UnexpectedSectionEnd, start, "expected ENDSEC;"));
        }
        cursor.take();
        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        sink.on_section_end(section);
        section = SectionInfo{};
        state = ParserState::AfterHeader;
        return outcome;
    }

    Outcome parse_end_file(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!is_end_file(cursor.peek())) {
            return failed(fail(ErrorCode::UnexpectedToken, start, "expected END-ISO-10303-21;"));
        }
        cursor.take();
        if (!cursor.is(TokenKind::Semicolon)) {
            return failed(fail(ErrorCode::InvalidStatement, cursor.index,
                               "expected ';' after END-ISO-10303-21"));
        }
        cursor.take();
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = true;

        finish_document();
        return outcome;
    }

    Outcome parse_header_entity(Cursor& cursor) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!cursor.is(TokenKind::Identifier)) {
            return failed(fail(ErrorCode::InvalidEntity, start, "header entity must start with a type name"));
        }
        Entity entity;
        entity.section = SectionKind::Header;
        entity.location = cursor.peek().begin;
        entity.name = token_text(cursor.peek());
        cursor.take();
        if (!cursor.is(TokenKind::LParen)) {
            return failed(fail(ErrorCode::InvalidEntity, cursor.index,
                               "expected '(' after header entity type name"));
        }
        cursor.take();
        if (auto failure = parse_value_list(cursor, TokenKind::RParen,
                                            options.materialize_values ? &entity.parameters : nullptr, 1)) {
            return failed(std::move(*failure));
        }
        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        ++section.entity_count;
        ++stats.entities;
        sink.on_entity(std::move(entity));
        return outcome;
    }

    Outcome parse_data_entity(Cursor& cursor) {
        Outcome outcome;
        Entity entity;
        entity.section = SectionKind::Data;
        if (auto failure = parse_entity(cursor, entity)) {
            return failed(std::move(*failure));
        }
        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        ++section.entity_count;
        ++stats.entities;
        sink.on_entity(std::move(entity));
        return outcome;
    }

    Outcome parse_link(Cursor& cursor, SectionKind kind) {
        Outcome outcome;
        const std::size_t start = cursor.index;
        if (!cursor.is(TokenKind::ExternalName)) {
            return failed(fail(ErrorCode::InvalidLink, start,
                               "anchor/reference entry must start with <name>"));
        }
        LinkEntry entry;
        entry.section = kind;
        entry.location = cursor.peek().begin;
        entry.name = token_text(cursor.peek());
        cursor.take();
        if (!cursor.is(TokenKind::Equals)) {
            return failed(fail(ErrorCode::InvalidLink, cursor.index,
                               "expected '=' after anchor/reference name"));
        }
        cursor.take();

        if (cursor.is(TokenKind::Reference)) {
            if (!parse_positive_id(token_text(cursor.peek()), entry.target_id)) {
                return failed(fail(ErrorCode::InvalidLink, cursor.index,
                                   "invalid entity target in anchor/reference entry"));
            }
            entry.target_kind = LinkTargetKind::Entity;
            cursor.take();
        } else if (cursor.is(TokenKind::ValueName)) {
            if (!parse_positive_id(token_text(cursor.peek()), entry.target_id)) {
                return failed(fail(ErrorCode::InvalidLink, cursor.index,
                                   "invalid @value target in reference entry"));
            }
            entry.target_kind = LinkTargetKind::Value;
            cursor.take();
        } else if (cursor.is(TokenKind::ExternalName)) {
            entry.target_kind = LinkTargetKind::Resource;
            entry.resource = token_text(cursor.peek());
            cursor.take();
        } else {
            return failed(fail(ErrorCode::InvalidLink, cursor.index,
                               "expected #entity, @value, or <resource> target"));
        }

        const bool had_semicolon = consume_terminator(cursor);
        outcome.ok = true;
        outcome.consumed = cursor.index;
        outcome.had_semicolon = had_semicolon;

        ++section.entity_count;
        if (kind == SectionKind::Anchor) {
            ++stats.anchors;
            sink.on_anchor(entry);
        } else {
            ++stats.references;
            sink.on_reference(entry);
        }
        return outcome;
    }

    void finish_document() {
        if (!document_open) {
            return;
        }
        document_open = false;
        state = ParserState::AfterDocument;
        if (!document_end_reported) {
            document_end_reported = true;
            sink.on_document_end(document);
        }
    }

    void close_section_recovered(Location location) {
        sink.on_section_end(section);
        section = SectionInfo{};
        state = ParserState::AfterHeader;
        report(ErrorCode::MissingEndSection, location,
               "section was not closed before the next section boundary", location, true);
    }

    bool section_is_open() const noexcept {
        return state == ParserState::InHeader || state == ParserState::InData ||
               state == ParserState::InAnchor || state == ParserState::InReference;
    }

    Outcome dispatch_one() {
        Cursor cursor{statement, 0};
        if (statement.empty()) {
            return Outcome{};
        }

        if (section_is_open() && !is_end_section(statement.front()) &&
            is_hard_boundary(statement.front())) {
            close_section_recovered(statement.front().begin);
            Outcome retry;
            retry.ok = true;
            retry.consumed = 0;
            return retry;
        }

        if (state == ParserState::ExpectHeader && is_hard_boundary(statement.front()) &&
            !keyword(statement.front(), "HEADER")) {
            report(ErrorCode::MissingHeader, statement.front().begin,
                   "HEADER section is missing", statement.front().begin, true);
            state = ParserState::AfterHeader;
            Outcome retry;
            retry.ok = true;
            retry.consumed = 0;
            return retry;
        }

        switch (state) {
        case ParserState::Start:
            return parse_signature(cursor);
        case ParserState::ExpectHeader:
            return parse_header_keyword(cursor);
        case ParserState::InHeader:
            if (is_end_section(statement.front())) {
                return parse_end_section(cursor);
            }
            return parse_header_entity(cursor);
        case ParserState::InData:
            if (is_end_section(statement.front())) {
                return parse_end_section(cursor);
            }
            return parse_data_entity(cursor);
        case ParserState::InAnchor:
            if (is_end_section(statement.front())) {
                return parse_end_section(cursor);
            }
            return parse_link(cursor, SectionKind::Anchor);
        case ParserState::InReference:
            if (is_end_section(statement.front())) {
                return parse_end_section(cursor);
            }
            return parse_link(cursor, SectionKind::Reference);
        case ParserState::AfterHeader:
            if (is_end_file(statement.front())) {
                return parse_end_file(cursor);
            }
            if (is_section_start(statement.front())) {
                if (keyword(statement.front(), "HEADER")) {
                    return failed(fail(ErrorCode::UnexpectedToken, 0,
                                       "HEADER section may only appear once"));
                }
                return parse_section_keyword(cursor);
            }
            return failed(fail(ErrorCode::UnexpectedToken, 0,
                               "expected DATA, ANCHOR, REFERENCE, or END-ISO-10303-21"));
        case ParserState::AfterDocument:
            if (is_signature(statement.front()) && options.allow_concatenated_files) {
                return parse_signature(cursor);
            }
            if (is_signature(statement.front())) {
                return failed(fail(ErrorCode::UnexpectedToken, 0,
                                   "concatenated exchange files are disabled"));
            }
            return failed(fail(ErrorCode::UnexpectedToken, 0,
                               "unexpected data after END-ISO-10303-21;"));
        }
        return failed(fail(ErrorCode::InvalidStatement, 0, "invalid parser state"));
    }

    bool recovery_candidate(std::size_t index) const {
        if (index == 0 || index >= statement.size()) {
            return false;
        }
        const Token& value = statement[index];
        const Token& previous = statement[index - 1];
        switch (state) {
        case ParserState::Start:
        case ParserState::AfterDocument:
            return is_signature(value);
        case ParserState::ExpectHeader:
            return keyword(value, "HEADER") || is_section_start(value) || is_end_file(value) ||
                   is_signature(value);
        case ParserState::AfterHeader:
            return is_section_start(value) || is_end_file(value) || is_signature(value);
        case ParserState::InHeader:
            return is_end_section(value) || is_hard_boundary(value) ||
                   (value.kind == TokenKind::Identifier &&
                    (value.begin.line > statement.front().begin.line ||
                     previous.kind == TokenKind::RParen));
        case ParserState::InData:
            return is_end_section(value) || is_hard_boundary(value) ||
                   value.kind == TokenKind::Reference;
        case ParserState::InAnchor:
        case ParserState::InReference:
            return is_end_section(value) || is_hard_boundary(value) ||
                   value.kind == TokenKind::ExternalName;
        }
        return false;
    }

    std::size_t find_recovery() const {
        int depth = 0;
        for (std::size_t i = 0; i < statement.size(); ++i) {
            if (depth == 0 && recovery_candidate(i)) {
                return i;
            }
            if (statement[i].kind == TokenKind::LParen) {
                ++depth;
            } else if (statement[i].kind == TokenKind::RParen && depth > 0) {
                --depth;
            }
        }
        return std::string::npos;
    }

    Location failure_location(const Failure& failure) const noexcept {
        if (failure.has_override_location) {
            return failure.override_location;
        }
        if (failure.index < statement.size()) {
            return statement[failure.index].begin;
        }
        if (!statement.empty()) {
            return statement.back().end;
        }
        return position;
    }

    void erase_prefix(std::size_t count) {
        if (count >= statement.size()) {
            statement.clear();
        } else if (count != 0) {
            statement.erase(statement.begin(), statement.begin() + static_cast<std::ptrdiff_t>(count));
        }
        parenthesis_depth = 0;
        materialized_value_count = 0;
    }

    void dispatch_statement() {
        std::size_t guard = 0;
        const std::size_t guard_limit = statement.size() + 16;
        while (!statement.empty() && guard++ < guard_limit) {
            const Outcome outcome = dispatch_one();
            if (!outcome.ok) {
                const Location location = failure_location(outcome.failure);
                const std::size_t recovery = find_recovery();
                const bool recovered = recovery != std::string::npos;
                report(outcome.failure.code, location, outcome.failure.message,
                       location, recovered);
                if (!recovered) {
                    statement.clear();
                    parenthesis_depth = 0;
                    return;
                }
                erase_prefix(recovery);
                continue;
            }

            if (outcome.consumed == 0) {
                continue;
            }

            if (!outcome.had_semicolon) {
                const Location location = outcome.consumed < statement.size()
                                              ? statement[outcome.consumed].begin
                                              : statement.back().end;
                report(ErrorCode::MissingSemicolon, location, "missing ';'", location, true);
            }
            if (outcome.consumed < statement.size() && outcome.had_semicolon) {
                report(ErrorCode::UnexpectedToken, statement[outcome.consumed].begin,
                       "unexpected token after statement", statement[outcome.consumed].begin, true);
            }
            erase_prefix(outcome.consumed);
        }

        if (!statement.empty()) {
            report(ErrorCode::InvalidStatement, statement.front().begin,
                   "parser recovery limit reached", statement.front().begin, false);
            statement.clear();
            parenthesis_depth = 0;
        }
    }

    void finish_lexer() {
        switch (lex) {
        case LexState::Normal:
            break;
        case LexState::Slash:
            abort_statement(ErrorCode::UnexpectedCharacter, slash_begin,
                            "stray '/' at end of input", false);
            break;
        case LexState::Comment:
        case LexState::CommentStar:
            abort_statement(ErrorCode::UnterminatedComment, comment_begin,
                            "unterminated block comment", false);
            break;
        case LexState::Identifier:
            emit(TokenKind::Identifier);
            break;
        case LexState::Reference:
            finish_reference();
            break;
        case LexState::ValueName:
            finish_value_name();
            break;
        case LexState::ExternalName:
            abort_statement(ErrorCode::InvalidLink, token_begin,
                            "unterminated external <name> at end of input", false);
            break;
        case LexState::Number:
            finish_number();
            break;
        case LexState::Sign:
            abort_statement(ErrorCode::InvalidNumber, token_begin,
                            "incomplete numeric sign at end of input", false);
            break;
        case LexState::Dot:
            abort_statement(ErrorCode::InvalidEnumeration, token_begin,
                            "incomplete '.' token at end of input", false);
            break;
        case LexState::Enumeration:
            abort_statement(ErrorCode::InvalidEnumeration, token_begin,
                            "unterminated enumeration literal", false);
            break;
        case LexState::String:
            abort_statement(ErrorCode::UnterminatedString, token_begin,
                            "unterminated string literal", false);
            break;
        case LexState::StringQuote:
            finish_string();
            break;
        case LexState::Binary:
            abort_statement(ErrorCode::UnterminatedBinary, token_begin,
                            "unterminated binary literal", false);
            break;
        }
        lex = LexState::Normal;
    }

    void finish() {
        if (finished) {
            return;
        }
        finished = true;

        if (!bom_prefix.empty()) {
            for (const char pending : bom_prefix) {
                step_byte(static_cast<unsigned char>(pending));
            }
            bom_prefix.clear();
            bom_decided = true;
        }

        finish_lexer();

        if (!statement.empty() && !dropping_statement) {
            report(ErrorCode::TruncatedStatement, statement.front().begin,
                   "input ended before the statement was terminated", position, false);
            statement.clear();
            parenthesis_depth = 0;
        }

        if (section_is_open()) {
            report(ErrorCode::MissingEndSection, position,
                   "input ended before ENDSEC;", position, false);
            return;
        }
        if (state == ParserState::ExpectHeader) {
            report(ErrorCode::MissingHeader, position,
                   "input ended before the HEADER section", position, false);
            return;
        }
        if (state == ParserState::AfterHeader) {
            report(ErrorCode::MissingEndFile, position,
                   "input ended before END-ISO-10303-21;", position, false);
            return;
        }
        if (state == ParserState::Start && !saw_nontrivia && stats.diagnostics == 0) {
            empty_input = true;
            report(ErrorCode::EmptyStream, position, "input contains no exchange structure", position, false);
        }
    }
};

std::optional<std::int64_t> Value::as_integer() const noexcept {
    if (kind != ValueKind::Integer || text.empty()) {
        return std::nullopt;
    }
    std::int64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return parsed;
}

std::optional<double> Value::as_real() const noexcept {
    if ((kind != ValueKind::Integer && kind != ValueKind::Real) || text.empty()) {
        return std::nullopt;
    }
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size()) {
        return std::nullopt;
    }
    return parsed;
}

Parser::Parser(EventSink& sink, Options options)
    : impl_(std::make_unique<Impl>(sink, options)) {}

Parser::~Parser() = default;

Parser::Parser(Parser&&) noexcept = default;

Parser& Parser::operator=(Parser&&) noexcept = default;

void Parser::feed(std::string_view chunk) {
    impl_->feed(chunk);
}

void Parser::feed(const char* data, std::size_t size) {
    if (size == 0) {
        impl_->feed({});
        return;
    }
    if (data == nullptr) {
        return;
    }
    impl_->feed(std::string_view(data, size));
}

void Parser::finish() {
    impl_->finish();
}

bool Parser::finished() const noexcept {
    return impl_->finished;
}

bool Parser::empty_stream() const noexcept {
    return impl_->empty_input;
}

Location Parser::position() const noexcept {
    return impl_->position;
}

const Statistics& Parser::statistics() const noexcept {
    return impl_->stats;
}

Statistics parse(std::string_view input, EventSink& sink, Options options) {
    Parser parser(sink, options);
    parser.feed(input);
    parser.finish();
    return parser.statistics();
}

} // namespace step21
