#include "gsb/matrix_functions.hpp"

#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>

using gsb::Complex;
using gsb::Matrix;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

double rel_diff(const Matrix& a, const Matrix& b) {
    double d2 = 0.0;
    double b2 = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        d2 += std::norm(a.data()[i] - b.data()[i]);
        b2 += std::norm(b.data()[i]);
    }
    return std::sqrt(d2) / std::max(1.0e-300, std::sqrt(b2));
}

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix c(a.rows(), b.cols());
    for (std::size_t i = 0; i < a.rows(); ++i) {
        for (std::size_t j = 0; j < b.cols(); ++j) {
            Complex s(0.0, 0.0);
            for (std::size_t k = 0; k < a.cols(); ++k) {
                s += a(i, k) * b(k, j);
            }
            c(i, j) = s;
        }
    }
    return c;
}

void test_scalar() {
    Matrix a(1, 1);
    a(0, 0) = Complex(7.0, 0.0);
    auto l = gsb::matrix_log(a);
    check(std::abs(l(0, 0) - std::log(7.0)) < 1e-15, "scalar log");
    auto p = gsb::matrix_power(a, 0.37);
    check(std::abs(p(0, 0) - std::pow(7.0, 0.37)) < 1e-14, "scalar power");
    Matrix e(1, 1);
    e(0, 0) = Complex(1.0, 0.0);
    auto d = gsb::frechet_power(a, 0.37, e);
    check(std::abs(d(0, 0) - 0.37 * std::pow(7.0, 0.37 - 1.0)) < 1e-14,
          "scalar Frechet power");
}

void test_triangular_2x2() {
    Matrix a(2, 2);
    a(0, 0) = Complex(1.0, 0.0);
    a(0, 1) = Complex(1.0, 0.0);
    a(1, 1) = Complex(2.0, 0.0);
    auto l = gsb::matrix_log(a);
    const double l2 = std::log(2.0);
    check(std::abs(l(0, 0)) < 1e-14, "2x2 log diag 0");
    check(std::abs(l(1, 1) - l2) < 1e-14, "2x2 log diag 1");
    check(std::abs(l(0, 1) - l2) < 1e-14, "2x2 log offdiag");
    check(l.is_real(), "2x2 log is real");
    auto p = gsb::matrix_power(a, 0.25);
    check(p.is_real(), "2x2 power is real");
    auto e = gsb::matrix_power(a, 1.0);
    check(rel_diff(e, a) < 1e-15, "power 1");
}

void test_jordan() {
    const std::size_t n = 6;
    Matrix a(n, n);
    for (std::size_t i = 0; i < n; ++i) {
        a(i, i) = Complex(1.0, 0.0);
        if (i + 1 < n) {
            a(i, i + 1) = Complex(1.0, 0.0);
        }
    }
    auto l = gsb::matrix_log(a);
    auto back = gsb::matrix_power(a, 1.0);
    check(rel_diff(back, a) < 1e-15, "jordan power 1");
    Matrix b = gsb::matrix_log(a);
    (void)b;

    // exp(log(A)) is checked by the certificate in the public evaluator.
    gsb::Workspace ws(n, false);
    gsb::Certificate cert;
    gsb::Error err;
    Matrix out;
    Matrix aeval(n, n);
    for (std::size_t i = 0; i < a.size(); ++i) {
        aeval.data()[i] = a.data()[i];
    }
    check(gsb::matrix_log_into(aeval, out, ws, &cert, &err), "jordan log call");
    check(cert.log_exp_relative_residual < 1e-11,
          "jordan log-exp residual " + std::to_string(cert.log_exp_relative_residual));
}

void test_rotation() {
    Matrix a(2, 2);
    a(0, 0) = Complex(0.0, 0.0);
    a(0, 1) = Complex(-1.0, 0.0);
    a(1, 0) = Complex(1.0, 0.0);
    a(1, 1) = Complex(0.0, 0.0);
    auto l = gsb::matrix_log(a);
    const double h = std::acos(-1.0) * 0.5;
    check(std::abs(l(0, 0)) < 1e-14, "rotation log diag00");
    check(std::abs(l(1, 1)) < 1e-14, "rotation log diag11");
    check(std::abs(l(0, 1) + h) < 1e-14, "rotation log off01");
    check(std::abs(l(1, 0) - h) < 1e-14, "rotation log off10");
    check(l.is_real(), "rotation log real closure");
    Matrix e(2, 2);
    e(0, 0) = Complex(1.0, 0.0);
    e(1, 1) = Complex(1.0, 0.0);
    auto dl = gsb::frechet_log(a, e);
    check(dl.is_real(), "rotation Frechet real closure");
}

void test_spd() {
    Matrix a(3, 3);
    a(0, 0) = Complex(4.0, 0.0);
    a(0, 1) = Complex(1.0, 0.0);
    a(0, 2) = Complex(0.5, 0.0);
    a(1, 0) = a(0, 1);
    a(1, 1) = Complex(3.0, 0.0);
    a(1, 2) = Complex(0.25, 0.0);
    a(2, 0) = a(0, 2);
    a(2, 1) = a(1, 2);
    a(2, 2) = Complex(2.0, 0.0);
    auto l = gsb::matrix_log(a);
    auto p = gsb::matrix_power(a, 0.3);
    check(l.is_real(), "SPD log real");
    check(p.is_real(), "SPD power real");
    Matrix e = a;
    for (std::size_t i = 0; i < e.size(); ++i) {
        e.data()[i] *= 1.0e-3;
    }
    auto dl = gsb::frechet_log(a, e);
    auto dp = gsb::frechet_power(a, 0.3, e);
    check(dl.is_real() && dp.is_real(), "SPD Frechet real");
}

void test_errors() {
    Matrix a(2, 3);
    gsb::Workspace ws(3, true);
    gsb::Error err;
    Matrix out;
    check(!gsb::matrix_log_into(a, out, ws, nullptr, &err), "non-square rejected");
    check(err.code == gsb::Status::non_square, "non-square status");

    Matrix z(2, 2);
    z(0, 0) = Complex(1.0, 0.0);
    z(0, 1) = Complex(1.0, 0.0);
    z(1, 1) = Complex(0.0, 0.0);
    check(!gsb::matrix_log_into(z, out, ws, nullptr, &err), "singular rejected");
    check(err.code == gsb::Status::singular, "singular status");

    Matrix neg(1, 1);
    neg(0, 0) = Complex(-2.0, 0.0);
    check(!gsb::matrix_log_into(neg, out, ws, nullptr, &err),
          "negative real rejected");
    check(err.code == gsb::Status::negative_real_eigenvalue,
          "negative real status");
}

} // namespace

int main() {
    test_scalar();
    test_triangular_2x2();
    test_jordan();
    test_rotation();
    test_spd();
    test_errors();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all tests passed\n";
    return EXIT_SUCCESS;
}
