#include "gsb/edit_search.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::uint32_t reference_distance(std::string_view a,
                                 std::string_view b) {
    std::vector<std::uint32_t> previous(b.size() + 1);
    std::vector<std::uint32_t> current(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) {
        previous[j] = static_cast<std::uint32_t>(j);
    }
    for (std::size_t i = 1; i <= a.size(); ++i) {
        current[0] = static_cast<std::uint32_t>(i);
        for (std::size_t j = 1; j <= b.size(); ++j) {
            current[j] = std::min(
                {previous[j] + 1, current[j - 1] + 1,
                 previous[j - 1] +
                     (a[i - 1] == b[j - 1] ? 0U : 1U)});
        }
        previous.swap(current);
    }
    return previous[b.size()];
}

std::vector<gsb::Match> reference_pairs(
    const std::vector<std::string>& strings,
    std::uint32_t k) {
    std::vector<gsb::Match> result;
    for (std::uint32_t i = 0; i < strings.size(); ++i) {
        for (std::uint32_t j = i + 1; j < strings.size(); ++j) {
            const std::uint32_t distance =
                reference_distance(strings[i], strings[j]);
            if (distance <= k) {
                result.push_back({i, j, distance});
            }
        }
    }
    return result;
}

void require_equal(const std::vector<gsb::Match>& actual,
                   const std::vector<gsb::Match>& expected,
                   const char* label) {
    if (actual == expected) {
        return;
    }
    std::cerr << "FAILED: " << label << "\nactual=" << actual.size()
              << " expected=" << expected.size() << '\n';
    const std::size_t shown = std::min<std::size_t>(
        10, std::max(actual.size(), expected.size()));
    for (std::size_t i = 0; i < shown; ++i) {
        std::cerr << "  [" << i << "] ";
        if (i < actual.size()) {
            std::cerr << actual[i].first << ',' << actual[i].second << ','
                      << actual[i].distance;
        }
        std::cerr << " | ";
        if (i < expected.size()) {
            std::cerr << expected[i].first << ','
                      << expected[i].second << ','
                      << expected[i].distance;
        }
        std::cerr << '\n';
    }
    for (const auto& match : expected) {
        if (!std::binary_search(actual.begin(), actual.end(), match,
                                [](const gsb::Match& lhs,
                                   const gsb::Match& rhs) {
                                    if (lhs.first != rhs.first) {
                                        return lhs.first < rhs.first;
                                    }
                                    return lhs.second < rhs.second;
                                })) {
            std::cerr << "missing " << match.first << ','
                      << match.second << ',' << match.distance << '\n';
            break;
        }
    }
    std::exit(1);
}

void check_case(const std::vector<std::string>& strings,
                std::uint32_t k,
                const char* label) {
    const auto actual = gsb::find_similar_pairs(strings, k);
    const auto expected = reference_pairs(strings, k);
    if (actual != expected) {
        for (const auto& match : expected) {
            const bool present = std::binary_search(
                actual.begin(), actual.end(), match,
                [](const gsb::Match& lhs, const gsb::Match& rhs) {
                    if (lhs.first != rhs.first) {
                        return lhs.first < rhs.first;
                    }
                    return lhs.second < rhs.second;
                });
            if (!present) {
                std::cerr << "missing detail pair=" << match.first << ','
                          << match.second << " len="
                          << strings[match.first].size() << ','
                          << strings[match.second].size() << " a='"
                          << strings[match.first] << "' b='"
                          << strings[match.second] << "'\n";
                break;
            }
        }
    }
    require_equal(actual, expected, label);
    std::vector<gsb::Match> streamed;
    gsb::EditDistanceSearch(strings, k)
        .for_each([&](std::uint32_t first, std::uint32_t second,
                      std::uint32_t distance) {
            streamed.push_back({first, second, distance});
        });
    require_equal(streamed, expected, label);
}

std::string mutate(std::string text,
                   std::mt19937& random,
                   std::uint32_t edits) {
    static constexpr std::string_view alphabet =
        "ACGTACGTACGT";
    for (std::uint32_t e = 0; e < edits; ++e) {
        const int operation = static_cast<int>(random() % 3);
        if (text.empty() || operation == 0) {
            text.insert(text.begin() + (random() % (text.size() + 1)),
                        alphabet[random() % alphabet.size()]);
        } else if (operation == 1) {
            text.erase(text.begin() + (random() % text.size()));
        } else {
            text[random() % text.size()] =
                alphabet[random() % alphabet.size()];
        }
    }
    return text;
}

}  // namespace

int main() {
    check_case({}, 4, "empty input");
    check_case({"", ""}, 4, "two empty strings");
    check_case({"", "a", "abcd", "abcde", "x"}, 4,
               "short and empty strings");
    check_case({"abc", "abc", "abc", "abd", "ab", "abcde"},
               2, "small duplicate cluster");
    check_case({std::string(256, 'A'), std::string(256, 'A'),
                std::string(256, 'A')},
               1, "long identical cluster");
    check_case({std::string(32, 'A'), std::string(32, 'A'),
                std::string(31, 'A'), std::string(28, 'A')},
               4, "single-character runs and length boundaries");
    check_case({"ACGTACGTACGTACGTACGTACGTACGTACGT",
                "ACGTACGTACGTACGTACGTACGTACGTACGA",
                "ACGTACGTACGTACGTACGTACGTACGTACGT",
                "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
                "ACGTACGTACGTACGTACGTACGTACGTACGA",
                "ACGTACGTACGTACGTACGTACGTACGTACGG",
                "ACGTACGTACGTACGTACGTACGTACGTACGT",
                "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTTTA"},
               1, "interleaved duplicate groups");

    std::mt19937 random(0x5eed1234U);
    for (std::uint32_t k = 0; k <= 4; ++k) {
        for (std::uint32_t round = 0; round < 30; ++round) {
            std::vector<std::string> strings;
            strings.reserve(120);
            for (int i = 0; i < 120; ++i) {
                std::string value;
                const std::uint32_t length =
                    1 + random() % (12 + k * 3);
                for (std::uint32_t j = 0; j < length; ++j) {
                    value.push_back("ACGT"[random() % 4]);
                }
                strings.push_back(std::move(value));
            }
            for (int i = 0; i < 18; ++i) {
                const std::uint32_t parent = random() % strings.size();
                strings.push_back(
                    mutate(strings[parent], random,
                           random() % (k + 2)));
            }
            check_case(strings, k, "randomized differential");
        }
    }

    for (std::uint32_t k = 1; k <= 4; ++k) {
        std::vector<std::string> strings;
        for (int i = 0; i < 600; ++i) {
            std::string value(32, 'A');
            value[random() % value.size()] = "CGT"[random() % 3];
            strings.push_back(std::move(value));
        }
        check_case(strings, k, "dense repeated cluster");
    }

    for (std::uint32_t k = 1; k <= 4; ++k) {
        for (std::uint32_t round = 0; round < 6; ++round) {
            std::vector<std::string> strings;
            strings.reserve(90);
            for (int i = 0; i < 70; ++i) {
                const std::uint32_t length =
                    32 + random() % 225;
                std::string value(length, 'A');
                for (char& c : value) {
                    c = "ACGT"[random() % 4];
                }
                strings.push_back(std::move(value));
            }
            for (int i = 0; i < 20; ++i) {
                const std::uint32_t parent = random() % strings.size();
                std::string copy = strings[parent];
                const std::uint32_t edits = random() % (k + 2);
                copy = mutate(std::move(copy), random, edits);
                strings.push_back(std::move(copy));
            }
            check_case(strings, k, "long randomized differential");
        }
    }

    for (std::uint32_t k = 0; k <= 4; ++k) {
        for (std::uint32_t round = 0; round < 2000; ++round) {
            std::string a;
            std::string b;
            const std::uint32_t length_a = random() % 90;
            const std::uint32_t length_b = random() % 90;
            for (std::uint32_t i = 0; i < length_a; ++i) {
                a.push_back("ACGT"[random() % 4]);
            }
            for (std::uint32_t i = 0; i < length_b; ++i) {
                b.push_back("ACGT"[random() % 4]);
            }
            if (round % 3 == 0) {
                b = mutate(std::move(b), random, random() % 6);
            }
            const std::uint32_t expected = reference_distance(a, b);
            const std::uint32_t actual =
                gsb::levenshtein_distance(a, b, k);
            const std::uint32_t capped =
                expected <= k ? expected : k + 1;
            if (actual != capped) {
                std::cerr << "distance mismatch k=" << k << " actual="
                          << actual << " expected=" << capped << '\n';
                return 1;
            }
        }
    }

    std::cout << "all edit-search tests passed\n";
}
