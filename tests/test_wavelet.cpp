#include "gsb/wavelet_index.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

using gsb::TopKEntry;
using gsb::WaveletIndex;

namespace {

int failures = 0;

#define GSB_CHECK(condition)                                                            \
    do {                                                                                 \
        if (!(condition)) {                                                              \
            std::printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            ++failures;                                                                  \
        }                                                                                \
    } while (false)

uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

uint64_t next_random() {
    uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

uint32_t random_below(uint32_t limit) {
    if (limit == 0) {
        return 0;
    }
    return static_cast<uint32_t>(next_random() % limit);
}

uint32_t naive_rank(const std::vector<uint32_t>& values, uint32_t symbol,
                    size_t position) {
    position = std::min(position, values.size());
    uint32_t result = 0;
    for (size_t i = 0; i < position; ++i) {
        result += static_cast<uint32_t>(values[i] == symbol);
    }
    return result;
}

std::vector<uint32_t> sorted_subrange(const std::vector<uint32_t>& values,
                                     size_t left, size_t right) {
    std::vector<uint32_t> result(values.begin() + static_cast<ptrdiff_t>(left),
                                 values.begin() + static_cast<ptrdiff_t>(right));
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<TopKEntry> naive_topk(const std::vector<uint32_t>& values,
                                  size_t left, size_t right, size_t k) {
    std::vector<uint32_t> sorted = sorted_subrange(values, left, right);
    std::vector<TopKEntry> entries;
    for (size_t i = 0; i < sorted.size();) {
        size_t j = i + 1;
        while (j < sorted.size() && sorted[j] == sorted[i]) {
            ++j;
        }
        entries.push_back({sorted[i], static_cast<uint32_t>(j - i)});
        i = j;
    }
    std::sort(entries.begin(), entries.end(),
              [](const TopKEntry& a, const TopKEntry& b) {
                  if (a.frequency != b.frequency) {
                      return a.frequency > b.frequency;
                  }
                  return a.symbol < b.symbol;
              });
    if (k < entries.size()) {
        entries.resize(k);
    }
    return entries;
}

void check_topk_matches(const WaveletIndex& index,
                        const std::vector<uint32_t>& values, size_t left,
                        size_t right, size_t k) {
    std::vector<TopKEntry> output(k);
    const size_t written = index.range_topk(left, right, k, output.data(), output.size());
    const std::vector<TopKEntry> expected = naive_topk(values, left, right, k);
    GSB_CHECK(written == expected.size());
    const bool sorted_deterministic = std::is_sorted(
        output.begin(), output.begin() + static_cast<std::ptrdiff_t>(written),
        [](const TopKEntry& a, const TopKEntry& b) {
            if (a.frequency != b.frequency) {
                return a.frequency > b.frequency;
            }
            return a.symbol < b.symbol;
        });
    GSB_CHECK(sorted_deterministic);
    for (size_t i = 0; i < std::min(written, expected.size()); ++i) {
        GSB_CHECK(output[i].symbol == expected[i].symbol);
        GSB_CHECK(output[i].frequency == expected[i].frequency);
    }
}

void check_property_sequence(const std::vector<uint32_t>& values, unsigned bits) {
    WaveletIndex index(values, bits);
    const size_t n = values.size();
    const uint32_t domain_limit = uint32_t{1} << bits;

    GSB_CHECK(index.size() == n);
    GSB_CHECK(index.bits() == bits);

    std::vector<uint32_t> symbols;
    if (bits <= 8) {
        symbols.reserve(domain_limit);
        for (uint32_t symbol = 0; symbol < domain_limit; ++symbol) {
            symbols.push_back(symbol);
        }
    } else {
        symbols.push_back(0);
        symbols.push_back(domain_limit - 1);
        for (uint32_t value : values) {
            symbols.push_back(value);
        }
        std::sort(symbols.begin(), symbols.end());
        symbols.erase(std::unique(symbols.begin(), symbols.end()), symbols.end());
    }

    for (uint32_t symbol : symbols) {
        uint32_t expected_prefix = 0;
        for (size_t position = 0; position <= n; ++position) {
            const uint32_t actual = index.rank_prefix(symbol, position);
            if (actual != expected_prefix) {
                std::printf("rank mismatch bits=%u sym=%u pos=%zu expected=%u actual=%u\n",
                            bits, symbol, position, expected_prefix, actual);
                ++failures;
                break;
            }
            if (position < n && values[position] == symbol) {
                ++expected_prefix;
            }
        }

        std::vector<size_t> occurrences;
        for (size_t i = 0; i < n; ++i) {
            if (values[i] == symbol) {
                occurrences.push_back(i);
            }
        }

        for (uint32_t k = 0; k < occurrences.size(); ++k) {
            size_t position = 0xdeadbeefdeadbeefULL;
            const bool ok = index.select(symbol, k, &position);
            GSB_CHECK(ok);
            GSB_CHECK(position == occurrences[k]);
        }

        size_t sentinel = 123456789ULL;
        GSB_CHECK(!index.select(symbol, occurrences.size(), &sentinel));
        GSB_CHECK(sentinel == 123456789ULL);
        GSB_CHECK(!index.select(symbol, UINT64_MAX, nullptr));

        for (int query = 0; query < 24; ++query) {
            const size_t left = random_below(static_cast<uint32_t>(n + 1));
            const size_t right = left + random_below(static_cast<uint32_t>(n - left + 1));
            const uint32_t expected = naive_rank(values, symbol, right) -
                                       naive_rank(values, symbol, left);
            GSB_CHECK(index.rank_symbol_range(symbol, left, right) == expected);
        }
    }

    GSB_CHECK(!index.select(domain_limit, 0, nullptr));
    GSB_CHECK(index.rank_prefix(domain_limit, n) == 0);

    for (int query = 0; query < 120; ++query) {
        const size_t left = random_below(static_cast<uint32_t>(n + 1));
        const size_t right = left + random_below(static_cast<uint32_t>(n - left + 1));
        if (right == left) {
            uint32_t value = 999;
            GSB_CHECK(!index.range_kth(left, right, 0, &value));
            continue;
        }
        const std::vector<uint32_t> sorted = sorted_subrange(values, left, right);
        const size_t k = random_below(static_cast<uint32_t>(sorted.size()));
        uint32_t actual = 0;
        const bool ok = index.range_kth(left, right, k, &actual);
        GSB_CHECK(ok);
        if (ok && actual != sorted[k]) {
            std::printf("kth mismatch bits=%u range=[%zu,%zu) k=%zu expected=%u actual=%u\n",
                        bits, left, right, k, sorted[k], actual);
            ++failures;
        }
        GSB_CHECK(!index.range_kth(left, right, sorted.size(), &actual));
    }

    for (int query = 0; query < 80; ++query) {
        const size_t left = random_below(static_cast<uint32_t>(n + 1));
        const size_t right = left + random_below(static_cast<uint32_t>(n - left + 1));
        const uint32_t low = random_below(domain_limit + 8);
        const uint32_t high = low + random_below(32);
        uint32_t expected = 0;
        for (size_t i = left; i < right; ++i) {
            expected += static_cast<uint32_t>(values[i] >= low && values[i] <= high);
        }
        GSB_CHECK(index.range_value_count(left, right, low, high) == expected);
    }

    for (size_t k : {1U, 2U, 3U, 7U, 16U}) {
        if (k <= n || n == 0) {
            const size_t left = random_below(static_cast<uint32_t>(n + 1));
            const size_t right = left + random_below(static_cast<uint32_t>(n - left + 1));
            if (right > left) {
                check_topk_matches(index, values, left, right, k);
            }
        }
    }

    uint32_t value = 0;
    GSB_CHECK(!index.range_kth(n + 1, n + 2, 0, &value));
    GSB_CHECK(!index.range_kth(0, n + 1, 0, &value));
    GSB_CHECK(index.range_value_count(n, n + 1, 0, domain_limit - 1) == 0);
    GSB_CHECK(index.rank_prefix(0, n + 1) == index.rank_prefix(0, n));
    std::vector<TopKEntry> topk_buffer(4);
    GSB_CHECK(index.range_topk(n + 1, n + 2, 4, topk_buffer) == 0);
    GSB_CHECK(index.range_topk(0, n, 0, topk_buffer) == 0);
    GSB_CHECK(index.range_topk(0, n, 4, nullptr, 0) == 0);
    GSB_CHECK(!index.range_kth(0, n, 0, nullptr));
    size_t position = 0;
    GSB_CHECK(!index.select(0, 0, nullptr));
    GSB_CHECK(!index.select(0, UINT64_MAX, &position));
}

void test_empty_and_degenerate() {
    for (unsigned bits : {0U, 1U, 2U, 8U, 24U}) {
        WaveletIndex empty_index(std::span<const uint32_t>(), bits);
        GSB_CHECK(empty_index.empty());
        GSB_CHECK(empty_index.size() == 0);
        GSB_CHECK(empty_index.bits() == bits);
        uint32_t value = 123;
        GSB_CHECK(!empty_index.range_kth(0, 0, 0, &value));
        GSB_CHECK(value == 123);
        GSB_CHECK(empty_index.rank_prefix(0, 0) == 0);
        GSB_CHECK(empty_index.range_value_count(0, 0, 0, 0) == 0);
        std::vector<TopKEntry> output(8, TopKEntry{999, 999});
        GSB_CHECK(empty_index.range_topk(0, 0, 8, output) == 0);
        size_t position = 777;
        GSB_CHECK(!empty_index.select(0, 0, &position));
        GSB_CHECK(position == 777);
    }

    for (unsigned bits : {0U, 1U, 2U, 8U, 16U, 24U}) {
        const uint32_t symbol = bits == 0 ? 0 : (uint32_t{1} << bits) - 1;
        std::vector<uint32_t> values(64, symbol);
        WaveletIndex index(values, bits);
        GSB_CHECK(index.rank_prefix(symbol, 64) == 64);
        GSB_CHECK(index.rank_prefix(symbol, 0) == 0);
        for (uint32_t k = 0; k < 64; ++k) {
            size_t position = 0;
            GSB_CHECK(index.select(symbol, k, &position));
            GSB_CHECK(position == k);
        }
        uint32_t kth = 0;
        GSB_CHECK(index.range_kth(10, 50, 30, &kth));
        GSB_CHECK(kth == symbol);
        GSB_CHECK(index.range_value_count(0, 64, symbol, symbol) == 64);
        if (bits > 0) {
            GSB_CHECK(index.range_value_count(0, 64, 0, symbol - 1) == 0);
        }
        std::vector<TopKEntry> output(2);
        const size_t written = index.range_topk(0, 64, 2, output);
        GSB_CHECK(written == 1);
        GSB_CHECK(output[0].symbol == symbol);
        GSB_CHECK(output[0].frequency == 64);
    }

    const std::vector<uint32_t> tie_values = {5, 1, 3, 1, 5, 3, 0, 0, 0};
    WaveletIndex tie_index(tie_values, 3);
    std::vector<TopKEntry> top2(2);
    GSB_CHECK(tie_index.range_topk(0, tie_values.size(), 2, top2) == 2);
    GSB_CHECK(top2[0].symbol == 0);
    GSB_CHECK(top2[0].frequency == 3);
    GSB_CHECK(top2[1].symbol == 1);
    GSB_CHECK(top2[1].frequency == 2);

    std::vector<TopKEntry> top4(4);
    GSB_CHECK(tie_index.range_topk(0, tie_values.size(), 4, top4) == 4);
    const uint32_t expected_symbols[4] = {0, 1, 3, 5};
    const uint32_t expected_frequencies[4] = {3, 2, 2, 2};
    for (size_t i = 0; i < 4; ++i) {
        GSB_CHECK(top4[i].symbol == expected_symbols[i]);
        GSB_CHECK(top4[i].frequency == expected_frequencies[i]);
    }
}

void test_random_corpora() {
    const unsigned bit_widths[] = {1, 2, 3, 4, 7, 8, 12, 16, 20, 24};
    for (unsigned bits : bit_widths) {
        const uint32_t limit = uint32_t{1} << bits;
        for (int case_index = 0; case_index < 12; ++case_index) {
            const size_t n = static_cast<size_t>(random_below(420)) +
                             (case_index == 0 ? 0 : 1);
            std::vector<uint32_t> values(n);
            const int distribution = case_index % 4;
            for (size_t i = 0; i < n; ++i) {
                if (distribution == 0) {
                    values[i] = random_below(limit);
                } else if (distribution == 1) {
                    const uint32_t hot[] = {0U, 1U, limit - 1,
                                            bits >= 2 ? 2U : 0U};
                    values[i] = hot[random_below(4)];
                } else if (distribution == 2) {
                    values[i] = static_cast<uint32_t>(i % std::max<size_t>(1, limit / 7));
                } else {
                    values[i] = (random_below(100) < 85)
                                    ? (random_below(2) == 0 ? 0U : limit - 1)
                                    : random_below(limit);
                }
            }
            check_property_sequence(values, bits);
        }
    }
}

void test_memory_budget() {
    const size_t sizes[] = {100'000U, 1'000'000U};
    for (size_t n : sizes) {
        constexpr unsigned bits = 24;
        std::vector<uint32_t> values(n);
        for (size_t i = 0; i < n; ++i) {
            values[i] = static_cast<uint32_t>(next_random() % (uint64_t{1} << bits));
        }
        WaveletIndex index(values, bits);
        const size_t footprint = index.footprint_bytes();
        const size_t packed = index.packed_bytes();
        const double ratio = index.footprint_ratio();
        std::printf("memory budget: n=%zu bits=%u packed=%zu footprint=%zu ratio=%.6f\n",
                    n, bits, packed, footprint, ratio);
        GSB_CHECK(ratio < 1.20);

        uint32_t value = 0;
        if (n > 200'000) {
            GSB_CHECK(index.range_kth(12345, 987654, 123456, &value));
            GSB_CHECK(value < (uint32_t{1} << bits));
        }
    }
}

} // namespace

int main() {
    test_empty_and_degenerate();
    test_random_corpora();
    test_memory_budget();

    if (failures == 0) {
        std::printf("all wavelet tests passed\n");
        return 0;
    }
    std::printf("%d test check(s) failed\n", failures);
    return 1;
}
