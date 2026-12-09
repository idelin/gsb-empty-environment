#include "gsb/wavelet_index.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using gsb::TopKEntry;
using gsb::WaveletIndex;

namespace {

uint64_t rng_state = 0x123456789abcdef0ULL;

uint64_t next_random() {
    uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

struct Query {
    uint32_t left;
    uint32_t right;
    uint32_t k;
};

struct RankQuery {
    uint32_t symbol;
    uint32_t position;
};

} // namespace

int main(int argc, char** argv) {
    size_t n = 20'000'000;
    unsigned bits = 24;
    bool skew = false;
    bool quick = false;
    bool check_thresholds = false;
    size_t rank_calls = 20'000'000;
    size_t kth_calls = 2'000'000;
    size_t symbol_rank_calls = 1'000'000;
    size_t topk_calls = 2'000;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--quick") {
            quick = true;
        } else if (argument == "--check") {
            check_thresholds = true;
        } else if (argument == "--skew") {
            skew = true;
        } else if (argument.rfind("--n=", 0) == 0) {
            n = static_cast<size_t>(std::strtoull(argument.substr(4).c_str(), nullptr, 10));
        } else if (argument.rfind("--bits=", 0) == 0) {
            bits = static_cast<unsigned>(std::strtoul(argument.substr(7).c_str(), nullptr, 10));
        } else if (argument.rfind("--distribution=", 0) == 0) {
            skew = argument.substr(15) == "skew";
        } else if (argument.rfind("--rank-calls=", 0) == 0) {
            rank_calls = static_cast<size_t>(
                std::strtoull(argument.substr(13).c_str(), nullptr, 10));
        } else if (argument.rfind("--kth-calls=", 0) == 0) {
            kth_calls = static_cast<size_t>(
                std::strtoull(argument.substr(12).c_str(), nullptr, 10));
        } else if (argument.rfind("--symbol-rank-calls=", 0) == 0) {
            symbol_rank_calls = static_cast<size_t>(
                std::strtoull(argument.substr(20).c_str(), nullptr, 10));
        } else if (argument.rfind("--topk-calls=", 0) == 0) {
            topk_calls = static_cast<size_t>(
                std::strtoull(argument.substr(13).c_str(), nullptr, 10));
        }
    }
    if (quick) {
        rank_calls = 2'000'000;
        kth_calls = 200'000;
        symbol_rank_calls = 100'000;
        topk_calls = 1'000;
    }
    if (n == 0 || bits == 0 || bits > gsb::WAVELET_MAX_BITS) {
        std::fprintf(stderr, "n must be non-zero and bits must be in [1,24]\n");
        return 2;
    }

    std::vector<uint32_t> data(n);
    const uint32_t domain_limit = uint32_t{1} << bits;
    for (size_t i = 0; i < n; ++i) {
        if (skew && (next_random() % 100) < 88) {
            data[i] = (next_random() % 2 == 0) ? 0U : domain_limit - 1;
        } else {
            data[i] = static_cast<uint32_t>(next_random() % domain_limit);
        }
    }

    const auto build_start = std::chrono::steady_clock::now();
    WaveletIndex index(data, bits);
    const double build_seconds = seconds_since(build_start);
    const double build_throughput = static_cast<double>(n) / build_seconds;

    const size_t footprint = index.footprint_bytes();
    const size_t packed = index.packed_bytes();
    const double ratio = static_cast<double>(footprint) / static_cast<double>(packed);

    std::printf("index: n=%zu bits=%u distribution=%s\n", n, bits,
                skew ? "skew" : "uniform");
    std::printf("build: %.3f s, %.3f M elements/s\n", build_seconds,
                build_throughput / 1'000'000.0);
    std::printf("memory: packed=%zu bytes footprint=%zu bytes ratio=%.6f (limit 1.20)\n",
                packed, footprint, ratio);
    if (ratio >= 1.20) {
        std::fprintf(stderr, "memory budget violated\n");
        return 3;
    }

    constexpr size_t position_batch = 1 << 20;
    std::vector<uint32_t> positions(position_batch);
    for (uint32_t& position : positions) {
        position = static_cast<uint32_t>(next_random() % (n + 1));
    }
    uint64_t sink = 0;
    const auto rank_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < rank_calls; ++i) {
        sink += index.rank_one(bits / 2, positions[i & (position_batch - 1)]);
    }
    const double rank_seconds = seconds_since(rank_start);
    const double rank_ops = static_cast<double>(rank_calls) / rank_seconds;
    std::printf("rank_one: %.3f M/s, %.1f ns/call (sink=%llu)\n",
                rank_ops / 1'000'000.0,
                rank_seconds * 1'000'000'000.0 / static_cast<double>(rank_calls),
                static_cast<unsigned long long>(sink));

    constexpr size_t query_batch = 1 << 16;
    std::vector<Query> queries(query_batch);
    for (Query& query : queries) {
        uint32_t left = static_cast<uint32_t>(next_random() % n);
        uint32_t length = 1 + static_cast<uint32_t>(next_random() % (n - left));
        query.left = left;
        query.right = left + length;
        query.k = static_cast<uint32_t>(next_random() % length);
    }

    uint32_t kth_sink = 0;
    const auto kth_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < kth_calls; ++i) {
        const Query& query = queries[i & (query_batch - 1)];
        uint32_t value = 0;
        if (index.range_kth(query.left, query.right, query.k, &value)) {
            kth_sink ^= value;
        }
    }
    const double kth_seconds = seconds_since(kth_start);
    const double kth_ops = static_cast<double>(kth_calls) / kth_seconds;
    std::printf("range_kth: %.3f M/s, %.1f ns/query (sink=%u)\n",
                kth_ops / 1'000'000.0,
                kth_seconds * 1'000'000'000.0 / static_cast<double>(kth_calls),
                kth_sink);

    std::vector<RankQuery> rank_queries(query_batch);
    for (RankQuery& query : rank_queries) {
        query.position = static_cast<uint32_t>(next_random() % (n + 1));
        query.symbol = data[static_cast<size_t>(next_random() % n)];
    }
    uint32_t symbol_rank_sink = 0;
    const auto symbol_rank_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < symbol_rank_calls; ++i) {
        const RankQuery& query = rank_queries[i & (query_batch - 1)];
        symbol_rank_sink += index.rank_prefix(query.symbol, query.position);
    }
    if (symbol_rank_calls > 0) {
        const double symbol_rank_seconds = seconds_since(symbol_rank_start);
        std::printf("rank_symbol_prefix: %.3f M/s, %.1f ns/query (sink=%u)\n",
                    static_cast<double>(symbol_rank_calls) / symbol_rank_seconds /
                        1'000'000.0,
                    symbol_rank_seconds * 1'000'000'000.0 /
                        static_cast<double>(symbol_rank_calls),
                    symbol_rank_sink);
    }

    if (topk_calls > 0) {
        std::vector<TopKEntry> topk_output(64);
        uint64_t topk_sink = 0;
        const auto topk_start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < topk_calls; ++i) {
            const Query& query = queries[i & (query_batch - 1)];
        const size_t written =
            index.range_topk(query.left, query.right, 16, topk_output);
        topk_sink += written;
        if (written > 0) {
                topk_sink += topk_output[0].symbol + topk_output[0].frequency;
            }
        }
        const double topk_seconds = seconds_since(topk_start);
        std::printf("range_topk(k=16): %.3f k/s, %.1f us/query (sink=%llu)\n",
                    static_cast<double>(topk_calls) / topk_seconds / 1'000.0,
                    topk_seconds * 1'000'000.0 / static_cast<double>(topk_calls),
                    static_cast<unsigned long long>(topk_sink));
    }

    bool thresholds_ok = build_throughput >= 10'000'000.0 &&
                         rank_ops >= 20'000'000.0 &&
                         kth_ops >= 2'000'000.0;
    std::printf("targets: build>=10M/s %s; rank_one>=20M/s %s; range_kth>=2M/s %s\n",
                build_throughput >= 10'000'000.0 ? "PASS" : "FAIL",
                rank_ops >= 20'000'000.0 ? "PASS" : "FAIL",
                kth_ops >= 2'000'000.0 ? "PASS" : "FAIL");
    if (check_thresholds && !thresholds_ok) {
        return 4;
    }
    return 0;
}
