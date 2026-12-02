#include "pike_regex/pike_regex.hpp"

#include <chrono>
#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using pike_regex::kNpos;
using pike_regex::Match;
using pike_regex::Options;
using pike_regex::Regex;
using pike_regex::Span;

namespace {

int g_failures = 0;

void report_failure(const char* file, int line, const std::string& message) {
    ++g_failures;
    std::cerr << "FAIL " << file << ':' << line << " - " << message << '\n';
}

#define CHECK(condition)                                                                      \
    do {                                                                                     \
        if (!(condition)) report_failure(__FILE__, __LINE__, "CHECK(" #condition ")");       \
    } while (false)

#define CHECK_EQ(actual, expected)                                                            \
    do {                                                                                     \
        auto actual_value = (actual);                                                       \
        auto expected_value = (expected);                                                    \
        if (!(actual_value == expected_value)) {                                             \
            ++g_failures;                                                                     \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << " CHECK_EQ(" #actual       \
                      << ", " #expected << ") actual=" << actual_value << " expected="      \
                      << expected_value << '\n';                                               \
        }                                                                                    \
    } while (false)

using GroupExpectation = std::pair<std::size_t, std::size_t>;

void check_match(const Match& match, std::size_t begin, std::size_t end,
                 const std::vector<GroupExpectation>& groups) {
    CHECK(match.found);
    CHECK_EQ(match.begin, begin);
    CHECK_EQ(match.end, end);
    if (match.groups.size() != groups.size()) {
        report_failure(__FILE__, __LINE__, "capture group count mismatch");
        return;
    }
    for (std::size_t i = 0; i < groups.size(); ++i) {
        CHECK_EQ(match.groups[i].begin, groups[i].first);
        CHECK_EQ(match.groups[i].end, groups[i].second);
    }
}

void expect_search(const std::string& pattern, const std::string& text, std::size_t begin,
                   std::size_t end, const std::vector<GroupExpectation>& groups = {},
                   bool expected_found = true, Options options = Options{}) {
    Regex regex(pattern, options);
    if (!regex.valid()) {
        report_failure(__FILE__, __LINE__, "compile failed for " + pattern + ": " + regex.error());
        return;
    }
    Match match = regex.search(text);
    CHECK_EQ(match.found, expected_found);
    if (expected_found) check_match(match, begin, end, groups);
}

void expect_full(const std::string& pattern, const std::string& text, std::size_t begin,
                 std::size_t end, const std::vector<GroupExpectation>& groups = {},
                 bool expected_found = true, Options options = Options{}) {
    Regex regex(pattern, options);
    if (!regex.valid()) {
        report_failure(__FILE__, __LINE__, "compile failed for " + pattern + ": " + regex.error());
        return;
    }
    Match match = regex.full_match(text);
    CHECK_EQ(match.found, expected_found);
    if (expected_found) check_match(match, begin, end, groups);
}

double elapsed_ms(std::chrono::steady_clock::time_point start,
                  std::chrono::steady_clock::time_point finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

void test_compilation() {
    CHECK(Regex("abc").valid());
    CHECK(Regex("(a)(?:b)[c-z]").valid());
    CHECK(Regex("a{0,1000}").valid());

    CHECK(!Regex("(").valid());
    CHECK(!Regex("[a-z").valid());
    CHECK(!Regex("a{2,1}").valid());
    CHECK(!Regex("*a").valid());
    CHECK(!Regex("(?=a)").valid());

    Regex good("(a)(b)");
    CHECK_EQ(good.capture_count(), 2U);
    Regex bad("(");
    CHECK(!bad.error().empty());
}

void test_basic_and_leftmost() {
    expect_search("abc", "xabc y", 1, 4);
    expect_search("abc", "abcd", 0, 3);
    expect_full("abc", "abc", 0, 3);
    expect_full("abc", "abcd", 0, 3, {}, false);

    Regex regex("abc");
    CHECK(regex.is_match("xxabc"));
    CHECK(!regex.is_match("ac"));

    Match match = regex.search("xabc");
    CHECK_EQ(match.text("xabc"), std::string_view("abc"));
    CHECK_EQ(match.span(0).begin, 1U);
    CHECK_EQ(match.span(0).end, 4U);
}

void test_alternation_priority() {
    expect_search("(a|ab)", "ab", 0, 1, {{0, 1}});
    expect_search("(ab|a)", "ab", 0, 2, {{0, 2}});
    expect_search("a|ab", "ab", 0, 1);
    expect_search("b|a", "cb", 1, 2);
    expect_search("x|a|b", "xa", 0, 1);
    expect_search("(?:foo|foobar)", "foobar", 0, 3);
    expect_search("(?:foobar|foo)", "foobar", 0, 6);
}

void test_capture_groups() {
    expect_search("(a+)(b+)", "aaabbb", 0, 6, {{0, 3}, {3, 6}});
    expect_search("((a)(b))", "ab", 0, 2, {{0, 2}, {0, 1}, {1, 2}});
    expect_search("(a)?b", "b", 0, 1, {{kNpos, kNpos}});
    expect_search("(a)+", "aaa", 0, 3, {{2, 3}});
    expect_search("(a){2}", "aaa", 0, 2, {{1, 2}});
    expect_search("(a){2,3}", "aaa", 0, 3, {{2, 3}});
    expect_search("(a){2,3}?", "aaa", 0, 2, {{1, 2}});

    Regex repeated("((a+))+");
    Match match = repeated.search("aaaa");
    check_match(match, 0, 4, {{0, 4}, {0, 4}});

    Regex nested("((a+)+)b");
    Match nested_match = nested.search("aaaaab");
    check_match(nested_match, 0, 6, {{0, 5}, {0, 5}});
}

void test_greedy_and_lazy() {
    expect_search("(a+?)(a+)", "aaaa", 0, 4, {{0, 1}, {1, 4}});
    expect_search("(a*?)(a*)", "aaa", 0, 3, {{0, 0}, {0, 3}});
    expect_search("a+?", "aaa", 0, 1);
    expect_search("a*?", "aaa", 0, 0);
    expect_search("a{2,4}", "aaaaa", 0, 4);
    expect_search("a{2,4}?", "aaaaa", 0, 2);
    expect_search("a{2,}", "aaaa", 0, 4);
    expect_search("a{2,}?", "aaaa", 0, 2);
    expect_search("a{2,4}b", "aaaab", 0, 5);
    expect_search("a{2,4}?b", "aaaab", 0, 5);
    expect_search("(a+?)(b+)", "aaabbb", 0, 6, {{0, 3}, {3, 6}});
}

void test_character_classes_and_escapes() {
    expect_search("[a-z]+", "ABC123abc", 6, 9);
    expect_search("[A-Z]+", "ABC123", 0, 3);
    expect_search("[^0-9]+", "abc123xyz", 0, 3);
    expect_search("[a-c]+", "zabc", 1, 4);
    expect_search("[^b]+", "abba", 0, 1);
    expect_search("\\d+", "a123b45", 1, 4);
    expect_search("\\D+", "123abc", 3, 6);
    expect_search("\\w+", "a_b-1", 0, 3);
    expect_search("\\W+", "a_b-1", 3, 4);
    expect_search("\\s+", "a \n b", 1, 4);
    expect_search("\\S+", " \tabc", 2, 5);
    expect_search("\\(a\\)", "(a)", 0, 3);
    expect_search("[\\d]+", "x123", 1, 4);
    expect_search("[^\\d]+", "12abc", 2, 5);
}

void test_anchors_and_options() {
    expect_search("^abc", "abc", 0, 3);
    expect_search("abc$", "abc", 0, 3);
    expect_search("^$", "", 0, 0);
    expect_search("abc$", "abc\n", 0, 3);
    expect_search("^abc", "x\nabc", 0, 3, {}, false);
    expect_search("abc$", "abc\nx", 0, 3, {}, false);

    Options multiline;
    multiline.line_anchors = true;
    expect_search("^abc", "x\nabc", 2, 5, {}, true, multiline);
    expect_search("abc$", "abc\nx", 0, 3, {}, true, multiline);
    expect_search("^", "a\nb", 0, 0, {}, true, multiline);
    expect_search("^b", "a\nb", 2, 3, {}, true, multiline);

    expect_search("a.b", "a\nb", 0, 3, {}, false);
    Options dot_newline;
    dot_newline.dot_matches_newline = true;
    expect_search("a.b", "a\nb", 0, 3, {}, true, dot_newline);
}

void test_zero_width_loops() {
    expect_search("(a*)*", "aaa", 0, 3, {{3, 3}});
    expect_search("(a*)*", "", 0, 0, {{0, 0}});
    expect_search("(a*)*b", "aaab", 0, 4, {{3, 3}});
    expect_search("(a*?)*b", "aaab", 0, 4, {{3, 3}});
    expect_search("(a*)*?b", "aaab", 0, 4, {{0, 3}});
    expect_search("(a*?)*", "aaa", 0, 0, {{0, 0}});
    expect_search("(a*)*?", "aaa", 0, 0, {{kNpos, kNpos}});
    expect_search("()*", "aaa", 0, 0, {{0, 0}});
    expect_search("()*?", "aaa", 0, 0, {{kNpos, kNpos}});
    expect_search("(a*)*b", "aaa", 0, 0, {}, false);
    expect_search("(a+)+b", "aaaaab", 0, 6, {{0, 5}});
    expect_full("(a*)*", "aaa", 0, 3, {{3, 3}});
    expect_full("(a*)*b", "aaab", 0, 4, {{3, 3}});
}

void test_find_all() {
    Regex letter("a");
    std::vector<Match> matches = letter.find_all("aba");
    CHECK_EQ(matches.size(), 2U);
    CHECK_EQ(matches[0].begin, 0U);
    CHECK_EQ(matches[0].end, 1U);
    CHECK_EQ(matches[1].begin, 2U);
    CHECK_EQ(matches[1].end, 3U);

    Regex stars("a*");
    matches = stars.find_all("aaa");
    CHECK_EQ(matches.size(), 2U);
    check_match(matches[0], 0, 3, {});
    check_match(matches[1], 3, 3, {});

    Regex empty("");
    matches = empty.find_all("ab");
    CHECK_EQ(matches.size(), 3U);
    for (std::size_t i = 0; i < matches.size(); ++i) {
        CHECK_EQ(matches[i].begin, i);
        CHECK_EQ(matches[i].end, i);
    }

    Regex lazy("a?");
    matches = lazy.find_all("aaa");
    CHECK_EQ(matches.size(), 4U);
    CHECK_EQ(matches.back().begin, 3U);
    CHECK_EQ(matches.back().end, 3U);
}

void test_pathological_performance() {
    constexpr std::size_t n = 20000;
    const std::string many_a(n, 'a');

    Regex redos_match("(a+)+b");
    Match match;
    auto start = std::chrono::steady_clock::now();
    bool found = redos_match.search(many_a + "b", match);
    double match_ms = elapsed_ms(start, std::chrono::steady_clock::now());
    std::cout << "perf (a+)+b match n=" << n << " " << match_ms << " ms\n";
    CHECK(found);
    check_match(match, 0, n + 1, {{0, n}});
    CHECK(match_ms < 5000.0);

    Regex redos_miss("(a+)+b");
    Match miss;
    start = std::chrono::steady_clock::now();
    found = redos_miss.search(many_a, miss);
    double miss_ms = elapsed_ms(start, std::chrono::steady_clock::now());
    std::cout << "perf (a+)+b miss n=" << n << " " << miss_ms << " ms\n";
    CHECK(!found);
    CHECK(miss_ms < 5000.0);

    Regex zero_loop("(a*)*");
    Match zero;
    start = std::chrono::steady_clock::now();
    found = zero_loop.search(many_a, zero);
    double zero_ms = elapsed_ms(start, std::chrono::steady_clock::now());
    std::cout << "perf (a*)* n=" << n << " " << zero_ms << " ms\n";
    CHECK(found);
    check_match(zero, 0, n, {{n, n}});
    CHECK(zero_ms < 5000.0);

    constexpr std::size_t bounded_n = 250;
    const std::string bounded_text(bounded_n, 'a');
    Regex bounded("(a?){" + std::to_string(bounded_n) + "}a{" +
                  std::to_string(bounded_n) + "}");
    Match bounded_match;
    start = std::chrono::steady_clock::now();
    found = bounded.search(bounded_text, bounded_match);
    double bounded_ms = elapsed_ms(start, std::chrono::steady_clock::now());
    std::cout << "perf (a?){n}a{n} n=" << bounded_n << " " << bounded_ms << " ms\n";
    CHECK(bounded.valid());
    CHECK(found);
    check_match(bounded_match, 0, bounded_n, {{0, 0}});
    CHECK(bounded_ms < 10000.0);
}

}  // namespace

int main() {
    test_compilation();
    test_basic_and_leftmost();
    test_alternation_priority();
    test_capture_groups();
    test_greedy_and_lazy();
    test_character_classes_and_escapes();
    test_anchors_and_options();
    test_zero_width_loops();
    test_find_all();
    test_pathological_performance();

    if (g_failures == 0) {
        std::cout << "All pike_regex tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " pike_regex test check(s) failed.\n";
    return 1;
}
