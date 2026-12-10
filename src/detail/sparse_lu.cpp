#include "detail/sparse_lu.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace lpsens {
namespace detail {

bool SparseLU::factorize(Index n,
                         const std::vector<Index>& bp,
                         const std::vector<Index>& bi,
                         const std::vector<double>& bx,
                         double pivot_tolerance,
                         std::string* error) {
    if (n <= 0) {
        if (error) *error = "empty basis";
        return false;
    }
    if (static_cast<Index>(bp.size()) != n + 1 ||
        static_cast<Index>(bi.size()) != static_cast<Index>(bx.size())) {
        if (error) *error = "invalid CSC basis";
        return false;
    }

    n_ = n;
    nonfinite_ = false;
    bp_ = bp;
    bi_ = bi;
    bx_ = bx;

    prow_.resize(n);
    pos_.resize(n);
    pinv_.assign(n, -1);
    for (Index i = 0; i < n; ++i) {
        prow_[i] = i;
        pos_[i] = i;
    }

    lp_.assign(n + 1, 0);
    li_.clear();
    lx_.clear();
    lcol_.clear();
    lnextrow_.clear();
    lrowhead_.assign(n, -1);
    li_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    lx_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    lcol_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    lnextrow_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));

    up_.assign(n + 1, 0);
    urowptr_.assign(n + 1, 0);
    urow_.clear();
    ucol_.clear();
    uval_.clear();
    urow_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    ucol_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    uval_.reserve(std::max<std::size_t>(static_cast<std::size_t>(n) * 2, 1024));
    udiag_.assign(n, 0.0);

    std::vector<double> x(n, 0.0);
    std::vector<int> reach_mark(n, 0);
    std::vector<int> init_mark(n, 0);
    std::vector<int> visited(n, 0);
    std::vector<int> touched;
    touched.reserve(n);
    std::vector<int> reach_pivoted;
    std::vector<int> reach_unpivoted;
    reach_pivoted.reserve(n);
    reach_unpivoted.reserve(n);
    std::vector<StackFrame> stack;
    stack.reserve(n);

    unsigned int stamp = 0;
    const int stamp_limit = std::numeric_limits<int>::max() - 1;

    for (Index k = 0; k < n; ++k) {
        if (stamp >= static_cast<unsigned int>(stamp_limit)) {
            std::fill(reach_mark.begin(), reach_mark.end(), 0);
            std::fill(init_mark.begin(), init_mark.end(), 0);
            std::fill(visited.begin(), visited.end(), 0);
            stamp = 0;
        }
        ++stamp;
        const int is = static_cast<int>(stamp);

        reach_pivoted.clear();
        reach_unpivoted.clear();

        // DFS reach in the graph of L.  It discovers both the pivoted
        // columns whose numeric values influence this column and the
        // unpivoted rows that can receive fill.
        auto push_unpivoted = [&](Index r) {
            if (reach_mark[r] != is) {
                reach_mark[r] = is;
                reach_unpivoted.push_back(static_cast<int>(r));
            }
        };
        auto dfs = [&](Index start) {
            if (start < 0 || start >= k || visited[start] == is) return;
            visited[start] = is;
            stack.clear();
            stack.push_back({start, lp_[start]});
            while (!stack.empty()) {
                StackFrame& f = stack.back();
                if (f.edge < lp_[f.col + 1]) {
                    const Index i = li_[f.edge++];
                    const Index p = pinv_[i];
                    if (p >= 0) {
                        if (visited[p] != is) {
                            visited[p] = is;
                            stack.push_back({p, lp_[p]});
                        }
                    } else {
                        push_unpivoted(i);
                    }
                } else {
                    // Postorder.  Edges always go from a smaller pivot
                    // position to a larger one, so reversing the postorder
                    // gives a valid topological (ascending) order.
                    reach_pivoted.push_back(static_cast<int>(f.col));
                    stack.pop_back();
                }
            }
        };

        for (Index e = bp_[k]; e < bp_[k + 1]; ++e) {
            const Index r = bi_[e];
            const Index p = pinv_[r];
            if (p >= 0) {
                dfs(p);
            } else {
                push_unpivoted(r);
            }
        }

        auto ensure_x = [&](Index r) {
            if (init_mark[r] != is) {
                init_mark[r] = is;
                x[r] = 0.0;
                touched.push_back(static_cast<int>(r));
            }
        };

        double column_scale = 0.0;
        for (Index e = bp_[k]; e < bp_[k + 1]; ++e) {
            const Index r = bi_[e];
            ensure_x(r);
            x[r] += bx_[e];
            const double a = std::abs(bx_[e]);
            if (a > column_scale) column_scale = a;
        }
        for (int j : reach_pivoted) ensure_x(prow_[j]);
        for (int r : reach_unpivoted) ensure_x(static_cast<Index>(r));

        std::reverse(reach_pivoted.begin(), reach_pivoted.end());

        double max_abs = 0.0;
        for (int j : reach_pivoted) {
            const Index r = prow_[j];
            const double xj = x[r];
            const double axj = std::abs(xj);
            if (axj > max_abs) max_abs = axj;
            if (xj != 0.0) {
                for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
                    const Index r2 = li_[e];
                    ensure_x(r2);
                    x[r2] -= lx_[e] * xj;
                }
            }
        }

        // Choose the largest entry among the not-yet-pivoted rows.
        Index pivot_row = -1;
        double pivot_abs = 0.0;
        for (int ri : reach_unpivoted) {
            const Index r = static_cast<Index>(ri);
            const double a = std::abs(x[r]);
            if (a > pivot_abs) {
                pivot_abs = a;
                pivot_row = r;
            }
        }
        const double scale = std::max(column_scale, max_abs);
        const double threshold = pivot_tolerance * scale;
        if (pivot_row < 0 || pivot_abs <= threshold || !std::isfinite(pivot_abs)) {
            if (error) *error = "singular basis: zero pivot at column " +
                                std::to_string(static_cast<long long>(k));
            return false;
        }

        const Index pivot_pos = pos_[pivot_row];
        if (pivot_pos != k) {
            const Index displaced = prow_[k];
            prow_[k] = pivot_row;
            prow_[pivot_pos] = displaced;
            pos_[pivot_row] = k;
            pos_[displaced] = pivot_pos;
        }

        const double pivot = x[pivot_row];
        if (!std::isfinite(pivot) || pivot == 0.0) {
            if (error) *error = "singular basis: non-finite pivot at column " +
                                std::to_string(static_cast<long long>(k));
            return false;
        }
        udiag_[k] = pivot;

        up_[k] = static_cast<Index>(urow_.size());
        // Entries above the diagonal of U.
        for (int j : reach_pivoted) {
            const double v = x[prow_[j]];
            if (v != 0.0) {
                urow_.push_back(static_cast<Index>(j));
                ucol_.push_back(k);
                uval_.push_back(v);
                if (!std::isfinite(v)) nonfinite_ = true;
            }
        }
        // Diagonal entry of U.
        {
            urow_.push_back(k);
            ucol_.push_back(k);
            uval_.push_back(pivot);
        }
        up_[k + 1] = static_cast<Index>(urow_.size());

        // Multipliers below the diagonal of L.
        lp_[k] = static_cast<Index>(li_.size());
        for (int ri : reach_unpivoted) {
            const Index r = static_cast<Index>(ri);
            if (r == pivot_row) continue;
            const double v = x[r] / pivot;
            if (v != 0.0) {
                const Index e = static_cast<Index>(li_.size());
                li_.push_back(r);
                lx_.push_back(v);
                lcol_.push_back(k);
                lnextrow_.push_back(lrowhead_[r]);
                lrowhead_[r] = e;
                if (!std::isfinite(v)) nonfinite_ = true;
            }
        }
        lp_[k + 1] = static_cast<Index>(li_.size());

        pinv_[pivot_row] = k;
        for (int r : touched) x[r] = 0.0;
        touched.clear();
    }

    if (nonfinite_) {
        if (error) *error = "non-finite value produced during factorization";
        return false;
    }
    return true;
}

void SparseLU::solve_primal(const std::vector<double>& rhs,
                            std::vector<double>& x) const {
    if (n_ <= 0) {
        x.clear();
        return;
    }
    work_.resize(n_);
    for (Index p = 0; p < n_; ++p) {
        work_[p] = rhs[prow_[p]];
    }

    // L y = P b, forward substitution.
    for (Index j = 0; j < n_; ++j) {
        const double yj = work_[j];
        if (yj == 0.0) continue;
        for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
            work_[pos_[li_[e]]] -= lx_[e] * yj;
        }
    }

    // U x = y, column-oriented backward substitution.
    sol_.resize(n_);
    for (Index k = n_ - 1; k >= 0; --k) {
        const double xk = work_[k] / udiag_[k];
        sol_[k] = xk;
        if (xk != 0.0) {
            for (Index e = uhead_[k]; e >= 0; e = unext_[e]) {
                const Index r = urow_[e];
                if (r != k) work_[r] -= uval_[e] * xk;
            }
        }
    }

    // U is upper triangular in elimination order, but its columns remain in
    // original basis-variable order.  No row permutation is applied to the
    // solution vector.
    x = sol_;
}

void SparseLU::solve_transpose(const std::vector<double>& rhs,
                               std::vector<double>& y) const {
    if (n_ <= 0) {
        y.clear();
        return;
    }
    work_.resize(n_);
    for (Index i = 0; i < n_; ++i) work_[i] = rhs[i];

    // U^T w = rhs, forward substitution.
    for (Index i = 0; i < n_; ++i) {
        double wi = work_[i];
        for (Index e = uhead_[i]; e >= 0; e = unext_[e]) {
            const Index r = urow_[e];
            if (r != i) wi -= uval_[e] * work_[r];
        }
        work_[i] = wi / udiag_[i];
    }

    // L^T z = w, backward substitution.
    sol_.resize(n_);
    for (Index j = 0; j < n_; ++j) sol_[j] = work_[j];
    for (Index j = n_ - 1; j >= 0; --j) {
        double zj = sol_[j];
        for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
            const Index r = li_[e];
            zj -= lx_[e] * sol_[pos_[r]];
        }
        sol_[j] = zj;
    }

    y.resize(n_);
    for (Index p = 0; p < n_; ++p) {
        y[prow_[p]] = sol_[p];
    }
}

void SparseLU::solve_primal_unit(Index original_row,
                                 const std::vector<double>*& values,
                                 const std::vector<Index>*& support) const {
    constexpr int stamp_limit = std::numeric_limits<int>::max() - 1;
    if (sstamp_ >= static_cast<unsigned int>(stamp_limit)) {
        std::fill(smark_.begin(), smark_.end(), 0);
        std::fill(svis_.begin(), svis_.end(), 0);
        sstamp_ = 0;
    }
    if (static_cast<Index>(smark_.size()) != n_) {
        smark_.assign(n_, 0);
        svis_.assign(n_, 0);
        sstamp_ = 0;
    }
    su_.resize(n_);
    sv_.resize(n_);
    support_values_.clear();
    for (Index i : clear_u_) su_[i] = 0.0;
    for (Index i : clear_v_) sv_[i] = 0.0;
    clear_u_.clear();
    clear_v_.clear();

    auto next_stamp = [&]() {
        ++sstamp_;
        return static_cast<int>(sstamp_);
    };

    std::vector<Index> reach_f;
    std::vector<Index> reach_u;
    std::vector<SparseLU::StackFrame> stack;
    reach_f.reserve(n_);
    reach_u.reserve(n_);
    stack.reserve(n_);

    // --- Forward solve L y = P e_row ---
    const Index start = pos_[original_row];
    const int mark_f = next_stamp();
    {
        stack.clear();
        svis_[start] = mark_f;
        stack.push_back({start, lp_[start]});
        while (!stack.empty()) {
            auto& f = stack.back();
            if (f.edge < lp_[f.col + 1]) {
                const Index r = li_[f.edge++];
                const Index t = pos_[r];
                if (svis_[t] != mark_f) {
                    svis_[t] = mark_f;
                    stack.push_back({t, lp_[t]});
                }
            } else {
                reach_f.push_back(f.col);
                stack.pop_back();
            }
        }
    }
    std::reverse(reach_f.begin(), reach_f.end());
    for (Index j : reach_f) su_[j] = 0.0;
    su_[start] = 1.0;
    for (Index j : reach_f) {
        const double yj = su_[j];
        if (yj == 0.0) continue;
        for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
            su_[pos_[li_[e]]] -= lx_[e] * yj;
        }
    }

    // --- Backward solve U x = y.  Only columns with nonzero x matter. ---
    const int mark_u = next_stamp();
    {
        std::vector<Index> starts;
        starts.reserve(reach_f.size());
        for (Index j : reach_f) {
            if (su_[j] != 0.0) starts.push_back(j);
        }
        stack.clear();
        for (Index s : starts) {
            if (svis_[s] == mark_u) continue;
            svis_[s] = mark_u;
            stack.push_back({s, uhead_[s]});
            while (!stack.empty()) {
                auto& f = stack.back();
                if (f.edge >= 0) {
                    const Index r = urow_[f.edge];
                    f.edge = unext_[f.edge];
                    if (r != f.col && svis_[r] != mark_u) {
                        svis_[r] = mark_u;
                        stack.push_back({r, uhead_[r]});
                    }
                } else {
                    reach_u.push_back(f.col);
                    stack.pop_back();
                }
            }
        }
    }
    std::reverse(reach_u.begin(), reach_u.end());
    for (Index k : reach_u) {
        const double xk = su_[k] / udiag_[k];
        sv_[k] = xk;
        if (xk != 0.0) {
            for (Index e = uhead_[k]; e >= 0; e = unext_[e]) {
                const Index r = urow_[e];
                if (r != k) su_[r] -= uval_[e] * xk;
            }
        }
    }
    for (Index k : reach_u) {
        if (sv_[k] != 0.0) support_values_.push_back(k);
    }
    values = &sv_;
    support = &support_values_;

    clear_u_.assign(reach_f.begin(), reach_f.end());
    for (Index k : reach_u) clear_u_.push_back(k);
    clear_v_.assign(reach_u.begin(), reach_u.end());
}

void SparseLU::solve_transpose_unit(Index basis_position,
                                    const std::vector<double>*& values,
                                    const std::vector<Index>*& support) const {
    constexpr int stamp_limit = std::numeric_limits<int>::max() - 1;
    if (sstamp_ >= static_cast<unsigned int>(stamp_limit)) {
        std::fill(smark_.begin(), smark_.end(), 0);
        std::fill(svis_.begin(), svis_.end(), 0);
        sstamp_ = 0;
    }
    if (static_cast<Index>(smark_.size()) != n_) {
        smark_.assign(n_, 0);
        svis_.assign(n_, 0);
        sstamp_ = 0;
    }
    su_.resize(n_);
    sv_.resize(n_);
    support_values_.clear();
    for (Index i : clear_u_) su_[i] = 0.0;
    for (Index i : clear_v_) sv_[i] = 0.0;
    clear_u_.clear();
    clear_v_.clear();

    auto next_stamp = [&]() {
        ++sstamp_;
        return static_cast<int>(sstamp_);
    };

    std::vector<Index> reach_ut;
    std::vector<Index> reach_lt;
    std::vector<SparseLU::StackFrame> stack;
    reach_ut.reserve(n_);
    reach_lt.reserve(n_);
    stack.reserve(n_);

    // --- Structural reach of U^T w = e_p.  w_i depends on w_j (j < i)
    // through U[j,i]; equivalently, a nonzero w_j propagates to the
    // columns listed in U row j. ---
    const int mark_ut = next_stamp();
    {
        stack.clear();
        svis_[basis_position] = mark_ut;
        stack.push_back({basis_position, uheadrow_[basis_position]});
        while (!stack.empty()) {
            auto& f = stack.back();
            if (f.edge >= 0) {
                const Index k = ucol_[f.edge];
                f.edge = unextrow_[f.edge];
                if (k != f.col && svis_[k] != mark_ut) {
                    svis_[k] = mark_ut;
                    stack.push_back({k, uheadrow_[k]});
                }
            } else {
                reach_ut.push_back(f.col);
                stack.pop_back();
            }
        }
    }
    std::reverse(reach_ut.begin(), reach_ut.end());

    // --- Reverse reach through L.  For pivot position q the original row
    // is prow[q]; every L entry of that row gives an edge q -> column. ---
    const int mark_lt = next_stamp();
    {
        stack.clear();
        for (Index s : reach_ut) {
            if (svis_[s] == mark_lt) continue;
            svis_[s] = mark_lt;
            stack.push_back({s, lrowhead_[prow_[s]]});
            while (!stack.empty()) {
                auto& f = stack.back();
                if (f.edge >= 0) {
                    const Index j = lcol_[f.edge];
                    f.edge = lnextrow_[f.edge];
                    if (svis_[j] != mark_lt) {
                        svis_[j] = mark_lt;
                        stack.push_back({j, lrowhead_[prow_[j]]});
                    }
                } else {
                    reach_lt.push_back(f.col);
                    stack.pop_back();
                }
            }
        }
    }
    std::reverse(reach_lt.begin(), reach_lt.end());

    // Zero the work vectors for the union of both reaches.
    for (Index j : reach_ut) su_[j] = 0.0;
    for (Index j : reach_lt) {
        su_[j] = 0.0;
        sv_[j] = 0.0;
    }

    // U^T forward solve.  reach_ut is ascending after the reversal above.
    su_[basis_position] = 1.0;
    for (Index i : reach_ut) {
        double wi = su_[i];
        for (Index e = uhead_[i]; e >= 0; e = unext_[e]) {
            const Index r = urow_[e];
            if (r != i) wi -= uval_[e] * su_[r];
        }
        su_[i] = wi / udiag_[i];
    }

    // L^T backward solve.  reach_lt is now descending pivot index.
    for (Index j : reach_lt) {
        double zj = su_[j];
        for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
            zj -= lx_[e] * sv_[pos_[li_[e]]];
        }
        sv_[j] = zj;
    }

    // Map the pivot-coordinate solution to original rows.
    for (Index q : reach_lt) {
        su_[prow_[q]] = sv_[q];
    }
    for (Index q : reach_lt) {
        const Index r = prow_[q];
        if (su_[r] != 0.0) support_values_.push_back(r);
    }
    values = &su_;
    support = &support_values_;

    clear_u_.assign(reach_ut.begin(), reach_ut.end());
    for (Index q : reach_lt) clear_u_.push_back(prow_[q]);
    clear_v_.assign(reach_lt.begin(), reach_lt.end());
}

void SparseLU::solve_primal_sparse(const std::vector<Index>& rhs_rows,
                                   const std::vector<double>& rhs_values,
                                   const std::vector<double>*& values,
                                   const std::vector<Index>*& support) const {
    constexpr int stamp_limit = std::numeric_limits<int>::max() - 1;
    if (sstamp_ >= static_cast<unsigned int>(stamp_limit)) {
        std::fill(smark_.begin(), smark_.end(), 0);
        std::fill(svis_.begin(), svis_.end(), 0);
        sstamp_ = 0;
    }
    if (static_cast<Index>(smark_.size()) != n_) {
        smark_.assign(n_, 0);
        svis_.assign(n_, 0);
        sstamp_ = 0;
    }
    su_.resize(n_);
    sv_.resize(n_);
    support_values_.clear();
    for (Index i : clear_u_) su_[i] = 0.0;
    for (Index i : clear_v_) sv_[i] = 0.0;
    clear_u_.clear();
    clear_v_.clear();

    auto next_stamp = [&]() {
        ++sstamp_;
        return static_cast<int>(sstamp_);
    };

    std::vector<Index> reach_f;
    std::vector<Index> reach_u;
    std::vector<Index> starts;
    std::vector<SparseLU::StackFrame> stack;
    reach_f.reserve(n_);
    reach_u.reserve(n_);
    starts.reserve(rhs_rows.size());
    stack.reserve(n_);

    for (std::size_t e = 0; e < rhs_rows.size(); ++e) {
        if (rhs_values[e] == 0.0) continue;
        starts.push_back(pos_[rhs_rows[e]]);
    }
    if (starts.empty()) {
        values = &sv_;
        support = &support_values_;
        return;
    }

    const int mark_f = next_stamp();
    for (Index s : starts) {
        if (svis_[s] == mark_f) continue;
        svis_[s] = mark_f;
        stack.clear();
        stack.push_back({s, lp_[s]});
        while (!stack.empty()) {
            auto& f = stack.back();
            if (f.edge < lp_[f.col + 1]) {
                const Index r = li_[f.edge++];
                const Index t = pos_[r];
                if (svis_[t] != mark_f) {
                    svis_[t] = mark_f;
                    stack.push_back({t, lp_[t]});
                }
            } else {
                reach_f.push_back(f.col);
                stack.pop_back();
            }
        }
    }
    std::reverse(reach_f.begin(), reach_f.end());
    for (Index j : reach_f) su_[j] = 0.0;
    for (std::size_t e = 0; e < rhs_rows.size(); ++e) {
        if (rhs_values[e] == 0.0) continue;
        su_[pos_[rhs_rows[e]]] += rhs_values[e];
    }
    for (Index j : reach_f) {
        const double yj = su_[j];
        if (yj == 0.0) continue;
        for (Index e = lp_[j]; e < lp_[j + 1]; ++e) {
            su_[pos_[li_[e]]] -= lx_[e] * yj;
        }
    }

    const int mark_u = next_stamp();
    {
        std::vector<Index> ustarts;
        ustarts.reserve(reach_f.size());
        for (Index j : reach_f) {
            if (su_[j] != 0.0) ustarts.push_back(j);
        }
        stack.clear();
        for (Index s : ustarts) {
            if (svis_[s] == mark_u) continue;
            svis_[s] = mark_u;
            stack.push_back({s, uhead_[s]});
            while (!stack.empty()) {
                auto& f = stack.back();
                if (f.edge >= 0) {
                    const Index r = urow_[f.edge];
                    f.edge = unext_[f.edge];
                    if (r != f.col && svis_[r] != mark_u) {
                        svis_[r] = mark_u;
                        stack.push_back({r, uhead_[r]});
                    }
                } else {
                    reach_u.push_back(f.col);
                    stack.pop_back();
                }
            }
        }
    }
    std::reverse(reach_u.begin(), reach_u.end());
    for (Index k : reach_u) {
        const double xk = su_[k] / udiag_[k];
        sv_[k] = xk;
        if (xk != 0.0) {
            for (Index e = uhead_[k]; e >= 0; e = unext_[e]) {
                const Index r = urow_[e];
                if (r != k) su_[r] -= uval_[e] * xk;
            }
        }
    }
    for (Index k : reach_u) {
        if (sv_[k] != 0.0) support_values_.push_back(k);
    }
    values = &sv_;
    support = &support_values_;

    clear_u_.assign(reach_f.begin(), reach_f.end());
    for (Index k : reach_u) clear_u_.push_back(k);
    clear_v_.assign(reach_u.begin(), reach_u.end());
}

}  // namespace detail
}  // namespace lpsens

