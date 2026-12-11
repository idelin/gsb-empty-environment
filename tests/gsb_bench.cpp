// Throughput / memory benchmark for the streaming MomentStream hot path.
// Usage: gsb_bench [vectors=200000] [dim=32] [reps=3]

#include "gsb/moments.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <time.h>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

// Fast deterministic xorshift generator; data generation is outside timing.
struct XorShift {
    std::uint64_t s = 0x123456789abcdef0ULL;
    double nextDouble() {
        std::uint64_t x = s;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        s = x;
        // Map 53 bits to [0,1), then to roughly standard-ish range.
        double u = static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
        return (u * 2.0 - 1.0) * 3.0;
    }
};

double benchOnce(int n, int d, bool compensated, double& skew, double& kurt,
                 std::size_t& stateBytes) {
    std::vector<double> data(static_cast<size_t>(n) * d);
    XorShift rng;
    for (double& v : data) v = rng.nextDouble();

    gsb::Config cfg;
    cfg.dimension = d;
    cfg.compensated = compensated;
    gsb::MomentStream stream(cfg);

    timespec cpu0{}, cpu1{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu0);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i)
        stream.add(data.data() + static_cast<size_t>(i) * d, 1.0);
    auto t1 = std::chrono::steady_clock::now();
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu1);

    gsb::Metrics m = stream.finalize();
    skew = m.skewness;
    kurt = m.kurtosis;
    stateBytes = stream.stateBytes();
    double wall = std::chrono::duration<double>(t1 - t0).count();
    double cpu = (cpu1.tv_sec - cpu0.tv_sec) + (cpu1.tv_nsec - cpu0.tv_nsec) * 1e-9;
    std::printf("    (wall %.3fs cpu %.3fs -> cpu-throughput %.0f vec/s)\n",
                wall, cpu, n / cpu);
    return wall;
}

} // namespace

int main(int argc, char** argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 200000;
    int d = argc > 2 ? std::atoi(argv[2]) : 32;
    int reps = argc > 3 ? std::atoi(argv[3]) : 3;
    if (n < 1000) n = 1000;
    if (d < 1 || d > gsb::kMaxDimension) d = gsb::kMaxDimension;

    std::printf("gsb_bench: n=%d d=%d reps=%d\n", n, d, reps);

    for (int mode = 0; mode < 2; ++mode) {
        bool compensated = (mode == 0);
        double best = 1e100;
        double skew = 0, kurt = 0;
        std::size_t bytes = 0;
        for (int r = 0; r < reps; ++r) {
            double sec = benchOnce(n, d, compensated, skew, kurt, bytes);
            best = std::min(best, sec);
        }
        double throughput = n / best;
        double usPerVec = 1.0e6 / throughput;
        std::printf("%-12s best=%8.3f s  throughput=%9.0f vec/s  "
                    "(%6.3f us/vec)  skew=%.6g kurt=%.6g state=%.3f MiB\n",
                    compensated ? "kahan" : "plain", best, throughput, usPerVec,
                    skew, kurt, bytes / 1048576.0);
    }

#if defined(__APPLE__)
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        std::printf("process ru_maxrss=%lld\n", static_cast<long long>(ru.ru_maxrss));
#endif
    std::printf("target: >= 200000 vec/s at d=32, state <= 16 MiB\n");
    return 0;
}
