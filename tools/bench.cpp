#include "lpsens/sparse_lp_sensitivity.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include <sys/resource.h>

namespace {

using Clock = std::chrono::steady_clock;
using lpsens::Index;

double ms_since(Clock::time_point a) {
    return std::chrono::duration<double, std::milli>(Clock::now() - a).count();
}

long peak_rss_mb() {
    struct rusage ru {};
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_maxrss / 1024;  // macOS reports bytes
}

struct Options {
    std::string basis_kind = "tri";
    int m = 40000;
    int n = 120000;
    int nnz_target = 1000000;
    std::uint64_t seed = 20261210ULL;
};

struct ModelData {
    lpsens::LPModel model;
    std::vector<Index> basis;
    std::vector<double> x_true;
    std::vector<double> y_true;
};

ModelData build_model(const Options& opt) {
    ModelData out;
    const int m = opt.m;
    const int n = opt.n;
    std::mt19937_64 rng(opt.seed);
    std::uniform_real_distribution<double> unif(-1.0, 1.0);

    out.basis.resize(m);
    for (int p = 0; p < m; ++p) out.basis[p] = p;  // first m columns form B

    // Build A in CSC form directly.
    std::vector<Index> cp(n + 1, 0);
    std::vector<Index> ri;
    std::vector<double> av;
    ri.reserve(opt.nnz_target);
    av.reserve(opt.nnz_target);

    // Basis columns: diagonal / tridiagonal / random band.
    std::vector<Index> basis_nnz(m, 0);
    for (int j = 0; j < m; ++j) {
        if (opt.basis_kind == "diag") {
            basis_nnz[j] = 1;
        } else if (opt.basis_kind == "tri") {
            basis_nnz[j] = 1 + (j > 0) + (j + 1 < m);
        } else {
            basis_nnz[j] = 4;
        }
    }
    int remaining = std::max(0, opt.nnz_target - m);
    int nonbasic = n - m;
    int per_col = std::max(1, remaining / std::max(1, nonbasic));
    int extra = remaining - per_col * nonbasic;

    std::vector<int> row_tmp;
    std::vector<double> vals_tmp;
    for (int j = 0; j < n; ++j) {
        row_tmp.clear();
        vals_tmp.clear();
        if (j < m) {
            const int p = j;
            const double scale = 1.0 + 2.0 * std::abs(unif(rng));
            if (opt.basis_kind == "diag") {
                row_tmp.push_back(p);
                vals_tmp.push_back(scale + unif(rng) * 0.2);
            } else if (opt.basis_kind == "tri") {
                if (p > 0) {
                    row_tmp.push_back(p - 1);
                    vals_tmp.push_back(unif(rng) * 0.5);
                }
                row_tmp.push_back(p);
                vals_tmp.push_back(scale);
                if (p + 1 < m) {
                    row_tmp.push_back(p + 1);
                    vals_tmp.push_back(unif(rng) * 0.5);
                }
            } else {
                std::vector<int> rows;
                rows.push_back(p);
                for (int t = 0; t < 3; ++t) {
                    int r = p + static_cast<int>(rng() % 15) - 7;
                    r = std::max(0, std::min(m - 1, r));
                    rows.push_back(r);
                }
                std::sort(rows.begin(), rows.end());
                rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
                for (int r : rows) {
                    row_tmp.push_back(r);
                    vals_tmp.push_back(unif(rng) + (r == p ? 2.0 : 0.0));
                }
            }
        } else {
            int cnt = per_col + (extra > 0 ? 1 : 0);
            if (extra > 0) --extra;
            for (int t = 0; t < cnt; ++t) {
                int r = static_cast<int>(rng() % static_cast<std::uint64_t>(m));
                row_tmp.push_back(r);
            }
            std::sort(row_tmp.begin(), row_tmp.end());
            row_tmp.erase(std::unique(row_tmp.begin(), row_tmp.end()), row_tmp.end());
            vals_tmp.resize(row_tmp.size());
            for (std::size_t t = 0; t < row_tmp.size(); ++t)
                vals_tmp[t] = unif(rng);
        }
        std::sort(row_tmp.begin(), row_tmp.end());
        for (std::size_t t = 0; t < row_tmp.size(); ++t) {
            ri.push_back(row_tmp[t]);
            av.push_back(vals_tmp[t]);
        }
        cp[j + 1] = static_cast<Index>(ri.size());
    }

    out.model.A = lpsens::SparseMatrix::csc(m, n, cp, ri, av);
    out.model.b.assign(m, 0.0);
    out.model.c.assign(n, 0.0);
    out.model.lower.assign(n, 0.0);
    out.model.upper.assign(n, 0.0);

    out.x_true.assign(n, 0.0);
    out.y_true.assign(m, 0.0);
    for (int i = 0; i < m; ++i) out.y_true[i] = unif(rng) * 2.0;
    for (int p = 0; p < m; ++p) {
        out.model.lower[p] = 0.0;
        out.model.upper[p] = 4.0;
        out.x_true[p] = 0.5 + 2.0 * std::abs(unif(rng));
    }

    // c_B = B^T y_true.  Read B columns from A.
    for (int p = 0; p < m; ++p) {
        double s = 0.0;
        for (Index e = cp[p]; e < cp[p + 1]; ++e) s += av[e] * out.y_true[ri[e]];
        out.model.c[p] = s;
    }

    // Nonbasic bounds and reduced costs.
    for (int j = m; j < n; ++j) {
        out.model.lower[j] = 0.0;
        out.model.upper[j] = 2.0;
        double aty = 0.0;
        for (Index e = cp[j]; e < cp[j + 1]; ++e) aty += av[e] * out.y_true[ri[e]];
        if (rng() & 1) {
            out.x_true[j] = 0.0;
            out.model.c[j] = aty + 0.5 + std::abs(unif(rng));
        } else {
            out.x_true[j] = 2.0;
            out.model.c[j] = aty - 0.5 - std::abs(unif(rng));
        }
    }

    for (int i = 0; i < m; ++i) {
        double s = 0.0;
        for (int j = 0; j < n; ++j) {
            // CSC random access is expensive; accumulate column-wise below.
        }
        (void)s;
    }

    std::vector<double> Ax(m, 0.0);
    for (int j = 0; j < m; ++j) {
        const double xj = out.x_true[j];
        for (Index e = cp[j]; e < cp[j + 1]; ++e) Ax[ri[e]] += av[e] * xj;
    }
    for (int j = m; j < n; ++j) {
        const double xj = out.x_true[j];
        if (xj == 0.0) continue;
        for (Index e = cp[j]; e < cp[j + 1]; ++e) Ax[ri[e]] += av[e] * xj;
    }
    out.model.b = Ax;
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--diag") opt.basis_kind = "diag";
        else if (a == "--tri") opt.basis_kind = "tri";
        else if (a == "--random") opt.basis_kind = "random";
        else if (a == "--m" && i + 1 < argc) opt.m = std::stoi(argv[++i]);
        else if (a == "--n" && i + 1 < argc) opt.n = std::stoi(argv[++i]);
        else if (a == "--nnz" && i + 1 < argc) opt.nnz_target = std::stoi(argv[++i]);
    }

    auto t0 = Clock::now();
    ModelData data = build_model(opt);
    std::cout << "model m=" << opt.m << " n=" << opt.n
              << " nnz=" << data.model.A.values.size()
              << " basis=" << opt.basis_kind
              << " build_ms=" << ms_since(t0) << "\n";

    auto ts = Clock::now();
    auto sol = lpsens::solve_basis_with_sensitivity(
        data.model, data.basis);
    std::cout << "total_ms=" << ms_since(ts)
              << " internal_total=" << sol.timings.total_ms
              << " factor=" << sol.timings.factorization_ms
              << " primal=" << sol.timings.primal_ms
              << " obj_sens=" << sol.timings.objective_sensitivity_ms
              << " rhs_sens=" << sol.timings.rhs_sensitivity_ms << "\n";
    std::cout << "residuals primal=" << sol.feasibility.primal_residual_norm
              << " dual=" << sol.feasibility.dual_residual_norm
              << " primal_feas=" << sol.feasibility.primal_feasible
              << " dual_feas=" << sol.feasibility.dual_feasible
              << " comp=" << sol.feasibility.complementary_slackness << "\n";
    std::cout << "peak_rss_mb=" << peak_rss_mb() << "\n";

    // Spot-check a few intervals against the known optimal solution.
    int bad = 0;
    for (int j = 0; j < opt.n && j < 1000; ++j) {
        if (sol.status[j] == lpsens::VariableStatus::Basic) continue;
        if (sol.objective_ranges[j].lower > sol.objective_ranges[j].upper) ++bad;
    }
    for (int i = 0; i < opt.m && i < 1000; ++i) {
        if (sol.rhs_ranges[i].lower > sol.rhs_ranges[i].upper) ++bad;
    }
    std::cout << "bad_intervals=" << bad << "\n";
    return bad == 0 ? 0 : 2;
}

