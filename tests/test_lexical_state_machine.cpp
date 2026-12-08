#include "gsb/lexical_state_machine.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace gsb::lex;

#define GSB_REQUIRE(condition)                                                                  \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            std::cerr << "GSB requirement failed: " #condition " at " << __FILE__ << ':'        \
                      << __LINE__ << '\n';                                                      \
            return 1;                                                                           \
        }                                                                                       \
    } while (0)

namespace {

LexerState parse_whole(std::string_view input) {
    LexerState state{};
    advance(state, input);
    return state;
}

bool verify_chunks(const std::vector<std::string_view>& chunks, const LexerState& reference,
                   Verdict expected) {
    LexerState state{};
    for (std::string_view chunk : chunks) {
        advance(state, chunk);
    }
    const Verdict actual = finish(state);
    if (actual.status != expected.status || actual.error != expected.error ||
        !(state == reference)) {
        std::cerr << "Segmentation mismatch: expected status="
                  << static_cast<int>(expected.status) << " error="
                  << static_cast<int>(expected.error) << ", actual status="
                  << static_cast<int>(actual.status) << " error="
                  << static_cast<int>(actual.error) << " state_equal="
                  << (state == reference) << '\n';
        return false;
    }
    return true;
}

int check_segmentation_equivalence(const std::string& input, std::mt19937& rng) {
    LexerState reference{};
    for (unsigned char byte : input) {
        const auto value = static_cast<std::uint8_t>(byte);
        advance_bytes(reference, &value, 1);
    }
    const Verdict expected = finish(reference);

    GSB_REQUIRE(verify_chunks({std::string_view{input}}, reference, expected));

    for (std::size_t cut = 1; cut < input.size(); ++cut) {
        std::vector<std::string_view> chunks;
        chunks.push_back(std::string_view{input}.substr(0, cut));
        chunks.push_back(std::string_view{input}.substr(cut));
        GSB_REQUIRE(verify_chunks(chunks, reference, expected));
    }

    for (std::size_t width = 1; width <= 16; ++width) {
        std::vector<std::string_view> chunks;
        for (std::size_t position = 0; position < input.size(); position += width) {
            const std::size_t length = std::min(width, input.size() - position);
            chunks.emplace_back(input.data() + position, length);
        }
        GSB_REQUIRE(verify_chunks(chunks, reference, expected));
    }

    for (int trial = 0; trial < 256; ++trial) {
        std::vector<std::string_view> chunks;
        std::size_t position = 0;
        while (position < input.size()) {
            const std::size_t maximum = std::min<std::size_t>(13, input.size() - position);
            const std::size_t length = 1 + static_cast<std::size_t>(rng() % maximum);
            chunks.emplace_back(input.data() + position, length);
            position += length;
        }
        GSB_REQUIRE(verify_chunks(chunks, reference, expected));
    }
    return 0;
}

int test_known_verdicts() {
    const std::string valid_source = R"GSB(
// line comment with café and 😀
/* block comment with é and ☃ */
int identifier_é$ = 42;
double pi = 3.14159e-2;
float leading_dot = .5;
int hexadecimal = 0xDEADBEEF;
int binary = 0b1010;
int octal = 077;
const char* text = "hello \"world\" \u00e9 \x41 \n";
char apostrophe = '\'';
// EOF line comment is complete
)GSB";

    GSB_REQUIRE(finish(parse_whole(valid_source)).status == LexStatus::Ok);
    GSB_REQUIRE(finish(parse_whole("// comment without newline")).status == LexStatus::Ok);
    GSB_REQUIRE(finish(parse_whole("/* closed */")).status == LexStatus::Ok);
    GSB_REQUIRE(finish(parse_whole("\"escaped \\\"quote\\\"\"")).status == LexStatus::Ok);
    GSB_REQUIRE(finish(parse_whole("0x1p-4")).status == LexStatus::Ok);
    GSB_REQUIRE(finish(parse_whole("1.")).status == LexStatus::Ok);

    struct InvalidCase {
        const char* source;
        LexError error;
    };
    const InvalidCase invalid_cases[] = {
        {R"GSB("unterminated)GSB", LexError::UnterminatedString},
        {R"GSB("bad \u12")GSB", LexError::UnterminatedUnicodeEscape},
        {R"GSB("bad \x")GSB", LexError::InvalidEscapeSequence},
        {R"GSB(/* unterminated)GSB", LexError::UnterminatedComment},
        {R"GSB(0x)GSB", LexError::MalformedNumber},
        {R"GSB(1e+)GSB", LexError::MalformedNumber},
        {R"GSB(1.2e)GSB", LexError::MalformedNumber},
        {R"GSB(0b2)GSB", LexError::MalformedNumber},
        {R"GSB(018)GSB", LexError::MalformedNumber},
    };

    for (const InvalidCase& test_case : invalid_cases) {
        const Verdict verdict = finish(parse_whole(test_case.source));
        GSB_REQUIRE(verdict.status == LexStatus::Rejected);
        GSB_REQUIRE(verdict.error == test_case.error);
    }

    std::string invalid_lead = "abc";
    invalid_lead.push_back(static_cast<char>(0xFF));
    GSB_REQUIRE(finish(parse_whole(invalid_lead)).error == LexError::InvalidUtf8Lead);

    std::string truncated_utf8;
    truncated_utf8.push_back(static_cast<char>(0xC3));
    GSB_REQUIRE(finish(parse_whole(truncated_utf8)).error == LexError::TruncatedUtf8);

    std::string split_invalid_continuation;
    split_invalid_continuation.push_back(static_cast<char>(0xC3));
    split_invalid_continuation.push_back('(');
    GSB_REQUIRE(finish(parse_whole(split_invalid_continuation)).error ==
                LexError::InvalidUtf8Continuation);

    std::string overlong_utf8;
    overlong_utf8.push_back(static_cast<char>(0xC0));
    overlong_utf8.push_back(static_cast<char>(0x80));
    GSB_REQUIRE(finish(parse_whole(overlong_utf8)).status == LexStatus::Rejected);

    std::string surrogate_utf8 = "\xED\xA0\x80";
    GSB_REQUIRE(finish(parse_whole(surrogate_utf8)).status == LexStatus::Rejected);

    std::string above_max_utf8 = "\xF4\x90\x80\x80";
    GSB_REQUIRE(finish(parse_whole(above_max_utf8)).status == LexStatus::Rejected);
    return 0;
}

int test_utf8_split_and_contexts(std::mt19937& rng) {
    const std::uint8_t first[][4] = {
        {0xC3, 0xA9, 0, 0},
        {0xE2, 0x82, 0xAC, 0},
        {0xF0, 0x9F, 0x98, 0x80},
    };
    const std::size_t lengths[] = {2, 3, 4};

    for (std::size_t sequence_index = 0; sequence_index < std::size(lengths);
         ++sequence_index) {
        const std::uint8_t* sequence = first[sequence_index];
        const std::size_t length = lengths[sequence_index];
        const std::string codepoint(reinterpret_cast<const char*>(sequence), length);

        for (std::size_t cut = 1; cut < length; ++cut) {
            LexerState split{};
            advance_bytes(split, sequence, cut);
            GSB_REQUIRE(split.utf8_expected == length - 1);
            GSB_REQUIRE(split.utf8_have == cut - 1);
            GSB_REQUIRE(current_status(split) == LexStatus::Partial);
            advance_bytes(split, sequence + cut, length - cut);
            GSB_REQUIRE(finish(split).status == LexStatus::Ok);
        }

        const std::vector<std::string> contexts = {
            "identifier_" + codepoint + "_tail",
            "\"" + codepoint + "\"",
            "// comment " + codepoint + "\n",
            "/* block " + codepoint + " */",
            "123" + codepoint + "_suffix",
            "abc " + codepoint + " def",
        };
        for (const std::string& context : contexts) {
            GSB_REQUIRE(check_segmentation_equivalence(context, rng) == 0);
        }
    }
    return 0;
}

int test_segmentation_corpus(std::mt19937& rng) {
    const std::vector<std::string> corpus = {
        "identifier_value_123",
        "caf\xc3\xa9_${x}",
        "auto x = 0x1Fp+4; // end\n",
        R"GSB("split across \"escaped\" boundaries \u1234 \xAB")GSB",
        "/* one\nline? no, block */",
        "// comment with \xE2\x82\xAC and \xF0\x9F\x98\x80\n",
        "number 3.14159e-10 suffix",
        "0b101101 077 0xDEADBEEF",
        "\""};
    for (const std::string& input : corpus) {
        GSB_REQUIRE(check_segmentation_equivalence(input, rng) == 0);
    }

    const char alphabet[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$ \t\n\r/"
        "\\*\"'.eExuU+-,;:(){}[]=<>!&|?#@";
    const std::size_t alphabet_size = std::char_traits<char>::length(alphabet);

    const std::vector<std::string> utf8_fragments = {
        "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\xC3", "\xE2\x82", "\xF0\x9F"};

    for (int trial = 0; trial < 160; ++trial) {
        std::string input;
        const std::size_t length = rng() % 96;
        for (std::size_t index = 0; index < length; ++index) {
            if (rng() % 100 < 72) {
                input.push_back(alphabet[rng() % alphabet_size]);
            } else {
                const std::string& fragment = utf8_fragments[rng() % utf8_fragments.size()];
                input += fragment;
            }
        }
        GSB_REQUIRE(check_segmentation_equivalence(input, rng) == 0);
    }
    return 0;
}

int test_checkpoints_and_pool() {
    using Pool = StatePool<kDefaultBranchCount, kDefaultCheckpointCapacity>;
    static_assert(Pool::pool_bytes <= kStatePoolByteLimit);

    Pool pool;
    std::vector<std::uint8_t> ids;
    ids.reserve(kDefaultBranchCount);
    for (std::uint8_t id = 0; id < kDefaultBranchCount; ++id) {
        const std::uint8_t acquired = pool.acquire();
        GSB_REQUIRE(acquired == id);
        ids.push_back(acquired);
    }
    GSB_REQUIRE(pool.acquire() == kInvalidBranchId);
    GSB_REQUIRE(Pool::pool_bytes <= kStatePoolByteLimit);
    std::cout << "StatePool<64,64> storage: " << Pool::pool_bytes
              << " bytes (" << static_cast<double>(Pool::pool_bytes) / 1024.0
              << " KiB, limit 128 KiB)\n";

    const std::uint8_t branch = ids[0];
    LexerState& state = pool.state(branch);
    advance(state, "int value = 12");
    const LexerState checkpoint_state = state;
    const Checkpoint first_checkpoint = pool.save_checkpoint(branch);
    GSB_REQUIRE(first_checkpoint.valid);

    advance(state, "34; // verification");
    GSB_REQUIRE(state.mode == Mode::LineComment);
    const Checkpoint second_checkpoint = pool.save_checkpoint(branch);
    GSB_REQUIRE(second_checkpoint.valid);
    advance(state, "\nnext = 7");

    GSB_REQUIRE(pool.rollback(first_checkpoint));
    GSB_REQUIRE(state == checkpoint_state);
    GSB_REQUIRE(!pool.rollback(second_checkpoint));

    LexerState alternate_reference{};
    advance(alternate_reference, "int value = 12");
    advance(alternate_reference, "345;");
    advance(state, "345;");
    GSB_REQUIRE(state == alternate_reference);

    const Checkpoint replacement_checkpoint = pool.save_checkpoint(branch);
    GSB_REQUIRE(replacement_checkpoint.slot == 1);
    advance(state, "_changed");
    GSB_REQUIRE(pool.rollback_latest(branch));
    GSB_REQUIRE(state == alternate_reference);

    pool.release(branch);
    GSB_REQUIRE(pool.acquire() == branch);

    for (std::uint8_t id : ids) {
        LexerState& branch_state = pool.state(id);
        const std::string fragment =
            "branch_" + std::to_string(static_cast<unsigned>(id)) + "_" +
            std::string(1, static_cast<char>('a' + (id % 26)));
        advance(branch_state, fragment);
        const LexerState saved_state = branch_state;
        const Checkpoint checkpoint = pool.save_checkpoint(id);
        GSB_REQUIRE(checkpoint.valid);
        advance(branch_state, "_candidate");
        GSB_REQUIRE(pool.rollback(checkpoint));
        GSB_REQUIRE(branch_state == saved_state);
    }

    const std::string million_identifier(1'000'000, 'a');
    LexerState& long_state = pool.state(ids[63]);
    const LexerState long_before_checkpoint = long_state;
    const Checkpoint long_checkpoint = pool.save_checkpoint(ids[63]);
    advance(long_state, million_identifier);
    GSB_REQUIRE(long_state.byte_count ==
                long_before_checkpoint.byte_count + million_identifier.size());
    GSB_REQUIRE(pool.rollback(long_checkpoint));
    GSB_REQUIRE(long_state == long_before_checkpoint);
    GSB_REQUIRE(Pool::pool_bytes == sizeof(Pool));

    StatePool<2, 2> small_pool;
    const std::uint8_t small_branch = small_pool.acquire();
    const Checkpoint c0 = small_pool.save_checkpoint(small_branch);
    const Checkpoint c1 = small_pool.save_checkpoint(small_branch);
    const Checkpoint c2 = small_pool.save_checkpoint(small_branch);
    GSB_REQUIRE(c0.valid && c1.valid && !c2.valid);
    advance(small_pool.state(small_branch), "abc");
    GSB_REQUIRE(small_pool.rollback(c0));
    GSB_REQUIRE(small_pool.state(small_branch).byte_count == 0);
    GSB_REQUIRE(!small_pool.rollback(c1));
    return 0;
}

int test_machine_wrapper() {
    LexicalMachine machine;
    AdvanceResult result = machine.advance(std::string_view{"/* split "});
    GSB_REQUIRE(result.status == LexStatus::Partial);
    result = machine.advance(std::string_view{"comment */"});
    GSB_REQUIRE(result.status == LexStatus::Ok);
    GSB_REQUIRE(machine.finish().status == LexStatus::Ok);

    machine.reset();
    machine.advance(std::string_view{"\"open"});
    GSB_REQUIRE(machine.finish().status == LexStatus::Rejected);
    machine.restore(LexerState{});
    GSB_REQUIRE(machine.finish().status == LexStatus::Ok);
    return 0;
}

}  // namespace

int main() {
    std::mt19937 rng(0x4EC835FAu);
    if (test_known_verdicts() != 0) {
        return 1;
    }
    if (test_utf8_split_and_contexts(rng) != 0) {
        return 1;
    }
    if (test_segmentation_corpus(rng) != 0) {
        return 1;
    }
    if (test_checkpoints_and_pool() != 0) {
        return 1;
    }
    if (test_machine_wrapper() != 0) {
        return 1;
    }
    std::cout << "All lexical state machine tests passed.\n";
    return 0;
}
