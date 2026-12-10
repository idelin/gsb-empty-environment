#include "detail/sparse_lu.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <vector>

using Vec = std::vector<double>;
using Mat = std::vector<Vec>;

static bool dense_solve(Mat A, Vec b, Vec& x) {
    int n = static_cast<int>(A.size());
    for (int k = 0; k < n; ++k) {
        int piv = k;
        for (int i = k + 1; i < n; ++i)
            if (std::abs(A[i][k]) > std::abs(A[piv][k])) piv = i;
        if (std::abs(A[piv][k]) < 1e-13) return false;
        if (piv != k) {
            std::swap(A[piv], A[k]);
            std::swap(b[piv], b[k]);
        }
        double d = A[k][k];
        for (int i = k + 1; i < n; ++i) {
            double f = A[i][k] / d;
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

static Mat dense_inverse(const Mat& A) {
    int n = static_cast<int>(A.size());
    Mat inv(n, Vec(n, 0.0));
    for (int c = 0; c < n; ++c) {
        Vec e(n, 0.0);
        e[c] = 1.0;
        Vec col;
        if (!dense_solve(A, e, col)) return {};
        for (int i = 0; i < n; ++i) inv[i][c] = col[i];
    }
    return inv;
}

int main() {
    std::mt19937_64 rng(987654321ULL);
    std::uniform_real_distribution<double> unif(-1.0, 1.0);

    for (int trial = 0; trial < 120; ++trial) {
        int n = 1 + static_cast<int>(rng() % 70);
        Mat B(n, Vec(n, 0.0));
        double density = 0.05 + 0.9 * (rng() % 1000) / 1000.0;
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                if (i == j || (rng() % 1000) / 1000.0 < density)
                    B[i][j] = (i == j ? 1.0 : 0.0) + unif(rng);
            }
        }
        // Force a row-pivoting situation sometimes.
        if (n > 1 && trial % 4 == 0) {
            std::swap(B[0], B[n - 1]);
            if (std::abs(B[0][0]) < 1e-6) B[0][0] = 1.0;
        }
        Mat Binv = dense_inverse(B);
        if (Binv.empty()) continue;

        std::vector<int> bp(n + 1, 0), bi;
        std::vector<double> bx;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                if (B[i][j] != 0.0) {
                    bi.push_back(i);
                    bx.push_back(B[i][j]);
                }
            }
            bp[j + 1] = static_cast<int>(bi.size());
        }
        lpsens::detail::SparseLU lu;
        std::string err;
        if (!lu.factorize(n, bp, bi, bx, 1e-13, &err)) {
            std::cerr << "factor failed: " << err << "\n";
            return 1;
        }

        for (int c = 0; c < n; ++c) {
            Vec e(n, 0.0);
            e[c] = 1.0;
            Vec x, y;
            lu.solve_primal(e, x);
            lu.solve_transpose(e, y);
            double maxp = 0.0, maxt = 0.0;
            for (int i = 0; i < n; ++i) {
                maxp = std::max(maxp, std::abs(x[i] - Binv[i][c]));
                maxt = std::max(maxt, std::abs(y[i] - Binv[c][i]));
            }
            if (maxp > 1e-7 || maxt > 1e-7) {
                std::cerr << "solve mismatch trial=" << trial << " n=" << n
                          << " c=" << c << " maxp=" << maxp
                          << " maxt=" << maxt << "\n";
                return 1;
            }

            const std::vector<double>* vals;
            const std::vector<int32_t>* supp;
            lu.solve_primal_unit(c, vals, supp);
            for (int p : *supp) {
                if (std::abs((*vals)[p] - Binv[p][c]) > 1e-7) {
                    std::cerr << "unit primal mismatch\n";
                    return 1;
                }
            }
            lu.solve_transpose_unit(c, vals, supp);
            for (int r : *supp) {
                if (std::abs((*vals)[r] - Binv[c][r]) > 1e-7) {
                    std::cerr << "unit transpose mismatch trial=" << trial
                              << " n=" << n << " c=" << c << " r=" << r
                              << " got=" << (*vals)[r]
                              << " ref=" << Binv[c][r] << "\n";
                    return 1;
                }
            }
        }
    }
    std::cout << "lu stress ok\n";
    return 0;
}

