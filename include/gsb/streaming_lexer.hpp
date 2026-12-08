#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gsb::lex {

inline constexpr std::size_t kStreamingStagingLimitBytes = 16U * 1024U;
inline constexpr std::size_t kMaxRawDelimiterBytes = 16U;

struct SourcePosition {
    std::uint64_t offset = 0;
    std::uint32_t line = 1;
    std::uint32_t column = 1;

    bool operator==(const SourcePosition&) const = default;
};

struct SourceSpan {
    SourcePosition start;
    SourcePosition end;

    bool operator==(const SourceSpan&) const = default;
};

enum class TokenKind : std::uint8_t {
    EndOfFile,
    Whitespace,
    LineComment,
    BlockComment,
    Identifier,
    Keyword,
    Number,
    StringLiteral,
    CharacterLiteral,
    RawStringLiteral,
    Punctuator,
    Error,
};

struct Token {
    TokenKind kind = TokenKind::Error;
    std::string text;
    SourceSpan span;
    bool directiveStart = false;
    bool terminated = true;
    std::string rawDelimiter;
    std::string diagnostic;

    bool operator==(const Token&) const = default;
};

struct LexerOptions {
    bool emitWhitespace = false;
    bool emitComments = true;
    bool classifyKeywords = true;
    bool allowDollarIdentifier = true;
};

struct LexerMemoryStats {
    std::size_t delimiterBytes = 0;
    std::size_t matcherPatternBytes = 0;
    std::size_t failureTableBytes = 0;
    std::size_t currentTokenBytes = 0;
    std::size_t retainedCompletedTokens = 0;

    std::size_t speculativeStagingBytes() const noexcept {
        return delimiterBytes + matcherPatternBytes + failureTableBytes;
    }
};

inline const char* tokenKindName(TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::EndOfFile: return "EndOfFile";
    case TokenKind::Whitespace: return "Whitespace";
    case TokenKind::LineComment: return "LineComment";
    case TokenKind::BlockComment: return "BlockComment";
    case TokenKind::Identifier: return "Identifier";
    case TokenKind::Keyword: return "Keyword";
    case TokenKind::Number: return "Number";
    case TokenKind::StringLiteral: return "StringLiteral";
    case TokenKind::CharacterLiteral: return "CharacterLiteral";
    case TokenKind::RawStringLiteral: return "RawStringLiteral";
    case TokenKind::Punctuator: return "Punctuator";
    case TokenKind::Error: return "Error";
    }
    return "Unknown";
}

inline bool isAsciiWhitespace(unsigned char value) noexcept {
    return value == ' ' || value == '\t' || value == '\n' ||
           value == '\r' || value == '\v' || value == '\f';
}

inline bool isAsciiDigit(unsigned char value) noexcept {
    return value >= '0' && value <= '9';
}

inline bool isAsciiLetter(unsigned char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

inline bool isIdentifierStartByte(unsigned char value, bool allowDollar) noexcept {
    return isAsciiLetter(value) || value == '_' ||
           (allowDollar && value == '$') || value >= 0x80U;
}

inline bool isIdentifierContinueByte(unsigned char value, bool allowDollar) noexcept {
    return isIdentifierStartByte(value, allowDollar) || isAsciiDigit(value);
}

inline bool isCxxPunctuationByte(unsigned char value) noexcept {
    switch (value) {
    case '!': case '%': case '&': case '(': case ')': case '*':
    case '+': case ',': case '-': case '.': case '/': case ':':
    case ';': case '<': case '=': case '>': case '?': case '[':
    case ']': case '^': case '{': case '|': case '}': case '~':
    case '#': case '\\':
        return true;
    default:
        return false;
    }
}

inline constexpr std::string_view kCxxPunctuators[] = {
    "{", "}", "[", "]", "(", ")", ";", ",", ".", "?", ":", "~", "!",
    "=", "<", ">", "+", "-", "*", "/", "%", "^", "&", "|", "#",
    "...", "::", ".*", "->", "->*", "++", "--", "<<", ">>", "<=", ">=",
    "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "^=", "&=",
    "|=", "<<=", ">>=", "##", "<=>", "?:",
    "<%", "%>", "<:", ":>", "%:", "%:%:",
};

inline bool isPunctuatorPrefix(std::string_view candidate) {
    for (std::string_view punctuator : kCxxPunctuators) {
        if (punctuator.starts_with(candidate)) {
            return true;
        }
    }
    return false;
}

inline bool isKnownPunctuator(std::string_view text) {
    return std::any_of(std::begin(kCxxPunctuators), std::end(kCxxPunctuators),
                       [text](std::string_view punctuator) { return punctuator == text; });
}

inline constexpr std::string_view kCxxKeywords[] = {
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor",
    "bool", "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t",
    "class", "compl", "concept", "const", "consteval", "constexpr", "constinit",
    "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype",
    "default", "delete", "do", "double", "dynamic_cast", "else", "enum",
    "explicit", "export", "extern", "false", "float", "for", "friend", "goto",
    "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept",
    "not", "not_eq", "nullptr", "operator", "or", "or_eq", "private", "protected",
    "public", "register", "reinterpret_cast", "requires", "return", "short",
    "signed", "sizeof", "static", "static_assert", "static_cast", "struct",
    "switch", "template", "this", "thread_local", "throw", "true", "try",
    "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual",
    "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
};

inline bool isCxxKeyword(std::string_view text) {
    return std::any_of(std::begin(kCxxKeywords), std::end(kCxxKeywords),
                       [text](std::string_view keyword) { return keyword == text; });
}

class StreamingLexer {
public:
    using TokenCallback = std::function<void(const Token&)>;

    explicit StreamingLexer(LexerOptions options = {}, TokenCallback callback = {})
        : options_(options), callback_(std::move(callback)) {}

    void feed(std::string_view data) {
        for (char byte : data) {
            processPhysicalByte(static_cast<unsigned char>(byte));
        }
    }

    void feed(const char* data, std::size_t size) {
        feed(std::string_view(data, size));
    }

    void finish() {
        if (finished_) {
            return;
        }
        finished_ = true;
        finishLineSplicer();
        finishActiveToken();
    }

    std::vector<Token> takeTokens() {
        return std::move(tokens_);
    }

    const std::vector<Token>& tokens() const noexcept {
        return tokens_;
    }

    LexerMemoryStats memoryStats() const noexcept {
        LexerMemoryStats stats;
        stats.delimiterBytes = rawDelimiter_.size();
        stats.matcherPatternBytes = rawCloseMarker_.size();
        stats.failureTableBytes = rawFailure_.size() * sizeof(std::size_t);
        stats.currentTokenBytes = current_.text.size();
        stats.retainedCompletedTokens = tokens_.size();
        return stats;
    }

private:
    struct MappedByte {
        unsigned char value = 0;
        SourcePosition start;
        SourcePosition end;
    };

    enum class State : std::uint8_t {
        Normal,
        Slash,
        Punctuator,
        Identifier,
        Number,
        Whitespace,
        LineComment,
        BlockComment,
        BlockCommentStar,
        StringLiteral,
        CharacterLiteral,
        RawDelimiter,
        RawBody,
    };

    LexerOptions options_;
    TokenCallback callback_;
    std::vector<Token> tokens_;

    SourcePosition physicalPosition_;
    bool physicalCrPending_ = false;
    bool atLineStart_ = true;
    bool byteAtLineStart_ = true;
    bool finished_ = false;

    State state_ = State::Normal;
    Token current_;
    bool hasCurrent_ = false;
    bool blockCommentStar_ = false;
    bool literalEscapePending_ = false;

    std::string rawDelimiter_;
    std::string rawCloseMarker_;
    std::vector<std::size_t> rawFailure_;
    std::size_t rawMatchLength_ = 0;

    bool spliceBackslashPending_ = false;
    bool spliceCrLinePending_ = false;
    MappedByte pendingBackslash_;

    MappedByte consumePhysicalByte(unsigned char value) {
        MappedByte mapped;
        mapped.value = value;

        if (physicalCrPending_ && value != '\n') {
            physicalPosition_.line += 1;
            physicalPosition_.column = 1;
            physicalCrPending_ = false;
        }

        mapped.start = physicalPosition_;
        mapped.end.offset = physicalPosition_.offset + 1;

        if (value == '\n') {
            mapped.end.line = physicalPosition_.line + 1;
            mapped.end.column = 1;
            physicalPosition_ = mapped.end;
            physicalCrPending_ = false;
        } else if (value == '\r') {
            mapped.end.line = physicalPosition_.line;
            mapped.end.column = physicalPosition_.column + 1;
            physicalPosition_ = mapped.end;
            physicalCrPending_ = true;
        } else {
            mapped.end.line = physicalPosition_.line;
            mapped.end.column = physicalPosition_.column + 1;
            physicalPosition_ = mapped.end;
        }
        return mapped;
    }

    SourcePosition physicalEndBoundary() const {
        SourcePosition end = physicalPosition_;
        if (physicalCrPending_) {
            end.line += 1;
            end.column = 1;
        }
        return end;
    }

    void noteSplicedEnd(const SourcePosition& end) {
        if (hasCurrent_) {
            current_.span.end = end;
        }
    }

    void startSpliceOrDeliver(const MappedByte& mapped) {
        if (mapped.value == '\\') {
            spliceBackslashPending_ = true;
            pendingBackslash_ = mapped;
        } else {
            deliverLogicalByte(mapped);
        }
    }

    void processPhysicalByte(unsigned char value) {
        const MappedByte mapped = consumePhysicalByte(value);

        if (spliceBackslashPending_) {
            if (value == '\n') {
                spliceBackslashPending_ = false;
                noteSplicedEnd(mapped.end);
                return;
            }
            if (value == '\r') {
                spliceBackslashPending_ = false;
                spliceCrLinePending_ = true;
                noteSplicedEnd(mapped.end);
                return;
            }

            const MappedByte backslash = pendingBackslash_;
            spliceBackslashPending_ = false;
            deliverLogicalByte(backslash);
            startSpliceOrDeliver(mapped);
            return;
        }

        if (spliceCrLinePending_) {
            spliceCrLinePending_ = false;
            if (value == '\n') {
                noteSplicedEnd(mapped.end);
                return;
            }
            startSpliceOrDeliver(mapped);
            return;
        }

        startSpliceOrDeliver(mapped);
    }

    void finishLineSplicer() {
        if (spliceBackslashPending_) {
            const MappedByte backslash = pendingBackslash_;
            spliceBackslashPending_ = false;
            deliverLogicalByte(backslash);
        }
        spliceCrLinePending_ = false;
    }

    void deliverLogicalByte(const MappedByte& mapped) {
        byteAtLineStart_ = atLineStart_;
        if (mapped.value == '\n' || mapped.value == '\r') {
            atLineStart_ = true;
        } else if (!isAsciiWhitespace(mapped.value)) {
            atLineStart_ = false;
        }
        dispatch(mapped);
    }

    void beginToken(TokenKind kind, const MappedByte& mapped) {
        current_ = Token{};
        hasCurrent_ = true;
        current_.kind = kind;
        current_.span.start = mapped.start;
        current_.span.end = mapped.end;
        current_.text.assign(1, static_cast<char>(mapped.value));
    }

    void appendToCurrent(const MappedByte& mapped) {
        current_.text.push_back(static_cast<char>(mapped.value));
        current_.span.end = mapped.end;
    }

    void resetLexicalScratch() {
        state_ = State::Normal;
        blockCommentStar_ = false;
        literalEscapePending_ = false;
        rawMatchLength_ = 0;
        rawDelimiter_.clear();
        rawCloseMarker_.clear();
        rawFailure_.clear();
    }

    void emitCurrentToken() {
        if (!hasCurrent_) {
            return;
        }

        Token token = std::move(current_);
        hasCurrent_ = false;
        resetLexicalScratch();

        if ((token.kind == TokenKind::Whitespace && !options_.emitWhitespace) ||
            ((token.kind == TokenKind::LineComment ||
              token.kind == TokenKind::BlockComment) &&
             !options_.emitComments)) {
            return;
        }

        if (options_.classifyKeywords && token.kind == TokenKind::Identifier &&
            isCxxKeyword(token.text)) {
            token.kind = TokenKind::Keyword;
        }

        if (token.kind == TokenKind::Punctuator &&
            !isKnownPunctuator(token.text)) {
            token.kind = TokenKind::Error;
            if (token.diagnostic.empty()) {
                token.diagnostic = "invalid C++ punctuator sequence";
            }
        }

        if (callback_) {
            callback_(token);
        } else {
            tokens_.push_back(std::move(token));
        }
    }

    void closeCurrent(const SourcePosition& end, bool terminated = true,
                      std::string diagnostic = {}) {
        if (!hasCurrent_) {
            return;
        }
        current_.span.end = end;
        current_.terminated = terminated;
        if (!diagnostic.empty()) {
            current_.diagnostic = std::move(diagnostic);
        }
        emitCurrentToken();
    }

    void emitOneByteError(const MappedByte& mapped, std::string diagnostic) {
        beginToken(TokenKind::Error, mapped);
        current_.diagnostic = std::move(diagnostic);
        closeCurrent(mapped.end);
    }

    void dispatch(const MappedByte& mapped) {
        switch (state_) {
        case State::Normal:
            processNormal(mapped);
            break;
        case State::Slash:
            processSlash(mapped);
            break;
        case State::Punctuator:
            processPunctuator(mapped);
            break;
        case State::Identifier:
            processIdentifier(mapped);
            break;
        case State::Number:
            processNumber(mapped);
            break;
        case State::Whitespace:
            processWhitespace(mapped);
            break;
        case State::LineComment:
            processLineComment(mapped);
            break;
        case State::BlockComment:
            processBlockComment(mapped);
            break;
        case State::BlockCommentStar:
            processBlockCommentStar(mapped);
            break;
        case State::StringLiteral:
            processQuotedLiteral(mapped, '"');
            break;
        case State::CharacterLiteral:
            processQuotedLiteral(mapped, '\'');
            break;
        case State::RawDelimiter:
            processRawDelimiter(mapped);
            break;
        case State::RawBody:
            processRawBody(mapped);
            break;
        }
    }

    void processNormal(const MappedByte& mapped) {
        const unsigned char value = mapped.value;

        if (value == '"') {
            beginToken(TokenKind::StringLiteral, mapped);
            state_ = State::StringLiteral;
            literalEscapePending_ = false;
            return;
        }
        if (value == '\'') {
            beginToken(TokenKind::CharacterLiteral, mapped);
            state_ = State::CharacterLiteral;
            literalEscapePending_ = false;
            return;
        }
        if (isAsciiDigit(value)) {
            beginToken(TokenKind::Number, mapped);
            state_ = State::Number;
            return;
        }
        if (isIdentifierStartByte(value, options_.allowDollarIdentifier)) {
            beginToken(TokenKind::Identifier, mapped);
            state_ = State::Identifier;
            return;
        }
        if (isAsciiWhitespace(value)) {
            beginToken(TokenKind::Whitespace, mapped);
            state_ = State::Whitespace;
            return;
        }
        if (value == '/') {
            beginToken(TokenKind::Punctuator, mapped);
            state_ = State::Slash;
            return;
        }
        if (value == '#') {
            beginToken(TokenKind::Punctuator, mapped);
            current_.directiveStart = byteAtLineStart_;
            state_ = State::Punctuator;
            return;
        }
        if (value == '\\') {
            emitOneByteError(mapped,
                             "unexpected backslash; line continuation requires "
                             "a backslash immediately followed by a line ending");
            return;
        }
        if (isCxxPunctuationByte(value)) {
            beginToken(TokenKind::Punctuator, mapped);
            state_ = State::Punctuator;
            return;
        }
        emitOneByteError(mapped, "unexpected byte in C++ source");
    }

    void processSlash(const MappedByte& mapped) {
        const unsigned char value = mapped.value;
        if (value == '/') {
            current_.kind = TokenKind::LineComment;
            appendToCurrent(mapped);
            state_ = State::LineComment;
            return;
        }
        if (value == '*') {
            current_.kind = TokenKind::BlockComment;
            appendToCurrent(mapped);
            state_ = State::BlockComment;
            blockCommentStar_ = false;
            return;
        }
        if (value == '=') {
            appendToCurrent(mapped);
            closeCurrent(mapped.end);
            return;
        }
        closeCurrent(mapped.start);
        dispatch(mapped);
    }

    void processLineComment(const MappedByte& mapped) {
        if (mapped.value == '\n' || mapped.value == '\r') {
            closeCurrent(mapped.start);
            dispatch(mapped);
            return;
        }
        appendToCurrent(mapped);
    }

    void processBlockComment(const MappedByte& mapped) {
        appendToCurrent(mapped);
        if (mapped.value == '*') {
            state_ = State::BlockCommentStar;
            blockCommentStar_ = true;
        }
    }

    void processBlockCommentStar(const MappedByte& mapped) {
        appendToCurrent(mapped);
        if (mapped.value == '/') {
            closeCurrent(mapped.end);
        } else if (mapped.value != '*') {
            state_ = State::BlockComment;
            blockCommentStar_ = false;
        }
    }

    void processWhitespace(const MappedByte& mapped) {
        if (isAsciiWhitespace(mapped.value)) {
            appendToCurrent(mapped);
            return;
        }
        closeCurrent(mapped.start);
        dispatch(mapped);
    }

    bool tryTransitionToPrefixedLiteral(const MappedByte& mapped) {
        const unsigned char value = mapped.value;
        const std::string& prefix = current_.text;

        if (value == '"') {
            if (prefix == "R" || prefix == "u8R" || prefix == "uR" ||
                prefix == "UR" || prefix == "LR") {
                current_.kind = TokenKind::RawStringLiteral;
                rawDelimiter_.clear();
                rawCloseMarker_.clear();
                rawFailure_.clear();
                rawMatchLength_ = 0;
                appendToCurrent(mapped);
                state_ = State::RawDelimiter;
                return true;
            }
            if (prefix.empty() || prefix == "u8" || prefix == "u" ||
                prefix == "U" || prefix == "L") {
                current_.kind = TokenKind::StringLiteral;
                literalEscapePending_ = false;
                appendToCurrent(mapped);
                state_ = State::StringLiteral;
                return true;
            }
        }

        if (value == '\'' &&
            (prefix == "u8" || prefix == "u" || prefix == "U" ||
             prefix == "L")) {
            current_.kind = TokenKind::CharacterLiteral;
            literalEscapePending_ = false;
            appendToCurrent(mapped);
            state_ = State::CharacterLiteral;
            return true;
        }

        return false;
    }

    void processIdentifier(const MappedByte& mapped) {
        if (isIdentifierContinueByte(mapped.value, options_.allowDollarIdentifier)) {
            appendToCurrent(mapped);
            return;
        }
        if (tryTransitionToPrefixedLiteral(mapped)) {
            return;
        }
        closeCurrent(mapped.start);
        dispatch(mapped);
    }

    bool numberContinues(const std::string& text, unsigned char value) const {
        if (isAsciiLetter(value) || isAsciiDigit(value) || value == '_' ||
            value == '.') {
            return true;
        }
        if (value == '\'') {
            return !text.empty() &&
                   (isAsciiLetter(static_cast<unsigned char>(text.back())) ||
                    isAsciiDigit(static_cast<unsigned char>(text.back())));
        }
        if (value == '+' || value == '-') {
            const char last = text.empty() ? '\0' : text.back();
            return last == 'e' || last == 'E' || last == 'p' || last == 'P';
        }
        return value >= 0x80U;
    }

    void processNumber(const MappedByte& mapped) {
        if (numberContinues(current_.text, mapped.value)) {
            appendToCurrent(mapped);
            return;
        }
        closeCurrent(mapped.start);
        dispatch(mapped);
    }

    void processPunctuator(const MappedByte& mapped) {
        if (current_.text == "." && isAsciiDigit(mapped.value)) {
            current_.kind = TokenKind::Number;
            state_ = State::Number;
            appendToCurrent(mapped);
            return;
        }

        if (isCxxPunctuationByte(mapped.value)) {
            std::string candidate = current_.text;
            candidate.push_back(static_cast<char>(mapped.value));
            if (isPunctuatorPrefix(candidate)) {
                appendToCurrent(mapped);
                return;
            }
        }

        closeCurrent(mapped.start);
        dispatch(mapped);
    }

    void processQuotedLiteral(const MappedByte& mapped, unsigned char closingQuote) {
        if (literalEscapePending_) {
            appendToCurrent(mapped);
            literalEscapePending_ = false;
            return;
        }
        if (mapped.value == '\\') {
            appendToCurrent(mapped);
            literalEscapePending_ = true;
            return;
        }
        if (mapped.value == closingQuote) {
            appendToCurrent(mapped);
            closeCurrent(mapped.end);
            return;
        }
        if (mapped.value == '\n' || mapped.value == '\r') {
            closeCurrent(mapped.start, false,
                         "unescaped line ending inside quoted literal");
            dispatch(mapped);
            return;
        }
        appendToCurrent(mapped);
    }

    void buildRawCloseMatcher() {
        rawCloseMarker_.clear();
        rawCloseMarker_.push_back(')');
        rawCloseMarker_ += rawDelimiter_;
        rawCloseMarker_.push_back('"');

        rawFailure_.assign(rawCloseMarker_.size(), 0);
        for (std::size_t index = 1; index < rawCloseMarker_.size(); ++index) {
            std::size_t prefix = rawFailure_[index - 1];
            while (prefix > 0 &&
                   rawCloseMarker_[index] != rawCloseMarker_[prefix]) {
                prefix = rawFailure_[prefix - 1];
            }
            if (rawCloseMarker_[index] == rawCloseMarker_[prefix]) {
                ++prefix;
            }
            rawFailure_[index] = prefix;
        }
        rawMatchLength_ = 0;
    }

    void processRawDelimiter(const MappedByte& mapped) {
        appendToCurrent(mapped);
        const unsigned char value = mapped.value;

        if (value == '(') {
            buildRawCloseMatcher();
            state_ = State::RawBody;
            return;
        }

        const bool invalidDelimiterByte =
            value == ')' || value == '\\' || isAsciiWhitespace(value) ||
            value < 0x20U || value == 0x7fU || value >= 0x80U;
        if (invalidDelimiterByte) {
            closeCurrent(mapped.end, false,
                         "invalid byte in C++ raw-string delimiter");
            return;
        }

        rawDelimiter_.push_back(static_cast<char>(value));
        if (rawDelimiter_.size() > kMaxRawDelimiterBytes) {
            closeCurrent(mapped.end, false,
                         "C++ raw-string delimiter exceeds 16 bytes");
        }
    }

    void processRawBody(const MappedByte& mapped) {
        appendToCurrent(mapped);
        const std::string& pattern = rawCloseMarker_;
        std::size_t match = rawMatchLength_;
        const unsigned char value = mapped.value;

        while (match > 0 &&
               static_cast<unsigned char>(pattern[match]) != value) {
            match = rawFailure_[match - 1];
        }
        if (static_cast<unsigned char>(pattern[match]) == value) {
            ++match;
        }
        rawMatchLength_ = match;

        if (match == pattern.size()) {
            current_.rawDelimiter = rawDelimiter_;
            closeCurrent(mapped.end, true);
        }
    }

    void finishActiveToken() {
        if (!hasCurrent_) {
            return;
        }

        const SourcePosition end = physicalEndBoundary();
        switch (state_) {
        case State::LineComment:
            closeCurrent(end, true);
            break;
        case State::BlockComment:
        case State::BlockCommentStar:
            closeCurrent(end, false, "unterminated block comment");
            break;
        case State::StringLiteral:
        case State::CharacterLiteral:
            closeCurrent(end, false, "unterminated quoted literal");
            break;
        case State::RawDelimiter:
            closeCurrent(end, false, "unterminated raw-string delimiter");
            break;
        case State::RawBody:
            current_.rawDelimiter = rawDelimiter_;
            closeCurrent(end, false, "unterminated raw string literal");
            break;
        default:
            closeCurrent(end, true);
            break;
        }
    }
};

} // namespace gsb::lex
