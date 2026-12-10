#include "prefix_index.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t splitmix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

struct Generator {
    std::uint64_t keys = 0;
    std::uint32_t length = 64;
    std::uint32_t prefix_length = 16;
    std::uint32_t stride = 4096;

    bool is_prefix_key(std::uint64_t index) const {
        return index % stride == 0;
    }

    std::uint32_t prefix_value(std::uint64_t index) const {
        return 0x80000000u | static_cast<std::uint32_t>(index / stride);
    }

    std::uint64_t prefix_count() const {
        return keys == 0 ? 0 : (keys + stride - 1) / stride;
    }

    void make(std::uint64_t index, std::uint32_t len, std::uint8_t* out) const {
        std::uint64_t x = splitmix64(index ^ 0xd1b54a32d192ed03ull);
        if (is_prefix_key(index)) {
            out[0] = 0xfeu;
        } else {
            out[0] = static_cast<std::uint8_t>(index % 0xfeu);
        }
        out[1] = static_cast<std::uint8_t>(index);
        out[2] = static_cast<std::uint8_t>(index >> 8);
        out[3] = static_cast<std::uint8_t>(index >> 16);
        for (std::uint32_t i = 4; i < len; ++i) {
            if (((i - 4) & 7u) == 0) x = splitmix64(x);
            out[i] = static_cast<std::uint8_t>(x >> (((i - 4) & 7u) * 8u));
        }
    }
};

struct Expected {
    bool found = false;
    std::uint32_t value = 0;
    std::uint32_t length = 0;
};

std::uint64_t query_hash(std::uint64_t q) {
    return splitmix64(q ^ 0xa0761d6478bd642full);
}

std::uint64_t non_prefix_index(std::uint64_t raw, const Generator& gen) {
    std::uint64_t i = raw % gen.keys;
    if (gen.is_prefix_key(i)) {
        i = (i + 1) % gen.keys;
        if (gen.is_prefix_key(i)) i = (i + 2) % gen.keys;
    }
    return i;
}

Expected expected_for(std::uint64_t q, const Generator& gen) {
    const std::uint64_t kind = q % 10;
    if (kind < 4) {
        const std::uint64_t i = query_hash(q) % gen.keys;
        return {true, static_cast<std::uint32_t>(i), gen.length};
    }
    if (kind < 6) {
        return {};
    }
    if (kind < 8) {
        if (gen.prefix_count() == 0) return {};
        const std::uint64_t p = (query_hash(q) >> 1) % gen.prefix_count();
        const std::uint64_t i = p * gen.stride;
        return {true, gen.prefix_value(i), gen.prefix_length};
    }
    return {};
}

void make_query(std::uint64_t q, const Generator& gen, std::uint8_t* out,
               std::uint32_t& len) {
    const std::uint64_t kind = q % 10;
    if (kind < 4) {
        const std::uint64_t i = query_hash(q) % gen.keys;
        len = gen.length;
        gen.make(i, len, out);
        return;
    }
    if (kind < 6) {
        const std::uint64_t i = non_prefix_index(query_hash(q), gen);
        len = gen.length;
        gen.make(i, len, out);
        out[len - 1] ^= 0x5a;
        return;
    }
    if (kind < 8) {
        const std::uint64_t p = (query_hash(q) >> 1) % gen.prefix_count();
        const std::uint64_t i = p * gen.stride;
        const std::uint32_t extra = gen.length > gen.prefix_length
                                        ? gen.length - gen.prefix_length - 1
                                        : 0;
        len = gen.prefix_length + static_cast<std::uint32_t>(
                                     extra == 0 ? 0 : (query_hash(q) % (extra + 1)));
        gen.make(i, len, out);
        return;
    }
    const std::uint64_t i = non_prefix_index(query_hash(q), gen);
    const std::uint32_t max_len = gen.length > 1 ? gen.length - 1 : 1;
    len = 1 + static_cast<std::uint32_t>((query_hash(q) >> 3) % max_len);
    gen.make(i, len, out);
}

prefix_index::BinaryPrefixIndex::Match baseline_lpm(
    const std::map<std::string, std::uint32_t, std::less<>>& reference,
    prefix_index::BinaryPrefixIndex::KeySpan query) {
    using Match = prefix_index::BinaryPrefixIndex::Match;
    const std::string_view q(reinterpret_cast<const char*>(query.data()), query.size());
    auto it = reference.find(q);
    if (it != reference.end()) {
        return Match{true, it->second, static_cast<std::uint32_t>(query.size())};
    }
    for (std::size_t len = query.size(); len-- > 0;) {
        it = reference.find(std::string_view(q.data(), len));
        if (it != reference.end()) {
            return Match{true, it->second, static_cast<std::uint32_t>(len)};
        }
    }
    return {};
}

double elapsed_seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

bool check_match(const prefix_index::BinaryPrefixIndex::Match& actual,
                 const Expected& expected) {
    return actual.found == expected.found &&
           (!expected.found ||
            (actual.value == expected.value && actual.length == expected.length));
}

void print_usage() {
    std::puts("usage: prefix_bench [--keys=N] [--queries=N] [--len=N] "
              "[--baseline] [--baseline-keys=N] [--baseline-queries=N] "
              "[--no-verify] [--quiet]");
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t keys = 10000000;
    std::uint64_t queries = 5000000;
    std::uint32_t length = 64;
    bool with_baseline = true;
    std::uint64_t baseline_keys = 1000000;
    std::uint64_t baseline_queries = 100000;
    bool verify = true;
    bool quiet = false;
    bool profile = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto value_after = [&](std::string_view name) -> std::uint64_t {
            const std::string prefix = std::string(name) + "=";
            if (arg.substr(0, prefix.size()) != prefix) return UINT64_MAX;
            return std::strtoull(argv[i] + prefix.size(), nullptr, 10);
        };
        if (value_after("--keys") != UINT64_MAX) {
            keys = value_after("--keys");
        } else if (value_after("--queries") != UINT64_MAX) {
            queries = value_after("--queries");
        } else if (value_after("--len") != UINT64_MAX) {
            length = static_cast<std::uint32_t>(value_after("--len"));
        } else if (value_after("--baseline-keys") != UINT64_MAX) {
            baseline_keys = value_after("--baseline-keys");
        } else if (value_after("--baseline-queries") != UINT64_MAX) {
            baseline_queries = value_after("--baseline-queries");
        } else if (arg == "--baseline") {
            with_baseline = true;
        } else if (arg == "--no-baseline") {
            with_baseline = false;
        } else if (arg == "--no-verify") {
            verify = false;
        } else if (arg == "--quiet") {
            quiet = true;
        } else if (arg == "--profile") {
            profile = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            print_usage();
            return 2;
        }
    }

    if (keys == 0 || queries == 0 || length < 17 || length > 65535) {
        std::fprintf(stderr, "keys/queries must be > 0 and len must be in [17, 65535]\n");
        return 2;
    }

    Generator gen{keys, length, 16, 4096};
    prefix_index::BinaryPrefixIndex index;
    index.reserve(keys + gen.prefix_count(),
                  static_cast<std::size_t>(keys) * length);

    std::vector<std::uint8_t> key(length);
    const auto build_start = Clock::now();
    for (std::uint64_t i = 0; i < keys; ++i) {
        gen.make(i, length, key.data());
        index.insert(prefix_index::BinaryPrefixIndex::KeySpan(key.data(), length),
                     static_cast<std::uint32_t>(i));
        if (gen.is_prefix_key(i)) {
            index.insert(prefix_index::BinaryPrefixIndex::KeySpan(key.data(),
                                                                  gen.prefix_length),
                         gen.prefix_value(i));
        }
    }
    const double build_seconds = elapsed_seconds(build_start);
    const std::size_t engine_memory = index.memory_bytes();

    if (!quiet) {
        std::printf("engine build: %llu keys + %llu prefix keys in %.3f s (%.1f Mkeys/s)\n",
                    static_cast<unsigned long long>(keys),
                    static_cast<unsigned long long>(gen.prefix_count()),
                    build_seconds,
                    (keys + gen.prefix_count()) / build_seconds / 1.0e6);
        std::printf("engine memory: %zu bytes (%.1f MiB)\n", engine_memory,
                    static_cast<double>(engine_memory) / (1024.0 * 1024.0));
        const auto stats = index.statistics();
        std::printf("engine layout: internals=%zu/%zu leaves=%zu/%zu edges=%zu/%zu "
                    "labels=%zu/%zu\n",
                    stats.internal_nodes, stats.internal_capacity,
                    stats.leaf_records, stats.leaf_capacity,
                    stats.live_edges, stats.edge_capacity,
                    stats.live_label_bytes, stats.label_arena_bytes);
        struct rusage usage {};
        getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
        const double rss_mib = static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
        const double rss_mib = static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
        std::printf("process peak RSS: %.1f MiB\n", rss_mib);
    }

    constexpr std::size_t batch_size = 1u << 16;
    std::vector<std::uint8_t> query_storage(batch_size * std::size_t(length));
    std::vector<prefix_index::BinaryPrefixIndex::KeySpan> query_spans(batch_size);
    std::vector<prefix_index::BinaryPrefixIndex::Match> query_results(batch_size);
    std::vector<std::uint32_t> query_lengths(batch_size);

    if (profile) {
        constexpr std::size_t profile_count = 200000;
        std::printf("query-kind profile (ns/query):\n");
        for (std::uint32_t kind = 0; kind < 10; ++kind) {
            std::size_t made = 0;
            double nanos = 0.0;
            std::uint64_t bad = 0;
            while (made < profile_count) {
                const std::size_t batch =
                    std::min<std::size_t>(batch_size, profile_count - made);
                for (std::size_t j = 0; j < batch; ++j) {
                    const std::uint64_t q = kind + 10ull * (made + j);
                    std::uint8_t* out = query_storage.data() + j * length;
                    std::uint32_t len = 0;
                    make_query(q, gen, out, len);
                    query_spans[j] = {out, len};
                }
                const auto start = Clock::now();
                index.longest_prefix_batch({query_spans.data(), batch},
                                           {query_results.data(), batch});
                nanos += std::chrono::duration<double, std::nano>(
                             Clock::now() - start)
                             .count();
                for (std::size_t j = 0; j < batch; ++j) {
                    if (!check_match(query_results[j],
                                     expected_for(kind + 10ull * (made + j), gen))) {
                        ++bad;
                    }
                }
                made += batch;
            }
            std::printf("  kind %u: %.1f ns/query, mismatches=%llu\n", kind,
                        nanos / static_cast<double>(profile_count),
                        static_cast<unsigned long long>(bad));
        }
    }

    std::uint64_t mismatches = 0;
    std::uint64_t processed = 0;
    double engine_query_nanoseconds = 0.0;
    while (processed < queries) {
        const std::size_t batch = static_cast<std::size_t>(
            std::min<std::uint64_t>(batch_size, queries - processed));
        for (std::size_t j = 0; j < batch; ++j) {
            std::uint8_t* out = query_storage.data() + j * length;
            std::uint32_t len = 0;
            make_query(processed + j, gen, out, len);
            query_lengths[j] = len;
            query_spans[j] = {out, len};
        }
        const auto batch_start = Clock::now();
        index.longest_prefix_batch(
            {query_spans.data(), batch},
            {query_results.data(), batch});
        engine_query_nanoseconds +=
            std::chrono::duration<double, std::nano>(Clock::now() - batch_start).count();
        if (verify) {
            for (std::size_t j = 0; j < batch; ++j) {
                if (!check_match(query_results[j],
                                 expected_for(processed + j, gen))) {
                    ++mismatches;
                }
            }
        }
        processed += batch;
    }
    const double query_seconds = engine_query_nanoseconds * 1.0e-9;
    const double engine_ns_per_query =
        engine_query_nanoseconds / static_cast<double>(queries);

    if (!quiet) {
        std::printf("engine longest-prefix: %llu queries in %.3f s (%.2f Mq/s, "
                    "%.1f ns/query), mismatches=%llu\n",
                    static_cast<unsigned long long>(queries), query_seconds,
                    queries / query_seconds / 1.0e6,
                    engine_ns_per_query,
                    static_cast<unsigned long long>(mismatches));
    }

    bool baseline_ok = true;
    double baseline_ns_per_query = 0.0;
    if (with_baseline) {
        if (baseline_keys == 0) baseline_keys = std::min<std::uint64_t>(keys, 1000000);
        if (baseline_queries == 0) baseline_queries = 100000;
        baseline_queries = std::min(baseline_queries, baseline_keys);
        Generator bgen{baseline_keys, length, 16, 4096};
        std::map<std::string, std::uint32_t, std::less<>> baseline;

        std::uint64_t baseline_built = 0;
        for (std::uint64_t i = 0; i < baseline_keys; ++i) {
            bgen.make(i, length, key.data());
            baseline.emplace(std::string(reinterpret_cast<const char*>(key.data()), length),
                             static_cast<std::uint32_t>(i));
            ++baseline_built;
            if (bgen.is_prefix_key(i)) {
                baseline.emplace(std::string(reinterpret_cast<const char*>(key.data()),
                                             bgen.prefix_length),
                                 bgen.prefix_value(i));
                ++baseline_built;
            }
        }

        std::uint64_t baseline_mismatches = 0;
        double baseline_nanoseconds = 0.0;
        for (std::uint64_t q = 0; q < baseline_queries; ++q) {
            std::uint8_t* out = query_storage.data();
            std::uint32_t len = 0;
            make_query(q, bgen, out, len);
            const auto query_start = Clock::now();
            const auto result = baseline_lpm(baseline, {out, len});
            baseline_nanoseconds +=
                std::chrono::duration<double, std::nano>(Clock::now() - query_start).count();
            if (verify && !check_match(result, expected_for(q, bgen))) {
                ++baseline_mismatches;
            }
        }
        const double baseline_seconds = baseline_nanoseconds * 1.0e-9;
        baseline_ns_per_query =
            baseline_nanoseconds / static_cast<double>(baseline_queries);
        baseline_ok = baseline_mismatches == 0;
        if (!quiet) {
            std::printf("baseline std::map: %llu keys, %llu LPM queries in %.3f s "
                        "(%.1f ns/query), mismatches=%llu\n",
                        static_cast<unsigned long long>(baseline_built),
                        static_cast<unsigned long long>(baseline_queries),
                        baseline_seconds, baseline_ns_per_query,
                        static_cast<unsigned long long>(baseline_mismatches));
            std::printf("normalized speedup vs std::map: %.1fx\n",
                        baseline_ns_per_query / engine_ns_per_query);
        }
    }

    const bool correctness_ok = mismatches == 0 && baseline_ok;
    if (!quiet) {
        std::printf("target check: correctness=%s, memory<850MiB=%s",
                    correctness_ok ? "yes" : "no",
                    engine_memory < (850ull << 20) ? "yes" : "no");
        if (with_baseline) {
            std::printf(", speedup>=20x=%s",
                        baseline_ns_per_query / engine_ns_per_query >= 20.0 ? "yes"
                                                                            : "no");
        }
        std::puts("");
    }

    return correctness_ok ? 0 : 1;
}
