#include "gsb/streaming_lexer.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using namespace gsb::lex;

namespace {

int g_failures = 0;

void reportFailure(const char* file, int line, const std::string& message) {
    ++g_failures;
    std::cerr << file << ':' << line << " CHECK failed: " << message << '\n';
}

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            reportFailure(__FILE__, __LINE__, "CHECK(" #condition ")");                          \
        }                                                                                        \
    } while (false)

template <typename Actual, typename Expected>
void checkEqual(const char* file, int line, const Actual& actual,
                const Expected& expected, const char* expression) {
    if (!(actual == expected)) {
        ++g_failures;
        std::cerr << file << ':' << line << " CHECK_EQ failed: " << expression << '\n';
    }
}

#define CHECK_EQ(actual, expected)                                                               \
    checkEqual(__FILE__, __LINE__, (actual), (expected), #actual " == " #expected)

LexerOptions allTokensOptions() {
    return LexerOptions{true, true, true, true};
}

std::vector<Token> scanWhole(const std::string& source, const LexerOptions& options) {
    StreamingLexer lexer(options);
    lexer.feed(source);
    lexer.finish();
    return lexer.takeTokens();
}

std::vector<Token> scanSingleBytes(const std::string& source,
                                   const LexerOptions& options) {
    StreamingLexer lexer(options);
    for (char byte : source) {
        lexer.feed(&byte, 1);
    }
    lexer.finish();
    return lexer.takeTokens();
}

std::vector<Token> scanFixedChunks(const std::string& source, std::size_t chunkSize,
                                   const LexerOptions& options) {
    StreamingLexer lexer(options);
    for (std::size_t offset = 0; offset < source.size(); offset += chunkSize) {
        const std::size_t length = std::min(chunkSize, source.size() - offset);
        lexer.feed(source.data() + offset, length);
    }
    lexer.finish();
    return lexer.takeTokens();
}

std::vector<Token> scanRandomChunks(const std::string& source, std::uint64_t seed,
                                    std::size_t maxChunk,
                                    const LexerOptions& options) {
    std::mt19937_64 rng(seed);
    StreamingLexer lexer(options);
    std::size_t offset = 0;
    while (offset < source.size()) {
        const std::size_t remaining = source.size() - offset;
        const std::size_t limit = std::min(remaining, maxChunk);
        const std::size_t length = 1 + static_cast<std::size_t>(rng() % limit);
        lexer.feed(source.data() + offset, length);
        offset += length;
    }
    lexer.finish();
    return lexer.takeTokens();
}

std::vector<Token> scanDrainingRandomChunks(const std::string& source,
                                            std::uint64_t seed, std::size_t maxChunk,
                                            const LexerOptions& options) {
    std::mt19937_64 rng(seed);
    StreamingLexer lexer(options);
    std::vector<Token> result;
    std::size_t offset = 0;
    while (offset < source.size()) {
        const std::size_t remaining = source.size() - offset;
        const std::size_t limit = std::min(remaining, maxChunk);
        const std::size_t length = 1 + static_cast<std::size_t>(rng() % limit);
        lexer.feed(source.data() + offset, length);
        std::vector<Token> completed = lexer.takeTokens();
        result.insert(result.end(), std::make_move_iterator(completed.begin()),
                      std::make_move_iterator(completed.end()));
        offset += length;
    }
    lexer.finish();
    std::vector<Token> tail = lexer.takeTokens();
    result.insert(result.end(), std::make_move_iterator(tail.begin()),
                  std::make_move_iterator(tail.end()));
    return result;
}

std::string escapeText(const std::string& text) {
    std::string escaped;
    escaped.reserve(text.size() + 8);
    for (unsigned char value : text) {
        switch (value) {
        case '\\': escaped += "\\\\"; break;
        case '"': escaped += "\\\""; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (value < 0x20 || value == 0x7f) {
                char buffer[5];
                std::snprintf(buffer, sizeof(buffer), "\\x%02X", value);
                escaped += buffer;
            } else {
                escaped.push_back(static_cast<char>(value));
            }
        }
    }
    return escaped;
}

void dumpTokens(const std::vector<Token>& tokens) {
    for (const Token& token : tokens) {
        std::cerr << "  " << tokenKindName(token.kind) << " ["
                  << token.span.start.offset << ',' << token.span.start.line << ':'
                  << token.span.start.column << " -> " << token.span.end.offset << ','
                  << token.span.end.line << ':' << token.span.end.column << "] \""
                  << escapeText(token.text) << '"';
        if (!token.rawDelimiter.empty()) {
            std::cerr << " delim=" << escapeText(token.rawDelimiter);
        }
        if (!token.diagnostic.empty()) {
            std::cerr << " diagnostic=" << escapeText(token.diagnostic);
        }
        std::cerr << '\n';
    }
}

void assertEquivalentModes(const std::string& source, const std::string& label) {
    const LexerOptions options = allTokensOptions();
    const std::vector<Token> whole = scanWhole(source, options);
    const std::vector<Token> single = scanSingleBytes(source, options);

    if (!(whole == single)) {
        std::cerr << "Equivalence mismatch in " << label
                  << " between whole-file and single-byte feeding.\n";
        std::cerr << "SOURCE: " << escapeText(source) << "\nWHOLE:\n";
        dumpTokens(whole);
        std::cerr << "SINGLE:\n";
        dumpTokens(single);
        ++g_failures;
    }

    const std::size_t fixedChunks[] = {1, 2, 3, 7, 16, 31, 64, 257, 4096};
    for (std::size_t chunkSize : fixedChunks) {
        const std::vector<Token> chunked = scanFixedChunks(source, chunkSize, options);
        if (!(whole == chunked)) {
            std::cerr << "Equivalence mismatch in " << label
                      << " at fixed chunk size " << chunkSize << ".\n";
            dumpTokens(whole);
            dumpTokens(chunked);
            ++g_failures;
        }
    }

    const std::uint64_t seeds[] = {
        1, 2, 3, 42, 0x123456789abcdef0ULL, 0x9e3779b97f4a7c15ULL,
        0xc0ffeeULL, 0xdeadbeefULL,
    };
    const std::size_t maxChunks[] = {1, 2, 17, 128, 4096};
    for (std::uint64_t seed : seeds) {
        for (std::size_t maxChunk : maxChunks) {
            const std::vector<Token> random =
                scanRandomChunks(source, seed, maxChunk, options);
            if (!(whole == random)) {
                std::cerr << "Equivalence mismatch in " << label
                          << " random seed " << seed << " max chunk " << maxChunk
                          << ".\n";
                dumpTokens(whole);
                dumpTokens(random);
                ++g_failures;
            }
        }
    }

    const std::vector<Token> draining =
        scanDrainingRandomChunks(source, 0x5151, 37, options);
    if (!(whole == draining)) {
        std::cerr << "Equivalence mismatch in " << label
                  << " for draining token output.\n";
        dumpTokens(whole);
        dumpTokens(draining);
        ++g_failures;
    }
}

const Token* findToken(const std::vector<Token>& tokens, TokenKind kind,
                       std::string_view text) {
    for (const Token& token : tokens) {
        if (token.kind == kind && token.text == text) {
            return &token;
        }
    }
    return nullptr;
}

void testPhysicalContinuationLocations() {
    const std::string lfSource = "int foo\\\nbar = 1;\n";
    std::vector<Token> tokens = scanWhole(lfSource, allTokensOptions());
    const Token* merged = findToken(tokens, TokenKind::Identifier, "foobar");
    CHECK(merged != nullptr);
    if (merged) {
        CHECK_EQ(merged->span.start.offset, 4ULL);
        CHECK_EQ(merged->span.start.line, 1U);
        CHECK_EQ(merged->span.start.column, 5U);
        CHECK_EQ(merged->span.end.offset, 12ULL);
        CHECK_EQ(merged->span.end.line, 2U);
        CHECK_EQ(merged->span.end.column, 4U);
    }
    assertEquivalentModes(lfSource, "LF line continuation");

    const std::string crlfSource = "int foo\\\r\nbar = 1;\n";
    tokens = scanWhole(crlfSource, allTokensOptions());
    merged = findToken(tokens, TokenKind::Identifier, "foobar");
    CHECK(merged != nullptr);
    if (merged) {
        CHECK_EQ(merged->span.start.offset, 4ULL);
        CHECK_EQ(merged->span.start.line, 1U);
        CHECK_EQ(merged->span.end.offset, 13ULL);
        CHECK_EQ(merged->span.end.line, 2U);
    }

    StreamingLexer splitLexer(allTokensOptions());
    splitLexer.feed("int foo\\", 8);
    splitLexer.feed("\r", 1);
    splitLexer.feed("\nbar = 1;\n", 10);
    splitLexer.finish();
    const std::vector<Token> split = splitLexer.takeTokens();
    CHECK(split == scanWhole(crlfSource, allTokensOptions()));
}

void testCommentAndPreprocessorBoundaries() {
    const std::string commentSource = "// hello \\\nworld\nint x;\n";
    std::vector<Token> tokens = scanWhole(commentSource, allTokensOptions());
    const Token* comment = findToken(tokens, TokenKind::LineComment,
                                     "// hello world");
    CHECK(comment != nullptr);
    if (comment) {
        CHECK_EQ(comment->span.start.offset, 0ULL);
        CHECK_EQ(comment->span.start.line, 1U);
        CHECK_EQ(comment->span.end.offset, 16ULL);
        CHECK_EQ(comment->span.end.line, 2U);
    }
    assertEquivalentModes(commentSource, "continued line comment");

    const std::string blockSource =
        "a/* split *\n still comment */b// line\nc";
    tokens = scanWhole(blockSource, allTokensOptions());
    CHECK(findToken(tokens, TokenKind::BlockComment,
                    "/* split *\n still comment */") != nullptr);
    CHECK(findToken(tokens, TokenKind::LineComment, "// line") != nullptr);
    assertEquivalentModes(blockSource, "block and line comments");

    const std::string directiveSource = "#define X(a) ((a)+1) \\\n  X(a)\n";
    tokens = scanWhole(directiveSource, allTokensOptions());
    const Token* hash = findToken(tokens, TokenKind::Punctuator, "#");
    CHECK(hash != nullptr);
    if (hash) {
        CHECK(hash->directiveStart);
        CHECK_EQ(hash->span.start.offset, 0ULL);
    }
    bool secondLineX = false;
    for (const Token& token : tokens) {
        if (token.kind == TokenKind::Identifier && token.text == "X" &&
            token.span.start.line == 2) {
            secondLineX = true;
        }
    }
    CHECK(secondLineX);
    assertEquivalentModes(directiveSource, "continued preprocessor directive");

    const std::string nonDirective = "x # y\n";
    tokens = scanWhole(nonDirective, allTokensOptions());
    hash = findToken(tokens, TokenKind::Punctuator, "#");
    CHECK(hash != nullptr);
    if (hash) {
        CHECK(!hash->directiveStart);
    }
}

void testRawStringMatchingAndFallback() {
    const std::string rawSource = "R\"delim(prefix )delim\"";
    std::vector<Token> tokens = scanWhole(rawSource, allTokensOptions());
    CHECK_EQ(tokens.size(), 1U);
    if (tokens.size() == 1) {
        const Token& raw = tokens.front();
        CHECK_EQ(raw.kind, TokenKind::RawStringLiteral);
        CHECK_EQ(raw.text, rawSource);
        CHECK_EQ(raw.rawDelimiter, std::string("delim"));
        CHECK(raw.terminated);
        CHECK_EQ(raw.span.start.offset, 0ULL);
        CHECK_EQ(raw.span.end.offset, rawSource.size());
    }
    assertEquivalentModes(rawSource, "ordinary custom raw delimiter");

    const std::string partialPrefixSource = "R\"x()xZ)x\"";
    tokens = scanWhole(partialPrefixSource, allTokensOptions());
    CHECK_EQ(tokens.size(), 1U);
    if (tokens.size() == 1) {
        CHECK_EQ(tokens.front().kind, TokenKind::RawStringLiteral);
        CHECK_EQ(tokens.front().text, partialPrefixSource);
        CHECK_EQ(tokens.front().rawDelimiter, std::string("x"));
    }
    assertEquivalentModes(partialPrefixSource, "partial closing prefix fallback");

    const std::string quotedDelimiterSource = "R\"a\"(body)a\"\"";
    tokens = scanWhole(quotedDelimiterSource, allTokensOptions());
    CHECK_EQ(tokens.size(), 1U);
    if (tokens.size() == 1) {
        CHECK_EQ(tokens.front().kind, TokenKind::RawStringLiteral);
        CHECK_EQ(tokens.front().text, quotedDelimiterSource);
        CHECK_EQ(tokens.front().rawDelimiter, std::string("a\""));
    }
    assertEquivalentModes(quotedDelimiterSource, "quote-containing raw delimiter");

    const std::string rawWithCommentLikeBody =
        R"CODE(R"d(// not a comment /* not a block */ )d")CODE";
    tokens = scanWhole(rawWithCommentLikeBody, allTokensOptions());
    CHECK_EQ(tokens.size(), 1U);
    if (tokens.size() == 1) {
        CHECK_EQ(tokens.front().kind, TokenKind::RawStringLiteral);
        CHECK_EQ(tokens.front().text, rawWithCommentLikeBody);
    }
    assertEquivalentModes(rawWithCommentLikeBody, "comment-like raw body");

    const std::string trickyRaw =
        "R\"long_delimiter_16?() )long_delimiter_16?\"";
    assertEquivalentModes(trickyRaw, "long-ish raw delimiter");
}

void testMaximalMunchAndLiterals() {
    const std::string operators = "a <<= b ->* c ...";
    std::vector<Token> tokens = scanWhole(operators, allTokensOptions());
    std::vector<std::pair<TokenKind, std::string>> significant;
    for (const Token& token : tokens) {
        if (token.kind != TokenKind::Whitespace) {
            significant.emplace_back(token.kind, token.text);
        }
    }
    const std::vector<std::pair<TokenKind, std::string>> expected = {
        {TokenKind::Identifier, "a"},
        {TokenKind::Punctuator, "<<="},
        {TokenKind::Identifier, "b"},
        {TokenKind::Punctuator, "->*"},
        {TokenKind::Identifier, "c"},
        {TokenKind::Punctuator, "..."},
    };
    CHECK(significant == expected);
    assertEquivalentModes(operators, "maximal munch operators");

    const std::string literals =
        "0x1F 0b101 1.5 1e-3 1'000ULL u8\"x\" L'\\n' \"a\\\"b\"";
    assertEquivalentModes(literals, "numeric and encoded literals");
    CHECK(findToken(scanWhole(literals, allTokensOptions()), TokenKind::Number,
                    "0x1F") != nullptr);
    CHECK(findToken(scanWhole(literals, allTokensOptions()), TokenKind::Number,
                    "1'000ULL") != nullptr);
}

void testAdversarialCorpus() {
    const std::vector<std::string> samples = {
        "",
        " ",
        "\n",
        "\r",
        "\r\n",
        "\\",
        "\\\n",
        "\\\r",
        "\\\r\n",
        "\\\\\n",
        "foo\\\nbar",
        "foo\\\r\nbar",
        "foo\\\\\nbar",
        "//\\\n",
        "// foo\\\nbar\n",
        "/* x */",
        "/* split *\n still comment */",
        "/*/still unterminated",
        "R\"()\"",
        "R\"x()x\"",
        "R\"x()xZ)x\"",
        "R\"a\"(body)a\"\"",
        R"CODE(R"d(// x /* y */ )d")CODE",
        "#define A(x) ((x)+1) \\\n  (x)\n",
        "x # y\n",
        "0x1F 0b101 1.5 1e-3 1'000ULL u8\"x\" L'\\n' \"a\\\"b\"",
        "a <<= b ->* c ... <% %> <: :> %: %:%:",
        "caf\xc3\xa9 = $x_",
    };

    for (std::size_t index = 0; index < samples.size(); ++index) {
        assertEquivalentModes(samples[index], "sample " + std::to_string(index));
    }

    const std::string alphabet = "\\\r\n/*#R\"()x a=01";
    std::mt19937_64 rng(0xC0FFEE123456789ULL);
    for (int caseIndex = 0; caseIndex < 240; ++caseIndex) {
        std::string source;
        const std::size_t length = rng() % 220U;
        for (std::size_t index = 0; index < length; ++index) {
            source.push_back(alphabet[rng() % alphabet.size()]);
        }
        assertEquivalentModes(source, "generated " + std::to_string(caseIndex));
    }
}

void testExhaustiveShortSequences() {
    const std::string alphabet = "\\\r\n/*#R\"()x a=";
    std::size_t checked = 0;

    std::string source;
    source.resize(4);

    const auto visit = [&](auto&& self, std::size_t position,
                           std::size_t length) -> void {
        if (position == length) {
            const LexerOptions options = allTokensOptions();
            const std::vector<Token> whole = scanWhole(source.substr(0, length),
                                                        options);
            const std::vector<Token> single = scanSingleBytes(
                source.substr(0, length), options);
            if (!(whole == single)) {
                std::cerr << "Exhaustive mismatch for "
                          << escapeText(source.substr(0, length)) << '\n';
                dumpTokens(whole);
                dumpTokens(single);
                ++g_failures;
            }
            ++checked;
            return;
        }
        for (char candidate : alphabet) {
            source[position] = candidate;
            self(self, position + 1, length);
        }
    };

    for (std::size_t length = 0; length <= 4; ++length) {
        visit(visit, 0, length);
    }
    std::cout << "Exhaustive short sequences checked: " << checked << '\n';
}

void testStagingBound() {
    const std::string raw = "R\"delim(abc)delim\"";
    StreamingLexer lexer(allTokensOptions());
    lexer.feed(raw);
    lexer.finish();
    CHECK(lexer.memoryStats().speculativeStagingBytes() <=
          kStreamingStagingLimitBytes);

    std::string oversizedDelimiter = "R\"";
    oversizedDelimiter.append(20000, 'd');
    oversizedDelimiter.push_back('(');
    StreamingLexer bounded(allTokensOptions());
    bounded.feed(oversizedDelimiter);
    bounded.finish();
    CHECK(bounded.memoryStats().speculativeStagingBytes() <=
          kStreamingStagingLimitBytes);
}

void testRawClosureOracle() {
    std::mt19937_64 rng(0x52A7C0DEULL);
    const std::string delimiterAlphabet = "abcXYZ019\"_";
    const std::string bodyAlphabet = "abc)\"xZ_ \n\r\t";
    const LexerOptions options = allTokensOptions();

    for (int iteration = 0; iteration < 2000; ++iteration) {
        std::string delimiter;
        const std::size_t delimiterLength = rng() % (kMaxRawDelimiterBytes + 1U);
        for (std::size_t index = 0; index < delimiterLength; ++index) {
            delimiter.push_back(
                delimiterAlphabet[rng() % delimiterAlphabet.size()]);
        }

        const std::string marker = ")" + delimiter + "\"";
        std::string source = "R\"" + delimiter + "(";
        std::string body;
        const std::size_t bodyLength = rng() % 120U;
        for (std::size_t index = 0; index < bodyLength; ++index) {
            body.push_back(bodyAlphabet[rng() % bodyAlphabet.size()]);
        }

        if ((rng() & 1U) != 0) {
            const std::size_t prefixLength = rng() % (marker.size() + 1U);
            body += marker.substr(0, prefixLength);
            if (prefixLength < marker.size()) {
                body.push_back(bodyAlphabet[rng() % bodyAlphabet.size()]);
            }
        }

        source += body;
        source += marker;

        const std::size_t openingParenthesis = 2U + delimiter.size();
        const std::size_t firstClosure =
            source.find(marker, openingParenthesis + 1U);
        CHECK(firstClosure != std::string::npos);
        if (firstClosure == std::string::npos) {
            continue;
        }
        const std::size_t expectedEnd = firstClosure + marker.size();

        const std::vector<Token> whole = scanWhole(source, options);
        const Token* raw = nullptr;
        for (const Token& token : whole) {
            if (token.kind == TokenKind::RawStringLiteral) {
                raw = &token;
                break;
            }
        }
        CHECK(raw != nullptr);
        if (raw != nullptr) {
            CHECK_EQ(raw->text.size(), expectedEnd);
            CHECK(raw->text == source.substr(0, expectedEnd));
            CHECK_EQ(raw->span.end.offset, expectedEnd);
            CHECK_EQ(raw->rawDelimiter, delimiter);
            CHECK(raw->terminated);
        }

        const std::vector<Token> single = scanSingleBytes(source, options);
        CHECK(whole == single);
        const std::vector<Token> random = scanRandomChunks(
            source, rng(), 1 + (rng() % 37U), options);
        CHECK(whole == random);
    }
}

} // namespace

int main() {
    testPhysicalContinuationLocations();
    testCommentAndPreprocessorBoundaries();
    testRawStringMatchingAndFallback();
    testMaximalMunchAndLiterals();
    testAdversarialCorpus();
    testExhaustiveShortSequences();
    testStagingBound();
    testRawClosureOracle();

    if (g_failures == 0) {
        std::cout << "All streaming lexer tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed.\n";
    return 1;
}
