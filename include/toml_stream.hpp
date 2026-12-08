#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace toml_stream {

inline constexpr std::size_t memory_budget = 64u * 1024u;

struct Position {
    std::uint64_t line = 1;
    std::uint64_t column = 1;
    std::uint64_t byte = 0;

    friend constexpr bool operator==(const Position&, const Position&) = default;
};

struct SourceSpan {
    Position begin;
    Position end;

    friend constexpr bool operator==(const SourceSpan&, const SourceSpan&) = default;
};

enum class EventKind : std::uint8_t {
    table,
    array_table,
    key_value,
};

enum class ValueKind : std::uint8_t {
    none,
    string,
    integer,
    float_number,
    boolean,
    offset_datetime,
    local_datetime,
    local_date,
    local_time,
    array,
    inline_table,
};

enum class StringStyle : std::uint8_t {
    none,
    basic,
    literal,
    multiline_basic,
    multiline_literal,
};

enum class ErrorCode : std::uint8_t {
    none,
    already_finished,
    unexpected_character,
    unexpected_eof,
    invalid_newline,
    invalid_bare_key,
    invalid_quoted_key,
    invalid_escape,
    invalid_unicode_escape,
    lone_surrogate,
    newline_in_string,
    newline_in_inline_table,
    invalid_inline_table,
    table_redefinition,
    dotted_key_conflict,
    duplicate_key,
    invalid_value,
    invalid_scalar,
    unterminated_string,
    unterminated_array,
    unterminated_inline_table,
    memory_limit,
};

struct Error {
    ErrorCode code = ErrorCode::none;
    SourceSpan span{};
    std::string_view message{};

    constexpr explicit operator bool() const noexcept {
        return code != ErrorCode::none;
    }

    constexpr const Position& position() const noexcept {
        return span.begin;
    }
};

struct Event {
    EventKind kind = EventKind::key_value;
    ValueKind value_kind = ValueKind::none;
    StringStyle string_style = StringStyle::none;
    SourceSpan span{};
    SourceSpan key_span{};
    SourceSpan value_span{};
    std::span<const std::string_view> path{};
    std::string_view value_text{};

    bool is_table() const noexcept {
        return kind == EventKind::table || kind == EventKind::array_table;
    }

    bool is_array_table() const noexcept {
        return kind == EventKind::array_table;
    }
};

namespace detail {

constexpr std::uint32_t no_node = 0xffffffffu;
constexpr std::uint16_t max_path_depth = 128;
constexpr std::uint16_t max_value_nesting = 128;
constexpr std::size_t token_capacity = 512;
constexpr std::size_t storage_bytes = memory_budget - 1024u;

enum class NodeKind : std::uint8_t {
    root,
    table,
    array_table,
    value,
};

enum NodeFlag : std::uint8_t {
    explicit_table = 1u << 0,
    dotted_implicit = 1u << 1,
    header_implicit = 1u << 2,
    array_element = 1u << 3,
    inline_table = 1u << 4,
    value_bound = 1u << 5,
};

struct Node {
    std::uint32_t parent = no_node;
    std::uint32_t first_child = no_node;
    std::uint32_t last_child = no_node;
    std::uint32_t next_sibling = no_node;
    std::uint32_t key_offset = 0;
    std::uint32_t key_length = 0;
    std::uint32_t array_current = no_node;
    std::uint8_t kind = static_cast<std::uint8_t>(NodeKind::table);
    std::uint8_t flags = 0;
    std::uint16_t reserved = 0;
};

struct Frame {
    bool inline_table = false;
    bool after_comma = false;
    bool reclaim_arena = false;
    std::uint32_t owner = no_node;
    std::uint32_t saved_current = no_node;
    std::uint32_t arena_mark = 0;
    SourceSpan owner_key_span{};
    Position owner_begin{};
    Position value_begin{};
};

struct Workspace {
    Frame frames[max_value_nesting];
    std::uint32_t key_offsets[max_path_depth];
    std::uint32_t key_lengths[max_path_depth];
    SourceSpan key_spans[max_path_depth];
    std::string_view path_views[max_path_depth];
};

enum class Mode : std::uint8_t {
    doc_start,
    top_after,
    comment,
    header_first_bracket,
    header_key_start,
    header_array_close,
    key_segment_start,
    key_bare,
    key_basic,
    key_literal,
    key_basic_escape,
    key_basic_unicode,
    key_after_segment,
    value_start,
    basic_after_first,
    basic_after_second,
    basic_string,
    basic_escape,
    basic_unicode,
    literal_after_first,
    literal_after_second,
    literal_string,
    multiline_basic,
    multiline_literal,
    multiline_quote_run,
    multiline_basic_escape,
    multiline_basic_unicode,
    multiline_escape_spaces,
    multiline_trim,
    scalar_token,
    scalar_date_space,
    array_value,
    array_after,
    inline_key_start,
    inline_after_value,
};

enum class KeyOrigin : std::uint8_t {
    key_value,
    table_header,
    array_header,
};

constexpr std::string_view message_for(ErrorCode code) {
    switch (code) {
    case ErrorCode::none: return "no error";
    case ErrorCode::already_finished: return "parser is no longer accepting input";
    case ErrorCode::unexpected_character: return "unexpected character";
    case ErrorCode::unexpected_eof: return "unexpected end of input";
    case ErrorCode::invalid_newline: return "bare carriage return is not a valid newline";
    case ErrorCode::invalid_bare_key: return "invalid character in bare key";
    case ErrorCode::invalid_quoted_key: return "invalid quoted key";
    case ErrorCode::invalid_escape: return "invalid escape sequence";
    case ErrorCode::invalid_unicode_escape: return "invalid Unicode escape";
    case ErrorCode::lone_surrogate: return "Unicode surrogate is not a scalar value";
    case ErrorCode::newline_in_string: return "newline in a single-line string";
    case ErrorCode::newline_in_inline_table: return "newline is not allowed in an inline table";
    case ErrorCode::invalid_inline_table: return "malformed inline table";
    case ErrorCode::table_redefinition: return "table is defined more than once";
    case ErrorCode::dotted_key_conflict: return "dotted-key table cannot be reopened by a table header";
    case ErrorCode::duplicate_key: return "duplicate key";
    case ErrorCode::invalid_value: return "invalid value";
    case ErrorCode::invalid_scalar: return "invalid scalar";
    case ErrorCode::unterminated_string: return "unterminated string";
    case ErrorCode::unterminated_array: return "unterminated array";
    case ErrorCode::unterminated_inline_table: return "unterminated inline table";
    case ErrorCode::memory_limit: return "internal 64 KiB storage limit exceeded";
    }
    return "parse error";
}

inline constexpr bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

inline constexpr bool is_hex_digit(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline constexpr std::uint32_t hex_value(char c) noexcept {
    return c <= '9' ? static_cast<std::uint32_t>(c - '0')
                    : static_cast<std::uint32_t>((c | 0x20) - 'a' + 10);
}

inline constexpr bool is_bare_key_char(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

inline constexpr bool is_horizontal_space(char c) noexcept {
    return c == ' ' || c == '\t';
}

inline constexpr bool is_forbidden_string_control(char c) noexcept {
    return (static_cast<unsigned char>(c) < 0x20 && c != '\t' && c != '\n') ||
           c == 0x7f;
}

inline constexpr bool is_date_shape(std::string_view text) noexcept {
    return text.size() == 10 &&
           is_ascii_digit(text[0]) && is_ascii_digit(text[1]) &&
           is_ascii_digit(text[2]) && is_ascii_digit(text[3]) &&
           text[4] == '-' &&
           is_ascii_digit(text[5]) && is_ascii_digit(text[6]) &&
           text[7] == '-' &&
           is_ascii_digit(text[8]) && is_ascii_digit(text[9]);
}

inline bool valid_date(std::string_view text) noexcept {
    if (!is_date_shape(text)) {
        return false;
    }
    const auto number = [](char a, char b) {
        return static_cast<unsigned>(a - '0') * 10u + static_cast<unsigned>(b - '0');
    };
    const unsigned year = number(text[0], text[1]) * 100u + number(text[2], text[3]);
    const unsigned month = number(text[5], text[6]);
    const unsigned day = number(text[8], text[9]);
    if (month < 1 || month > 12 || day < 1) {
        return false;
    }
    constexpr std::array<unsigned, 12> days{
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
    };
    unsigned limit = days[month - 1];
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) {
        limit = 29;
    }
    return day <= limit;
}

inline bool valid_time(std::string_view text) noexcept {
    if (text.size() < 8 || text[2] != ':' || text[5] != ':') {
        return false;
    }
    const auto pair = [](char a, char b) -> int {
        if (!is_ascii_digit(a) || !is_ascii_digit(b)) {
            return -1;
        }
        return static_cast<int>(a - '0') * 10 + static_cast<int>(b - '0');
    };
    const int hour = pair(text[0], text[1]);
    const int minute = pair(text[3], text[4]);
    const int second = pair(text[6], text[7]);
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 60) {
        return false;
    }
    std::size_t i = 8;
    if (i < text.size() && text[i] == '.') {
        ++i;
        const std::size_t fraction_begin = i;
        while (i < text.size() && is_ascii_digit(text[i])) {
            ++i;
        }
        if (i == fraction_begin) {
            return false;
        }
    }
    return i == text.size();
}

inline bool valid_offset(std::string_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    if (text == "Z" || text == "z") {
        return true;
    }
    if (text.size() != 6 || (text[0] != '+' && text[0] != '-') || text[3] != ':') {
        return false;
    }
    const auto pair = [](char a, char b) -> int {
        if (!is_ascii_digit(a) || !is_ascii_digit(b)) {
            return -1;
        }
        return static_cast<int>(a - '0') * 10 + static_cast<int>(b - '0');
    };
    const int hour = pair(text[1], text[2]);
    const int minute = pair(text[4], text[5]);
    return hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

inline bool valid_digit_run(std::string_view text, std::size_t begin, std::size_t end,
                            int base) noexcept {
    if (begin >= end) {
        return false;
    }
    bool previous_digit = false;
    bool previous_underscore = false;
    bool saw_digit = false;
    for (std::size_t i = begin; i < end; ++i) {
        const char c = text[i];
        if (c == '_') {
            if (!previous_digit || previous_underscore || i + 1 == end) {
                return false;
            }
            previous_underscore = true;
            previous_digit = false;
            continue;
        }
        bool digit = false;
        if (base == 10) {
            digit = is_ascii_digit(c);
        } else if (base == 16) {
            digit = is_hex_digit(c);
        } else if (base == 8) {
            digit = c >= '0' && c <= '7';
        } else {
            digit = c == '0' || c == '1';
        }
        if (!digit) {
            return false;
        }
        saw_digit = true;
        previous_digit = true;
        previous_underscore = false;
    }
    return saw_digit && !previous_underscore;
}

inline bool valid_decimal_integer(std::string_view text, bool signed_value) noexcept {
    std::size_t i = 0;
    if (signed_value && i < text.size() && (text[i] == '+' || text[i] == '-')) {
        ++i;
    }
    if (i >= text.size() || !valid_digit_run(text, i, text.size(), 10)) {
        return false;
    }
    if (text[i] == '0' && text.size() != i + 1) {
        return false;
    }
    return true;
}

inline bool valid_float(std::string_view text) noexcept {
    std::size_t i = 0;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
        ++i;
    }
    const std::size_t integer_begin = i;
    while (i < text.size() && (is_ascii_digit(text[i]) || text[i] == '_')) {
        ++i;
    }
    if (i == integer_begin) {
        return false;
    }
    if (!valid_digit_run(text, integer_begin, i, 10)) {
        return false;
    }
    if (text[integer_begin] == '0' && i > integer_begin + 1) {
        return false;
    }
    bool has_fraction = false;
    bool has_exponent = false;
    if (i < text.size() && text[i] == '.') {
        has_fraction = true;
        ++i;
        const std::size_t begin = i;
        while (i < text.size() && (is_ascii_digit(text[i]) || text[i] == '_')) {
            ++i;
        }
        if (!valid_digit_run(text, begin, i, 10)) {
            return false;
        }
    }
    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        has_exponent = true;
        ++i;
        if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
            ++i;
        }
        const std::size_t begin = i;
        while (i < text.size() && (is_ascii_digit(text[i]) || text[i] == '_')) {
            ++i;
        }
        if (!valid_digit_run(text, begin, i, 10)) {
            return false;
        }
    }
    return i == text.size() && (has_fraction || has_exponent);
}

struct Classification {
    ValueKind kind;
    bool ok;
};

inline Classification classify_number(std::string_view text) noexcept {
    bool signed_value = false;
    std::string_view body = text;
    if (!body.empty() && (body.front() == '+' || body.front() == '-')) {
        signed_value = true;
        body.remove_prefix(1);
    }
    if (body.size() > 2 && body[0] == '0' &&
        (body[1] == 'x' || body[1] == 'X' || body[1] == 'o' || body[1] == 'O' ||
         body[1] == 'b' || body[1] == 'B')) {
        if (signed_value) {
            return {ValueKind::integer, false};
        }
        const int base = body[1] == 'x' || body[1] == 'X' ? 16
                        : body[1] == 'o' || body[1] == 'O' ? 8
                                                           : 2;
        return {ValueKind::integer,
                valid_digit_run(body, 2, body.size(), base)};
    }
    if (valid_decimal_integer(text, signed_value)) {
        return {ValueKind::integer, true};
    }
    if (valid_float(text)) {
        return {ValueKind::float_number, true};
    }
    return {ValueKind::integer, false};
}

inline Classification classify_scalar(std::string_view text) noexcept {
    if (text == "true" || text == "false") {
        return {ValueKind::boolean, true};
    }
    std::string_view unsigned_text = text;
    if (!unsigned_text.empty() && (unsigned_text.front() == '+' || unsigned_text.front() == '-')) {
        unsigned_text.remove_prefix(1);
    }
    if (unsigned_text == "inf" || unsigned_text == "nan") {
        return {ValueKind::float_number, true};
    }

    if (text.size() >= 8 && text[0] >= '0' && text[0] <= '9' &&
        text[2] == ':' && text[5] == ':') {
        return {ValueKind::local_time, valid_time(text)};
    }

    if (is_date_shape(text)) {
        return {ValueKind::local_date, valid_date(text)};
    }

    if (text.size() > 10 && is_date_shape(text.substr(0, 10)) &&
        (text[10] == 'T' || text[10] == 't' || text[10] == ' ')) {
        if (!valid_date(text.substr(0, 10))) {
            return {ValueKind::local_datetime, false};
        }
        std::string_view rest = text.substr(11);
        std::size_t time_length = rest.size();
        bool has_offset = false;
        std::string_view offset;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (rest[i] == 'Z' || rest[i] == 'z') {
                time_length = i;
                has_offset = true;
                offset = rest.substr(i);
                break;
            }
            if ((rest[i] == '+' || rest[i] == '-') && i >= 8) {
                time_length = i;
                has_offset = true;
                offset = rest.substr(i);
                break;
            }
        }
        if (time_length > 0) {
            const bool valid = valid_time(rest.substr(0, time_length)) &&
                               (!has_offset || valid_offset(offset));
            return {has_offset ? ValueKind::offset_datetime
                               : ValueKind::local_datetime,
                    valid};
        }
        return {ValueKind::local_datetime, false};
    }

    return classify_number(text);
}

class Parser {
public:
    using EventCallback = std::function<void(const Event&)>;

    explicit Parser(EventCallback callback = {}, Position start = {})
        : callback_(std::move(callback)), position_(start) {
        std::uint32_t token_offset = 0;
        if (!allocate(token_capacity, 1, token_offset)) {
            failed_ = true;
            error_ = {ErrorCode::memory_limit, {position_, position_},
                      message_for(ErrorCode::memory_limit)};
            return;
        }
        token_offset_ = token_offset;
        std::uint32_t workspace_offset = 0;
        if (!allocate(sizeof(Workspace), alignof(Workspace),
                      workspace_offset)) {
            failed_ = true;
            error_ = {ErrorCode::memory_limit, {position_, position_},
                      message_for(ErrorCode::memory_limit)};
            return;
        }
        workspace_ =
            new (storage_.data() + workspace_offset) Workspace;
        statement_key_offsets_ = workspace_->key_offsets;
        statement_key_lengths_ = workspace_->key_lengths;
        statement_key_spans_ = workspace_->key_spans;
        frames_ = workspace_->frames;
        path_views_ = workspace_->path_views;
        root_ = alloc_node(no_node, 0, 0, NodeKind::root, 0);
        if (root_ == no_node) {
            failed_ = true;
            error_ = {ErrorCode::memory_limit, {position_, position_},
                      message_for(ErrorCode::memory_limit)};
            return;
        }
        current_table_ = root_;
    }

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;
    Parser(Parser&&) = delete;
    Parser& operator=(Parser&&) = delete;

    ~Parser() {
        if (workspace_ != nullptr) {
            workspace_->~Workspace();
        }
    }

    bool feed(std::string_view chunk) {
        return feed(chunk.data(), chunk.size());
    }

    bool feed(const std::string& chunk) {
        return feed(std::string_view(chunk));
    }

    bool feed(const char* chunk) {
        return chunk == nullptr ? false : feed(chunk, std::strlen(chunk));
    }

    bool feed(std::span<const char> chunk) {
        return feed(chunk.data(), chunk.size());
    }

    bool feed(const char* data, std::size_t size) {
        if (failed_) {
            return false;
        }
        if (finished_) {
            set_error(ErrorCode::already_finished,
                      {position_, position_});
            return false;
        }
        for (std::size_t i = 0; i < size && !failed_;) {
            const char c = data[i];
            Position newline_begin = position_;
            bool newline_after_cr = false;
            if (pending_cr_) {
                if (c != '\n') {
                    Position end = after('\r', pending_cr_position_);
                    fail(ErrorCode::invalid_newline, {pending_cr_position_, end});
                    break;
                }
                pending_cr_ = false;
                newline_after_cr = true;
                newline_begin = pending_cr_position_;
            }
            if (c == '\r') {
                pending_cr_position_ = position_;
                pending_cr_ = true;
                position_ = after(c, position_);
                ++i;
                continue;
            }

            if (mode_ == Mode::array_value) {
                std::size_t consumed = 0;
                if (try_fast_simple_array_element(data + i, size - i,
                                                  consumed)) {
                    i += consumed;
                    continue;
                }
            }

            const std::size_t run = fast_scan(data + i, size - i);
            if (run != 0) {
                position_.byte += run;
                position_.column += run;
                if (mode_ == Mode::scalar_token) {
                    token_end_ = position_;
                }
                i += run;
                continue;
            }

            const Position begin = newline_after_cr ? newline_begin : position_;
            const Position end =
                newline_after_cr ? after(c, position_) : after(c, begin);
            bool consumed = false;
            while (!consumed && !failed_) {
                consumed = dispatch(c, begin, end);
            }
            if (failed_) {
                break;
            }
            position_ = end;
            ++i;
        }
        return !failed_;
    }

    bool finish() {
        if (failed_) {
            return false;
        }
        if (finished_) {
            return true;
        }
        if (pending_cr_) {
            Position end = after('\r', pending_cr_position_);
            fail(ErrorCode::invalid_newline, {pending_cr_position_, end});
            return false;
        }

        for (;;) {
            if (failed_) {
                return false;
            }
            if (mode_ == Mode::comment) {
                mode_ = comment_return_;
                continue;
            }
            switch (mode_) {
            case Mode::doc_start:
            case Mode::top_after:
                if (frames_count_ != 0) {
                    fail_at_eof(ErrorCode::unexpected_eof);
                    return false;
                }
                finished_ = true;
                return true;
            case Mode::scalar_token:
                finish_scalar(token_end_, scalar_begin_);
                if (!failed_) {
                    if (mode_ == Mode::doc_start || mode_ == Mode::top_after) {
                        finished_ = true;
                        return true;
                    }
                    continue;
                }
                return false;
            case Mode::scalar_date_space:
                finish_scalar(token_end_, scalar_begin_);
                if (!failed_) {
                    if (mode_ == Mode::doc_start || mode_ == Mode::top_after) {
                        finished_ = true;
                        return true;
                    }
                    continue;
                }
                return false;
            case Mode::key_bare:
                complete_segment(position_);
                mode_ = Mode::key_after_segment;
                continue;
            case Mode::basic_after_second:
                finish_string(ValueKind::string, StringStyle::basic,
                              value_begin_, position_);
                if (!failed_) {
                    continue;
                }
                return false;
            case Mode::literal_after_second:
                finish_string(ValueKind::string, StringStyle::literal,
                              value_begin_, position_);
                if (!failed_) {
                    continue;
                }
                return false;
            case Mode::multiline_quote_run:
                if (quote_run_ >= 3) {
                    finish_string(ValueKind::string,
                                  multi_literal_ ? StringStyle::multiline_literal
                                                 : StringStyle::multiline_basic,
                                  value_begin_, position_);
                    if (!failed_) {
                        continue;
                    }
                    return false;
                }
                fail_at_eof(ErrorCode::unterminated_string);
                return false;
            case Mode::basic_after_first:
            case Mode::literal_after_first:
            case Mode::basic_string:
            case Mode::literal_string:
            case Mode::multiline_basic:
            case Mode::multiline_literal:
            case Mode::multiline_trim:
            case Mode::basic_escape:
            case Mode::basic_unicode:
            case Mode::multiline_basic_escape:
            case Mode::multiline_basic_unicode:
                fail_at_eof(ErrorCode::unterminated_string);
                return false;
            case Mode::multiline_escape_spaces:
                fail_at_eof(ErrorCode::invalid_escape);
                return false;
            case Mode::array_value:
            case Mode::array_after:
                fail_at_eof(ErrorCode::unterminated_array);
                return false;
            case Mode::inline_key_start:
            case Mode::inline_after_value:
                fail_at_eof(ErrorCode::unterminated_inline_table);
                return false;
            default:
                fail_at_eof(ErrorCode::unexpected_eof);
                return false;
            }
        }
    }

    const Error& error() const noexcept {
        return error_;
    }

    const Position& position() const noexcept {
        return position_;
    }

    bool failed() const noexcept {
        return failed_;
    }

    bool finished() const noexcept {
        return finished_;
    }

    std::size_t storage_used() const noexcept {
        return storage_used_;
    }

    static constexpr std::size_t storage_capacity() noexcept {
        return storage_bytes;
    }

private:
    static constexpr Position after(char c, Position p) noexcept {
        ++p.byte;
        if (c == '\n') {
            ++p.line;
            p.column = 1;
        } else {
            ++p.column;
        }
        return p;
    }

    static constexpr SourceSpan char_span(Position begin, char c) noexcept {
        return {begin, after(c, begin)};
    }

    void fail(ErrorCode code, SourceSpan span) noexcept {
        if (failed_) {
            return;
        }
        failed_ = true;
        error_ = {code, span, message_for(code)};
    }

    void set_error(ErrorCode code, SourceSpan span) noexcept {
        failed_ = true;
        error_ = {code, span, message_for(code)};
    }

    void fail_at_eof(ErrorCode code) noexcept {
        fail(code, {position_, position_});
    }

    void fail_char(ErrorCode code, Position begin, char c) noexcept {
        fail(code, char_span(begin, c));
    }

    bool allocate(std::size_t bytes, std::size_t alignment,
                  std::uint32_t& offset) noexcept {
        std::size_t aligned = (storage_used_ + alignment - 1u) &
                              ~(alignment - 1u);
        if (aligned > storage_bytes || bytes > storage_bytes - aligned) {
            fail(ErrorCode::memory_limit, {position_, position_});
            return false;
        }
        offset = static_cast<std::uint32_t>(aligned);
        storage_used_ = aligned + bytes;
        return true;
    }

    Node* node(std::uint32_t id) noexcept {
        return reinterpret_cast<Node*>(storage_.data() + id);
    }

    const Node* node(std::uint32_t id) const noexcept {
        return reinterpret_cast<const Node*>(storage_.data() + id);
    }

    std::uint32_t alloc_node(std::uint32_t parent, std::uint32_t key_offset,
                             std::uint32_t key_length, NodeKind kind,
                             std::uint8_t flags) noexcept {
        std::uint32_t offset = 0;
        if (!allocate(sizeof(Node), alignof(Node), offset)) {
            return no_node;
        }
        Node* n = new (storage_.data() + offset) Node();
        n->parent = parent;
        n->key_offset = key_offset;
        n->key_length = key_length;
        n->kind = static_cast<std::uint8_t>(kind);
        n->flags = flags;
        return offset;
    }

    void link_child(std::uint32_t parent, std::uint32_t child) noexcept {
        Node* p = node(parent);
        Node* c = node(child);
        c->parent = parent;
        c->next_sibling = no_node;
        if (p->last_child == no_node) {
            p->first_child = child;
        } else {
            node(p->last_child)->next_sibling = child;
        }
        p->last_child = child;
    }

    std::uint32_t find_child(std::uint32_t parent, std::uint32_t offset,
                             std::uint32_t length) const noexcept {
        std::uint32_t child = node(parent)->first_child;
        const char* key = reinterpret_cast<const char*>(storage_.data() + offset);
        while (child != no_node) {
            const Node* n = node(child);
            if (n->key_length == length &&
                (length == 0 ||
                 std::memcmp(key,
                             reinterpret_cast<const char*>(storage_.data() +
                                                           n->key_offset),
                             length) == 0)) {
                return child;
            }
            child = n->next_sibling;
        }
        return no_node;
    }

    std::string_view key_view(const Node& n) const noexcept {
        return std::string_view(
            reinterpret_cast<const char*>(storage_.data() + n.key_offset),
            n.key_length);
    }

    std::string_view token_view() const noexcept {
        return std::string_view(
            reinterpret_cast<const char*>(storage_.data() + token_offset_),
            token_length_);
    }

    bool append_token(char c) noexcept {
        if (token_length_ >= token_capacity) {
            fail(ErrorCode::invalid_scalar, {token_begin_, position_});
            return false;
        }
        storage_[token_offset_ + token_length_] = static_cast<std::byte>(c);
        ++token_length_;
        return true;
    }

    bool append_key_byte(char c) noexcept {
        if (storage_used_ >= storage_bytes) {
            fail(ErrorCode::memory_limit, {position_, position_});
            return false;
        }
        storage_[storage_used_++] = static_cast<std::byte>(c);
        ++segment_length_;
        return true;
    }

    bool append_key_codepoint(std::uint32_t code_point) noexcept {
        char encoded[4];
        std::size_t count = 0;
        if (code_point <= 0x7f) {
            encoded[count++] = static_cast<char>(code_point);
        } else if (code_point <= 0x7ff) {
            encoded[count++] = static_cast<char>(0xc0 | (code_point >> 6));
            encoded[count++] = static_cast<char>(0x80 | (code_point & 0x3f));
        } else if (code_point <= 0xffff) {
            encoded[count++] = static_cast<char>(0xe0 | (code_point >> 12));
            encoded[count++] =
                static_cast<char>(0x80 | ((code_point >> 6) & 0x3f));
            encoded[count++] = static_cast<char>(0x80 | (code_point & 0x3f));
        } else {
            encoded[count++] = static_cast<char>(0xf0 | (code_point >> 18));
            encoded[count++] =
                static_cast<char>(0x80 | ((code_point >> 12) & 0x3f));
            encoded[count++] =
                static_cast<char>(0x80 | ((code_point >> 6) & 0x3f));
            encoded[count++] = static_cast<char>(0x80 | (code_point & 0x3f));
        }
        if (storage_used_ + count > storage_bytes) {
            fail(ErrorCode::memory_limit, {position_, position_});
            return false;
        }
        for (std::size_t i = 0; i < count; ++i) {
            storage_[storage_used_++] = static_cast<std::byte>(encoded[i]);
        }
        segment_length_ += static_cast<std::uint32_t>(count);
        return true;
    }

    void push_frame(const Frame& frame) noexcept {
        if (frames_count_ >= max_value_nesting) {
            fail(ErrorCode::memory_limit, {position_, position_});
            return;
        }
        frames_[frames_count_++] = frame;
    }

    Frame& top_frame() noexcept {
        return frames_[frames_count_ - 1];
    }

    bool dispatch(char c, Position begin, Position end) noexcept;
    bool try_fast_simple_array_element(const char* data,
                                       std::size_t available,
                                       std::size_t& consumed) noexcept;
    std::size_t fast_scan(const char* data, std::size_t available) noexcept;
    bool handle_string(char c, Position begin, Position end) noexcept;
    bool handle_key(char c, Position begin, Position end) noexcept;
    bool handle_value_start(char c, Position begin, Position end) noexcept;
    bool begin_value(char c, Position begin, Position end) noexcept;
    bool handle_scalar(char c, Position begin, Position end) noexcept;
    bool handle_escape(char c, Position begin, Position end, Mode return_mode,
                       bool key_escape, bool multiline) noexcept;
    bool handle_unicode(char c, Position begin, Position end) noexcept;
    bool resolve_quote_run(Position boundary) noexcept;
    bool complete_segment(Position end) noexcept;
    bool finish_key_value_key() noexcept;
    bool finish_header(bool array_header, Position begin, Position end) noexcept;
    bool prepare_binding() noexcept;
    bool resolve_header(bool array_header, SourceSpan error_span) noexcept;
    uint32_t create_table(uint32_t parent, uint32_t offset, uint32_t length,
                          uint8_t flags) noexcept;
    uint32_t create_value(uint32_t parent, uint32_t offset,
                          uint32_t length) noexcept;
    void reset_statement() noexcept;
    void begin_segment(Position begin) noexcept;
    bool start_scalar(char c, Position begin) noexcept;
    bool finish_scalar(Position end, Position begin) noexcept;
    bool finish_string(ValueKind kind, StringStyle style, Position begin,
                       Position end) noexcept;
    bool finish_value(ValueKind kind, StringStyle style, Position begin,
                      Position end) noexcept;
    bool start_array(Position begin) noexcept;
    bool start_inline_table(Position begin) noexcept;
    bool complete_container(ValueKind kind, Position begin,
                            Position end) noexcept;
    bool bind_and_emit(uint32_t target, ValueKind kind, StringStyle style,
                       Position statement_begin, SourceSpan key_span,
                       Position value_begin, Position value_end) noexcept;
    bool emit_table(uint32_t target, bool array_table, SourceSpan span,
                    SourceSpan key_span) noexcept;
    bool build_path(uint32_t target) noexcept;
    void callback_event(const Event& event) noexcept;

    EventCallback callback_;
    Error error_{};
    Position position_{};
    bool failed_ = false;
    bool finished_ = false;
    bool pending_cr_ = false;
    Position pending_cr_position_{};

    alignas(std::max_align_t) std::array<std::byte, storage_bytes> storage_{};
    std::size_t storage_used_ = 0;
    Workspace* workspace_ = nullptr;
    std::uint32_t token_offset_ = 0;
    std::uint32_t token_length_ = 0;
    std::uint32_t root_ = no_node;
    std::uint32_t current_table_ = no_node;

    Mode mode_ = Mode::doc_start;
    Mode comment_return_ = Mode::doc_start;
    KeyOrigin key_origin_ = KeyOrigin::key_value;
    Position header_begin_{};
    Position segment_begin_{};
    std::uint32_t segment_offset_ = 0;
    std::uint32_t segment_length_ = 0;
    Position statement_begin_{};
    Position statement_key_end_{};

    std::uint32_t* statement_key_offsets_ = nullptr;
    std::uint32_t* statement_key_lengths_ = nullptr;
    SourceSpan* statement_key_spans_ = nullptr;
    std::uint16_t statement_depth_ = 0;

    std::uint32_t bind_target_ = no_node;
    SourceSpan bind_key_span_{};
    Position bind_statement_begin_{};

    Frame* frames_ = nullptr;
    std::uint16_t frames_count_ = 0;

    Position value_begin_{};
    Position scalar_begin_{};
    Position token_begin_{};
    Position token_end_{};

    Position escape_begin_{};
    std::uint32_t escape_value_ = 0;
    std::uint8_t escape_digits_ = 0;
    bool escape_is_key_ = false;
    Mode unicode_return_ = Mode::basic_string;

    std::uint8_t quote_run_ = 0;
    bool multi_literal_ = false;

    std::string_view* path_views_ = nullptr;
    std::uint16_t path_depth_ = 0;
};

inline bool Parser::try_fast_simple_array_element(const char* data,
                                                  std::size_t available,
                                                  std::size_t& consumed) noexcept {
    consumed = 0;
    if (mode_ != Mode::array_value || frames_count_ == 0 ||
        top_frame().inline_table) {
        return false;
    }
    const auto scalar_char = [](char c) {
        return is_ascii_digit(c) || (c >= 'A' && c <= 'Z') ||
               (c >= 'a' && c <= 'z') || c == '_' || c == '+' ||
               c == '-' || c == '.' || c == ':';
    };
    const auto valid_simple_integer = [](std::string_view token) {
        std::size_t i = 0;
        if (!token.empty() && (token[0] == '+' || token[0] == '-')) {
            ++i;
        }
        const std::size_t begin = i;
        bool previous_underscore = false;
        bool saw_digit = false;
        while (i < token.size()) {
            const char c = token[i];
            if (is_ascii_digit(c)) {
                saw_digit = true;
                previous_underscore = false;
                ++i;
            } else if (c == '_') {
                if (!saw_digit || previous_underscore) {
                    return false;
                }
                previous_underscore = true;
                ++i;
            } else {
                return false;
            }
        }
        return saw_digit && !previous_underscore &&
               !(token[begin] == '0' && i != begin + 1);
    };
    const auto valid_scalar = [&](std::string_view token) {
        if (valid_simple_integer(token)) {
            return true;
        }
        if (token.size() == 3 &&
            (token == "inf" || token == "nan")) {
            return true;
        }
        if (token.size() == 4 && (token[0] == '+' || token[0] == '-') &&
            (token.substr(1) == "inf" || token.substr(1) == "nan")) {
            return true;
        }
        return classify_scalar(token).ok;
    };

    std::size_t cursor = 0;
    while (cursor < available) {
        const std::size_t token_begin = cursor;
        if (!scalar_char(data[token_begin])) {
            break;
        }
        std::size_t i = token_begin + 1;
        while (i < available && scalar_char(data[i])) {
            ++i;
        }
        if (i >= available || i - token_begin > token_capacity) {
            break;
        }
        const char delimiter = data[i];
        if (delimiter != ',' && delimiter != ']') {
            break;
        }
        const std::string_view token(data + token_begin, i - token_begin);
        if (!valid_scalar(token)) {
            break;
        }
        if (delimiter == ',') {
            cursor = i + 1;
            continue;
        }
        const std::size_t count = i + 1;
        const Position container_begin = top_frame().value_begin;
        position_.byte += count;
        position_.column += count;
        consumed = count;
        complete_container(ValueKind::array, container_begin, position_);
        return true;
    }
    if (cursor != 0) {
        position_.byte += cursor;
        position_.column += cursor;
        consumed = cursor;
        return true;
    }
    return false;
}

inline std::size_t Parser::fast_scan(const char* data,
                                     std::size_t available) noexcept {
    switch (mode_) {
    case Mode::basic_string: {
        std::size_t i = 0;
        while (i < available) {
            const char c = data[i];
            if (c == '"' || c == '\\' || c == '\n' || c == '\r' ||
                (static_cast<unsigned char>(c) < 0x20 && c != '\t') ||
                c == 0x7f) {
                break;
            }
            ++i;
        }
        return i;
    }
    case Mode::literal_string: {
        std::size_t i = 0;
        while (i < available) {
            const char c = data[i];
            if (c == '\'' || c == '\n' || c == '\r' ||
                (static_cast<unsigned char>(c) < 0x20 && c != '\t') ||
                c == 0x7f) {
                break;
            }
            ++i;
        }
        return i;
    }
    case Mode::multiline_basic: {
        std::size_t i = 0;
        while (i < available) {
            const char c = data[i];
            if (c == '"' || c == '\\' || c == '\n' || c == '\r' ||
                (static_cast<unsigned char>(c) < 0x20 && c != '\t') ||
                c == 0x7f) {
                break;
            }
            ++i;
        }
        return i;
    }
    case Mode::multiline_literal: {
        std::size_t i = 0;
        while (i < available) {
            const char c = data[i];
            if (c == '\'' || c == '\n' || c == '\r' ||
                (static_cast<unsigned char>(c) < 0x20 && c != '\t') ||
                c == 0x7f) {
                break;
            }
            ++i;
        }
        return i;
    }
    case Mode::comment: {
        std::size_t i = 0;
        while (i < available) {
            const char c = data[i];
            if (c == '\n' || c == '\r') {
                break;
            }
            ++i;
        }
        return i;
    }
    case Mode::scalar_token: {
        const std::size_t capacity = token_capacity - token_length_;
        std::size_t i = 0;
        while (i < available && i < capacity) {
            const char c = data[i];
            const bool scalar_char =
                is_ascii_digit(c) || (c >= 'A' && c <= 'Z') ||
                (c >= 'a' && c <= 'z') || c == '_' || c == '+' ||
                c == '-' || c == '.' || c == ':';
            if (!scalar_char) {
                break;
            }
            ++i;
        }
        if (i != 0) {
            std::memcpy(storage_.data() + token_offset_ + token_length_, data,
                        i);
            token_length_ += static_cast<std::uint32_t>(i);
        }
        return i;
    }
    default:
        return 0;
    }
}

inline bool Parser::dispatch(char c, Position begin, Position end) noexcept {
    switch (mode_) {
    case Mode::doc_start:
        if (is_horizontal_space(c) || c == '\n') {
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::doc_start;
            mode_ = Mode::comment;
            return true;
        }
        if (c == '[') {
            reset_statement();
            header_begin_ = begin;
            mode_ = Mode::header_first_bracket;
            return true;
        }
        reset_statement();
        key_origin_ = KeyOrigin::key_value;
        mode_ = Mode::key_segment_start;
        return false;

    case Mode::top_after:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '\n') {
            mode_ = Mode::doc_start;
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::top_after;
            mode_ = Mode::comment;
            return true;
        }
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;

    case Mode::comment:
        if (c == '\n') {
            mode_ = comment_return_;
            return false;
        }
        return true;

    case Mode::header_first_bracket:
        if (c == '[') {
            key_origin_ = KeyOrigin::array_header;
            mode_ = Mode::header_key_start;
            return true;
        }
        key_origin_ = KeyOrigin::table_header;
        mode_ = Mode::header_key_start;
        return false;

    case Mode::header_key_start:
        if (is_horizontal_space(c)) {
            return true;
        }
        mode_ = Mode::key_segment_start;
        return false;

    case Mode::header_array_close:
        if (c == ']') {
            finish_header(true, begin, end);
            return true;
        }
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;

    case Mode::key_segment_start:
    case Mode::key_bare:
    case Mode::key_basic:
    case Mode::key_literal:
    case Mode::key_basic_escape:
    case Mode::key_basic_unicode:
    case Mode::key_after_segment:
        return handle_key(c, begin, end);

    case Mode::value_start:
        return handle_value_start(c, begin, end);

    case Mode::basic_after_first:
    case Mode::basic_after_second:
    case Mode::basic_string:
    case Mode::basic_escape:
    case Mode::basic_unicode:
    case Mode::literal_after_first:
    case Mode::literal_after_second:
    case Mode::literal_string:
    case Mode::multiline_basic:
    case Mode::multiline_literal:
    case Mode::multiline_quote_run:
    case Mode::multiline_basic_escape:
    case Mode::multiline_basic_unicode:
    case Mode::multiline_escape_spaces:
    case Mode::multiline_trim:
        return handle_string(c, begin, end);

    case Mode::scalar_token:
    case Mode::scalar_date_space:
        return handle_scalar(c, begin, end);

    case Mode::array_value:
        if (is_horizontal_space(c) || c == '\n') {
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::array_value;
            mode_ = Mode::comment;
            return true;
        }
        if (c == ']') {
            complete_container(ValueKind::array, top_frame().value_begin, end);
            return true;
        }
        bind_target_ = no_node;
        return begin_value(c, begin, end);

    case Mode::array_after:
        if (is_horizontal_space(c) || c == '\n') {
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::array_after;
            mode_ = Mode::comment;
            return true;
        }
        if (c == ',') {
            mode_ = Mode::array_value;
            return true;
        }
        if (c == ']') {
            complete_container(ValueKind::array, top_frame().value_begin, end);
            return true;
        }
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;

    case Mode::inline_key_start:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '\n') {
            fail_char(ErrorCode::newline_in_inline_table, begin, c);
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::inline_key_start;
            mode_ = Mode::comment;
            return true;
        }
        if (c == '}') {
            if (top_frame().after_comma) {
                fail_char(ErrorCode::invalid_inline_table, begin, c);
                return true;
            }
            complete_container(ValueKind::inline_table, top_frame().value_begin,
                               end);
            return true;
        }
        top_frame().after_comma = false;
        reset_statement();
        key_origin_ = KeyOrigin::key_value;
        mode_ = Mode::key_segment_start;
        return false;

    case Mode::inline_after_value:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '\n') {
            fail_char(ErrorCode::newline_in_inline_table, begin, c);
            return true;
        }
        if (c == '#') {
            comment_return_ = Mode::inline_after_value;
            mode_ = Mode::comment;
            return true;
        }
        if (c == ',') {
            top_frame().after_comma = true;
            mode_ = Mode::inline_key_start;
            return true;
        }
        if (c == '}') {
            complete_container(ValueKind::inline_table, top_frame().value_begin,
                               end);
            return true;
        }
        fail_char(ErrorCode::invalid_inline_table, begin, c);
        return true;
    }
    fail_char(ErrorCode::unexpected_character, begin, c);
    return true;
}

inline bool Parser::handle_key(char c, Position begin, Position end) noexcept {
    if (c == '\n' && frames_count_ != 0 && top_frame().inline_table) {
        fail_char(ErrorCode::newline_in_inline_table, begin, c);
        return true;
    }
    switch (mode_) {
    case Mode::key_segment_start:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '"') {
            begin_segment(begin);
            mode_ = Mode::key_basic;
            return true;
        }
        if (c == '\'') {
            begin_segment(begin);
            mode_ = Mode::key_literal;
            return true;
        }
        if (is_bare_key_char(c)) {
            begin_segment(begin);
            if (!append_key_byte(c)) {
                return true;
            }
            mode_ = Mode::key_bare;
            return true;
        }
        fail_char(ErrorCode::invalid_bare_key, begin, c);
        return true;

    case Mode::key_bare:
        if (is_bare_key_char(c)) {
            append_key_byte(c);
            return true;
        }
        if (is_horizontal_space(c) || c == '.' || c == '=' || c == ']') {
            complete_segment(begin);
            return false;
        }
        fail_char(ErrorCode::invalid_bare_key, begin, c);
        return true;

    case Mode::key_basic:
        if (c == '"') {
            complete_segment(end);
            return true;
        }
        if (c == '\\') {
            escape_begin_ = begin;
            mode_ = Mode::key_basic_escape;
            return true;
        }
        if (c == '\n' || is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_quoted_key, begin, c);
            return true;
        }
        append_key_byte(c);
        return true;

    case Mode::key_literal:
        if (c == '\'') {
            complete_segment(end);
            return true;
        }
        if (c == '\n' || is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_quoted_key, begin, c);
            return true;
        }
        append_key_byte(c);
        return true;

    case Mode::key_basic_escape:
        return handle_escape(c, begin, end, Mode::key_basic, true, false);

    case Mode::key_basic_unicode:
        return handle_unicode(c, begin, end);

    case Mode::key_after_segment:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '.') {
            mode_ = Mode::key_segment_start;
            return true;
        }
        if (c == '=' && key_origin_ == KeyOrigin::key_value) {
            finish_key_value_key();
            return true;
        }
        if (c == ']' && key_origin_ != KeyOrigin::key_value) {
            if (key_origin_ == KeyOrigin::array_header) {
                mode_ = Mode::header_array_close;
            } else {
                finish_header(false, begin, end);
            }
            return true;
        }
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;

    default:
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;
    }
}

inline bool Parser::handle_value_start(char c, Position begin,
                                       Position end) noexcept {
    if (is_horizontal_space(c)) {
        return true;
    }
    if (c == '\n') {
        if (frames_count_ != 0 && top_frame().inline_table) {
            fail_char(ErrorCode::newline_in_inline_table, begin, c);
        } else {
            fail_char(ErrorCode::unexpected_character, begin, c);
        }
        return true;
    }
    if (c == '#') {
        fail_char(ErrorCode::invalid_value, begin, c);
        return true;
    }
    return begin_value(c, begin, end);
}

inline bool Parser::begin_value(char c, Position begin,
                                Position end) noexcept {
    (void)end;
    value_begin_ = begin;
    if (c == '"') {
        mode_ = Mode::basic_after_first;
        return true;
    }
    if (c == '\'') {
        mode_ = Mode::literal_after_first;
        return true;
    }
    if (c == '[') {
        start_array(begin);
        return true;
    }
    if (c == '{') {
        start_inline_table(begin);
        return true;
    }
    if (is_ascii_digit(c) || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z') || c == '+' || c == '-' || c == '_') {
        return start_scalar(c, begin);
    }
    fail_char(ErrorCode::invalid_value, begin, c);
    return true;
}

inline bool Parser::start_scalar(char c, Position begin) noexcept {
    scalar_begin_ = begin;
    token_begin_ = begin;
    token_end_ = after(c, begin);
    token_length_ = 0;
    if (!append_token(c)) {
        return true;
    }
    mode_ = Mode::scalar_token;
    return true;
}

inline bool Parser::handle_scalar(char c, Position begin,
                                  Position end) noexcept {
    if (mode_ == Mode::scalar_date_space) {
        if (is_horizontal_space(c)) {
            finish_scalar(token_end_, scalar_begin_);
            return false;
        }
        if (is_ascii_digit(c)) {
            if (!append_token(' ') || !append_token(c)) {
                return true;
            }
            token_end_ = end;
            mode_ = Mode::scalar_token;
            return true;
        }
        finish_scalar(token_end_, scalar_begin_);
        return false;
    }

    if (is_horizontal_space(c)) {
        if (is_date_shape(token_view())) {
            token_end_ = begin;
            mode_ = Mode::scalar_date_space;
            return true;
        }
        finish_scalar(begin, scalar_begin_);
        return false;
    }
    if (c == '\n' || c == '#' || c == ',' || c == ']' || c == '}') {
        finish_scalar(begin, scalar_begin_);
        return false;
    }
    const bool scalar_char = is_ascii_digit(c) || (c >= 'A' && c <= 'Z') ||
                             (c >= 'a' && c <= 'z') || c == '_' || c == '+' ||
                             c == '-' || c == '.' || c == ':';
    if (!scalar_char) {
        fail_char(ErrorCode::invalid_scalar, begin, c);
        return true;
    }
    if (!append_token(c)) {
        return true;
    }
    token_end_ = end;
    return true;
}

inline bool Parser::handle_escape(char c, Position begin, Position end,
                                  Mode return_mode, bool key_escape,
                                  bool multiline) noexcept {
    (void)begin;
    if (multiline && is_horizontal_space(c)) {
        mode_ = Mode::multiline_escape_spaces;
        return true;
    }
    if (multiline && c == '\n') {
        mode_ = Mode::multiline_trim;
        return true;
    }
    char decoded = 0;
    switch (c) {
    case 'b': decoded = '\b'; break;
    case 't': decoded = '\t'; break;
    case 'n': decoded = '\n'; break;
    case 'f': decoded = '\f'; break;
    case 'r': decoded = '\r'; break;
    case '"': decoded = '"'; break;
    case '\\': decoded = '\\'; break;
    case 'u':
    case 'U':
        escape_value_ = 0;
        escape_digits_ = c == 'u' ? 4 : 8;
        escape_is_key_ = key_escape;
        unicode_return_ = return_mode;
        mode_ = key_escape ? Mode::key_basic_unicode
                           : (multiline ? Mode::multiline_basic_unicode
                                        : Mode::basic_unicode);
        return true;
    default:
        fail(ErrorCode::invalid_escape, {escape_begin_, end});
        return true;
    }
    if (key_escape && !append_key_byte(decoded)) {
        return true;
    }
    mode_ = return_mode;
    return true;
}

inline bool Parser::handle_unicode(char c, Position begin,
                                   Position end) noexcept {
    if (!is_hex_digit(c)) {
        fail(ErrorCode::invalid_unicode_escape, {escape_begin_, end});
        return true;
    }
    escape_value_ = (escape_value_ << 4) | hex_value(c);
    if (--escape_digits_ == 0) {
        if (escape_value_ >= 0xd800 && escape_value_ <= 0xdfff) {
            fail(ErrorCode::lone_surrogate, {escape_begin_, end});
            return true;
        }
        if (escape_value_ > 0x10ffff) {
            fail(ErrorCode::invalid_unicode_escape, {escape_begin_, end});
            return true;
        }
        if (escape_is_key_ && !append_key_codepoint(escape_value_)) {
            return true;
        }
        mode_ = unicode_return_;
    }
    (void)begin;
    return true;
}

inline bool Parser::handle_string(char c, Position begin,
                                  Position end) noexcept {
    switch (mode_) {
    case Mode::basic_after_first:
        if (c == '"') {
            mode_ = Mode::basic_after_second;
            return true;
        }
        mode_ = Mode::basic_string;
        return false;

    case Mode::basic_after_second:
        if (c == '"') {
            multi_literal_ = false;
            mode_ = Mode::multiline_basic;
            return true;
        }
        finish_string(ValueKind::string, StringStyle::basic, value_begin_,
                      begin);
        return false;

    case Mode::basic_string:
        if (c == '"') {
            finish_string(ValueKind::string, StringStyle::basic, value_begin_,
                          end);
            return true;
        }
        if (c == '\\') {
            escape_begin_ = begin;
            mode_ = Mode::basic_escape;
            return true;
        }
        if (c == '\n') {
            fail_char(ErrorCode::newline_in_string, begin, c);
            return true;
        }
        if (is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_value, begin, c);
            return true;
        }
        return true;

    case Mode::basic_escape:
        return handle_escape(c, begin, end, Mode::basic_string, false, false);

    case Mode::basic_unicode:
        return handle_unicode(c, begin, end);

    case Mode::literal_after_first:
        if (c == '\'') {
            mode_ = Mode::literal_after_second;
            return true;
        }
        mode_ = Mode::literal_string;
        return false;

    case Mode::literal_after_second:
        if (c == '\'') {
            multi_literal_ = true;
            mode_ = Mode::multiline_literal;
            return true;
        }
        finish_string(ValueKind::string, StringStyle::literal, value_begin_,
                      begin);
        return false;

    case Mode::literal_string:
        if (c == '\'') {
            finish_string(ValueKind::string, StringStyle::literal, value_begin_,
                          end);
            return true;
        }
        if (c == '\n') {
            fail_char(ErrorCode::newline_in_string, begin, c);
            return true;
        }
        if (is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_value, begin, c);
            return true;
        }
        return true;

    case Mode::multiline_basic:
        if (c == '"') {
            quote_run_ = 1;
            mode_ = Mode::multiline_quote_run;
            return true;
        }
        if (c == '\\') {
            escape_begin_ = begin;
            mode_ = Mode::multiline_basic_escape;
            return true;
        }
        if (is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_value, begin, c);
            return true;
        }
        return true;

    case Mode::multiline_literal:
        if (c == '\'') {
            quote_run_ = 1;
            mode_ = Mode::multiline_quote_run;
            return true;
        }
        if (is_forbidden_string_control(c)) {
            fail_char(ErrorCode::invalid_value, begin, c);
            return true;
        }
        return true;

    case Mode::multiline_quote_run:
        if (multi_literal_ ? c == '\'' : c == '"') {
            ++quote_run_;
            if (quote_run_ > 5) {
                fail_char(ErrorCode::invalid_value, begin, c);
            }
            return true;
        }
        if (quote_run_ >= 3) {
            finish_string(ValueKind::string,
                          multi_literal_ ? StringStyle::multiline_literal
                                         : StringStyle::multiline_basic,
                          value_begin_, begin);
            return false;
        }
        mode_ = multi_literal_ ? Mode::multiline_literal
                               : Mode::multiline_basic;
        return false;

    case Mode::multiline_basic_escape:
        return handle_escape(c, begin, end, Mode::multiline_basic, false,
                             true);

    case Mode::multiline_basic_unicode:
        return handle_unicode(c, begin, end);

    case Mode::multiline_escape_spaces:
        if (is_horizontal_space(c)) {
            return true;
        }
        if (c == '\n') {
            mode_ = Mode::multiline_trim;
            return true;
        }
        fail(ErrorCode::invalid_escape, {escape_begin_, end});
        return true;

    case Mode::multiline_trim:
        if (is_horizontal_space(c) || c == '\n') {
            return true;
        }
        mode_ = multi_literal_ ? Mode::multiline_literal
                               : Mode::multiline_basic;
        return false;

    default:
        fail_char(ErrorCode::unexpected_character, begin, c);
        return true;
    }
}

inline bool Parser::resolve_quote_run(Position boundary) noexcept {
    if (quote_run_ >= 3) {
        finish_string(ValueKind::string,
                      multi_literal_ ? StringStyle::multiline_literal
                                     : StringStyle::multiline_basic,
                      value_begin_, boundary);
        return true;
    }
    mode_ = multi_literal_ ? Mode::multiline_literal : Mode::multiline_basic;
    return false;
}

inline void Parser::reset_statement() noexcept {
    statement_depth_ = 0;
}

inline void Parser::begin_segment(Position begin) noexcept {
    if (statement_depth_ >= max_path_depth) {
        fail(ErrorCode::memory_limit, {begin, begin});
        return;
    }
    if (statement_depth_ == 0) {
        statement_begin_ = begin;
    }
    segment_begin_ = begin;
    segment_offset_ = static_cast<std::uint32_t>(storage_used_);
    segment_length_ = 0;
}

inline bool Parser::complete_segment(Position end) noexcept {
    if (statement_depth_ >= max_path_depth) {
        fail(ErrorCode::memory_limit, {end, end});
        return false;
    }
    if (mode_ == Mode::key_bare && segment_length_ == 0) {
        fail(ErrorCode::invalid_bare_key, {segment_begin_, end});
        return false;
    }
    const std::uint16_t index = statement_depth_;
    statement_key_offsets_[index] = segment_offset_;
    statement_key_lengths_[index] = segment_length_;
    statement_key_spans_[index] = {segment_begin_, end};
    statement_key_end_ = end;
    ++statement_depth_;
    mode_ = Mode::key_after_segment;
    return true;
}

inline bool Parser::finish_key_value_key() noexcept {
    if (statement_depth_ == 0) {
        fail(ErrorCode::unexpected_character, {statement_begin_, statement_begin_});
        return false;
    }
    if (!prepare_binding()) {
        return false;
    }
    bind_key_span_ = {statement_begin_, statement_key_end_};
    bind_statement_begin_ = statement_begin_;
    mode_ = Mode::value_start;
    return true;
}

inline std::uint32_t Parser::create_table(std::uint32_t parent,
                                          std::uint32_t offset,
                                          std::uint32_t length,
                                          std::uint8_t flags) noexcept {
    const std::uint32_t id =
        alloc_node(parent, offset, length, NodeKind::table, flags);
    if (id != no_node && parent != no_node) {
        link_child(parent, id);
    }
    return id;
}

inline std::uint32_t Parser::create_value(std::uint32_t parent,
                                          std::uint32_t offset,
                                          std::uint32_t length) noexcept {
    const std::uint32_t id =
        alloc_node(parent, offset, length, NodeKind::value, value_bound);
    if (id != no_node && parent != no_node) {
        link_child(parent, id);
    }
    return id;
}

inline bool Parser::prepare_binding() noexcept {
    if (statement_depth_ == 0) {
        fail(ErrorCode::invalid_value, {position_, position_});
        return false;
    }
    std::uint32_t table = current_table_;
    for (std::uint16_t i = 0; i + 1u < statement_depth_; ++i) {
        const std::uint32_t offset = statement_key_offsets_[i];
        const std::uint32_t length = statement_key_lengths_[i];
        std::uint32_t child = find_child(table, offset, length);
        if (child == no_node) {
            child = create_table(table, offset, length,
                                 dotted_implicit);
            if (child == no_node) {
                return false;
            }
            table = child;
            continue;
        }
        const Node* n = node(child);
        if (n->kind == static_cast<std::uint8_t>(NodeKind::array_table)) {
            if (n->array_current == no_node) {
                fail(ErrorCode::dotted_key_conflict,
                     statement_key_spans_[i]);
                return false;
            }
            table = n->array_current;
        } else if (n->kind == static_cast<std::uint8_t>(NodeKind::table)) {
            if ((n->flags & inline_table) != 0) {
                fail(ErrorCode::dotted_key_conflict,
                     statement_key_spans_[i]);
                return false;
            }
            table = child;
        } else {
            fail(ErrorCode::dotted_key_conflict, statement_key_spans_[i]);
            return false;
        }
    }

    const std::uint16_t last = statement_depth_ - 1u;
    const std::uint32_t offset = statement_key_offsets_[last];
    const std::uint32_t length = statement_key_lengths_[last];
    if (find_child(table, offset, length) != no_node) {
        fail(ErrorCode::duplicate_key, statement_key_spans_[last]);
        return false;
    }
    const std::uint32_t value = create_value(table, offset, length);
    if (value == no_node) {
        return false;
    }
    bind_target_ = value;
    return true;
}

inline bool Parser::finish_scalar(Position end, Position begin) noexcept {
    const Classification classification =
        classify_scalar(token_view());
    if (!classification.ok) {
        fail(ErrorCode::invalid_scalar, {begin, end});
        return false;
    }
    return finish_value(classification.kind, StringStyle::none, begin, end);
}

inline bool Parser::finish_string(ValueKind kind, StringStyle style,
                                  Position begin, Position end) noexcept {
    return finish_value(kind, style, begin, end);
}

inline bool Parser::finish_value(ValueKind kind, StringStyle style,
                                 Position begin, Position end) noexcept {
    if (frames_count_ == 0) {
        if (bind_target_ == no_node) {
            fail(ErrorCode::invalid_value, {begin, end});
            return false;
        }
        if (!bind_and_emit(bind_target_, kind, style, bind_statement_begin_,
                           bind_key_span_, begin, end)) {
            return false;
        }
        bind_target_ = no_node;
        mode_ = Mode::top_after;
        return true;
    }

    Frame& frame = top_frame();
    if (frame.inline_table) {
        if (bind_target_ != no_node &&
            !bind_and_emit(bind_target_, kind, style, bind_statement_begin_,
                           bind_key_span_, begin, end)) {
            return false;
        }
        bind_target_ = no_node;
        mode_ = Mode::inline_after_value;
    } else {
        bind_target_ = no_node;
        mode_ = Mode::array_after;
    }
    return true;
}

inline bool Parser::start_array(Position begin) noexcept {
    Frame frame;
    frame.inline_table = false;
    frame.owner = bind_target_;
    frame.saved_current = current_table_;
    frame.owner_key_span = bind_key_span_;
    frame.owner_begin = bind_statement_begin_;
    frame.value_begin = begin;
    push_frame(frame);
    if (failed_) {
        return false;
    }
    bind_target_ = no_node;
    mode_ = Mode::array_value;
    return true;
}

inline bool Parser::start_inline_table(Position begin) noexcept {
    const std::uint32_t arena_mark = static_cast<std::uint32_t>(storage_used_);
    Frame frame;
    frame.inline_table = true;
    frame.owner = bind_target_;
    frame.saved_current = current_table_;
    frame.owner_key_span = bind_key_span_;
    frame.owner_begin = bind_statement_begin_;
    frame.value_begin = begin;
    frame.after_comma = false;

    std::uint32_t root = bind_target_;
    if (root != no_node) {
        Node* n = node(root);
        n->kind = static_cast<std::uint8_t>(NodeKind::table);
        n->flags |= inline_table;
    } else {
        frame.reclaim_arena = true;
        frame.arena_mark = arena_mark;
        root = alloc_node(no_node, 0, 0, NodeKind::table, inline_table);
        if (root == no_node) {
            return false;
        }
    }
    push_frame(frame);
    if (failed_) {
        return false;
    }
    current_table_ = root;
    bind_target_ = no_node;
    mode_ = Mode::inline_key_start;
    return true;
}

inline bool Parser::complete_container(ValueKind kind, Position begin,
                                       Position end) noexcept {
    if (frames_count_ == 0) {
        fail(ErrorCode::unexpected_character, {begin, end});
        return false;
    }
    const Frame frame = frames_[--frames_count_];
    current_table_ = frame.saved_current;
    if (frame.owner != no_node) {
        if (!bind_and_emit(frame.owner, kind, StringStyle::none,
                           frame.owner_begin, frame.owner_key_span, begin,
                           end)) {
            return false;
        }
    }
    if (frame.reclaim_arena) {
        storage_used_ = frame.arena_mark;
    }
    bind_target_ = no_node;
    if (frames_count_ == 0) {
        mode_ = Mode::top_after;
    } else if (top_frame().inline_table) {
        mode_ = Mode::inline_after_value;
    } else {
        mode_ = Mode::array_after;
    }
    return true;
}

inline bool Parser::bind_and_emit(std::uint32_t target, ValueKind kind,
                                  StringStyle style,
                                  Position statement_begin,
                                  SourceSpan key_span, Position value_begin,
                                  Position value_end) noexcept {
    Node* n = node(target);
    if (kind == ValueKind::inline_table) {
        n->kind = static_cast<std::uint8_t>(NodeKind::table);
        n->flags |= inline_table | value_bound;
    } else {
        n->kind = static_cast<std::uint8_t>(NodeKind::value);
        n->flags |= value_bound;
    }
    if (!build_path(target)) {
        return false;
    }

    Event event;
    event.kind = EventKind::key_value;
    event.value_kind = kind;
    event.string_style = style;
    event.span = {statement_begin, value_end};
    event.key_span = key_span;
    event.value_span = {value_begin, value_end};
    event.path = std::span<const std::string_view>(path_views_,
                                                   path_depth_);
    if (kind != ValueKind::string && kind != ValueKind::array &&
        kind != ValueKind::inline_table) {
        event.value_text = token_view();
    }
    callback_event(event);
    return true;
}

inline bool Parser::emit_table(std::uint32_t target, bool array_table,
                               SourceSpan span, SourceSpan key_span) noexcept {
    if (!build_path(target)) {
        return false;
    }
    Event event;
    event.kind = array_table ? EventKind::array_table : EventKind::table;
    event.span = span;
    event.key_span = key_span;
    event.path = std::span<const std::string_view>(path_views_,
                                                   path_depth_);
    callback_event(event);
    return true;
}

inline bool Parser::build_path(std::uint32_t target) noexcept {
    path_depth_ = 0;
    if (!callback_) {
        return true;
    }

    std::array<std::uint32_t, max_path_depth> nodes{};
    std::uint16_t count = 0;
    std::uint32_t id = target;
    while (id != no_node && id != root_) {
        const Node* n = node(id);
        const bool anonymous =
            n->parent == no_node && n->key_length == 0;
        if ((n->flags & array_element) == 0 && !anonymous) {
            if (count >= max_path_depth) {
                fail(ErrorCode::memory_limit, {position_, position_});
                return false;
            }
            nodes[count++] = id;
        }
        id = n->parent;
    }
    for (std::uint16_t i = 0; i < count; ++i) {
        path_views_[i] = key_view(*node(nodes[count - 1u - i]));
    }
    path_depth_ = count;
    return true;
}

inline void Parser::callback_event(const Event& event) noexcept {
    if (callback_) {
        callback_(event);
    }
}

inline bool Parser::resolve_header(bool array_header,
                                   SourceSpan error_span) noexcept {
    std::uint32_t table = root_;
    for (std::uint16_t i = 0; i + 1u < statement_depth_; ++i) {
        const std::uint32_t offset = statement_key_offsets_[i];
        const std::uint32_t length = statement_key_lengths_[i];
        std::uint32_t child = find_child(table, offset, length);
        if (child == no_node) {
            child = create_table(table, offset, length, header_implicit);
            if (child == no_node) {
                return false;
            }
            table = child;
            continue;
        }
        const Node* n = node(child);
        if (n->kind == static_cast<std::uint8_t>(NodeKind::array_table)) {
            if (n->array_current == no_node) {
                fail(ErrorCode::table_redefinition, error_span);
                return false;
            }
            table = n->array_current;
        } else if (n->kind == static_cast<std::uint8_t>(NodeKind::table)) {
            if ((n->flags & inline_table) != 0) {
                fail(ErrorCode::table_redefinition, error_span);
                return false;
            }
            table = child;
        } else {
            fail(ErrorCode::dotted_key_conflict, error_span);
            return false;
        }
    }

    const std::uint16_t last = statement_depth_ - 1u;
    const std::uint32_t offset = statement_key_offsets_[last];
    const std::uint32_t length = statement_key_lengths_[last];
    std::uint32_t child = find_child(table, offset, length);
    if (!array_header) {
        if (child == no_node) {
            child = create_table(table, offset, length, explicit_table);
            if (child == no_node) {
                return false;
            }
        } else {
            Node* n = node(child);
            if (n->kind != static_cast<std::uint8_t>(NodeKind::table)) {
                fail(ErrorCode::table_redefinition, error_span);
                return false;
            }
            if ((n->flags & inline_table) != 0 ||
                (n->flags & explicit_table) != 0) {
                fail(ErrorCode::table_redefinition, error_span);
                return false;
            }
            if ((n->flags & dotted_implicit) != 0) {
                fail(ErrorCode::dotted_key_conflict, error_span);
                return false;
            }
            n->flags = static_cast<std::uint8_t>(
                (n->flags | explicit_table) & ~header_implicit);
        }
        current_table_ = child;
        return true;
    }

    if (child == no_node) {
        child = alloc_node(table, offset, length, NodeKind::array_table, 0);
        if (child == no_node) {
            return false;
        }
        link_child(table, child);
    } else if (node(child)->kind !=
               static_cast<std::uint8_t>(NodeKind::array_table)) {
        fail(ErrorCode::table_redefinition, error_span);
        return false;
    }
    Node* array = node(child);
    const std::uint32_t element =
        alloc_node(child, 0, 0, NodeKind::table, array_element);
    if (element == no_node) {
        return false;
    }
    array->array_current = element;
    current_table_ = element;
    return true;
}

inline bool Parser::finish_header(bool array_header, Position begin,
                                  Position end) noexcept {
    if (statement_depth_ == 0) {
        fail(ErrorCode::invalid_quoted_key, {begin, end});
        return false;
    }
    const SourceSpan error_span{begin, end};
    if (!resolve_header(array_header, error_span)) {
        return false;
    }
    std::uint32_t event_target = current_table_;
    if (array_header) {
        // The array container is the last path key, not its element.
        std::uint32_t table = root_;
        for (std::uint16_t i = 0; i + 1u < statement_depth_; ++i) {
            std::uint32_t child =
                find_child(table, statement_key_offsets_[i],
                           statement_key_lengths_[i]);
            const Node* n = node(child);
            table = n->kind == static_cast<std::uint8_t>(NodeKind::array_table)
                        ? n->array_current
                        : child;
        }
        event_target =
            find_child(table, statement_key_offsets_[statement_depth_ - 1u],
                       statement_key_lengths_[statement_depth_ - 1u]);
    }

    const SourceSpan key_span{statement_begin_, statement_key_end_};
    const SourceSpan full_span{header_begin_, end};
    if (!emit_table(event_target, array_header, full_span, key_span)) {
        return false;
    }
    reset_statement();
    mode_ = Mode::top_after;
    return true;
}

} // namespace detail

using Parser = detail::Parser;
using StreamingParser = Parser;
using StreamingTomlParser = Parser;

static_assert(sizeof(Parser) <= memory_budget,
              "Parser retained state must fit in 64 KiB");

} // namespace toml_stream
