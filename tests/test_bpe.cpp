#include "bpe/bpe.hpp"
#include "bpe/bpe_c.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(cond) checkTrue((cond), #cond, __FILE__, __LINE__)

using bpe::Token;
using bpe::Vocab;

// The literal reference semantics from the task: every round scans the whole
// sequence left to right, picks the adjacent pair with the smallest priority
// rank (strict update => leftmost occurrence on ties), merges exactly that
// one occurrence, and restarts. Spans are tracked in original byte offsets.
std::vector<Token> naiveEncode(const Vocab& vocab,
                               const uint8_t* data, std::size_t length) {
    struct RefNode {
        uint32_t id;
        uint32_t start;
        uint32_t end;
    };
    std::vector<RefNode> sequence;
    sequence.reserve(length);
    for (uint32_t i = 0; i < length; ++i) {
        sequence.push_back({vocab.byteTokenId(data[i]), i, i + 1u});
    }

    while (sequence.size() >= 2) {
        uint32_t bestRank = std::numeric_limits<uint32_t>::max();
        uint32_t bestResult = 0;
        size_t bestPosition = std::numeric_limits<size_t>::max();
        for (size_t i = 0; i + 1 < sequence.size(); ++i) {
            uint32_t rank = 0;
            uint32_t result = 0;
            if (vocab.lookup(sequence[i].id, sequence[i + 1].id,
                             rank, result) &&
                rank < bestRank) {
                bestRank = rank;
                bestResult = result;
                bestPosition = i;
            }
        }
        if (bestPosition == std::numeric_limits<size_t>::max()) break;
        sequence[bestPosition].id = bestResult;
        sequence[bestPosition].end = sequence[bestPosition + 1].end;
        sequence.erase(sequence.begin() +
                       static_cast<std::ptrdiff_t>(bestPosition + 1));
    }

    std::vector<Token> tokens;
    tokens.reserve(sequence.size());
    for (const RefNode& node : sequence) {
        tokens.push_back({node.id, node.start, node.end});
    }
    return tokens;
}

void assertSameTokens(const std::vector<Token>& expected,
                      const std::vector<Token>& actual,
                      const std::string& label) {
    if (expected.size() != actual.size()) {
        CHECK(false);
        std::printf("  [%s] token count mismatch: naive=%zu fast=%zu\n",
                    label.c_str(), expected.size(), actual.size());
        return;
    }
    for (size_t i = 0; i < expected.size(); ++i) {
        if (expected[i].id != actual[i].id ||
            expected[i].start != actual[i].start ||
            expected[i].end != actual[i].end) {
            CHECK(false);
            std::printf("  [%s] token %zu mismatch: naive=(id=%u,%u,%u) "
                        "fast=(id=%u,%u,%u)\n",
                        label.c_str(), i, expected[i].id, expected[i].start,
                        expected[i].end, actual[i].id, actual[i].start,
                        actual[i].end);
            if (i > 4) break;
        }
    }
    CHECK(true);
}

void checkPartition(const std::vector<Token>& tokens, uint32_t length,
                    const std::string& label) {
    if (length == 0) {
        CHECK(tokens.empty());
        return;
    }
    CHECK(!tokens.empty());
    if (tokens.empty()) return;
    CHECK(tokens.front().start == 0);
    CHECK(tokens.back().end == length);
    for (size_t i = 0; i < tokens.size(); ++i) {
        CHECK(tokens[i].end > tokens[i].start);
        if (i + 1 < tokens.size()) {
            CHECK(tokens[i].end == tokens[i + 1].start);
        }
    }
    CHECK(true);
    (void)label;
}

// Deterministic 100k-rule well-formed vocabulary + realistic mixed text.
struct ScaleFixture {
    std::vector<bpe::Rule> rules;
    std::vector<uint8_t> text;
};

ScaleFixture makeScaleFixture() {
    ScaleFixture fixture;
    std::mt19937_64 rng(0xA258A88129ULL);
    auto nextRandom = [&]() -> uint64_t { return rng(); };

    const std::vector<std::string> fragments = {
        "the", "quick", "brown", "fox", "jumps", "over", "lazy", "dog",
        "hello", "world", "token", "merge", "byte", "offset", "stream",
        "language", "model", "inference", "gateway", "encoding", "engine",
        "performance", "throughput", "utf8", "unicode", "whitespace",
        "人工智能", "子词合并", "分词引擎", "字节偏移", "多语种文本",
        "高速批量编码", "词表优先级", "准确等价",
        "café", "naïve", "résumé", "über", "größe", "élève",
        "привет", "мир", "спасибо", "русский",
        "مرحبا", "العالم", "شكرا",
        "😀", "🚀", "🧠", "🔤",
        "2026", "180", "0123456789", "v1.0.0"
    };

    std::unordered_map<std::string, uint32_t> pieceId;
    pieceId.reserve(200000);
    for (uint32_t b = 0; b < 256; ++b) {
        pieceId.emplace(std::string(1, static_cast<char>(b)), b);
    }
    std::vector<uint32_t> allIds;
    allIds.reserve(110000);
    for (uint32_t b = 0; b < 256; ++b) allIds.push_back(b);
    uint32_t nextId = 256;
    std::unordered_set<uint64_t> usedPairs;
    usedPairs.reserve(200000);

    auto internChain = [&](const std::string& piece) {
        std::string accumulated;
        uint32_t currentId = 0;
        bool first = true;
        for (unsigned char byte : piece) {
            uint32_t byteId = static_cast<uint32_t>(byte);
            if (first) {
                accumulated.push_back(static_cast<char>(byte));
                currentId = byteId;
                first = false;
                continue;
            }
            uint32_t resultId = nextId++;
            fixture.rules.push_back({currentId, byteId, resultId});
            usedPairs.insert((static_cast<uint64_t>(currentId) << 32) |
                             byteId);
            accumulated.push_back(static_cast<char>(byte));
            pieceId.emplace(accumulated, resultId);
            allIds.push_back(resultId);
            currentId = resultId;
        }
    };

    for (const std::string& fragment : fragments) internChain(fragment);

    // Phrase-level chains with spaces and punctuation.
    const std::vector<std::string> phrases = {
        "the quick brown fox", "hello world", "token merge engine",
        "byte offset stream", "人工智能 子词合并", "high throughput bpe",
        "multilang text 2026", "café résumé über",
        "привет мир", "مرحبا العالم"
    };
    for (const std::string& phrase : phrases) internChain(phrase);

    // Fill the ordered table to exactly 100k rules with unique, well-formed
    // id pairs (components always reference already-created tokens).
    while (fixture.rules.size() < 100000) {
        uint32_t left = allIds[nextRandom() % allIds.size()];
        uint32_t right = allIds[nextRandom() % allIds.size()];
        uint64_t key = (static_cast<uint64_t>(left) << 32) | right;
        if (!usedPairs.insert(key).second) continue;
        uint32_t result = nextId++;
        fixture.rules.push_back({left, right, result});
        allIds.push_back(result);
    }

    // Assemble a ~1.5 MB realistic stream.
    std::vector<uint8_t>& text = fixture.text;
    text.reserve(1500000);
    const char* separators[] = {" ", "  ", "\n", "\t", ", ", ". ", "! ",
                                " "};
    while (text.size() < 1400000) {
        uint64_t choice = nextRandom() % 100;
        if (choice < 70) {
            const std::string& fragment =
                fragments[nextRandom() % fragments.size()];
            text.insert(text.end(), fragment.data(),
                        fragment.data() + fragment.size());
        } else if (choice < 90) {
            const std::string& phrase =
                phrases[nextRandom() % phrases.size()];
            text.insert(text.end(), phrase.data(), phrase.data() + phrase.size());
        } else if (choice < 97) {
            const char* separator = separators[nextRandom() % 8];
            std::size_t len = std::strlen(separator);
            text.insert(text.end(), separator, separator + len);
        } else {
            // Sparse arbitrary / invalid bytes to exercise fallback paths.
            text.push_back(static_cast<uint8_t>(nextRandom() & 0xFF));
        }
        const char* separator = separators[nextRandom() % 8];
        std::size_t len = std::strlen(separator);
        text.insert(text.end(), separator, separator + len);
    }
    // Explicit adversarial tails and runs.
    const std::string longRun(20000, 'a');
    text.insert(text.end(), longRun.data(), longRun.data() + longRun.size());
    const std::string cjkRun(5000, '\xE4'); // placeholder replaced below
    text.insert(text.end(), cjkRun.data(), cjkRun.data() + cjkRun.size());
    const std::string cjkRepeat = "\xE4\xB8\xAD"; // 中
    for (int i = 0; i < 3000; ++i) {
        text.insert(text.end(), cjkRepeat.data(), cjkRepeat.data() + 3);
    }
    static const uint8_t invalidTail[] = {0xFF, 0xFE, 0x80, 0xE4, 0xB8,
                                          0xF0, 0x9F, 0x98};
    text.insert(text.end(), invalidTail, invalidTail + sizeof(invalidTail));
    return fixture;
}

void testEmptyAndSingleBytes() {
    Vocab vocab = Vocab::fromRules({});
    bpe::Encoder encoder(vocab);
    std::vector<Token> empty =
        encoder.encode(static_cast<const uint8_t*>(nullptr), 0);
    CHECK(empty.empty());

    std::vector<uint8_t> allBytes(256);
    for (int i = 0; i < 256; ++i) allBytes[i] = static_cast<uint8_t>(i);
    std::vector<Token> tokens = encoder.encode(allBytes.data(), 256);
    CHECK(tokens.size() == 256);
    for (uint32_t i = 0; i < 256; ++i) {
        CHECK(tokens[i].id == i);
        CHECK(tokens[i].start == i);
        CHECK(tokens[i].end == i + 1);
    }
}

void testRandomDifferentialFuzz() {
    std::mt19937 rng(0x12345678u);
    for (int iteration = 0; iteration < 2500; ++iteration) {
        uint32_t ruleCount = rng() % 60;
        std::vector<bpe::Rule> rules;
        std::unordered_set<uint64_t> pairs;
        for (uint32_t r = 0; r < ruleCount; ++r) {
            uint32_t left = rng() % 48;
            uint32_t right = rng() % 48;
            uint64_t key = (static_cast<uint64_t>(left) << 32) | right;
            if (!pairs.insert(key).second) {
                --r;
                continue;
            }
            uint32_t result = rng() % 900; // may alias component ids
            rules.push_back({left, right, result});
        }
        Vocab vocab = Vocab::fromRules(std::move(rules));
        bpe::Encoder encoder(vocab);

        uint32_t length = rng() % 220;
        std::vector<uint8_t> data(length);
        for (uint32_t i = 0; i < length; ++i) {
            uint32_t mode = rng() % 10;
            if (mode < 6) data[i] = static_cast<uint8_t>(rng() % 16);
            else if (mode < 9) data[i] = static_cast<uint8_t>('a' + (rng() % 26));
            else data[i] = static_cast<uint8_t>(rng() & 0xFF);
        }

        std::vector<Token> expected = naiveEncode(vocab, data.data(), length);
        bpe::Scratch scratch;
        std::vector<Token> actual;
        encoder.encodeInto(data.data(), length, actual, scratch);
        assertSameTokens(expected, actual, "fuzz#" + std::to_string(iteration));
        checkPartition(actual, length, "fuzz-partition");

        // Scratch reuse must produce identical results.
        std::vector<Token> again;
        encoder.encodeInto(data.data(), length, again, scratch);
        assertSameTokens(actual, again, "fuzz-reuse#" + std::to_string(iteration));
    }
}

void testRepeatDegenerate() {
    // Doubling chain over byte 'a' (id 97): rank r merges token T_r with
    // itself into T_{r+1}. Stresses long overlapping repetition chains and
    // the quadratic-naive comparison path.
    std::vector<bpe::Rule> rules;
    uint32_t nextId = 300;
    uint32_t current = 97;
    for (int level = 0; level < 80; ++level) {
        uint32_t result = nextId++;
        rules.push_back({current, current, result});
        current = result;
    }
    Vocab vocab = Vocab::fromRules(std::move(rules));
    bpe::Encoder encoder(vocab);

    const std::string repeated(20000, 'a');
    const uint8_t* data = reinterpret_cast<const uint8_t*>(repeated.data());
    std::vector<Token> expected = naiveEncode(vocab, data, repeated.size());
    std::vector<Token> actual = encoder.encode(data, repeated.size());
    assertSameTokens(expected, actual, "repeat-20000");
    checkPartition(actual, static_cast<uint32_t>(repeated.size()), "repeat");
    std::printf("  repeat-20000 -> %zu tokens (naive == fast)\n",
                actual.size());

    // Same for a CJK character repeated (3-byte atom sequence 中 = E4 B8 AD).
    const std::string cjkUnit = "\xE4\xB8\xAD";
    std::string cjkRepeat;
    for (int i = 0; i < 5000; ++i) cjkRepeat += cjkUnit;
    std::vector<Token> cjkExpected =
        naiveEncode(vocab, reinterpret_cast<const uint8_t*>(cjkRepeat.data()),
                    cjkRepeat.size());
    std::vector<Token> cjkActual = encoder.encode(
        reinterpret_cast<const uint8_t*>(cjkRepeat.data()), cjkRepeat.size());
    assertSameTokens(cjkExpected, cjkActual, "cjk-repeat");
    checkPartition(cjkActual, static_cast<uint32_t>(cjkRepeat.size()),
                   "cjk-repeat");
}

void testInvalidUtf8AndBoundaries() {
    std::vector<bpe::Rule> rules = {
        {0xE4u, 0xB8u, 400u},
        {400u, 0xADu, 401u},       // full 中 merged across its 3 bytes
        {0xF0u, 0x9Fu, 402u},
        {402u, 0x98u, 403u},
        {403u, 0x80u, 404u},      // 😀 = F0 9F 98 80
        {0xFFu, 0xFEu, 405u},     // invalid byte pair rule
        {0x20u, 0x20u, 406u},     // double space
        {0x20u, 0x61u, 407u},     // " a"
    };
    Vocab vocab = Vocab::fromRules(std::move(rules));
    bpe::Encoder encoder(vocab);

    const uint8_t cases[][16] = {
        {0xFF, 0xFE},
        {0xE4, 0xB8},                       // truncated 3-byte sequence
        {0xF0, 0x9F, 0x98},                 // truncated 4-byte sequence
        {0xE4, 0xB8, 0xAD},                 // valid 中
        {0xF0, 0x9F, 0x98, 0x80},           // valid 😀
        {0x20, 0x20, 0x61, 0x20, 0x61},     // "  a a"
        {0x80}, {0xC0}, {0xC1}, {0xF5}, {0xFF}, // lone invalid/edge bytes
        {0x61, 0xE4, 0xB8, 0x62, 0xF0, 0x9F, 0x98, 0xFF}
    };
    const size_t lengths[] = {2, 2, 3, 3, 4, 5, 1, 1, 1, 1, 1, 8};
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        std::vector<Token> expected =
            naiveEncode(vocab, cases[c], lengths[c]);
        std::vector<Token> actual = encoder.encode(cases[c], lengths[c]);
        std::string label = "utf8-case-" + std::to_string(c);
        assertSameTokens(expected, actual, label);
        checkPartition(actual, static_cast<uint32_t>(lengths[c]), label);
    }
}

void testLoaderAndCApi() {
    const char* tmpDir = std::getenv("TMPDIR");
    std::string dir = (tmpDir != nullptr && *tmpDir != '\0')
                          ? std::string(tmpDir)
                          : std::string(".");
    std::string vocabPath = dir + "/bpe_test_vocab.txt";
    {
        std::ofstream out(vocabPath, std::ios::binary | std::ios::trunc);
        out << "# ordered merge vocabulary (test)\n"
               "\n"
               "a b\n"
               "ab c\n"
               "\\x20 x\n"
               "10 20\n";
    }

    Vocab vocab = Vocab::loadMergeFile(vocabPath);
    CHECK(vocab.ruleCount() == 4);
    uint32_t rank = 0, result = 0;
    CHECK(vocab.lookup(97, 98, rank, result) && rank == 0 && result == 256);
    CHECK(vocab.lookup(256, 99, rank, result) && rank == 1 && result == 257);
    CHECK(vocab.lookup(32, 120, rank, result) && rank == 2 && result == 258);
    CHECK(vocab.lookup(10, 20, rank, result) && rank == 3 && result == 259);

    // Parse error path.
    std::string badPath = dir + "/bpe_test_bad_vocab.txt";
    {
        std::ofstream out(badPath, std::ios::binary | std::ios::trunc);
        out << "only_one_field\n";
    }
    bool threw = false;
    try {
        Vocab::loadMergeFile(badPath);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);

    // C ABI smoke test including undersized-capacity contract.
    char errorBuffer[256] = {0};
    bpe_vocab* handle = bpe_vocab_load(vocabPath.c_str(), errorBuffer,
                                       sizeof(errorBuffer));
    CHECK(handle != nullptr);
    if (handle != nullptr) {
        CHECK(bpe_vocab_rule_count(handle) == 4);
        const uint8_t input[] = {'a', 'b', 'c', ' ', 'x'};
        int needed = bpe_encode(handle, input, sizeof(input), nullptr, nullptr,
                                nullptr, 0);
        CHECK(needed > 0);
        std::vector<int32_t> ids(static_cast<size_t>(needed));
        std::vector<uint32_t> starts(static_cast<size_t>(needed));
        std::vector<uint32_t> ends(static_cast<size_t>(needed));
        int written = bpe_encode(handle, input, sizeof(input), ids.data(),
                                 starts.data(), ends.data(),
                                 ids.size());
        CHECK(written == needed);

        int32_t* allocIds = nullptr;
        uint32_t *allocStarts = nullptr, *allocEnds = nullptr;
        size_t count = 0;
        int status = bpe_encode_alloc(handle, input, sizeof(input), &allocIds,
                                     &allocStarts, &allocEnds, &count);
        CHECK(status == BPE_OK);
        CHECK(count == static_cast<size_t>(written));
        for (size_t i = 0; i < count; ++i) {
            CHECK(allocIds[i] == ids[i]);
            CHECK(allocStarts[i] == starts[i]);
            CHECK(allocEnds[i] == ends[i]);
        }
        bpe_free(allocIds);
        bpe_free(allocStarts);
        bpe_free(allocEnds);
        bpe_vocab_free(handle);
    }
    CHECK(std::strcmp(bpe_version(), "1.0.0") == 0);

    std::remove(vocabPath.c_str());
    std::remove(badPath.c_str());
}

void testLargeScaleEquivalenceAndInvariants() {
    ScaleFixture fixture = makeScaleFixture();
    CHECK(fixture.rules.size() == 100000);
    Vocab vocab = Vocab::fromRules(std::move(fixture.rules));
    bpe::Encoder encoder(vocab);

    // Exact differential on a prefix that the naive scanner can finish.
    const size_t prefixLength = 6000;
    std::vector<Token> expected = naiveEncode(
        vocab, fixture.text.data(), prefixLength);
    std::vector<Token> actual =
        encoder.encode(fixture.text.data(), prefixLength);
    assertSameTokens(expected, actual, "scale-prefix-6k");
    checkPartition(actual, static_cast<uint32_t>(prefixLength),
                   "scale-prefix");

    // Full multi-MB stream: structural invariants + timing only.
    bpe::Scratch scratch;
    std::vector<Token> tokens;
    auto begin = std::chrono::steady_clock::now();
    encoder.encodeInto(fixture.text.data(), fixture.text.size(), tokens,
                       scratch);
    auto end = std::chrono::steady_clock::now();
    checkPartition(tokens, static_cast<uint32_t>(fixture.text.size()),
                   "scale-full");
    double seconds =
        std::chrono::duration<double>(end - begin).count();
    double mbPerSecond =
        (static_cast<double>(fixture.text.size()) / (1024.0 * 1024.0)) /
        seconds;
    std::printf("  scale full: %zu bytes -> %zu tokens in %.3f s "
                "(%.1f MiB/s)\n",
                fixture.text.size(), tokens.size(), seconds, mbPerSecond);
}

// Clean canonical 100k hierarchy (prefix-sharing chains + unique id fillers)
// forces the monotonic rank-sweep fast path; compare it against the naive
// reference on a merge-rich stream and check invariants on a larger one.
void testCleanMonotonicScale() {
    std::mt19937_64 rng(0xC1EA7B01ULL);
    const std::vector<std::string> words = {
        "the", "quick", "brown", "fox", "jumps", "over", "lazy", "dog",
        "hello", "world", "token", "merge", "engine", "throughput",
        "whitespace", "batch", "multilingual", "encoding",
        "人工智能", "子词合并", "分词引擎", "字节偏移", "高频空白",
        "café", "naïve", "résumé", "привет", "мир", "مرحبا", "😀"};

    std::unordered_map<std::string, uint32_t> pieceId;
    pieceId.reserve(200000);
    for (uint32_t b = 0; b < 256; ++b) {
        pieceId.emplace(std::string(1, static_cast<char>(b)), b);
    }
    std::vector<bpe::Rule> rules;
    rules.reserve(100000);
    std::unordered_set<uint64_t> usedPairs;
    usedPairs.reserve(200000);
    std::vector<uint32_t> allIds;
    allIds.reserve(110000);
    for (uint32_t b = 0; b < 256; ++b) allIds.push_back(b);

    auto chain = [&](const std::string& piece) {
        std::string prefix;
        uint32_t currentId = 0;
        bool have = false;
        for (unsigned char byte : piece) {
            prefix.push_back(static_cast<char>(byte));
            auto existing = pieceId.find(prefix);
            if (existing != pieceId.end()) {
                currentId = existing->second;
                have = true;
                continue;
            }
            const uint32_t byteId = static_cast<uint32_t>(byte);
            if (!have) {
                currentId = byteId;
                have = true;
                continue;
            }
            const uint32_t rank = static_cast<uint32_t>(rules.size());
            const uint32_t resultId = 256u + rank;
            const uint64_t key =
                (static_cast<uint64_t>(currentId) << 32) | byteId;
            CHECK(usedPairs.insert(key).second);
            rules.push_back({currentId, byteId, resultId});
            pieceId.emplace(prefix, resultId);
            allIds.push_back(resultId);
            currentId = resultId;
        }
    };
    for (const std::string& word : words) chain(word);
    while (rules.size() < 100000) {
        uint32_t left = allIds[rng() % allIds.size()];
        uint32_t right = allIds[rng() % allIds.size()];
        uint64_t key = (static_cast<uint64_t>(left) << 32) | right;
        if (!usedPairs.insert(key).second) continue;
        uint32_t result = 256u + static_cast<uint32_t>(rules.size());
        rules.push_back({left, right, result});
        allIds.push_back(result);
    }
    CHECK(rules.size() == 100000);

    Vocab vocab = Vocab::fromRules(std::move(rules));
    CHECK(vocab.monotonic());
    bpe::Encoder encoder(vocab);

    std::string text;
    text.reserve(20000);
    while (text.size() < 12000) {
        const std::string& word = words[rng() % words.size()];
        text += word;
        text.push_back(rng() % 3 == 0 ? ' ' : '\n');
    }
    text += std::string(256, 'a');
    const std::string cjk = "\xE4\xB8\xAD";
    for (int i = 0; i < 128; ++i) text += cjk;
    static const uint8_t edge[] = {0xFF, 0xFE, 0xE4, 0xB8, 0xF0, 0x9F, 0x98};
    text.append(reinterpret_cast<const char*>(edge), sizeof(edge));

    const uint8_t* data = reinterpret_cast<const uint8_t*>(text.data());
    std::vector<Token> expected = naiveEncode(vocab, data, text.size());
    std::vector<Token> actual = encoder.encode(data, text.size());
    assertSameTokens(expected, actual, "clean-monotonic-12k");
    checkPartition(actual, static_cast<uint32_t>(text.size()),
                   "clean-monotonic");
    std::printf("  clean monotonic 100k: %zu bytes -> %zu tokens "
                "(sweep == naive)\n", text.size(), actual.size());

    std::string big;
    big.reserve(400000);
    while (big.size() < 300000) {
        const std::string& word = words[rng() % words.size()];
        big += word;
        big.push_back(' ');
    }
    bpe::Scratch scratch;
    std::vector<Token> tokens;
    encoder.encodeInto(reinterpret_cast<const uint8_t*>(big.data()),
                       big.size(), tokens, scratch);
    checkPartition(tokens, static_cast<uint32_t>(big.size()),
                   "clean-monotonic-big");
}

} // namespace

int main() {
    testEmptyAndSingleBytes();
    testRandomDifferentialFuzz();
    testRepeatDegenerate();
    testInvalidUtf8AndBoundaries();
    testLoaderAndCApi();
    testLargeScaleEquivalenceAndInvariants();
    testCleanMonotonicScale();

    std::printf("\nbpe_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
