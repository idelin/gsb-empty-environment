#include "lpsens/sparse_lp_sensitivity.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

namespace {

using Vec = std::vector<double>;
using Mat = std::vector<Vec>;

const double INF = std::numeric_limits<double>::infinity();

bool solve_dense(Mat A, Vec b, Vec& x) {
    const int n = static_cast<int>(A.size());
    for (int k = 0; k < n; ++k) {
        int piv = k;
        for (int i = k + 1; i < n; ++i) {
            if (std::abs(A[i][k]) > std::abs(A[piv][k])) piv = i;
        }
        if (std::abs(A[piv][k]) < 1e-14) return false;
        if (piv != k) {
            std::swap(A[piv], A[k]);
            std::swap(b[piv], b[k]);
        }
        const double d = A[k][k];
        for (int i = k + 1; i < n; ++i) {
            const double f = A[i][k] / d;
            if (f == 0) continue;
            for (int j = k; j < n; ++j) A[i][j] -= f * A[k][j];
            b[i] -= f * b[k];
        }
    }
    x.assign(n, 0.0);
    for (int i = n - 1; i >= 0; --i) {
        double s = b[i];
        for (int j = i + 1; j < n; ++j) s -= A[i][j] * x[j];
        x[i] = s / A[i][i];
    }
    return true;
}

Mat inverse_dense(const Mat& A) {
    const int n = static_cast<int>(A.size());
    Mat inv(n, Vec(n, 0.0));
    for (int c = 0; c < n; ++c) {
        Vec e(n, 0.0);
        e[c] = 1.0;
        Vec col;
        if (!solve_dense(A, e, col)) return {};
        for (int i = 0; i < n; ++i) inv[i][c] = col[i];
    }
    return inv;
}

struct RefInterval {
    double lo;
    double hi;
};

bool approx_equal(double a, double b, double tol) {
    if (std::isinf(a) || std::isinf(b)) return a == b;
    return std::abs(a - b) <= tol * std::max({1.0, std::abs(a), std::abs(b)});
}

RefInterval ref_from_delta(long double lo, long double hi, double base) {
    RefInterval r;
    r.lo = std::isfinite(lo) ? static_cast<double>(lo + base) : -INF;
    r.hi = std::isfinite(hi) ? static_cast<double>(hi + base) : INF;
    return r;
}

void check_interval(const lpsens::SensitivityInterval& got, RefInterval ref,
                    const char* what, int idx, double tol) {
    if (!approx_equal(got.lower, ref.lo, tol) ||
        !approx_equal(got.upper, ref.hi, tol)) {
        std::cerr << what << "[" << idx << "] got [" << got.lower << ", "
                  << got.upper << "] ref [" << ref.lo << ", " << ref.hi << "]\n";
        std::abort();
    }
}

void random_basis_test(std::mt19937_64& rng, int m, int n, int trial) {
    std::uniform_real_distribution<double> unif(-1.0, 1.0);
    std::uniform_int_distribution<int> pick(0, n - 1);
    std::uniform_int_distribution<int> status_pick(0, 3);

    // Choose a random basis order.
    std::vector<int> basis;
    std::vector<char> used(n, 0);
    while (static_cast<int>(basis.size()) < m) {
        int v = pick(rng);
        if (!used[v]) {
            used[v] = 1;
            basis.push_back(v);
        }
    }
    std::vector<int> nonbasic;
    for (int j = 0; j < n; ++j) if (!used[j]) nonbasic.push_back(j);

    Mat B(m, Vec(m));
    if (trial % 6 == 0) {
        for (int i = 0; i < m; ++i)
            for (int p = 0; p < m; ++p) B[i][p] = unif(rng) * 1.5;
    } else {
        for (int i = 0; i < m; ++i)
            for (int p = 0; p < m; ++p)
                B[i][p] = (i == p ? 2.0 : 0.0) + unif(rng) * 0.3;
    }
    if (trial % 7 == 0 && m > 1) std::swap(B[0], B[m - 1]);
    Mat Binv = inverse_dense(B);
    if (Binv.empty()) return;

    Mat A(m, Vec(n, 0.0));
    for (int i = 0; i < m; ++i)
        for (int p = 0; p < m; ++p) A[i][basis[p]] = B[i][p];
    for (int j : nonbasic)
        for (int i = 0; i < m; ++i) A[i][j] = unif(rng);

    Vec lo(n), hi(n), c(n);
    for (int p = 0; p < m; ++p) {
        lo[basis[p]] = -10.0;
        hi[basis[p]] = 10.0;
    }
    for (int j : nonbasic) {
        int mode = status_pick(rng) % 3;  // lower, upper, fixed
        if (mode == 0) {
            lo[j] = -5.0;
            hi[j] = 5.0;
        } else if (mode == 1) {
            lo[j] = -5.0;
            hi[j] = 5.0;
        } else {
            lo[j] = 1.0;
            hi[j] = 1.0;
        }
    }

    Vec y(m);
    for (int i = 0; i < m; ++i) y[i] = unif(rng) * 3.0;
    Vec cB(m);
    for (int p = 0; p < m; ++p) {
        double s = 0.0;
        for (int i = 0; i < m; ++i) s += B[i][p] * y[i];
        cB[p] = s;
        c[basis[p]] = s;
    }
    Vec xB(m), xN(n, 0.0);
    for (int p = 0; p < m; ++p) xB[p] = unif(rng) * 2.0;
    Vec x(n, 0.0);
    for (int p = 0; p < m; ++p) x[basis[p]] = xB[p];

    Vec r(n, 0.0);
    for (int j : nonbasic) {
        int mode = 0;
        if (lo[j] == hi[j]) {
            mode = 2;
            x[j] = lo[j];
            r[j] = 0.0;
        } else {
            mode = status_pick(rng) % 2;
            if (mode == 0) {
                x[j] = lo[j];
                r[j] = 0.5 + std::abs(unif(rng));
            } else {
                x[j] = hi[j];
                r[j] = -0.5 - std::abs(unif(rng));
            }
        }
        double s = r[j];
        for (int i = 0; i < m; ++i) s += A[i][j] * y[i];
        c[j] = s;
    }

    Vec b(m, 0.0);
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < n; ++j) b[i] += A[i][j] * x[j];
    }

    // Build sparse A from dense.
    std::vector<lpsens::Index> ri, ci;
    std::vector<double> av;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < m; ++i) {
            if (A[i][j] != 0.0) {
                ri.push_back(i);
                ci.push_back(j);
                av.push_back(A[i][j]);
            }
        }
    }
    auto Asp = lpsens::SparseMatrix::triplets(m, n, ri, ci, av);

    lpsens::LPModel model;
    model.A = Asp;
    model.b = b;
    model.c = c;
    model.lower = lo;
    model.upper = hi;
    std::vector<lpsens::Index> sp_basis(basis.begin(), basis.end());
    auto sol = lpsens::solve_basis_with_sensitivity(model, sp_basis);
    if (sol.feasibility.primal_residual_norm > 1e-11 ||
        sol.feasibility.dual_residual_norm > 1e-11 ||
        !sol.feasibility.primal_feasible ||
        !sol.feasibility.dual_feasible ||
        !sol.feasibility.complementary_slackness) {
        std::cerr << "certificate failed m=" << m << " n=" << n
                  << " pr=" << sol.feasibility.primal_residual_norm
                  << " dr=" << sol.feasibility.dual_residual_norm
                  << " pv=" << sol.feasibility.primal_violation
                  << " dv=" << sol.feasibility.dual_violation << "\n";
        std::abort();
    }

    // Reference objective ranges.
    for (int j = 0; j < n; ++j) {
        if (used[j]) {
            // Handled below for basic variables.
            continue;
        }
        RefInterval ref;
        if (lo[j] == hi[j]) {
            ref = {-INF, INF};
        } else if (lo[j] == -INF && hi[j] == INF) {
            ref = {c[j], c[j]};
        } else if (lo[j] == -INF) {
            ref = {-INF, c[j] - r[j]};
        } else if (hi[j] == INF) {
            ref = {c[j] - r[j], INF};
        } else if (r[j] >= 0) {
            ref = {c[j] - r[j], INF};
        } else {
            ref = {-INF, c[j] - r[j]};
        }
        check_interval(sol.objective_ranges[j], ref, "c", j, 2e-10);
    }

    for (int p = 0; p < m; ++p) {
        int jb = basis[p];
        long double dlo = -INF;
        long double dhi = INF;
        for (int j : nonbasic) {
            if (lo[j] == hi[j]) continue;
            long double w = 0.0L;
            for (int i = 0; i < m; ++i) w += static_cast<long double>(Binv[p][i]) * A[i][j];
            if (w == 0.0L) continue;
            long double ratio = static_cast<long double>(r[j]) / w;
            if (lo[j] == -INF && hi[j] == INF) {
                dlo = std::max(dlo, 0.0L);
                dhi = std::min(dhi, 0.0L);
            } else if (r[j] >= 0 && std::isfinite(lo[j])) {
                if (w > 0) dhi = std::min(dhi, ratio);
                else dlo = std::max(dlo, ratio);
            } else {
                if (w > 0) dlo = std::max(dlo, ratio);
                else dhi = std::min(dhi, ratio);
            }
        }
        RefInterval ref = ref_from_delta(dlo, dhi, c[jb]);
        check_interval(sol.objective_ranges[jb], ref, "cbasic", jb, 2e-10);
    }

    // Reference RHS ranges.
    for (int i = 0; i < m; ++i) {
        long double dlo = -INF;
        long double dhi = INF;
        for (int p = 0; p < m; ++p) {
            const int jb = basis[p];
            const long double v = Binv[p][i];
            if (v == 0.0L) continue;
            if (std::isfinite(lo[jb])) {
                const long double ratio =
                    (static_cast<long double>(lo[jb]) - x[jb]) / v;
                if (v > 0) dlo = std::max(dlo, ratio);
                else dhi = std::min(dhi, ratio);
            }
            if (std::isfinite(hi[jb])) {
                const long double ratio =
                    (static_cast<long double>(hi[jb]) - x[jb]) / v;
                if (v > 0) dhi = std::min(dhi, ratio);
                else dlo = std::max(dlo, ratio);
            }
        }
        RefInterval ref = ref_from_delta(dlo, dhi, b[i]);
        check_interval(sol.rhs_ranges[i], ref, "b", i, 2e-10);
    }
}

void error_tests() {
    auto good = lpsens::SparseMatrix::csc(
        2, 2, {0, 2, 4}, {0, 1, 0, 1}, {2.0, 1.0, 1.0, 3.0});
    lpsens::LPModel model;
    model.A = good;
    model.b = {4.0, 5.0};
    model.c = {3.0, 4.0};
    model.lower = {0.0, 0.0};
    model.upper = {INF, INF};

    bool thrown = false;
    try {
        lpsens::solve_basis_with_sensitivity(model, {0});
    } catch (const lpsens::DimensionMismatchError&) {
        thrown = true;
    }
    assert(thrown);

    thrown = false;
    try {
        lpsens::solve_basis_with_sensitivity(model, {0, 0});
    } catch (const lpsens::LPSensitivityError&) {
        thrown = true;
    }
    assert(thrown);

    lpsens::LPModel bad = model;
    bad.lower = {5.0, 0.0};
    thrown = false;
    try {
        lpsens::solve_basis_with_sensitivity(bad, {0, 1});
    } catch (const lpsens::InvalidBoundsError&) {
        thrown = true;
    }
    assert(thrown);

    bad = model;
    bad.A.values[0] = std::numeric_limits<double>::quiet_NaN();
    thrown = false;
    try {
        lpsens::solve_basis_with_sensitivity(bad, {0, 1});
    } catch (const lpsens::NonFiniteCoefficientError&) {
        thrown = true;
    }
    assert(thrown);

    // Singular 2x2 candidate basis.
    auto singular = lpsens::SparseMatrix::csc(
        2, 2, {0, 2, 4}, {0, 1, 0, 1}, {1.0, 2.0, 2.0, 4.0});
    lpsens::LPModel sing;
    sing.A = singular;
    sing.b = {1.0, 2.0};
    sing.c = {1.0, 1.0};
    sing.lower = {0.0, 0.0};
    sing.upper = {INF, INF};
    thrown = false;
    try {
        lpsens::solve_basis_with_sensitivity(sing, {0, 1});
    } catch (const lpsens::SingularBasisError&) {
        thrown = true;
    }
    assert(thrown);
}

}  // namespace

int main() {
    std::mt19937_64 rng(123456789ULL);
    for (int trial = 0; trial < 60; ++trial) {
        const int m = 2 + static_cast<int>(rng() % 7);
        const int n = m + 1 + static_cast<int>(rng() % 8);
        random_basis_test(rng, m, n, trial);
    }
    error_tests();
    std::cout << "correctness ok\n";
    return 0;
}

