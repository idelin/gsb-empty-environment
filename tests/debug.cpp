#include "gsb/matrix_functions.hpp"

#include <iomanip>
#include <iostream>
#include <vector>

int main() {
    using gsb::Complex;
    using gsb::Matrix;
    std::size_t n = 6;
    Matrix a(n, n);
    for (std::size_t i = 0; i < n; ++i) {
        a(i, i) = Complex(1.0, 0.0);
        if (i + 1 < n) a(i, i + 1) = Complex(1.0, 0.0);
    }
    auto l = gsb::matrix_log(a);
    std::cout << "log\n" << std::setprecision(17);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) std::cout << l(i, j) << " ";
        std::cout << "\n";
    }
    gsb::Workspace ws(n, false);
    gsb::Certificate c;
    gsb::Error e;
    Matrix out;
    gsb::matrix_log_into(a, out, ws, &c, &e);
    std::cout << "status " << gsb::status_name(e.code) << " resid "
              << c.log_exp_relative_residual << "\n";

    std::vector<Complex> t(a.size()), q(a.size());
    gsb::Error se;
    gsb::Backend::schur(a.data(), t.data(), q.data(), n, ws, &se);
    std::cout << "T\n";
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) std::cout << t[i * n + j] << " ";
        std::cout << "\n";
    }

    std::size_t m = n;
    std::vector<Complex> b(m * m), s0(m * m), s1(m * m), s2(m * m), lc(m * m);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = i; j < m; ++j) b[i * m + j] = a(i, j);
    }
    std::size_t roots = 0;
    while (true) {
        double dn = 0;
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                dn += std::norm(b[i * m + j] -
                                (i == j ? Complex(1, 0) : Complex(0, 0)));
            }
        }
        dn = std::sqrt(dn);
        std::cout << "root " << roots << " dn " << dn << " diag " << b[0]
                  << " off " << b[1] << "\n";
        if (dn <= 1e-4) break;
        std::vector<Complex> outv(m * m);
        gsb::Backend::sqrt_upper(b.data(), outv.data(), m, s0.data(), s1.data(),
                                 nullptr);
        for (std::size_t i = 0; i < m * m; ++i) b[i] = outv[i];
        ++roots;
        if (roots > 96) break;
    }
    for (std::size_t i = 0; i < m; ++i) b[i * m + i] -= Complex(1, 0);
    gsb::Error le;
    gsb::Backend::log_series(b.data(), lc.data(), m, s1.data(), s2.data(), &le);
    std::cout << "series\n";
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < m; ++j) std::cout << lc[i * m + j] << " ";
        std::cout << "\n";
    }
}
