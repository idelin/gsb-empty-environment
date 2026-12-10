// Single-core 10M-event performance + memory bench for the shipped ABI dylib.
#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"

#include <dlfcn.h>
#include <sys/resource.h>

#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace hfttest;

using ReplayContigFn = int (*)(const uint8_t *, const uint32_t *,
                               const int32_t *, const int32_t *,
                               const int32_t *, int64_t, const int64_t *,
                               int64_t, double *, int64_t, double, int32_t);

static double now_seconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

static double cpu_seconds() {
    timespec ts {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) +
           static_cast<double>(ts.tv_nsec) / 1e9;
}

int main(int argc, char **argv) {
    std::string dylib = argc > 1 ? argv[1] : "hftbook/libhftbook.dylib";
    int64_t n = argc > 2 ? std::strtoll(argv[2], nullptr, 10) : 10'000'000;
    int64_t nsamp = argc > 3 ? std::strtoll(argv[3], nullptr, 10) : 2000;
    int iters = argc > 4 ? std::atoi(argv[4]) : 2;

    void *handle = dlopen(dylib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::printf("dlopen failed: %s\n", dlerror());
        return 2;
    }
    auto replay =
        reinterpret_cast<ReplayContigFn>(dlsym(handle, "hft_replay_narrow_c"));
    auto ncols_fn = reinterpret_cast<int (*)()>(dlsym(handle, "hft_ncols"));
    if (!replay || !ncols_fn) {
        std::printf("missing symbols\n");
        return 3;
    }
    const int ncols = ncols_fn();
    std::printf("hft_ncols=%d\n", ncols);

    double tg0 = now_seconds();
    EventColumns ev = generate_day(n, nsamp);
    double tg1 = now_seconds();
    std::printf("generated %lld events / %lld samples in %.3f s\n",
                (long long)n, (long long)nsamp, tg1 - tg0);

    std::vector<double> out(static_cast<size_t>(nsamp) * ncols, 0.0);
    const double scale = 10000.0;
    const int32_t flags = hft::FLAG_ADD_CROSS_MATCH;

    double best = 1e9;
    double best_cpu = 1e9;
    for (int it = 0; it < iters; ++it) {
        double t0 = now_seconds();
        double c0 = cpu_seconds();
        int rc = replay(ev.code.data(), ev.oid.data(), ev.price.data(),
                        ev.qty.data(), ev.qty2.data(), n, ev.samples.data(),
                        nsamp, out.data(), ncols, scale, flags);
        double t1 = now_seconds();
        double c1 = cpu_seconds();
        double dt = t1 - t0;
        double dc = c1 - c0;
        std::printf("replay iter %d: rc=%d time=%.4f s  (%.1f ns/event, "
                    "%.1f M events/s) cpu=%.4f s (%.1f ns/event)\n",
                    it, rc, dt, dt * 1e9 / static_cast<double>(n),
                    static_cast<double>(n) / dt / 1e6, dc,
                    dc * 1e9 / static_cast<double>(n));
        if (rc != 0) return 4;
        best = std::min(best, dt);
        best_cpu = std::min(best_cpu, dc);
    }

    // Simple output checksum so the matrix is not optimized away.
    double checksum = 0.0;
    for (double v : out) checksum += v;
    std::printf("output checksum=%.6f (rows=%lld cols=%d)\n", checksum,
                (long long)nsamp, ncols);

    struct rusage ru {};
    getrusage(RUSAGE_SELF, &ru);
#if defined(__APPLE__)
    // macOS reports ru_maxrss in bytes.
    double maxrss_mb =
        static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0);
#else
    // Linux reports ru_maxrss in kilobytes.
    double maxrss_mb = static_cast<double>(ru.ru_maxrss) / 1024.0;
#endif
    std::printf("peak RSS=%.1f MiB (ru_maxrss=%ld)\n", maxrss_mb,
                static_cast<long>(ru.ru_maxrss));
    std::printf("BEST_REPLAY_SECONDS=%.4f  THRESHOLD=1.1  %s\n", best,
                best <= 1.1 ? "PASS" : "FAIL");
    std::printf("BEST_CPU_SECONDS=%.4f (contention-independent)\n", best_cpu);
    std::printf("RSS_MIB=%.1f  THRESHOLD=350  %s\n", maxrss_mb,
                maxrss_mb <= 350.0 ? "PASS" : "FAIL");
    return (best <= 1.1 && maxrss_mb <= 350.0) ? 0 : 5;
}
