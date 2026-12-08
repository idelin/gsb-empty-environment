#include "gsb/streaming_lexer.hpp"

#include <array>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace gsb::lex;

namespace {

std::string escapeOutput(const std::string& text) {
    std::string result;
    result.reserve(text.size() + 16);
    for (unsigned char value : text) {
        if (value == '\\') {
            result += "\\\\";
        } else if (value == '"') {
            result += "\\\"";
        } else if (value == '\n') {
            result += "\\n";
        } else if (value == '\r') {
            result += "\\r";
        } else if (value == '\t') {
            result += "\\t";
        } else if (value < 0x20 || value == 0x7f) {
            static constexpr char hex[] = "0123456789ABCDEF";
            result += "\\x";
            result.push_back(hex[value >> 4]);
            result.push_back(hex[value & 0x0f]);
        } else {
            result.push_back(static_cast<char>(value));
        }
    }
    return result;
}

void printToken(const Token& token) {
    std::cout << tokenKindName(token.kind) << '\t'
              << token.span.start.line << ':' << token.span.start.column << '-'
              << token.span.end.line << ':' << token.span.end.column << '\t'
              << token.span.start.offset << '-' << token.span.end.offset << '\t'
              << '"' << escapeOutput(token.text) << '"';
    if (token.directiveStart) {
        std::cout << "\tdirective";
    }
    if (!token.terminated) {
        std::cout << "\tunterminated";
    }
    if (!token.diagnostic.empty()) {
        std::cout << '\t' << escapeOutput(token.diagnostic);
    }
    std::cout << '\n';
}

int scanStream(std::istream& input) {
    LexerOptions options;
    options.emitWhitespace = true;
    options.emitComments = true;
    StreamingLexer lexer(options);

    std::array<char, 4096> buffer{};
    while (input.good()) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count > 0) {
            lexer.feed(buffer.data(), static_cast<std::size_t>(count));
            std::vector<Token> tokens = lexer.takeTokens();
            for (const Token& token : tokens) {
                printToken(token);
            }
        }
    }

    lexer.finish();
    std::vector<Token> tail = lexer.takeTokens();
    for (const Token& token : tail) {
        printToken(token);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: gsb_lex_cli [source-file]\n";
        return 2;
    }

    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file) {
            std::cerr << "cannot open source file: " << argv[1] << '\n';
            return 2;
        }
        return scanStream(file);
    }
    return scanStream(std::cin);
}
