#include "sparse_rank.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using gsb::rank::Matrix;

static int check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    return cond ? 0 : 1;
}

int main() {
    int failures = 0;
    const int64_t n = 2000;
    {
        Matrix m;
        m.rows = n;
        m.cols = n;
        m.reserve(static_cast<std::size_t>(n));
        for (int64_t i = 0; i < n; ++i) {
            double v = 1.0;
            if (i == n - 1) v = 1e-6;
            if (i == n - 2) v = 1e-12;
            m.add(i, i, v);
        }
        auto t0 = std::chrono::steady_clock::now();
        auto r = gsb::rank::diagnose(m, 1e-9);
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("diag: struct=%lld num=%lld sigma=%.3g time=%.1fms\n",
                    (long long)r.structural_rank, (long long)r.numerical_rank,
                    r.sigma_max_estimate, ms);
        failures += check(r.structural_rank == n && r.numerical_rank == n - 1,
                          "sparse scaled diagonal");
    }
    {
        Matrix m;
        m.rows = n;
        m.cols = n;
        m.reserve(static_cast<std::size_t>(2 * n));
        // Oriented cycle-incidence matrix: full structural pattern, exact
        // null vector of all ones, rank n-1.
        for (int64_t i = 0; i < n; ++i) {
            m.add(i, i, 1.0);
            m.add(i, (i + 1) % n, -1.0);
        }
        auto t0 = std::chrono::steady_clock::now();
        auto r = gsb::rank::diagnose(m, 1e-12);
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("cancel: struct=%lld num=%lld witness=%zu time=%.1fms\n",
                    (long long)r.structural_rank, (long long)r.numerical_rank,
                    r.dependent_rows.size(), ms);
        failures += check(r.structural_rank == n && r.numerical_rank == n - 1,
                          "sparse exact cancellation");
        failures += check(!r.dependent_rows.empty(),
                          "sparse cancellation witness");
        std::vector<double> combo(n, 0.0);
        for (std::size_t k = 0; k < r.dependent_rows.size(); ++k) {
            int64_t row = r.dependent_rows[k];
            combo[row] += r.row_coefficients[k] * 1.0;
            combo[(row + 1) % n] -= r.row_coefficients[k] * 1.0;
        }
        double mx = 0.0;
        for (double v : combo) mx = std::max(mx, std::fabs(v));
        failures += check(mx < 1e-9, "sparse cancellation residual");
    }
    std::printf("failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
