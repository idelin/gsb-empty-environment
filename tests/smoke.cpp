#include "sparse_rank.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using gsb::rank::Matrix;

static Matrix from_rows(int64_t rows, int64_t cols,
                        const std::vector<std::vector<double>>& dense) {
    Matrix m;
    m.rows = rows;
    m.cols = cols;
    for (int64_t r = 0; r < rows; ++r) {
        for (int64_t c = 0; c < cols; ++c) {
            if (dense[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0.0) {
                m.add(r, c, dense[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)]);
            }
        }
    }
    return m;
}

static int check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    return cond ? 0 : 1;
}

int main() {
    int failures = 0;
    {
        Matrix m;
        m.rows = 0;
        m.cols = 0;
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.ok() && r.structural_rank == 0 &&
                          r.numerical_rank == 0, "empty");
    }
    {
        Matrix m;
        m.rows = 4;
        m.cols = 7;
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.ok() && r.zero_rows == 4 && r.zero_cols == 7 &&
                          r.structural_rank == 0 && r.numerical_rank == 0,
                          "all-zero");
    }
    {
        auto m = from_rows(3, 3, {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}});
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.structural_rank == 3 && r.numerical_rank == 3,
                          "identity");
    }
    {
        auto m = from_rows(2, 2, {{1, 2}, {2, 4}});
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.structural_rank == 2 && r.numerical_rank == 1,
                          "exact cancelled rank");
        failures += check(r.dependent_rows.size() >= 2,
                          "exact cancelled witness");
        double resid = 0.0;
        for (std::size_t k = 0; k < r.dependent_rows.size(); ++k) {
            (void)k;
        }
        std::vector<double> combo(2, 0.0);
        for (std::size_t k = 0; k < r.dependent_rows.size(); ++k) {
            int64_t row = r.dependent_rows[k];
            combo[0] += r.row_coefficients[k] * (row == 0 ? 1.0 : 2.0);
            combo[1] += r.row_coefficients[k] * (row == 0 ? 2.0 : 4.0);
        }
        resid = std::max(std::fabs(combo[0]), std::fabs(combo[1]));
        failures += check(resid < 1e-10, "exact cancelled residual");
    }
    {
        auto m = from_rows(3, 3, {{1, 0, 0}, {0, 1e-6, 0}, {0, 0, 1e-12}});
        auto r = gsb::rank::diagnose(m, 1e-9);
        failures += check(r.structural_rank == 3 && r.numerical_rank == 2,
                          "scaled diagonal tolerance");
    }
    {
        auto m = from_rows(3, 3, {{1, 0, 0}, {0, 1e-6, 0}, {0, 0, 1e-6}});
        auto r = gsb::rank::diagnose(m, 1e-9);
        failures += check(r.structural_rank == 3 && r.numerical_rank == 3,
                          "ill-conditioned but full");
    }
    {
        Matrix m;
        m.rows = 2;
        m.cols = 2;
        m.add(0, 0, 1.0);
        m.add(0, 0, -1.0);
        m.add(0, 1, 2.0);
        m.add(1, 1, 3.0);
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.ok() && r.stored_entries == 2 &&
                          r.structural_rank == 1 && r.numerical_rank == 1,
                          "duplicates coalesced");
    }
    {
        Matrix m;
        m.rows = 2;
        m.cols = 2;
        m.add(0, 0, std::nan(""));
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.status == gsb::rank::Status::non_finite_value,
                          "nan rejected");
    }
    {
        Matrix m;
        m.rows = 2;
        m.cols = 2;
        m.add(2, 0, 1.0);
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.status == gsb::rank::Status::index_out_of_range,
                          "index rejected");
    }
    {
        Matrix m;
        m.rows = 2;
        m.cols = 2;
        auto r = gsb::rank::diagnose(m, -1.0);
        failures += check(r.status == gsb::rank::Status::invalid_tolerance,
                          "tolerance rejected");
    }
    {
        auto m = from_rows(3, 2, {{1, 0}, {0, 1}, {1, 1}});
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.structural_rank == 2 && r.numerical_rank == 2,
                          "tall full column rank");
    }
    {
        auto m = from_rows(2, 3, {{1, 0, 1}, {0, 1, 1}});
        auto r = gsb::rank::diagnose(m, 1e-12);
        failures += check(r.structural_rank == 2 && r.numerical_rank == 2,
                          "wide full row rank");
        failures += check(r.dependent_columns.size() >= 2,
                          "wide column witness");
    }
    std::printf("failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
