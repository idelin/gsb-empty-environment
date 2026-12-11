#include "gsb/weighted_stats.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

struct DeterministicRandom {
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;

    double next_unit() noexcept {
        state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
    }
};

std::uint64_t parse_u64(const std::string& text, std::uint64_t fallback) {
    if (text.empty()) {
        return fallback;
    }
    return static_cast<std::uint64_t>(std::stoull(text));
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t count = 10'000'000ULL;
    std::uint32_t bins = gsb::kDefaultGridBins;
    double tail_mass = gsb::kDefaultTailMass;
    bool bounded = true;
    bool require_target = false;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--n" && i + 1 < argc) {
            count = parse_u64(argv[++i], count);
        } else if (argument == "--bins" && i + 1 < argc) {
            bins = static_cast<std::uint32_t>(parse_u64(argv[++i], bins));
        } else if (argument == "--tail" && i + 1 < argc) {
            tail_mass = std::stod(argv[++i]);
        } else if (argument == "--exact") {
            bounded = false;
        } else if (argument == "--check") {
            require_target = true;
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: gsb_bench [--n N] [--bins B] [--tail A] [--exact] [--check]\n";
            return 0;
        }
    }

    gsb::Options options;
    options.grid_bins = bins;
    options.tail_mass = tail_mass;

    const auto start = std::chrono::steady_clock::now();
    gsb::Metrics metrics;
    std::size_t state_bytes = 0;

    if (bounded) {
        gsb::RankGridMonitor monitor(options);
        DeterministicRandom random;
        for (std::uint64_t i = 0; i < count; ++i) {
            const double ux = random.next_unit();
            const double uy = random.next_unit();
            const double x = 1.0 + 100.0 * ux;
            const double y = 0.75 * x + 12.0 + 8.0 * (uy - 0.5);
            monitor.add(x, y, 1.0);
        }
        const auto ingest_end = std::chrono::steady_clock::now();
        metrics = monitor.metrics();
        state_bytes = monitor.state_bytes();

        const double seconds =
            std::chrono::duration<double>(ingest_end - start).count();
        const double throughput = static_cast<double>(count) / seconds;

#if defined(__APPLE__)
        struct rusage usage {};
        getrusage(RUSAGE_SELF, &usage);
        const long max_rss = usage.ru_maxrss;
#else
        const long max_rss = -1;
#endif

        std::cout << std::fixed << std::setprecision(6);
        std::cout << "mode=bounded n=" << count << " bins=" << bins << '\n';
        std::cout << "ingest_seconds=" << seconds << " throughput_per_second="
                  << throughput << '\n';
        std::cout << "state_bytes=" << state_bytes
                  << " state_mib=" << static_cast<double>(state_bytes) /
                                        static_cast<double>(gsb::kMiB)
                  << " max_rss_native=" << max_rss << '\n';
        std::cout << "spearman=" << metrics.spearman
                  << " kendall_binned=" << metrics.kendall_tau_b
                  << " lower_tail=" << metrics.lower_tail
                  << " upper_tail=" << metrics.upper_tail << '\n';

        if (require_target && throughput < 2'000'000.0) {
            std::cerr << "throughput target not met\n";
            return 2;
        }
        if (state_bytes > 16ULL * gsb::kMiB) {
            std::cerr << "fixed state exceeds 16 MiB\n";
            return 3;
        }
        return 0;
    }

    gsb::ExactPairAccumulator accumulator(options);
    accumulator.reserve(static_cast<std::size_t>(count));
    DeterministicRandom random;
    for (std::uint64_t i = 0; i < count; ++i) {
        const double ux = random.next_unit();
        const double uy = random.next_unit();
        const double x = 1.0 + 100.0 * ux;
        const double y = 0.75 * x + 12.0 + 8.0 * (uy - 0.5);
        accumulator.add(x, y, 1.0);
    }
    const auto ingest_end = std::chrono::steady_clock::now();
    metrics = accumulator.metrics();
    state_bytes = accumulator.memory_bytes();

    const double seconds = std::chrono::duration<double>(ingest_end - start).count();
    std::cout << std::fixed << std::setprecision(6);
    std::cout << "mode=exact n=" << count << '\n';
    std::cout << "ingest_seconds=" << seconds
              << " throughput_per_second=" << static_cast<double>(count) / seconds << '\n';
    std::cout << "state_bytes=" << state_bytes
              << " state_mib=" << static_cast<double>(state_bytes) /
                                    static_cast<double>(gsb::kMiB)
              << '\n';
    std::cout << "spearman=" << metrics.spearman
              << " kendall=" << metrics.kendall_tau_b
              << " lower_tail=" << metrics.lower_tail
              << " upper_tail=" << metrics.upper_tail << '\n';
    return 0;
}
