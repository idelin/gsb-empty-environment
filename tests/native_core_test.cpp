#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <tuple>
#include <vector>

#include "suffix_array/native/saca_core.hpp"

namespace {

std::vector<std::uint32_t> naive_sa(const std::vector<std::uint32_t>& text) {
    const std::size_t n = text.size();
    std::vector<std::uint32_t> sa(n);
    for (std::size_t i = 0; i < n; ++i) sa[i] = static_cast<std::uint32_t>(i);
    std::sort(sa.begin(), sa.end(), [&](std::uint32_t left, std::uint32_t right) {
        return std::lexicographical_compare(
            text.begin() + left, text.end(),
            text.begin() + right, text.end());
    });
    return sa;
}

std::vector<std::uint32_t> naive_lcp(
    const std::vector<std::uint32_t>& text,
    const std::vector<std::uint32_t>& sa) {
    const std::size_t n = text.size();
    std::vector<std::uint32_t> lcp(n, 0);
    for (std::size_t i = 1; i < n; ++i) {
        std::size_t common = 0;
        const std::size_t left = sa[i - 1];
        const std::size_t right = sa[i];
        while (left + common < n
               && right + common < n
               && text[left + common] == text[right + common]) {
            ++common;
        }
        lcp[i] = static_cast<std::uint32_t>(common);
    }
    return lcp;
}

std::size_t query_count(
    const std::vector<std::uint32_t>& text,
    const std::vector<std::uint32_t>& sa,
    const std::vector<std::uint32_t>& pattern) {
    if (pattern.empty() || pattern.size() > text.size()) return 0;
    const auto compare = [&](std::uint32_t suffix) {
        for (std::size_t i = 0; i < pattern.size(); ++i) {
            if (suffix + i >= text.size()) return -1;
            if (text[suffix + i] != pattern[i]) {
                return text[suffix + i] < pattern[i] ? -1 : 1;
            }
        }
        return 0;
    };
    std::size_t low = 0;
    std::size_t high = sa.size();
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        if (compare(sa[middle]) < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    const std::size_t first = low;
    high = sa.size();
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        if (compare(sa[middle]) <= 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low - first;
}

bool check(const std::vector<std::uint32_t>& text, std::uint64_t seed) {
    const std::size_t n = text.size();
    std::vector<std::uint32_t> sa(std::max<std::size_t>(n, 1));
    std::vector<std::uint32_t> work_a(std::max<std::size_t>(n, 1));
    std::vector<std::uint32_t> work_b(std::max<std::size_t>(n, 1));
    auto get = [&](std::uint32_t i) {
        if (i == UINT32_MAX) std::exit(7);
        return text[i];
    };

    auto result = token_suffix_array::build_suffix_array(
        n, get, sa.data(), work_a.data(), work_b.data());
    if (n != 0 && !result.lcp_ready) {
        assert(result.rank != nullptr);
        token_suffix_array::compute_lcp(
            n, get, sa.data(), result.rank, result.lcp_buffer);
    }

    const auto expected_sa = naive_sa(text);
    const auto expected_lcp = naive_lcp(text, expected_sa);
    for (std::size_t i = 0; i < n; ++i) {
        if (sa[i] != expected_sa[i]) {
            std::cerr << "SA mismatch n=" << n << " seed=" << seed
                      << " at " << i << ": got " << sa[i]
                      << " expected " << expected_sa[i] << "\n";
            return false;
        }
    }
    if (n != 0) {
        const auto* lcp = result.lcp_ready ? work_a.data() : result.lcp_buffer;
        for (std::size_t i = 0; i < n; ++i) {
            if (lcp[i] != expected_lcp[i]) {
                std::cerr << "LCP mismatch n=" << n << " seed=" << seed
                          << " at " << i << ": got " << lcp[i]
                          << " expected " << expected_lcp[i] << "\n";
                return false;
            }
        }
        std::vector<std::uint32_t> pattern;
        for (std::size_t trial = 0; trial < 12; ++trial) {
            const std::size_t width = n == 0 ? 0 : (seed >> (trial % 8)) % (n + 1);
            const std::size_t start = n == 0 ? 0 : (seed >> (trial * 3 % 16)) % (n - width + 1);
            pattern.assign(text.begin() + start, text.begin() + start + width);
            std::size_t expected = 0;
            if (!pattern.empty()) {
                for (std::size_t pos = 0; pos + width <= n; ++pos) {
                    if (std::equal(
                            pattern.begin(), pattern.end(), text.begin() + pos)) {
                        ++expected;
                    }
                }
            }
            const std::size_t actual = query_count(text, sa, pattern);
            if (actual != expected) {
                std::cerr << "query mismatch n=" << n << " seed=" << seed
                          << " width=" << width << ": got " << actual
                          << " expected " << expected << "\n";
                return false;
            }
        }
    }
    return true;
}

}  // namespace

int main() {
    std::random_device device;
    std::mt19937_64 random(device());

    for (std::uint32_t alphabet : {1u, 2u, 4u, 16u, 300u, 100000u}) {
        for (std::size_t n = 0; n <= 160; ++n) {
            for (int trial = 0; trial < 24; ++trial) {
                std::vector<std::uint32_t> text(n);
                for (auto& value : text) value = random() % alphabet;
                if (!check(text, random())) return 1;
            }
        }
    }

    for (std::size_t n : {1000u, 5000u, 20000u}) {
        for (std::uint32_t alphabet : {2u, 8u, 100000u}) {
            std::vector<std::uint32_t> text(n);
            for (auto& value : text) value = random() % alphabet;
            if (!check(text, random())) return 1;
        }
        std::vector<std::uint32_t> equal(n, 7);
        if (!check(equal, random())) return 1;
    }

    std::cout << "native core tests passed\n";
    return 0;
}
