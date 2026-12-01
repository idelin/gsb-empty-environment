#include "tokenizer.h"

namespace sepgate {
namespace detail {

bool isIdentifierStart(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

bool isIdentifierPart(char ch) {
    return isIdentifierStart(ch) || (ch >= '0' && ch <= '9');
}

namespace {

bool isPunctuation(char ch) {
    switch (ch) {
        case '{': case '}': case ':': case ';': case ',':
        case '-': case '~': case '!': case '*': case '=':
        case '(': case ')':
            return true;
        default:
            return false;
    }
}

} // namespace

std::vector<Token> tokenize(const std::string& text, const std::string& sourceName,
                            std::vector<Finding>& errors) {
    std::vector<Token> tokens;
    std::size_t index = 0;
    int line = 1;
    int column = 1;

    auto advance = [&]() -> char {
        char ch = text[index];
        ++index;
        if (ch == '\n') {
            ++line;
            column = 1;
        } else {
            ++column;
        }
        return ch;
    };

    while (index < text.size()) {
        char ch = text[index];

        if (ch == '\n' || ch == ' ' || ch == '\t' || ch == '\r') {
            advance();
            continue;
        }

        // Line comments: '#' (TE convention) and '//'.
        if (ch == '#') {
            while (index < text.size() && text[index] != '\n') {
                advance();
            }
            continue;
        }
        if (ch == '/' && index + 1 < text.size() && text[index + 1] == '/') {
            advance();
            advance();
            while (index < text.size() && text[index] != '\n') {
                advance();
            }
            continue;
        }
        // Block comments.
        if (ch == '/' && index + 1 < text.size() && text[index + 1] == '*') {
            SourceLocation start{sourceName, line, column};
            advance(); // '/'
            advance(); // '*'
            bool closed = false;
            while (index < text.size()) {
                if (text[index] == '*' && index + 1 < text.size() &&
                    text[index + 1] == '/') {
                    advance();
                    advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) {
                errors.push_back(makeFinding("PARSE_ERROR", Severity::Error,
                                             "Unterminated block comment.", start));
            }
            continue;
        }

        SourceLocation loc{sourceName, line, column};

        if (isIdentifierStart(ch)) {
            std::string value;
            while (index < text.size() && isIdentifierPart(text[index])) {
                value.push_back(advance());
            }
            Token token;
            token.kind = TokenKind::Identifier;
            token.text = std::move(value);
            token.loc = loc;
            tokens.push_back(std::move(token));
            continue;
        }

        if (isPunctuation(ch)) {
            Token token;
            token.kind = TokenKind::Punctuation;
            token.text.assign(1, advance());
            token.loc = loc;
            tokens.push_back(std::move(token));
            continue;
        }

        errors.push_back(makeFinding(
            "PARSE_ERROR", Severity::Error,
            std::string("Unexpected character '") + ch + "' in policy.", loc));
        advance();
    }

    Token eof;
    eof.kind = TokenKind::EndOfFile;
    eof.loc = SourceLocation{sourceName, line, column};
    tokens.push_back(std::move(eof));
    return tokens;
}

} // namespace detail
} // namespace sepgate
