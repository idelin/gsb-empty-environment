#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace gsb::lex {

inline constexpr std::size_t kDefaultBranchCount = 64;
inline constexpr std::size_t kDefaultCheckpointCapacity = 64;
inline constexpr std::size_t kStatePoolByteLimit = 128ULL * 1024;
inline constexpr std::uint8_t kInvalidBranchId = 0xFF;

enum class LexStatus : std::uint8_t {
    Ok = 0,
    Partial = 1,
    Rejected = 2,
};

enum class LexError : std::uint8_t {
    None = 0,
    InvalidUtf8Lead,
    InvalidUtf8Continuation,
    TruncatedUtf8,
    IllegalControlCharacter,
    UnterminatedString,
    InvalidEscapeSequence,
    UnterminatedUnicodeEscape,
    UnterminatedComment,
    MalformedNumber,
};

enum class Mode : std::uint8_t {
    Normal = 0,
    Slash,
    Identifier,
    Number,
    String,
    StringEscape,
    StringOctal,
    StringHex,
    StringUnicode,
    LineComment,
    BlockComment,
    BlockCommentStar,
    Rejected,
};

enum class NumberPhase : std::uint8_t {
    None = 0,
    LeadingZero,
    HexPrefix,
    HexDigits,
    HexDot,
    HexFraction,
    HexExpMarker,
    HexExpSign,
    HexExpDigits,
    DecDigits,
    DecDot,
    DecFraction,
    DecExpMarker,
    DecExpSign,
    DecExpDigits,
    OctalDigits,
    BinPrefix,
    BinDigits,
    LeadingDot,
    Suffix,
};

struct LexerState {
    Mode mode = Mode::Normal;
    LexError error = LexError::None;
    std::uint8_t utf8_expected = 0;
    std::uint8_t utf8_have = 0;
    NumberPhase number_phase = NumberPhase::None;
    std::uint8_t number_flags = 0;
    std::uint8_t escape_count = 0;
    std::uint8_t escape_required = 0;
    std::uint32_t utf8_value = 0;
    std::uint32_t reserved = 0;
    std::uint64_t byte_count = 0;

    friend bool operator==(const LexerState&, const LexerState&) = default;
};

static_assert(std::is_trivially_copyable_v<LexerState>);
static_assert(sizeof(LexerState) == 24);

struct AdvanceResult {
    LexStatus status = LexStatus::Ok;
    LexError error = LexError::None;
    std::size_t bytes_processed = 0;
};

struct Verdict {
    LexStatus status;
    LexError error;
};

struct Checkpoint {
    std::uint8_t branch = kInvalidBranchId;
    std::uint8_t slot = 0xFF;
    bool valid = false;
};

inline constexpr std::uint8_t kNumberHasIntegerDigit = 1U << 0;
inline constexpr std::uint8_t kNumberHasFractionDigit = 1U << 1;
inline constexpr std::uint8_t kNumberHasExponentDigit = 1U << 2;
inline constexpr std::uint8_t kNumberHasDot = 1U << 3;

inline constexpr bool is_ascii_whitespace(std::uint8_t byte) noexcept {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' ||
           byte == '\v' || byte == '\f';
}

inline constexpr bool is_ascii_digit(std::uint8_t byte) noexcept {
    return byte >= '0' && byte <= '9';
}

inline constexpr bool is_hex_digit(std::uint8_t byte) noexcept {
    return is_ascii_digit(byte) || (byte >= 'a' && byte <= 'f') ||
           (byte >= 'A' && byte <= 'F');
}

inline constexpr bool is_ascii_alpha(std::uint8_t byte) noexcept {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
}

inline constexpr bool is_identifier_continue(std::uint8_t byte) noexcept {
    return is_ascii_alpha(byte) || is_ascii_digit(byte) || byte == '_' ||
           byte == '$';
}

inline constexpr bool is_valid_utf8_lead(std::uint8_t byte) noexcept {
    return (byte >= 0xC2 && byte <= 0xDF) || (byte >= 0xE0 && byte <= 0xEF) ||
           (byte >= 0xF0 && byte <= 0xF4);
}

inline void reject_state(LexerState& state, LexError error) noexcept {
    state.mode = Mode::Rejected;
    state.error = error;
}

enum class Utf8Action : std::uint8_t {
    Ascii,
    Pending,
    Complete,
    Invalid,
};

inline Utf8Action feed_utf8(LexerState& state, std::uint8_t byte) noexcept {
    if (state.utf8_expected == 0) {
        if (byte < 0x80) {
            return Utf8Action::Ascii;
        }

        std::uint8_t expected = 0;
        std::uint32_t value = 0;
        if (byte >= 0xC2 && byte <= 0xDF) {
            expected = 1;
            value = static_cast<std::uint32_t>(byte & 0x1F);
        } else if (byte >= 0xE0 && byte <= 0xEF) {
            expected = 2;
            value = static_cast<std::uint32_t>(byte & 0x0F);
            if (byte == 0xE0) {
                value = 0;
            } else if (byte == 0xED) {
                value = 13;
            }
        } else if (byte >= 0xF0 && byte <= 0xF4) {
            expected = 3;
            value = static_cast<std::uint32_t>(byte & 0x07);
            if (byte == 0xF0) {
                value = 0;
            } else if (byte == 0xF4) {
                value = 4;
            }
        } else {
            return Utf8Action::Invalid;
        }

        state.utf8_expected = expected;
        state.utf8_have = 0;
        state.utf8_value = value;
        return Utf8Action::Pending;
    }

    if (byte < 0x80 || byte > 0xBF) {
        return Utf8Action::Invalid;
    }

    if (state.utf8_have == 0) {
        if (state.utf8_expected == 2 && state.utf8_value == 0 && byte < 0xA0) {
            return Utf8Action::Invalid;
        }
        if (state.utf8_expected == 2 && state.utf8_value == 13 && byte > 0x9F) {
            return Utf8Action::Invalid;
        }
        if (state.utf8_expected == 3 && state.utf8_value == 0 && byte < 0x90) {
            return Utf8Action::Invalid;
        }
        if (state.utf8_expected == 3 && state.utf8_value == 4 && byte > 0x8F) {
            return Utf8Action::Invalid;
        }
    }

    state.utf8_value = (state.utf8_value << 6) | static_cast<std::uint32_t>(byte & 0x3F);
    ++state.utf8_have;

    if (state.utf8_have == state.utf8_expected) {
        state.utf8_expected = 0;
        state.utf8_have = 0;
        return Utf8Action::Complete;
    }
    return Utf8Action::Pending;
}

inline constexpr bool number_end_accepts(const LexerState& state) noexcept {
    switch (state.number_phase) {
    case NumberPhase::LeadingZero:
    case NumberPhase::OctalDigits:
    case NumberPhase::DecDigits:
    case NumberPhase::DecDot:
    case NumberPhase::DecFraction:
    case NumberPhase::DecExpDigits:
    case NumberPhase::HexDigits:
    case NumberPhase::HexDot:
    case NumberPhase::HexFraction:
    case NumberPhase::HexExpDigits:
    case NumberPhase::BinDigits:
    case NumberPhase::Suffix:
    case NumberPhase::LeadingDot:
        return true;
    case NumberPhase::None:
    case NumberPhase::HexPrefix:
    case NumberPhase::HexExpMarker:
    case NumberPhase::HexExpSign:
    case NumberPhase::DecExpMarker:
    case NumberPhase::DecExpSign:
    case NumberPhase::BinPrefix:
        return false;
    }
    return false;
}

inline constexpr LexStatus current_status(const LexerState& state) noexcept {
    if (state.mode == Mode::Rejected || state.error != LexError::None) {
        return LexStatus::Rejected;
    }
    if (state.utf8_expected != 0) {
        return LexStatus::Partial;
    }

    switch (state.mode) {
    case Mode::String:
    case Mode::StringEscape:
    case Mode::StringOctal:
    case Mode::StringHex:
    case Mode::StringUnicode:
    case Mode::BlockComment:
    case Mode::BlockCommentStar:
        return LexStatus::Partial;
    case Mode::Number:
        return number_end_accepts(state) ? LexStatus::Ok : LexStatus::Partial;
    case Mode::Normal:
    case Mode::Slash:
    case Mode::Identifier:
    case Mode::LineComment:
    case Mode::Rejected:
        return LexStatus::Ok;
    }
    return LexStatus::Partial;
}

inline constexpr Verdict finish(const LexerState& state) noexcept {
    if (state.mode == Mode::Rejected || state.error != LexError::None) {
        return {LexStatus::Rejected, state.error};
    }
    if (state.utf8_expected != 0) {
        return {LexStatus::Rejected, LexError::TruncatedUtf8};
    }

    switch (state.mode) {
    case Mode::Normal:
    case Mode::Slash:
    case Mode::Identifier:
    case Mode::LineComment:
        return {LexStatus::Ok, LexError::None};
    case Mode::Number:
        if (number_end_accepts(state)) {
            return {LexStatus::Ok, LexError::None};
        }
        return {LexStatus::Rejected, LexError::MalformedNumber};
    case Mode::String:
        return {LexStatus::Rejected, LexError::UnterminatedString};
    case Mode::StringEscape:
        return {LexStatus::Rejected, LexError::InvalidEscapeSequence};
    case Mode::StringOctal:
    case Mode::StringHex:
        return {LexStatus::Rejected, LexError::UnterminatedString};
    case Mode::StringUnicode:
        return {LexStatus::Rejected, LexError::UnterminatedUnicodeEscape};
    case Mode::BlockComment:
    case Mode::BlockCommentStar:
        return {LexStatus::Rejected, LexError::UnterminatedComment};
    case Mode::Rejected:
        return {LexStatus::Rejected, LexError::None};
    }
    return {LexStatus::Rejected, LexError::MalformedNumber};
}
inline void handle_ascii(LexerState& state, std::uint8_t byte) noexcept;

inline void handle_number(LexerState& state, std::uint8_t byte) noexcept {
    auto finish_number_and_dispatch = [&](std::uint8_t delimiter) noexcept {
        state.mode = Mode::Normal;
        handle_ascii(state, delimiter);
    };

    switch (state.number_phase) {
    case NumberPhase::LeadingZero:
        if (byte == 'x' || byte == 'X') {
            state.number_phase = NumberPhase::HexPrefix;
            return;
        }
        if (byte == 'b' || byte == 'B') {
            state.number_phase = NumberPhase::BinPrefix;
            return;
        }
        if (byte == '.') {
            state.number_phase = NumberPhase::DecDot;
            state.number_flags |= kNumberHasDot | kNumberHasIntegerDigit;
            return;
        }
        if (byte == 'e' || byte == 'E') {
            state.number_phase = NumberPhase::DecExpMarker;
            return;
        }
        if (byte >= '0' && byte <= '7') {
            state.number_phase = NumberPhase::OctalDigits;
            return;
        }
        if (byte == '8' || byte == '9') {
            reject_state(state, LexError::MalformedNumber);
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::OctalDigits:
        if (byte >= '0' && byte <= '7') {
            return;
        }
        if (is_ascii_digit(byte)) {
            reject_state(state, LexError::MalformedNumber);
            return;
        }
        if (byte == '.') {
            state.number_phase = NumberPhase::DecDot;
            state.number_flags |= kNumberHasDot | kNumberHasIntegerDigit;
            return;
        }
        if (byte == 'e' || byte == 'E') {
            state.number_phase = NumberPhase::DecExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::HexPrefix:
        if (is_hex_digit(byte)) {
            state.number_phase = NumberPhase::HexDigits;
            state.number_flags |= kNumberHasIntegerDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::HexDigits:
        if (is_hex_digit(byte)) {
            return;
        }
        if (byte == '.') {
            state.number_phase = NumberPhase::HexDot;
            state.number_flags |= kNumberHasDot | kNumberHasIntegerDigit;
            return;
        }
        if (byte == 'p' || byte == 'P') {
            state.number_phase = NumberPhase::HexExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::HexDot:
        if (is_hex_digit(byte)) {
            state.number_phase = NumberPhase::HexFraction;
            state.number_flags |= kNumberHasFractionDigit;
            return;
        }
        if (byte == 'p' || byte == 'P') {
            state.number_phase = NumberPhase::HexExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::HexFraction:
        if (is_hex_digit(byte)) {
            return;
        }
        if (byte == 'p' || byte == 'P') {
            state.number_phase = NumberPhase::HexExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::HexExpMarker:
        if (byte == '+' || byte == '-') {
            state.number_phase = NumberPhase::HexExpSign;
            return;
        }
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::HexExpDigits;
            state.number_flags |= kNumberHasExponentDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::HexExpSign:
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::HexExpDigits;
            state.number_flags |= kNumberHasExponentDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::HexExpDigits:
        if (is_ascii_digit(byte)) {
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::DecDigits:
        if (is_ascii_digit(byte)) {
            return;
        }
        if (byte == '.') {
            state.number_phase = NumberPhase::DecDot;
            state.number_flags |= kNumberHasDot | kNumberHasIntegerDigit;
            return;
        }
        if (byte == 'e' || byte == 'E') {
            state.number_phase = NumberPhase::DecExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::DecDot:
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::DecFraction;
            state.number_flags |= kNumberHasFractionDigit;
            return;
        }
        if (byte == 'e' || byte == 'E') {
            state.number_phase = NumberPhase::DecExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::DecFraction:
        if (is_ascii_digit(byte)) {
            return;
        }
        if (byte == 'e' || byte == 'E') {
            state.number_phase = NumberPhase::DecExpMarker;
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::DecExpMarker:
        if (byte == '+' || byte == '-') {
            state.number_phase = NumberPhase::DecExpSign;
            return;
        }
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::DecExpDigits;
            state.number_flags |= kNumberHasExponentDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::DecExpSign:
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::DecExpDigits;
            state.number_flags |= kNumberHasExponentDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::DecExpDigits:
        if (is_ascii_digit(byte)) {
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::BinPrefix:
        if (byte == '0' || byte == '1') {
            state.number_phase = NumberPhase::BinDigits;
            state.number_flags |= kNumberHasIntegerDigit;
            return;
        }
        reject_state(state, LexError::MalformedNumber);
        return;

    case NumberPhase::BinDigits:
        if (byte == '0' || byte == '1') {
            return;
        }
        if (is_identifier_continue(byte)) {
            state.number_phase = NumberPhase::Suffix;
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::LeadingDot:
        if (is_ascii_digit(byte)) {
            state.number_phase = NumberPhase::DecFraction;
            state.number_flags |= kNumberHasFractionDigit;
            return;
        }
        state.mode = Mode::Normal;
        handle_ascii(state, byte);
        return;

    case NumberPhase::Suffix:
        if (is_identifier_continue(byte)) {
            return;
        }
        finish_number_and_dispatch(byte);
        return;

    case NumberPhase::None:
        reject_state(state, LexError::MalformedNumber);
        return;
    }
}

inline void handle_ascii(LexerState& state, std::uint8_t byte) noexcept {
    switch (state.mode) {
    case Mode::Normal:
        if (is_ascii_whitespace(byte)) {
            return;
        }
        if (byte == '/') {
            state.mode = Mode::Slash;
            return;
        }
        if (byte == '"') {
            state.mode = Mode::String;
            state.escape_count = 0;
            state.escape_required = 0;
            return;
        }
        if (is_ascii_alpha(byte) || byte == '_' || byte == '$') {
            state.mode = Mode::Identifier;
            return;
        }
        if (is_ascii_digit(byte)) {
            state.mode = Mode::Number;
            state.number_flags = 0;
            state.escape_count = 0;
            state.escape_required = 0;
            if (byte == '0') {
                state.number_phase = NumberPhase::LeadingZero;
            } else {
                state.number_phase = NumberPhase::DecDigits;
                state.number_flags |= kNumberHasIntegerDigit;
            }
            return;
        }
        if (byte == '.') {
            state.mode = Mode::Number;
            state.number_phase = NumberPhase::LeadingDot;
            state.number_flags = 0;
            return;
        }
        if (byte < 0x20 || byte == 0x7F) {
            reject_state(state, LexError::IllegalControlCharacter);
            return;
        }
        return;

    case Mode::Slash:
        if (byte == '/') {
            state.mode = Mode::LineComment;
            return;
        }
        if (byte == '*') {
            state.mode = Mode::BlockComment;
            return;
        }
        state.mode = Mode::Normal;
        handle_ascii(state, byte);
        return;

    case Mode::Identifier:
        if (is_identifier_continue(byte)) {
            return;
        }
        state.mode = Mode::Normal;
        handle_ascii(state, byte);
        return;

    case Mode::Number:
        handle_number(state, byte);
        return;

    case Mode::String:
        if (byte == '"') {
            state.mode = Mode::Normal;
            return;
        }
        if (byte == '\\') {
            state.mode = Mode::StringEscape;
            state.escape_count = 0;
            state.escape_required = 0;
            return;
        }
        if (byte == '\n') {
            reject_state(state, LexError::UnterminatedString);
            return;
        }
        if (byte != '\t' && (byte < 0x20 || byte == 0x7F)) {
            reject_state(state, LexError::IllegalControlCharacter);
            return;
        }
        return;

    case Mode::StringEscape:
        if (byte == 'n' || byte == 't' || byte == 'r' || byte == 'b' ||
            byte == 'f' || byte == 'v' || byte == 'a' || byte == '\\' ||
            byte == '"' || byte == '\'' || byte == '?') {
            state.mode = Mode::String;
            state.escape_count = 0;
            state.escape_required = 0;
            return;
        }
        if (byte >= '0' && byte <= '7') {
            state.mode = Mode::StringOctal;
            state.escape_count = 1;
            return;
        }
        if (byte == 'x') {
            state.mode = Mode::StringHex;
            state.escape_count = 0;
            return;
        }
        if (byte == 'u') {
            state.mode = Mode::StringUnicode;
            state.escape_required = 4;
            state.escape_count = 0;
            return;
        }
        if (byte == 'U') {
            state.mode = Mode::StringUnicode;
            state.escape_required = 8;
            state.escape_count = 0;
            return;
        }
        if (byte == '\n') {
            state.mode = Mode::String;
            state.escape_count = 0;
            state.escape_required = 0;
            return;
        }
        if (byte == '\r') {
            return;
        }
        state.mode = Mode::String;
        state.escape_count = 0;
        state.escape_required = 0;
        return;

    case Mode::StringOctal:
        if (byte >= '0' && byte <= '7' && state.escape_count < 3) {
            ++state.escape_count;
            return;
        }
        state.mode = Mode::String;
        handle_ascii(state, byte);
        return;

    case Mode::StringHex:
        if (is_hex_digit(byte)) {
            state.escape_count = 1;
            return;
        }
        if (state.escape_count == 0) {
            reject_state(state, LexError::InvalidEscapeSequence);
            return;
        }
        state.mode = Mode::String;
        handle_ascii(state, byte);
        return;

    case Mode::StringUnicode:
        if (is_hex_digit(byte) && state.escape_count < state.escape_required) {
            ++state.escape_count;
            if (state.escape_count == state.escape_required) {
                state.mode = Mode::String;
                state.escape_count = 0;
                state.escape_required = 0;
            }
            return;
        }
        reject_state(state, LexError::UnterminatedUnicodeEscape);
        return;

    case Mode::LineComment:
        if (byte == '\n' || byte == '\r') {
            state.mode = Mode::Normal;
        }
        return;

    case Mode::BlockComment:
        if (byte == '*') {
            state.mode = Mode::BlockCommentStar;
        }
        return;

    case Mode::BlockCommentStar:
        if (byte == '/') {
            state.mode = Mode::Normal;
        } else if (byte == '*') {
            state.mode = Mode::BlockCommentStar;
        } else {
            state.mode = Mode::BlockComment;
        }
        return;

    case Mode::Rejected:
        return;
    }
}
inline void begin_utf8_sequence(LexerState& state) noexcept {
    switch (state.mode) {
    case Mode::Normal:
    case Mode::Slash:
        state.mode = Mode::Identifier;
        state.number_phase = NumberPhase::None;
        return;
    case Mode::Number:
        state.number_phase = NumberPhase::Suffix;
        return;
    case Mode::BlockCommentStar:
        state.mode = Mode::BlockComment;
        return;
    case Mode::StringHex:
    case Mode::StringUnicode:
    case Mode::StringOctal:
        reject_state(state, LexError::InvalidEscapeSequence);
        return;
    case Mode::Identifier:
    case Mode::String:
    case Mode::StringEscape:
    case Mode::LineComment:
    case Mode::BlockComment:
    case Mode::Rejected:
        return;
    }
}

inline void complete_utf8_sequence(LexerState& state) noexcept {
    switch (state.mode) {
    case Mode::StringEscape:
        state.mode = Mode::String;
        state.escape_count = 0;
        state.escape_required = 0;
        return;
    case Mode::BlockCommentStar:
        state.mode = Mode::BlockComment;
        return;
    case Mode::Normal:
        state.mode = Mode::Identifier;
        return;
    case Mode::Identifier:
    case Mode::Number:
    case Mode::String:
    case Mode::StringHex:
    case Mode::StringUnicode:
    case Mode::StringOctal:
    case Mode::LineComment:
    case Mode::BlockComment:
    case Mode::Slash:
    case Mode::Rejected:
        return;
    }
}

inline void step_byte(LexerState& state, std::uint8_t byte) noexcept {
    if (state.mode == Mode::Rejected) {
        return;
    }

    if (byte >= 0x80 && state.utf8_expected == 0) {
        if (!is_valid_utf8_lead(byte)) {
            reject_state(state, LexError::InvalidUtf8Lead);
            return;
        }
        begin_utf8_sequence(state);
        if (state.mode == Mode::Rejected) {
            return;
        }
    }

    const Utf8Action utf8_action = feed_utf8(state, byte);
    if (utf8_action == Utf8Action::Invalid) {
        reject_state(state,
                    state.utf8_expected != 0 ? LexError::InvalidUtf8Continuation
                                              : LexError::InvalidUtf8Lead);
        return;
    }
    if (utf8_action == Utf8Action::Pending) {
        return;
    }
    if (utf8_action == Utf8Action::Complete) {
        complete_utf8_sequence(state);
        return;
    }

    handle_ascii(state, byte);
}

inline AdvanceResult advance_bytes(LexerState& state, const std::uint8_t* data,
                                  std::size_t length) noexcept {
    if (data == nullptr) {
        return {current_status(state), state.error, 0};
    }

    for (std::size_t index = 0; index < length; ++index) {
        step_byte(state, data[index]);
    }
    state.byte_count += length;
    return {current_status(state), state.error, length};
}

inline AdvanceResult advance(LexerState& state, std::string_view fragment) noexcept {
    return advance_bytes(state, reinterpret_cast<const std::uint8_t*>(fragment.data()),
                         fragment.size());
}

inline AdvanceResult advance(LexerState& state,
                            std::span<const std::uint8_t> fragment) noexcept {
    return advance_bytes(state, fragment.data(), fragment.size());
}

inline AdvanceResult advance(LexerState& state,
                            std::span<const std::byte> fragment) noexcept {
    return advance_bytes(state, reinterpret_cast<const std::uint8_t*>(fragment.data()),
                         fragment.size());
}

class LexicalMachine {
public:
    LexicalMachine() = default;
    explicit LexicalMachine(LexerState state) noexcept : state_(state) {}

    AdvanceResult advance(std::string_view fragment) noexcept {
        return gsb::lex::advance(state_, fragment);
    }

    AdvanceResult advance(std::span<const std::uint8_t> fragment) noexcept {
        return gsb::lex::advance(state_, fragment);
    }

    AdvanceResult advance(std::span<const std::byte> fragment) noexcept {
        return gsb::lex::advance(state_, fragment);
    }

    [[nodiscard]] Verdict finish() const noexcept {
        return gsb::lex::finish(state_);
    }

    [[nodiscard]] const LexerState& state() const noexcept {
        return state_;
    }

    void reset() noexcept {
        state_ = LexerState{};
    }

    void restore(LexerState state) noexcept {
        state_ = state;
    }

private:
    LexerState state_{};
};
template <std::size_t BranchCount = kDefaultBranchCount,
          std::size_t CheckpointCapacity = kDefaultCheckpointCapacity>
class StatePool {
    static_assert(BranchCount > 0 && BranchCount <= 255);
    static_assert(CheckpointCapacity > 0 && CheckpointCapacity <= 255);

    struct Branch {
        LexerState current{};
        std::array<LexerState, CheckpointCapacity> checkpoints{};
        std::uint8_t checkpoint_depth = 0;
        bool active = false;
    };

    std::array<Branch, BranchCount> branches_{};

public:
    static constexpr std::size_t branch_count = BranchCount;
    static constexpr std::size_t checkpoint_capacity = CheckpointCapacity;
    static constexpr std::size_t pool_bytes = sizeof(StatePool);

    static_assert(sizeof(Branch) * BranchCount <= kStatePoolByteLimit,
                  "StatePool resident storage exceeds 128 KiB");

    [[nodiscard]] std::uint8_t acquire() noexcept {
        for (std::uint8_t id = 0; id < BranchCount; ++id) {
            if (!branches_[id].active) {
                branches_[id] = Branch{};
                branches_[id].active = true;
                return id;
            }
        }
        return kInvalidBranchId;
    }

    void release(std::uint8_t id) noexcept {
        if (id < BranchCount) {
            branches_[id] = Branch{};
        }
    }

    [[nodiscard]] bool active(std::uint8_t id) const noexcept {
        return id < BranchCount && branches_[id].active;
    }

    [[nodiscard]] LexerState& state(std::uint8_t id) noexcept {
        return branches_[id].current;
    }

    [[nodiscard]] const LexerState& state(std::uint8_t id) const noexcept {
        return branches_[id].current;
    }

    [[nodiscard]] std::uint8_t checkpoint_depth(std::uint8_t id) const noexcept {
        return id < BranchCount ? branches_[id].checkpoint_depth : 0;
    }

    [[nodiscard]] Checkpoint save_checkpoint(std::uint8_t id) noexcept {
        if (!active(id) || branches_[id].checkpoint_depth >= CheckpointCapacity) {
            return Checkpoint{};
        }

        Branch& branch = branches_[id];
        const std::uint8_t slot = branch.checkpoint_depth;
        branch.checkpoints[slot] = branch.current;
        ++branch.checkpoint_depth;
        return Checkpoint{id, slot, true};
    }

    bool rollback(const Checkpoint& checkpoint) noexcept {
        if (!checkpoint.valid || checkpoint.branch >= BranchCount ||
            checkpoint.slot >= CheckpointCapacity) {
            return false;
        }

        Branch& branch = branches_[checkpoint.branch];
        if (!branch.active || checkpoint.slot >= branch.checkpoint_depth) {
            return false;
        }

        branch.current = branch.checkpoints[checkpoint.slot];
        branch.checkpoint_depth = static_cast<std::uint8_t>(checkpoint.slot + 1);
        return true;
    }

    bool rollback_latest(std::uint8_t id) noexcept {
        if (!active(id) || branches_[id].checkpoint_depth == 0) {
            return false;
        }
        const Checkpoint checkpoint{
            id, static_cast<std::uint8_t>(branches_[id].checkpoint_depth - 1), true};
        return rollback(checkpoint);
    }

    void clear_checkpoints(std::uint8_t id) noexcept {
        if (id < BranchCount) {
            branches_[id].checkpoint_depth = 0;
        }
    }
};

using LexicalConstraintStateMachine = LexicalMachine;
using DraftBranchPool = StatePool<kDefaultBranchCount, kDefaultCheckpointCapacity>;

}  // namespace gsb::lex
