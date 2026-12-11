#include "gsb/edit_search.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__) || defined(__unix__)
#include <sys/resource.h>
#endif

namespace {

std::uint32_t full_distance(std::string_view a, std::string_view b) {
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

std::uint64_t naive_count(const std::vector<std::string>& strings,
                          std::uint32_t k) {
    std::uint64_t count = 0;
    for (std::size_t i = 0; i < strings.size(); ++i) {
        for (std::size_t j = i + 1; j < strings.size(); ++j) {
            const auto left = static_cast<std::uint32_t>(
                strings[i].size());
            const auto right = static_cast<std::uint32_t>(
                strings[j].size());
            const std::uint32_t difference =
                left > right ? left - right : right - left;
            if (difference <= k &&
                full_distance(strings[i], strings[j]) <= k) {
                ++count;
            }
        }
    }
    return count;
}

void mutate(std::string& text,
            std::mt19937_64& random,
            std::uint32_t edits,
            std::string_view alphabet) {
    for (std::uint32_t edit = 0; edit < edits; ++edit) {
        const int operation = static_cast<int>(random() % 3);
        if (text.empty() || operation == 0) {
            text.insert(
                text.begin() +
                    static_cast<std::ptrdiff_t>(random() % (text.size() + 1)),
                alphabet[static_cast<std::size_t>(
                    random() % alphabet.size())]);
        } else if (operation == 1) {
            text.erase(text.begin() +
                       static_cast<std::ptrdiff_t>(random() % text.size()));
        } else {
            text[static_cast<std::size_t>(random() % text.size())] =
                alphabet[static_cast<std::size_t>(
                    random() % alphabet.size())];
        }
    }
}

long peak_rss_kib() {
#if defined(__APPLE__) || defined(__unix__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        return usage.ru_maxrss / 1024;
#else
        return usage.ru_maxrss;
#endif
    }
#endif
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 200000;
    std::uint32_t k = 2;
    std::string mode = "random";
    bool stream = false;
    if (argc >= 2) {
        n = static_cast<std::size_t>(std::stoull(argv[1]));
    }
    if (argc >= 3) {
        k = static_cast<std::uint32_t>(std::stoul(argv[2]));
    }
    if (argc >= 4) {
        mode = argv[3];
    }
    if (argc >= 5) {
        stream = std::string_view(argv[4]) == "stream";
    }

    std::mt19937_64 random(0x5eed1234ULL);
    const std::string_view alphabet =
        mode == "dna" ? std::string_view("ACGT")
                      : std::string_view("ACGTACGTACGTACGTACGT");
    std::vector<std::string> strings;
    strings.reserve(n);
    if (mode == "cluster") {
        constexpr std::size_t members = 25;
        const std::size_t bases = (n + members - 1) / members;
        std::vector<std::string> templates;
        templates.reserve(bases);
        for (std::size_t i = 0; i < bases; ++i) {
            std::string value(100, 'A');
            for (char& c : value) {
                c = alphabet[static_cast<std::size_t>(
                    random() % alphabet.size())];
            }
            templates.push_back(std::move(value));
        }
        for (std::size_t i = 0; i < n; ++i) {
            std::string value = templates[i % bases];
            mutate(value, random, static_cast<std::uint32_t>(random() % 5),
                   alphabet);
            strings.push_back(std::move(value));
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t length =
                mode == "max" ? 256
                              : (mode == "min" ? 32
                                               : 32 + (random() % 225));
            std::string value(length, 'A');
            for (char& c : value) {
                c = alphabet[static_cast<std::size_t>(
                    random() % alphabet.size())];
            }
            strings.push_back(std::move(value));
        }
    }

    const auto fast_start = std::chrono::steady_clock::now();
    std::uint64_t match_count = 0;
    std::vector<gsb::Match> matches;
    if (stream) {
        gsb::EditDistanceSearch(strings, k)
            .for_each([&](std::uint32_t, std::uint32_t, std::uint32_t) {
                ++match_count;
            });
    } else {
        matches = gsb::find_similar_pairs(strings, k);
        match_count = matches.size();
    }
    const auto fast_end = std::chrono::steady_clock::now();
    const double fast_seconds =
        std::chrono::duration<double>(fast_end - fast_start).count();
    std::cout << "n=" << n << " k=" << k << " mode=" << mode
              << " matches=" << match_count
              << " fast_seconds=" << fast_seconds
              << " peak_rss_kib=" << peak_rss_kib() << '\n';

    if (n <= 12000) {
        const auto naive_start = std::chrono::steady_clock::now();
        const std::uint64_t count = naive_count(strings, k);
        const auto naive_end = std::chrono::steady_clock::now();
        const double naive_seconds =
            std::chrono::duration<double>(naive_end - naive_start).count();
        std::cout << "naive_matches=" << count
                  << " naive_seconds=" << naive_seconds
                  << " speedup=" << naive_seconds / fast_seconds << '\n';
        if (count != match_count) {
            std::cerr << "count mismatch\n";
            return 1;
        }
    }
}
