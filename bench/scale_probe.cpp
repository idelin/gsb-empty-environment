// Development scaling probe (not part of the CMake targets): generates one
// full-scale pair and times the SpGEMM kernel at several thread counts plus
// the naive triple baseline. Compile manually:
//   clang++ -std=c++20 -O3 -ffp-contract=off -Iinclude bench/scale_probe.cpp \
//     -o build/scale_probe

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

#include <spgemm/spgemm.hpp>

using namespace spgemm;

static double now_ms() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int main() {
    PowerLawGenOptions oa;
    oa.rows = 1'000'000;
    oa.cols = 4'000'000;
    oa.target_nnz = 12'000'000;
    oa.seed = 20261209ULL;
    oa.row_rank_beta = 1.30;
    oa.empty_fraction = 0.70;
    oa.max_row_degree = 400'000;
    oa.value_mode = ValueMode::SmallInteger;
    PowerLawGenOptions ob = oa;
    ob.rows = 4'000'000;
    ob.cols = 120'000;
    ob.target_nnz = 12'000'000;
    ob.seed = 20261210ULL;

    const double tg = now_ms();
    auto a = generate_power_law_csr<double>(oa);
    auto b = generate_power_law_csr<double>(ob);
    std::printf("gen %.1f ms  A nnz=%lld empty=%lld maxdeg=%lld | B nnz=%lld "
                "empty=%lld maxdeg=%lld\n",
                now_ms() - tg, (long long)a.nnz(),
                (long long)degree_statistics(a).empty_rows,
                (long long)degree_statistics(a).max_row_degree,
                (long long)b.nnz(), (long long)degree_statistics(b).empty_rows,
                (long long)degree_statistics(b).max_row_degree);

    auto naive = naive_triple_spgemm_csr(a, b, true);
    std::printf("naive stable-triple: products=%lld out=%lld time=%.1f ms\n",
                (long long)naive.product_count, (long long)naive.matrix.nnz(),
                naive.seconds);

    const int widths[] = {1, 2, 4, 8, 10};
    for (int width : widths) {
        SpGemmOptions options;
        options.threads = width;
        spgemm_csr(a, b, options);  // warmup
        double best = 1e100;
        double sum = 0.0;
        SpGemmStats stats;
        for (int rep = 0; rep < 3; ++rep) {
            const double t0 = now_ms();
            auto result = spgemm_csr(a, b, options);
            const double elapsed = now_ms() - t0;
            best = std::min(best, elapsed);
            sum += elapsed;
            stats = result.stats;
        }
        std::printf("threads=%2d best=%7.1f ms avg=%7.1f ms | sym=%6.1f num=%6.1f "
                    "P=%lld D=%lld aux=%lld ratio=%.4f speedup_vs_naive=%.2fx\n",
                    width, best, sum / 3.0, stats.symbolic_ms, stats.numeric_ms,
                    (long long)stats.product_visits, (long long)stats.output_nnz,
                    (long long)stats.aux_bytes_peak, stats.aux_ratio,
                    naive.seconds / best);
        std::fflush(stdout);
    }
    return 0;
}
