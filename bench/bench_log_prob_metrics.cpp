#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "gsb/log_prob_metrics.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::uint64_t xorshift64(std::uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

double unit_double(std::uint64_t random_value) {
    return static_cast<double>(random_value >> 11) *
           (1.0 / 9007199254740992.0);
}

void print_peak_rss() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) == 0) {
        std::printf("peak_rss_ru_maxrss=%lld\n",
                    static_cast<long long>(usage.ru_maxrss));
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t terms =
        argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10))
                 : 10'000'000ULL;
    const std::size_t keys =
        argc > 2 ? static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10))
                 : 1024ULL;
    const bool extreme = argc > 3 && std::string(argv[3]) == "extreme";

    std::printf("log_prob_metrics benchmark: terms=%zu keys=%zu mode=%s\n", terms,
                keys, extreme ? "extreme" : "moderate");

    std::vector<double> logs(terms);
    std::uint64_t generator = 0x123456789abcdef0ULL;
    for (std::size_t i = 0; i < terms; ++i) {
        const double unit = unit_double(xorshift64(generator));
        logs[i] = extreme ? unit * 2'000'000.0 - 1'000'000.0 : unit * 40.0 - 20.0;
    }

    Clock::time_point core_start = Clock::now();
    const gsb::lpm::DistributionAnalysis analysis =
        gsb::lpm::analyze_log_distribution(logs.data(), logs.size());
    const double core_seconds = seconds_since(core_start);
    std::printf("array_analyze: %.3f ms, %.3f M terms/s, entropy=%.12g\n",
                core_seconds * 1000.0,
                static_cast<double>(terms) / core_seconds / 1'000'000.0,
                analysis.entropy);

    logs.clear();
    logs.shrink_to_fit();

    gsb::lpm::LogWeightAccumulator<std::int64_t> accumulator(keys);
    generator = 0xfedcba9876543210ULL;
    Clock::time_point stream_start = Clock::now();
    for (std::size_t i = 0; i < terms; ++i) {
        const std::int64_t key = static_cast<std::int64_t>(i % keys);
        const double unit = unit_double(xorshift64(generator));
        const double log_value =
            extreme ? unit * 2'000'000.0 - 1'000'000.0 : unit * 40.0 - 20.0;
        accumulator.add(key, log_value);
    }
    const double add_seconds = seconds_since(stream_start);

    Clock::time_point finish_start = Clock::now();
    const gsb::lpm::MergedDistribution<std::int64_t> merged = accumulator.finish();
    const double finish_seconds = seconds_since(finish_start);
    const double stream_total_seconds = add_seconds + finish_seconds;

    double checksum = 0.0;
    for (const auto& entry : merged.log_weights) checksum += entry.log_value;
    std::printf("stream_merge_add: %.3f ms, %.3f M terms/s\n",
                add_seconds * 1000.0,
                static_cast<double>(terms) / add_seconds / 1'000'000.0);
    std::printf("stream_finish: %.3f ms, unique_keys=%zu, entropy=%.12g, "
                "normalized_checksum=%.12g\n",
                finish_seconds * 1000.0, merged.log_weights.size(),
                merged.entropy, checksum);
    std::printf("stream_total: %.3f ms, %.3f M terms/s\n",
                stream_total_seconds * 1000.0,
                static_cast<double>(terms) / stream_total_seconds / 1'000'000.0);

    constexpr std::size_t fragment_size = 64;
    const std::size_t fragment_count = terms / fragment_size;
    gsb::lpm::RoutingMerger<std::int64_t> router(keys);
    std::vector<gsb::lpm::LogEntry<std::int64_t>> fragment;
    fragment.reserve(fragment_size);
    generator = 0x13579bdf2468ace0ULL;

    Clock::time_point routing_start = Clock::now();
    for (std::size_t fragment_index = 0; fragment_index < fragment_count;
         ++fragment_index) {
        fragment.clear();
        const double log_weight = unit_double(xorshift64(generator)) * 20.0 - 10.0;
        for (std::size_t item = 0; item < fragment_size; ++item) {
            const std::size_t term_index = fragment_index * fragment_size + item;
            const std::int64_t key = static_cast<std::int64_t>(term_index % keys);
            const double unit = unit_double(xorshift64(generator));
            const double log_value =
                extreme ? unit * 2'000'000.0 - 1'000'000.0
                        : unit * 40.0 - 20.0;
            fragment.push_back({key, log_value});
        }
        router.add_expert_fragment(
            gsb::lpm::Span<const gsb::lpm::LogEntry<std::int64_t>>(fragment),
            log_weight);
    }
    const double routing_add_seconds = seconds_since(routing_start);

    Clock::time_point routing_finish_start = Clock::now();
    const gsb::lpm::RoutingResult<std::int64_t> routing_result = router.finish();
    const double routing_finish_seconds = seconds_since(routing_finish_start);
    std::printf("routing_fragments: fragments=%zu terms=%zu add=%.3f ms, "
                "%.3f M terms/s; finish=%.3f ms; H=%.12g H(X|E)=%.12g\n",
                fragment_count, fragment_count * fragment_size,
                routing_add_seconds * 1000.0,
                static_cast<double>(fragment_count * fragment_size) /
                    routing_add_seconds / 1'000'000.0,
                routing_finish_seconds * 1000.0, routing_result.entropy,
                routing_result.conditional_entropy);

    print_peak_rss();
    return 0;
}
