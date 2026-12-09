#include "sparse_rank.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include <vector>

static std::uint64_t state = 0x9e3779b97f4a7c15ULL;
static std::uint64_t next_u64() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}
static double next_unit() {
    return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
}

int main(int argc, char** argv) {
    int64_t n = argc > 1 ? std::atoll(argv[1]) : 150000;
    int64_t nnz = argc > 2 ? std::atoll(argv[2]) : 2000000;
    double tol = argc > 3 ? std::atof(argv[3]) : 1e-10;
    double scale_range = argc > 4 ? std::atof(argv[4]) : 1.0;
    int mode = argc > 5 ? std::atoi(argv[5]) : 0;
    bool deps = argc > 6 ? std::atoi(argv[6]) != 0 : true;
    int64_t rowcap = argc > 7 ? std::atoll(argv[7]) : 48;
    int64_t fillbud = argc > 8 ? std::atoll(argv[8]) : 0;
    gsb::rank::Matrix m;
    m.rows = n;
    m.cols = n;
    m.reserve(static_cast<std::size_t>(nnz));
    auto value = [&]() {
        return (next_unit() < 0.5 ? -1.0 : 1.0) *
               std::pow(10.0, scale_range * (next_unit() * 2.0 - 1.0));
    };
    if (mode == 1) {
        const int64_t band = std::max<int64_t>(1, nnz / n / 2);
        for (int64_t r = 0; r < n; ++r) {
            for (int64_t d = -band; d <= band; ++d) {
                const int64_t c = r + d;
                if (c >= 0 && c < n) m.add(r, c, value());
            }
        }
    } else if (mode == 2) {
        const int64_t block = std::max<int64_t>(2, nnz / n);
        for (int64_t r = 0; r < n; ++r) {
            const int64_t base = (r / block) * block;
            for (int64_t c = base; c < std::min(n, base + block); ++c) {
                m.add(r, c, value());
            }
        }
    } else {
        for (int64_t r = 0; r < n; ++r) {
            const int64_t c =
                static_cast<int64_t>(next_u64() % static_cast<std::uint64_t>(n));
            m.add(r, c, value());
        }
        for (int64_t k = n; k < nnz; ++k) {
            const int64_t r = static_cast<int64_t>(
                next_u64() % static_cast<std::uint64_t>(n));
            const int64_t c = static_cast<int64_t>(
                next_u64() % static_cast<std::uint64_t>(n));
            m.add(r, c, value());
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    gsb::rank::Options opt;
    opt.compute_dependencies = deps;
    opt.max_row_fill = rowcap;
    opt.max_fill_entries = fillbud;
    auto r = gsb::rank::diagnose(m, tol, opt);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("n=%lld nnz=%lld tol=%.3g scale=%.1f struct=%lld num=%lld "
                "stored=%lld time=%.1fms",
                (long long)n, (long long)nnz, tol, scale_range,
                (long long)r.structural_rank, (long long)r.numerical_rank,
                (long long)r.stored_entries, ms);
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    std::printf(" maxrss=%.1fMB status=%s\n",
                (double)usage.ru_maxrss / (1024.0 * 1024.0),
                gsb::rank::status_name(r.status));
    return r.ok() ? 0 : 1;
}
