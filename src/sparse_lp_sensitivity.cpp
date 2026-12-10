#include "lpsens/sparse_lp_sensitivity.hpp"

#include "detail/sparse_lu.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>
#include <utility>

namespace lpsens {

namespace {

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

double l2_norm(const std::vector<double>& v) {
    long double s = 0.0L;
    for (double x : v) {
        s += static_cast<long double>(x) * static_cast<long double>(x);
    }
    return static_cast<double>(std::sqrt(s));
}

bool finite_or_inf(double x) {
    return std::isinf(x) || std::isfinite(x);
}

bool bounds_ok(double lo, double hi) {
    if (std::isnan(lo) || std::isnan(hi)) return false;
    if (lo == std::numeric_limits<double>::infinity()) return false;
    if (hi == -std::numeric_limits<double>::infinity()) return false;
    return lo <= hi;
}

struct CanonicalSparse {
    Index rows = 0;
    Index cols = 0;
    std::vector<Index> cp;  // CSC pointers
    std::vector<Index> ri;  // CSC row indices
    std::vector<double> cv;
    std::vector<Index> rp;  // CSR pointers
    std::vector<Index> ci;  // CSR column indices
    std::vector<double> rv;
};

void canonicalize_by_outer(Index outer_n,
                           Index inner_dim,
                           std::vector<Index>& ptr,
                           std::vector<Index>& idx,
                           std::vector<double>& val) {
    // ptr has size outer_n+1, idx/val are in arbitrary order within each
    // outer slice.  Sort each slice and merge duplicates in place.
    std::vector<Index> new_ptr(outer_n + 1, 0);
    std::vector<Index> new_idx;
    std::vector<double> new_val;
    new_idx.reserve(idx.size());
    new_val.reserve(val.size());

    for (Index k = 0; k < outer_n; ++k) {
        const Index b = ptr[k];
        const Index e = ptr[k + 1];
        if (b > e || b < 0 || e > static_cast<Index>(idx.size())) {
            throw DimensionMismatchError("sparse matrix outer pointer is invalid");
        }
        if (e == b) {
            new_ptr[k + 1] = static_cast<Index>(new_idx.size());
            continue;
        }
        std::vector<std::pair<Index, double>> slice;
        slice.reserve(static_cast<std::size_t>(e - b));
        for (Index p = b; p < e; ++p) {
            const Index j = idx[p];
            if (j < 0 || j >= inner_dim) {
                throw DimensionMismatchError("sparse matrix inner index out of range");
            }
            slice.emplace_back(j, val[p]);
        }
        std::sort(slice.begin(), slice.end(),
                  [](const auto& a, const auto& b2) { return a.first < b2.first; });
        for (std::size_t p = 0; p < slice.size(); ++p) {
            const Index j = slice[p].first;
            double v = slice[p].second;
            if (p + 1 < slice.size() && slice[p + 1].first == j) {
                v += slice[p + 1].second;
                ++p;
            }
            if (v == 0.0) continue;
            new_idx.push_back(j);
            new_val.push_back(v);
        }
        new_ptr[k + 1] = static_cast<Index>(new_idx.size());
    }
    ptr.swap(new_ptr);
    idx.swap(new_idx);
    val.swap(new_val);
}

CanonicalSparse canonicalize(const SparseMatrix& A) {
    if (A.rows <= 0 || A.cols <= 0) {
        throw DimensionMismatchError("matrix dimensions must be positive");
    }
    const Index n = A.storage == SparseMatrix::Storage::Csc ? A.cols : A.rows;
    const Index other =
        A.storage == SparseMatrix::Storage::Csc ? A.rows : A.cols;
    if (static_cast<Index>(A.outer.size()) != n + 1) {
        throw DimensionMismatchError("sparse matrix outer array has invalid size");
    }
    if (A.inner.size() != A.values.size()) {
        throw DimensionMismatchError("sparse matrix indices/values size mismatch");
    }
    if (A.outer[0] != 0 ||
        A.outer[n] != static_cast<Index>(A.inner.size())) {
        throw DimensionMismatchError("sparse matrix outer array endpoints are invalid");
    }
    for (Index k = 0; k < n; ++k) {
        if (A.outer[k] > A.outer[k + 1] || A.outer[k] < 0 ||
            A.outer[k + 1] > static_cast<Index>(A.inner.size())) {
            throw DimensionMismatchError("sparse matrix outer array is not monotone");
        }
    }
    for (Index e = 0; e < static_cast<Index>(A.inner.size()); ++e) {
        if (!std::isfinite(A.values[e])) {
            throw NonFiniteCoefficientError("sparse matrix contains a non-finite coefficient");
        }
        if (A.inner[e] < 0 || A.inner[e] >= other) {
            throw DimensionMismatchError("sparse matrix inner index out of range");
        }
    }

    CanonicalSparse out;
    out.rows = A.rows;
    out.cols = A.cols;

    if (A.storage == SparseMatrix::Storage::Csc) {
        out.cp = A.outer;
        out.ri = A.inner;
        out.cv = A.values;
        canonicalize_by_outer(A.cols, A.rows, out.cp, out.ri, out.cv);
    } else {
        out.rp = A.outer;
        out.ci = A.inner;
        out.rv = A.values;
        canonicalize_by_outer(A.rows, A.cols, out.rp, out.ci, out.rv);
    }

    // Build the missing orientation.
    if (!out.cp.empty()) {
        std::vector<Index> counts(static_cast<std::size_t>(out.rows) + 1, 0);
        for (Index j = 0; j < out.cols; ++j) {
            for (Index e = out.cp[j]; e < out.cp[j + 1]; ++e) {
                ++counts[static_cast<std::size_t>(out.ri[e]) + 1];
            }
        }
        for (Index i = 0; i < out.rows; ++i) {
            counts[static_cast<std::size_t>(i) + 1] += counts[static_cast<std::size_t>(i)];
        }
        out.rp = counts;
        out.ci.resize(out.ri.size());
        out.rv.resize(out.ri.size());
        std::vector<Index> next(out.rp.begin(), out.rp.end() - 1);
        for (Index j = 0; j < out.cols; ++j) {
            for (Index e = out.cp[j]; e < out.cp[j + 1]; ++e) {
                const Index i = out.ri[e];
                const Index dst = next[static_cast<std::size_t>(i)]++;
                out.ci[dst] = j;
                out.rv[dst] = out.cv[e];
            }
        }
    } else {
        std::vector<Index> counts(static_cast<std::size_t>(out.cols) + 1, 0);
        for (Index i = 0; i < out.rows; ++i) {
            for (Index e = out.rp[i]; e < out.rp[i + 1]; ++e) {
                ++counts[static_cast<std::size_t>(out.ci[e]) + 1];
            }
        }
        for (Index j = 0; j < out.cols; ++j) {
            counts[static_cast<std::size_t>(j) + 1] += counts[static_cast<std::size_t>(j)];
        }
        out.cp = counts;
        out.ri.resize(out.ci.size());
        out.cv.resize(out.ci.size());
        std::vector<Index> next(out.cp.begin(), out.cp.end() - 1);
        for (Index i = 0; i < out.rows; ++i) {
            for (Index e = out.rp[i]; e < out.rp[i + 1]; ++e) {
                const Index j = out.ci[e];
                const Index dst = next[static_cast<std::size_t>(j)]++;
                out.ri[dst] = i;
                out.cv[dst] = out.rv[e];
            }
        }
    }

    for (double v : out.cv) {
        if (!std::isfinite(v)) {
            throw NonFiniteCoefficientError(
                "sparse matrix contains a non-finite coefficient after duplicate merging");
        }
    }
    return out;
}

void validate_model(const LPModel& model, const CanonicalSparse& A) {
    if (model.b.size() != static_cast<std::size_t>(A.rows) ||
        model.c.size() != static_cast<std::size_t>(A.cols) ||
        model.lower.size() != static_cast<std::size_t>(A.cols) ||
        model.upper.size() != static_cast<std::size_t>(A.cols)) {
        throw DimensionMismatchError(
            "LPModel vector dimensions do not match A rows/columns");
    }
    for (double v : model.b) {
        if (!std::isfinite(v)) throw NonFiniteCoefficientError("b contains a non-finite value");
    }
    for (double v : model.c) {
        if (!std::isfinite(v)) throw NonFiniteCoefficientError("c contains a non-finite value");
    }
    for (Index j = 0; j < A.cols; ++j) {
        if (!finite_or_inf(model.lower[j]) || !finite_or_inf(model.upper[j])) {
            throw NonFiniteCoefficientError("variable bound is NaN");
        }
        if (!bounds_ok(model.lower[j], model.upper[j])) {
            throw InvalidBoundsError("lower bound is greater than upper bound");
        }
    }
}

void validate_basis(const std::vector<Index>& basis, Index m, Index n) {
    if (static_cast<Index>(basis.size()) != m) {
        throw DimensionMismatchError("basis size must equal the number of constraints");
    }
    std::vector<unsigned char> seen(static_cast<std::size_t>(n), 0);
    for (Index v : basis) {
        if (v < 0 || v >= n) {
            throw LPSensitivityError(ErrorCode::InvalidBasisIndex,
                                     "basis index is out of range");
        }
        if (seen[static_cast<std::size_t>(v)]) {
            throw LPSensitivityError(ErrorCode::DuplicateBasisIndex,
                                     "basis contains a duplicate variable index");
        }
        seen[static_cast<std::size_t>(v)] = 1;
    }
}

void build_basis_csc(const CanonicalSparse& A,
                     const std::vector<Index>& basis,
                     std::vector<Index>& bp,
                     std::vector<Index>& bi,
                     std::vector<double>& bx) {
    const Index m = static_cast<Index>(basis.size());
    std::size_t nnz = 0;
    for (Index v : basis) nnz += static_cast<std::size_t>(A.cp[v + 1] - A.cp[v]);
    bp.assign(static_cast<std::size_t>(m) + 1, 0);
    bi.clear();
    bx.clear();
    bi.reserve(nnz);
    bx.reserve(nnz);
    for (Index p = 0; p < m; ++p) {
        const Index v = basis[p];
        for (Index e = A.cp[v]; e < A.cp[v + 1]; ++e) {
            bi.push_back(A.ri[e]);
            bx.push_back(A.cv[e]);
        }
        bp[p + 1] = static_cast<Index>(bi.size());
    }
}

double dot_column(const std::vector<Index>& ptr,
                  const std::vector<Index>& idx,
                  const std::vector<double>& val,
                  Index col,
                  const std::vector<double>& x) {
    double s = 0.0;
    for (Index e = ptr[col]; e < ptr[col + 1]; ++e) {
        s += val[e] * x[static_cast<std::size_t>(idx[e])];
    }
    return s;
}

void matvec_csc(const CanonicalSparse& A,
                const std::vector<double>& x,
                std::vector<double>& y) {
    y.assign(static_cast<std::size_t>(A.rows), 0.0);
    for (Index j = 0; j < A.cols; ++j) {
        const double xj = x[j];
        if (xj == 0.0) continue;
        for (Index e = A.cp[j]; e < A.cp[j + 1]; ++e) {
            y[static_cast<std::size_t>(A.ri[e])] += A.cv[e] * xj;
        }
    }
}

void matvec_basis(const std::vector<Index>& bp,
                  const std::vector<Index>& bi,
                  const std::vector<double>& bx,
                  const std::vector<double>& xbasis,
                  std::vector<double>& y) {
    const Index m = static_cast<Index>(xbasis.size());
    y.assign(static_cast<std::size_t>(m), 0.0);
    for (Index p = 0; p < m; ++p) {
        const double xp = xbasis[p];
        if (xp == 0.0) continue;
        for (Index e = bp[p]; e < bp[p + 1]; ++e) {
            y[static_cast<std::size_t>(bi[e])] += bx[e] * xp;
        }
    }
}

double basis_transpose_dot(const std::vector<Index>& bp,
                           const std::vector<Index>& bi,
                           const std::vector<double>& bx,
                           Index p,
                           const std::vector<double>& y) {
    double s = 0.0;
    for (Index e = bp[p]; e < bp[p + 1]; ++e) {
        s += bx[e] * y[static_cast<std::size_t>(bi[e])];
    }
    return s;
}

struct BoundsAccum {
    long double lo = -std::numeric_limits<long double>::infinity();
    long double hi = std::numeric_limits<long double>::infinity();
};

void update_delta_bound(BoundsAccum& acc, long double ratio, bool lower) {
    if (lower) {
        if (ratio > acc.lo) acc.lo = ratio;
    } else {
        if (ratio < acc.hi) acc.hi = ratio;
    }
}

void finish_interval(BoundsAccum acc, double base, SensitivityInterval& out,
                     double scale_guard) {
    long double lo = acc.lo;
    long double hi = acc.hi;
    if (std::isfinite(lo) && std::isfinite(hi) && lo > hi) {
        // This can only be a tiny numerical inconsistency for a degenerate
        // basis.  Collapse to the midpoint when the gap is negligible.
        const long double gap = lo - hi;
        const long double scale =
            std::max<long double>(1.0L, std::max(std::abs(lo), std::abs(hi)));
        if (gap <= 1e-12L * scale) {
            const long double mid = 0.5L * (lo + hi);
            lo = hi = mid;
        } else {
            lo = hi = 0.0L;
        }
    }
    out.lower = std::isfinite(lo)
                    ? static_cast<double>(std::max<long double>(
                          -std::numeric_limits<double>::max(),
                          lo + static_cast<long double>(base)))
                    : -std::numeric_limits<double>::infinity();
    out.upper = std::isfinite(hi)
                    ? static_cast<double>(std::min<long double>(
                          std::numeric_limits<double>::max(),
                          hi + static_cast<long double>(base)))
                    : std::numeric_limits<double>::infinity();
    (void)scale_guard;
}

}  // namespace

SparseMatrix SparseMatrix::csc(Index rows,
                               Index cols,
                               std::vector<Index> col_ptr,
                               std::vector<Index> row_idx,
                               std::vector<double> vals) {
    SparseMatrix A;
    A.rows = rows;
    A.cols = cols;
    A.storage = Storage::Csc;
    A.outer = std::move(col_ptr);
    A.inner = std::move(row_idx);
    A.values = std::move(vals);
    return A;
}

SparseMatrix SparseMatrix::csr(Index rows,
                               Index cols,
                               std::vector<Index> row_ptr,
                               std::vector<Index> col_idx,
                               std::vector<double> vals) {
    SparseMatrix A;
    A.rows = rows;
    A.cols = cols;
    A.storage = Storage::Csr;
    A.outer = std::move(row_ptr);
    A.inner = std::move(col_idx);
    A.values = std::move(vals);
    return A;
}

SparseMatrix SparseMatrix::triplets(Index rows,
                                    Index cols,
                                    const std::vector<Index>& row_idx,
                                    const std::vector<Index>& col_idx,
                                    const std::vector<double>& vals) {
    if (row_idx.size() != col_idx.size() || row_idx.size() != vals.size()) {
        throw DimensionMismatchError("triplet arrays have inconsistent lengths");
    }
    std::vector<Index> rp(static_cast<std::size_t>(rows) + 1, 0);
    for (Index r : row_idx) {
        if (r < 0 || r >= rows) throw DimensionMismatchError("triplet row out of range");
        ++rp[static_cast<std::size_t>(r) + 1];
    }
    for (Index i = 0; i < rows; ++i) rp[static_cast<std::size_t>(i) + 1] += rp[i];
    std::vector<Index> ci(row_idx.size());
    std::vector<double> rv(row_idx.size());
    std::vector<Index> next(rp.begin(), rp.end() - 1);
    for (std::size_t e = 0; e < row_idx.size(); ++e) {
        const Index r = row_idx[e];
        const Index j = col_idx[e];
        if (j < 0 || j >= cols) throw DimensionMismatchError("triplet column out of range");
        const Index dst = next[static_cast<std::size_t>(r)]++;
        ci[dst] = j;
        rv[dst] = vals[e];
    }
    canonicalize_by_outer(rows, cols, rp, ci, rv);
    return csr(rows, cols, std::move(rp), std::move(ci), std::move(rv));
}

bool SensitivityInterval::lower_is_infinite() const noexcept {
    return lower == -std::numeric_limits<double>::infinity();
}

bool SensitivityInterval::upper_is_infinite() const noexcept {
    return upper == std::numeric_limits<double>::infinity();
}

bool SensitivityInterval::is_zero_range() const noexcept {
    return std::isfinite(lower) && std::isfinite(upper) && lower == upper;
}

BasisSolution solve_basis_with_sensitivity(const LPModel& model,
                                           const std::vector<Index>& basis,
                                           const SolveOptions& options) {
    const auto t_start = Clock::now();
    BasisSolution result;

    const auto tv0 = Clock::now();
    CanonicalSparse A = canonicalize(model.A);
    validate_model(model, A);
    validate_basis(basis, A.rows, A.cols);
    const auto tv1 = Clock::now();
    result.timings.validation_ms = elapsed_ms(tv0, tv1);

    const Index m = A.rows;
    const Index n = A.cols;
    result.basis = basis;
    result.basic_position.assign(static_cast<std::size_t>(n), -1);
    for (Index p = 0; p < m; ++p) {
        result.basic_position[static_cast<std::size_t>(basis[p])] = p;
    }

    std::vector<Index> bp, bi;
    std::vector<double> bx;
    build_basis_csc(A, basis, bp, bi, bx);

    detail::SparseLU lu;
    std::string factor_error;
    const auto tf0 = Clock::now();
    if (!lu.factorize(m, bp, bi, bx, options.pivot_tolerance, &factor_error)) {
        throw SingularBasisError(factor_error.empty() ? "candidate basis is singular"
                                                       : factor_error);
    }
    const auto tf1 = Clock::now();
    result.timings.factorization_ms = elapsed_ms(tf0, tf1);

    std::vector<double> cB(static_cast<std::size_t>(m));
    for (Index p = 0; p < m; ++p) cB[static_cast<std::size_t>(p)] = model.c[basis[p]];

    // ---- Dual solution with iterative refinement. ----
    std::vector<double> y;
    lu.solve_transpose(cB, y);
    std::vector<double> res(static_cast<std::size_t>(m));
    std::vector<double> dy;
    double dual_residual = std::numeric_limits<double>::infinity();
    const double dual_target = std::max(0.0, options.refinement_tolerance);
    for (int it = 0; it <= options.max_refinement_iterations; ++it) {
        for (Index p = 0; p < m; ++p) {
            res[static_cast<std::size_t>(p)] =
                cB[static_cast<std::size_t>(p)] - basis_transpose_dot(bp, bi, bx, p, y);
        }
        dual_residual = l2_norm(res);
        if (dual_residual <= dual_target) break;
        if (it == options.max_refinement_iterations) break;
        lu.solve_transpose(res, dy);
        for (Index p = 0; p < m; ++p) y[static_cast<std::size_t>(p)] += dy[static_cast<std::size_t>(p)];
        if (!std::isfinite(dual_residual)) break;
    }

    // ---- Reduced costs and nonbasic statuses. ----
    std::vector<double> r(static_cast<std::size_t>(n));
    for (Index j = 0; j < n; ++j) {
        r[static_cast<std::size_t>(j)] =
            model.c[j] -
            dot_column(A.cp, A.ri, A.cv, j, y);
    }

    result.status.assign(static_cast<std::size_t>(n), VariableStatus::Basic);
    std::vector<double> x(static_cast<std::size_t>(n), 0.0);
    std::vector<double> rhs = model.b;
    for (Index j = 0; j < n; ++j) {
        if (result.basic_position[static_cast<std::size_t>(j)] >= 0) {
            result.status[static_cast<std::size_t>(j)] = VariableStatus::Basic;
            continue;
        }
        const double lo = model.lower[j];
        const double hi = model.upper[j];
        VariableStatus st;
        double vj;
        if (lo == hi) {
            st = VariableStatus::Fixed;
            vj = lo;
        } else if (std::isinf(lo) && std::isinf(hi)) {
            st = VariableStatus::Free;
            vj = 0.0;
        } else if (std::isinf(lo)) {
            st = VariableStatus::AtUpper;
            vj = hi;
        } else if (std::isinf(hi)) {
            st = VariableStatus::AtLower;
            vj = lo;
        } else {
            if (r[static_cast<std::size_t>(j)] >= 0.0) {
                st = VariableStatus::AtLower;
                vj = lo;
            } else {
                st = VariableStatus::AtUpper;
                vj = hi;
            }
        }
        result.status[static_cast<std::size_t>(j)] = st;
        x[static_cast<std::size_t>(j)] = vj;
        if (vj != 0.0) {
            for (Index e = A.cp[j]; e < A.cp[j + 1]; ++e) {
                rhs[static_cast<std::size_t>(A.ri[e])] -= A.cv[e] * vj;
            }
        }
    }

    // ---- Primal solution with iterative refinement. ----
    const auto tp0 = Clock::now();
    std::vector<double> xB;
    lu.solve_primal(rhs, xB);
    std::vector<double> bres(static_cast<std::size_t>(m));
    std::vector<double> dx;
    double primal_linear_residual = std::numeric_limits<double>::infinity();
    const double primal_target = std::max(0.0, options.refinement_tolerance);
    for (int it = 0; it <= options.max_refinement_iterations; ++it) {
        std::vector<double> Bx;
        matvec_basis(bp, bi, bx, xB, Bx);
        for (Index i = 0; i < m; ++i) {
            bres[static_cast<std::size_t>(i)] =
                rhs[static_cast<std::size_t>(i)] - Bx[static_cast<std::size_t>(i)];
        }
        primal_linear_residual = l2_norm(bres);
        if (primal_linear_residual <= primal_target) break;
        if (it == options.max_refinement_iterations) break;
        lu.solve_primal(bres, dx);
        for (Index p = 0; p < m; ++p) xB[static_cast<std::size_t>(p)] += dx[static_cast<std::size_t>(p)];
    }
    result.timings.primal_ms = elapsed_ms(tp0, Clock::now());
    result.timings.dual_ms = 0.0;  // retained only for compatibility

    for (Index p = 0; p < m; ++p) {
        x[static_cast<std::size_t>(basis[p])] = xB[static_cast<std::size_t>(p)];
    }

    result.primal = x;
    result.dual = y;
    result.reduced_costs = r;
    result.basic_values = xB;

    // Actual primal residual ||A x - b||_2.
    std::vector<double> Ax;
    matvec_csc(A, x, Ax);
    double primal_residual = 0.0;
    {
        long double s = 0.0L;
        for (Index i = 0; i < m; ++i) {
            const long double d = static_cast<long double>(Ax[static_cast<std::size_t>(i)]) -
                                  static_cast<long double>(model.b[i]);
            s += d * d;
        }
        primal_residual = static_cast<double>(std::sqrt(s));
    }

    double objective = 0.0;
    {
        long double s = 0.0L;
        for (Index j = 0; j < n; ++j) {
            s += static_cast<long double>(model.c[j]) *
                 static_cast<long double>(x[static_cast<std::size_t>(j)]);
        }
        objective = static_cast<double>(s);
    }
    result.objective_value = objective;

    // ---- Feasibility / complementarity certificate. ----
    double primal_violation = 0.0;
    double dual_violation = 0.0;
    double comp_violation = 0.0;
    for (Index j = 0; j < n; ++j) {
        const double xj = x[static_cast<std::size_t>(j)];
        const double lo = model.lower[j];
        const double hi = model.upper[j];
        if (std::isfinite(lo)) primal_violation = std::max(primal_violation, lo - xj);
        if (std::isfinite(hi)) primal_violation = std::max(primal_violation, xj - hi);
        const double rj = r[static_cast<std::size_t>(j)];
        const VariableStatus st = result.status[static_cast<std::size_t>(j)];
        switch (st) {
            case VariableStatus::Basic:
                dual_violation = std::max(dual_violation, std::abs(rj));
                comp_violation = std::max(comp_violation, std::abs(rj));
                break;
            case VariableStatus::AtLower:
                dual_violation = std::max(dual_violation, -rj);
                comp_violation = std::max(comp_violation, -rj);
                break;
            case VariableStatus::AtUpper:
                dual_violation = std::max(dual_violation, rj);
                comp_violation = std::max(comp_violation, rj);
                break;
            case VariableStatus::Free:
                dual_violation = std::max(dual_violation, std::abs(rj));
                comp_violation = std::max(comp_violation, std::abs(rj));
                break;
            case VariableStatus::Fixed:
                break;
        }
    }
    primal_violation = std::max(0.0, primal_violation);
    dual_violation = std::max(0.0, dual_violation);
    comp_violation = std::max(0.0, comp_violation);

    result.feasibility.primal_residual_norm = primal_residual;
    result.feasibility.dual_residual_norm = dual_residual;
    result.feasibility.primal_violation = primal_violation;
    result.feasibility.dual_violation = dual_violation;
    result.feasibility.complementarity_violation = comp_violation;
    result.feasibility.primal_feasible = primal_violation <= options.primal_tolerance;
    result.feasibility.dual_feasible = dual_violation <= options.dual_tolerance;
    result.feasibility.complementary_slackness =
        comp_violation <= options.complementarity_tolerance;

    // ---- Objective coefficient ranges. ----
    const auto to0 = Clock::now();
    result.objective_ranges.resize(static_cast<std::size_t>(n));
    for (Index j = 0; j < n; ++j) {
        auto& iv = result.objective_ranges[static_cast<std::size_t>(j)];
        const VariableStatus st = result.status[static_cast<std::size_t>(j)];
        const double cj = model.c[j];
        const double rj = r[static_cast<std::size_t>(j)];
        if (st == VariableStatus::Basic) {
            // Filled by the tableau-row pass below.
            continue;
        } else if (st == VariableStatus::Fixed) {
            iv.lower = -std::numeric_limits<double>::infinity();
            iv.upper = std::numeric_limits<double>::infinity();
        } else if (st == VariableStatus::Free) {
            iv.lower = cj;
            iv.upper = cj;
        } else if (st == VariableStatus::AtLower) {
            iv.lower = static_cast<double>(static_cast<long double>(cj) -
                                          static_cast<long double>(rj));
            iv.upper = std::numeric_limits<double>::infinity();
        } else {  // AtUpper
            iv.lower = -std::numeric_limits<double>::infinity();
            iv.upper = static_cast<double>(static_cast<long double>(cj) -
                                          static_cast<long double>(rj));
        }
    }

    // Objective ranges for basic variables.  For basic position p the
    // tableau row is z^T A with B^T z = e_p.  A sparse unit solve plus
    // row-wise traversal of A costs O(m * average row nnz).
    std::vector<double> wvec(static_cast<std::size_t>(n), 0.0);
    std::vector<Index> wtouched;
    wtouched.reserve(static_cast<std::size_t>(n));
    std::vector<long double> dlo(static_cast<std::size_t>(m));
    std::vector<long double> dhi(static_cast<std::size_t>(m));
    for (Index p = 0; p < m; ++p) {
        dlo[static_cast<std::size_t>(p)] = -std::numeric_limits<long double>::infinity();
        dhi[static_cast<std::size_t>(p)] = std::numeric_limits<long double>::infinity();
    }
    for (Index p = 0; p < m; ++p) {
        const std::vector<double>* zvals = nullptr;
        const std::vector<Index>* zsupport = nullptr;
        lu.solve_transpose_unit(p, zvals, zsupport);
        BoundsAccum acc;
        acc.lo = dlo[static_cast<std::size_t>(p)];
        acc.hi = dhi[static_cast<std::size_t>(p)];
        wtouched.clear();
        for (Index rrow : *zsupport) {
            const double zr = (*zvals)[static_cast<std::size_t>(rrow)];
            if (zr == 0.0) continue;
            for (Index e = A.rp[rrow]; e < A.rp[rrow + 1]; ++e) {
                const Index k = A.ci[e];
                if (wvec[static_cast<std::size_t>(k)] == 0.0) wtouched.push_back(k);
                wvec[static_cast<std::size_t>(k)] += zr * A.rv[e];
            }
        }
        for (Index k : wtouched) {
            const double wk = wvec[static_cast<std::size_t>(k)];
            if (wk == 0.0) continue;
            const VariableStatus st = result.status[static_cast<std::size_t>(k)];
            if (st == VariableStatus::Fixed || st == VariableStatus::Basic) continue;
            const double rk = r[static_cast<std::size_t>(k)];
            const long double ratio =
                static_cast<long double>(rk) / static_cast<long double>(wk);
            if (st == VariableStatus::AtLower) {
                if (wk > 0.0) update_delta_bound(acc, ratio, false);
                else update_delta_bound(acc, ratio, true);
            } else if (st == VariableStatus::AtUpper) {
                if (wk > 0.0) update_delta_bound(acc, ratio, true);
                else update_delta_bound(acc, ratio, false);
            } else {  // Free nonbasic: reduced cost must remain exactly zero.
                update_delta_bound(acc, 0.0L, true);
                update_delta_bound(acc, 0.0L, false);
            }
        }
        dlo[static_cast<std::size_t>(p)] = acc.lo;
        dhi[static_cast<std::size_t>(p)] = acc.hi;
        for (Index k : wtouched) wvec[static_cast<std::size_t>(k)] = 0.0;
    }
    for (Index p = 0; p < m; ++p) {
        const Index j = basis[p];
        SensitivityInterval iv;
        BoundsAccum acc{dlo[static_cast<std::size_t>(p)], dhi[static_cast<std::size_t>(p)]};
        finish_interval(acc, model.c[j], iv, 1.0);
        result.objective_ranges[static_cast<std::size_t>(j)] = iv;
    }
    result.timings.objective_sensitivity_ms = elapsed_ms(to0, Clock::now());

    // ---- Right-hand-side ranges. ----
    const auto tr0 = Clock::now();
    result.rhs_ranges.resize(static_cast<std::size_t>(m));
    std::vector<double> xbvals = xB;
    for (Index i = 0; i < m; ++i) {
        const std::vector<double>* vvals = nullptr;
        const std::vector<Index>* vsupport = nullptr;
        lu.solve_primal_unit(i, vvals, vsupport);
        BoundsAccum acc;
        for (Index p : *vsupport) {
            const double vp = (*vvals)[static_cast<std::size_t>(p)];
            if (vp == 0.0) continue;
            const Index var = basis[p];
            const double xp = xbvals[static_cast<std::size_t>(p)];
            const double lo = model.lower[var];
            const double hi = model.upper[var];
            if (std::isfinite(lo)) {
                const long double ratio =
                    (static_cast<long double>(lo) - static_cast<long double>(xp)) /
                    static_cast<long double>(vp);
                update_delta_bound(acc, ratio, vp > 0.0);
            }
            if (std::isfinite(hi)) {
                const long double ratio =
                    (static_cast<long double>(hi) - static_cast<long double>(xp)) /
                    static_cast<long double>(vp);
                update_delta_bound(acc, ratio, vp > 0.0 ? false : true);
            }
        }
        SensitivityInterval iv;
        finish_interval(acc, model.b[i], iv, 1.0);
        result.rhs_ranges[static_cast<std::size_t>(i)] = iv;
    }
    result.timings.rhs_sensitivity_ms = elapsed_ms(tr0, Clock::now());

    result.timings.total_ms = elapsed_ms(t_start, Clock::now());
    return result;
}

BasisSolution analyze_basis(const LPModel& model,
                            const std::vector<Index>& basis,
                            const SolveOptions& options) {
    return solve_basis_with_sensitivity(model, basis, options);
}

BasisSolution solve_basis(const LPModel& model,
                          const std::vector<Index>& basis,
                          const SolveOptions& options) {
    return solve_basis_with_sensitivity(model, basis, options);
}

}  // namespace lpsens

