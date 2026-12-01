#pragma once

#include "sepolicy_gate/diagnostic.h"

#include <string>
#include <vector>

namespace sepgate {
namespace detail {

enum class TokenKind { Identifier, Punctuation, EndOfFile };

struct Token {
    TokenKind kind = TokenKind::EndOfFile;
    std::string text;
    SourceLocation loc;
};

// Tokenize the TE-like DSL. Lexical errors (unterminated comment) are reported
// through `errors`; tokenization otherwise always terminates.
std::vector<Token> tokenize(const std::string& text, const std::string& sourceName,
                            std::vector<Finding>& errors);

bool isIdentifierStart(char ch);
bool isIdentifierPart(char ch);

} // namespace detail
} // namespace sepgate
