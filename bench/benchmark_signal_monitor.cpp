#include "signal_monitor.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

using i64 = std::int64_t;
using signal_monitor::RangeSignalEngine;
using signal_monitor::sum_type;

namespace {

i64 random_between(std::mt19937_64& rng, i64 lo, i64 hi) {
    return lo + static_cast<i64>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
}

void linear_reference(const std::vector<i64>& values, int n, int operations, std::uint64_t seed) {
    std::vector<i64> a = values;
    std::vector<i64> history = values;
    std::mt19937_64 rng(seed);
    sum_type checksum = 0;
    auto start = std::chrono::steady_clock::now();
    for (int qi = 0; qi < operations; ++qi) {
        int op = static_cast<int>(rng() % 5);
        int l = static_cast<int>(rng() % static_cast<std::uint64_t>(n));
        int r = l + 1 + static_cast<int>(rng() % static_cast<std::uint64_t>(n - l));
        i64 x = random_between(rng, -1000000, 1000000);
        if (op == 0) {
            for (int i = l; i < r; ++i) {
                a[i] += x;
                history[i] = std::max(history[i], a[i]);
            }
        } else if (op == 1) {
            for (int i = l; i < r; ++i) {
                a[i] = std::min(a[i], x);
                history[i] = std::max(history[i], a[i]);
            }
        } else if (op == 2) {
            for (int i = l; i < r; ++i) {
                a[i] = std::max(a[i], x);
                history[i] = std::max(history[i], a[i]);
            }
        } else if (op == 3) {
            sum_type sum = 0;
            for (int i = l; i < r; ++i) sum += a[i];
            checksum += sum;
        } else {
            i64 peak = std::numeric_limits<i64>::min();
            for (int i = l; i < r; ++i) peak = std::max(peak, history[i]);
            checksum += peak;
        }
    }
    auto stop = std::chrono::steady_clock::now();
    double seconds = std::chrono::duration<double>(stop - start).count();
    std::cout << "linear_seconds=" << seconds << " linear_checksum="
              << signal_monitor::to_string(checksum) << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 5000000;
    int q = argc > 2 ? std::atoi(argv[2]) : 500000;
    std::uint64_t seed = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 20261211ULL;
    bool baseline = argc > 4 && std::string(argv[4]) == "baseline";

    std::vector<i64> values(n);
    std::mt19937_64 rng(seed ^ 0x9e3779b97f4a7c15ULL);
    for (i64& value : values) value = random_between(rng, -1000000000, 1000000000);

    auto build_start = std::chrono::steady_clock::now();
    RangeSignalEngine engine(std::span<const i64>(values.data(), values.size()));
    auto build_stop = std::chrono::steady_clock::now();

    std::mt19937_64 op_rng(seed);
    sum_type checksum = 0;
    auto start = std::chrono::steady_clock::now();
    for (int qi = 0; qi < q; ++qi) {
        int op = static_cast<int>(op_rng() % 5);
        int l = static_cast<int>(op_rng() % static_cast<std::uint64_t>(n));
        int r = l + 1 + static_cast<int>(op_rng() % static_cast<std::uint64_t>(n - l));
        i64 x = random_between(op_rng, -1000000, 1000000);
        if (op == 0) {
            engine.range_add(l, r, x);
        } else if (op == 1) {
            engine.range_chmin(l, r, x);
        } else if (op == 2) {
            engine.range_chmax(l, r, x);
        } else if (op == 3) {
            checksum += engine.range_sum(l, r);
        } else {
            checksum += engine.range_historical_max(l, r);
        }
    }
    auto stop = std::chrono::steady_clock::now();
    double seconds = std::chrono::duration<double>(stop - start).count();
    double build_seconds =
        std::chrono::duration<double>(build_stop - build_start).count();

    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
    long maxrss_kib = usage.ru_maxrss;
#ifdef __APPLE__
    maxrss_kib /= 1024;
#endif
    std::cout << "n=" << n << " q=" << q << " build_seconds=" << build_seconds
              << " query_seconds=" << seconds << " checksum="
              << signal_monitor::to_string(checksum)
              << " maxrss_kib=" << maxrss_kib << "\n";

    if (baseline) {
        linear_reference(values, n, q, seed);
    }
    return 0;
}
