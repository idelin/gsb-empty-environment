#include "banded/banded.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <random>
#include <vector>

namespace {

int failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);  \
            ++failures;                                                         \
        }                                                                       \
    } while (0)

struct DenseLU {
    int n = 0;
    std::vector<double> lu;
    std::vector<int> piv;
    int sign = 1;
    double logdet = 0.0;
};

DenseLU dense_factor(const std::vector<double>& a, int n) {
    DenseLU d;
    d.n = n;
    d.lu = a;
    d.piv.resize(n);
    for (int j = 0; j < n; ++j) {
        int p = j;
        double best = std::fabs(d.lu[(size_t)j * n + j]);
        for (int i = j + 1; i < n; ++i) {
            const double v = std::fabs(d.lu[(size_t)i * n + j]);
            if (v > best) {
                best = v;
                p = i;
            }
        }
        d.piv[j] = p;
        if (p != j) {
            d.sign = -d.sign;
            for (int c = 0; c < n; ++c)
                std::swap(d.lu[(size_t)j * n + c], d.lu[(size_t)p * n + c]);
        }
        if (d.lu[(size_t)j * n + j] == 0.0) {
            d.sign = 0;
            d.logdet = -std::numeric_limits<double>::infinity();
            return d;
        }
        if (d.lu[(size_t)j * n + j] < 0.0) d.sign = -d.sign;
        d.logdet += std::log(std::fabs(d.lu[(size_t)j * n + j]));
        for (int i = j + 1; i < n; ++i) {
            const double l = d.lu[(size_t)i * n + j] / d.lu[(size_t)j * n + j];
            d.lu[(size_t)i * n + j] = l;
            for (int c = j + 1; c < n; ++c)
                d.lu[(size_t)i * n + c] -= l * d.lu[(size_t)j * n + c];
        }
    }
    return d;
}

std::vector<double> dense_solve(const DenseLU& d, const std::vector<double>& b, int nrhs) {
    const int n = d.n;
    std::vector<double> x = b;
    for (int k = 0; k < nrhs; ++k) {
        for (int j = 0; j < n; ++j)
            if (d.piv[j] != j)
                std::swap(x[(size_t)j * nrhs + k], x[(size_t)d.piv[j] * nrhs + k]);
        for (int i = 0; i < n; ++i) {
            double s = x[(size_t)i * nrhs + k];
            for (int j = 0; j < i; ++j) s -= d.lu[(size_t)i * n + j] * x[(size_t)j * nrhs + k];
            x[(size_t)i * nrhs + k] = s;
        }
        for (int i = n - 1; i >= 0; --i) {
            double s = x[(size_t)i * nrhs + k];
            for (int j = i + 1; j < n; ++j) s -= d.lu[(size_t)i * n + j] * x[(size_t)j * nrhs + k];
            x[(size_t)i * nrhs + k] = s / d.lu[(size_t)i * n + i];
        }
    }
    return x;
}

std::vector<double> band_to_dense(const banded::BandMatrix& m) {
    std::vector<double> a((size_t)m.n * m.n, 0.0);
    for (int j = 0; j < m.n; ++j)
        for (int i = std::max(0, j - m.ku); i <= std::min(m.n - 1, j + m.kl); ++i)
            a[(size_t)i * m.n + j] = m.data[(size_t)j * m.ld + (m.ku + i - j)];
    return a;
}

std::vector<double> make_band(int n, int kl, int ku, int seed, bool zero_diag,
                              bool singular = false) {
    const int ld = kl + ku + 1;
    std::vector<double> ab((size_t)n * ld, 0.0);
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);
    for (int j = 0; j < n; ++j) {
        const double scale = std::pow(10.0, (j % 11) - 5.0);
        for (int i = std::max(0, j - ku); i <= std::min(n - 1, j + kl); ++i) {
            double v = 0.15 * dist(rng);
            if (i == j) {
                v = zero_diag ? 0.0 : 2.0 + 0.05 * (i % 7);
                if (zero_diag && (i % 3) == 0) v = 0.0;
            }
            if (singular && j > 0 && i == j) v = 0.0;
            ab[(size_t)j * ld + (ku + i - j)] = v * scale;
        }
        if (zero_diag && (j % 3) == 0 && j + 1 < n)
            ab[(size_t)j * ld + (ku + 1)] = 3.0 * scale;
        if (singular && j == 1) {
            // Duplicate row 0's band into row 1 to force exact singularity.
            for (int i = std::max(0, j - 1 - ku); i <= std::min(n - 1, j - 1 + kl); ++i) {
                const int jj = j - 1;
                if (i >= jj - ku && i <= jj + kl)
                    ab[(size_t)j * ld + (ku + i - j)] =
                        ab[(size_t)jj * ld + (ku + i - jj)];
            }
        }
    }
    return ab;
}

void test_solve_and_det() {
    for (int zero = 0; zero < 2; ++zero) {
        const int n = 61, kl = 6, ku = 5, nrhs = 3;
        auto ab = make_band(n, kl, ku, 11 + zero, zero != 0);
        auto ac = ab;
        banded::BandMatrix bm{n, kl, ku, kl + ku + 1, ab.data()};
        std::vector<double> a = band_to_dense(bm);
        DenseLU ref = dense_factor(a, n);
        CHECK(ref.sign != 0, "reference matrix unexpectedly singular");

        std::vector<double> b((size_t)n * nrhs), b0;
        std::mt19937_64 rng(31);
        std::uniform_real_distribution<double> dist(-1.0, 1.0);
        for (auto& v : b) v = dist(rng);
        b0 = b;
        std::vector<double> xref = dense_solve(ref, b0, nrhs);

        banded::Options opt;
        opt.estimate_condition = false;
        banded::Diagnostics diag;
        auto st = banded::banded_solve_in_place(bm, b.data(), nrhs, nrhs, &diag, opt);
        CHECK(st == banded::Status::ok, "solve failed");
        CHECK(diag.det_sign == ref.sign, "determinant sign mismatch");
        const double det_rel =
            std::fabs(diag.log_abs_det - ref.logdet) / std::max(1.0, std::fabs(ref.logdet));
        CHECK(det_rel < 1e-11, "determinant log accuracy");

        double max_rel = 0.0;
        for (int i = 0; i < n; ++i)
            for (int k = 0; k < nrhs; ++k) {
                const double denom = std::max(1.0, std::fabs(xref[(size_t)i * nrhs + k]));
                max_rel = std::max(max_rel,
                                   std::fabs(b[(size_t)i * nrhs + k] -
                                             xref[(size_t)i * nrhs + k]) /
                                       denom);
            }
        CHECK(max_rel < 1e-10, "solution differs from dense reference");
        (void)ac;
    }
}

void test_residual_and_refinement() {
    const int n = 120, kl = 8, ku = 7, nrhs = 64;
    auto ab = make_band(n, kl, ku, 41, true);
    auto original = ab;
    banded::BandMatrix bm{n, kl, ku, kl + ku + 1, ab.data()};
    std::vector<double> b((size_t)n * nrhs), b0;
    for (size_t i = 0; i < b.size(); ++i) b[i] = std::sin(0.01 * i);
    b0 = b;
    banded::BandMatrix orig{n, kl, ku, kl + ku + 1, original.data()};
    banded::Options opt;
    opt.keep_original = true;
    banded::Factorization f;
    auto st = f.factorize_in_place(bm, opt);
    CHECK(st == banded::Status::ok, "refinement factorization failed");
    banded::Diagnostics d;
    st = f.solve_refined(b.data(), nrhs, nrhs, &d);
    CHECK(st == banded::Status::ok, "refined solve failed");
    CHECK(d.residual_checked, "residual was not checked");
    CHECK(d.max_rel_residual < 1e-11, "true relative residual target");
    double rel = 0.0;
    st = banded::Factorization::true_relative_residual(orig, b0.data(), nrhs, b.data(),
                                                       nrhs, nrhs, &rel);
    CHECK(st == banded::Status::ok && rel < 1e-11, "external residual check");
}

void test_condition() {
    const int n = 180, kl = 4, ku = 4;
    auto ab = make_band(n, kl, ku, 51, false);
    banded::BandMatrix bm{n, kl, ku, kl + ku + 1, ab.data()};
    auto a = band_to_dense(bm);
    DenseLU ref = dense_factor(a, n);
    CHECK(ref.sign != 0, "condition matrix singular");

    double norm1 = 0.0;
    for (int j = 0; j < n; ++j) {
        double s = 0.0;
        for (int i = 0; i < n; ++i) s += std::fabs(a[(size_t)i * n + j]);
        norm1 = std::max(norm1, s);
    }
    double invnorm = 0.0;
    for (int j = 0; j < n; ++j) {
        std::vector<double> e((size_t)n, 0.0);
        e[j] = 1.0;
        auto col = dense_solve(ref, e, 1);
        double s = 0.0;
        for (double v : col) s += std::fabs(v);
        invnorm = std::max(invnorm, s);
    }
    const double exact = norm1 * invnorm;

    std::vector<double> b((size_t)n, 1.0);
    banded::Options opt;
    banded::Diagnostics d;
    auto st = banded::banded_solve_in_place(bm, b.data(), 1, 1, &d, opt);
    CHECK(st == banded::Status::ok, "condition solve failed");
    const double rel = std::fabs(d.cond1_estimate - exact) / exact;
    CHECK(rel < 1e-8, "1-norm condition estimate");
}

void test_errors() {
    std::vector<double> ab(10);
    banded::BandMatrix bm{5, 1, 1, 3, ab.data()};

    banded::BandMatrix bad{0, 1, 1, 3, ab.data()};
    CHECK(banded::banded_solve_in_place(bad, ab.data(), 1, 1) ==
              banded::Status::invalid_dimension,
          "zero dimension");

    bad = {5, 5, 1, 7, ab.data()};
    CHECK(banded::banded_solve_in_place(bad, ab.data(), 1, 1) ==
              banded::Status::invalid_bandwidth,
          "bandwidth >= n");

    bad = {5, 1, 1, 2, ab.data()};
    CHECK(banded::banded_solve_in_place(bad, ab.data(), 1, 1) ==
              banded::Status::invalid_stride,
          "short leading dimension");

    bad = {5, 1, 1, 3, nullptr};
    CHECK(banded::banded_solve_in_place(bad, ab.data(), 1, 1) ==
              banded::Status::null_pointer,
          "null matrix");

    auto ab2 = make_band(20, 2, 2, 71, false);
    banded::BandMatrix m{20, 2, 2, 5, ab2.data()};
    ab2[0] = std::numeric_limits<double>::quiet_NaN();
    CHECK(banded::banded_solve_in_place(m, ab2.data(), 1, 1) ==
              banded::Status::non_finite_input,
          "non-finite matrix");

    auto ab3 = make_band(8, 1, 1, 72, false, true);
    banded::BandMatrix s{8, 1, 1, 3, ab3.data()};
    std::vector<double> rhs(8, 1.0);
    banded::Diagnostics d;
    CHECK(banded::banded_solve_in_place(s, rhs.data(), 1, 1, &d) ==
              banded::Status::singular_matrix,
          "singular matrix detection");
    CHECK(d.det_sign == 0, "singular determinant sign");

    std::vector<double> good(100, 0.0);
    for (int j = 0; j < 10; ++j) {
        good[(size_t)j * 3 + 1] = 4.0;
        if (j > 0) good[(size_t)j * 3] = 0.5;
    }
    banded::BandMatrix g{10, 1, 1, 3, good.data()};
    std::vector<double> br(10, 1.0);
    br[3] = std::numeric_limits<double>::infinity();
    CHECK(banded::banded_solve_in_place(g, br.data(), 1, 1) ==
              banded::Status::non_finite_input,
          "non-finite RHS");
}

void test_copy_mode() {
    const int n = 50, kl = 3, ku = 3, nrhs = 2;
    auto ab = make_band(n, kl, ku, 81, false);
    auto before = ab;
    banded::BandMatrix bm{n, kl, ku, kl + ku + 1, ab.data()};
    std::vector<double> b((size_t)n * nrhs, 1.0);
    banded::Options opt;
    opt.estimate_condition = true;
    banded::Factorization f;
    auto st = f.factorize_copy(bm, opt);
    CHECK(st == banded::Status::ok, "copy factorization failed");
    CHECK(ab == before, "copy factorization modified caller data");
    banded::Diagnostics d;
    st = f.solve(b.data(), nrhs, nrhs, &d);
    CHECK(st == banded::Status::ok, "copy solve failed");
    CHECK(d.residual_checked, "copy mode residual");
    CHECK(d.max_rel_residual < 1e-11, "copy mode residual target");
}

}  // namespace

int main() {
    test_solve_and_det();
    test_residual_and_refinement();
    test_condition();
    test_errors();
    test_copy_mode();
    if (failures == 0) {
        std::printf("all banded solver tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d test failure(s)\n", failures);
    return 1;
}
