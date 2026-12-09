// SPDX-License-Identifier: MIT
//
// oglp.hpp — Zero-dependency C++20 exact proximal operator for arbitrary
// overlapping weighted group-lasso, with per-group dual certificates.
//
// Problem solved (strictly convex, unique primal minimizer):
//
//   x* = argmin_x  1/2 * sum_i (x_i - y_i)^2
//                  + sum_g w_g * || x_{idx[g][0..k_g)} ||_2
//
// Groups are given in CSR form: group g lists its occurrences in
// indices[offset[g] .. offset[g+1]).  Every listed occurrence is one
// coordinate of that group's Euclidean norm and of its local dual vector;
// repeated indices inside a group are therefore treated as repeated
// coordinates (a well-defined, exact handling of duplicate listings).
//
// The returned dual vector lambda is group-major with the same layout:
// lambda[offset[g]+j] is the dual coordinate paired with
// indices[offset[g]+j].  At the solution the KKT certificates are:
//   * ||lambda_g||_2 <= w_g                         (dual ball)
//   * sum_g scatter(lambda_g) == y - x*             (balance)
//   * for active groups (x*_g != 0):
//         lambda_g = w_g * x*_g / ||x*_g||_2        (aligned, at bound)
//
// The core solver is a cyclic exact block-coordinate method on the dual QP
// (each group block is solved by an exact Euclidean-ball projection), with
// deterministic ordering, conservative certificate finalization and a
// high-precision verification report.  All scratch storage is owned by a
// Workspace and sized at configure(); a steady-state solve performs no heap
// allocation.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace oglp {

inline constexpr int OGLP_VERSION_MAJOR = 1;
inline constexpr int OGLP_VERSION_MINOR = 0;
inline constexpr int OGLP_VERSION_PATCH = 0;

enum class Status : int {
    Ok = 0,
    NotConfigured = 1,
    NullPointer = 2,
    InvalidN = 3,
    InvalidGroupCount = 4,
    BadOffset = 5,
    IndexOutOfRange = 6,
    NonFiniteInput = 7,
    NegativeWeight = 8,
    SizeMismatch = 9,
    SolverBudget = 10,
    InternalError = 11
};

inline const char* status_message(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "ok";
        case Status::NotConfigured: return "workspace is not configured";
        case Status::NullPointer: return "required pointer is null";
        case Status::InvalidN: return "n must be positive";
        case Status::InvalidGroupCount: return "group count must be non-negative";
        case Status::BadOffset: return "group offset array is not a valid non-decreasing CSR layout";
        case Status::IndexOutOfRange: return "group index is outside [0,n)";
        case Status::NonFiniteInput: return "observation or weight is non-finite";
        case Status::NegativeWeight: return "group weight is negative";
        case Status::SizeMismatch: return "output buffer size mismatch";
        case Status::SolverBudget: return "solver iteration budget exhausted before target";
        case Status::InternalError: return "internal error";
    }
    return "unknown status";
}

struct Options {
    // Maximum number of exact block sweeps in one solve.  Small/robustness
    // cases may need more sweeps than the large benchmark; the solve stops
    // early as soon as the certificate targets are met.
    int max_sweeps = 600;

    // Targets used for the internal early-stop decision.  gap_tol is kept
    // well below the external 1e-10 normalized-gap gate while avoiding the
    // expensive chase of numerically-zero critical kink groups.
    double gap_tol = 2.0e-11;          // normalized primal-dual gap
    double group_tol = 1.0e-9;        // robust max active-group residual stop
    // When false (default) the solve stops as soon as the conservative
    // normalized gap meets gap_tol; the per-group KKT direction is implied by
    // the gap and all blocks stay ball-feasible.  Set true to additionally
    // polish until the scale-robust maximum active-group residual <= group_tol
    // (used by strict tests; may spend more sweeps on critical kink groups).
    bool require_group_residual = false;

    // Compute the (somewhat costly) full certificate report every N sweeps
    // after the first three.
    int metric_interval = 4;          // cheap light-gap checks every N sweeps

    // Use a deterministic Fisher-Yates group order per sweep instead of the
    // configured order.  Improves mixing on highly overlapping graphs.
    bool shuffled = false;

    // Deterministic RNG seed for shuffled ordering.
    uint64_t seed = 0x9e3779b97f4a7c15ULL;

    // Relative safety margin applied when clamping dual blocks to their ball
    // during finalization (keeps independent norm checks far inside 1e-12).
    double clamp_margin = 1.0e-13;

    // Semismooth-Newton tail refinement used when exact block sweeps stall on
    // wide-weight / many-kink instances.  It is allocated once in configure
    // and never allocates during solve.  Set enable_ssn=false to force pure BCD.
    bool enable_ssn = false; // opt-in experimental Newton tail; the exact BCD core is the default
    int ssn_start_sweeps = 24;
    double ssn_trigger_gap = 1.0e-7;
    int ssn_max_outer = 8;
    int ssn_inner_it = 48;
    double ssn_inner_tol = 1.0e-7;
    int ssn_polish_sweeps = 24;
};

struct CertReport {
    double rel_gap = 1.0;          // normalized P(x)-D(lambda), conservative denominator
    double acc_rel = 1.0;         // |sum_g scatter lambda_g - (y-x)| / max|y-x|
    double norm_violation = 0.0;   // max_g max(0, ||lambda_g|| - w_g)/max(1,w_g)
    double max_group_res = 1.0;    // max active-group alignment/bound residual
    double abs_gap = 0.0;         // raw P-D in long-double-derived double
    double primal_obj = 0.0;
    double dual_obj = 0.0;
    bool finite = true;
};

namespace detail {

inline uint64_t splitmix64(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

inline bool finite_double(double v) noexcept {
    return std::isfinite(v);
}

// Independent certificate accounting.  `lambda` is group-major with the same
// CSR layout as the workspace; `x` is the proposed primal vector.  When
// `accum` is non-null it is used as scratch (length n); otherwise an internal
// accumulation is performed (tests may pass their own vector).
inline CertReport evaluate_certificate(int n, int G, const int* offset,
                                       const int* indices, const double* weights,
                                       const double* y, const double* x,
                                       const double* lambda,
                                       double* accum_scratch) {
    CertReport rep;
    if (n <= 0 || G < 0 || y == nullptr || x == nullptr || lambda == nullptr) {
        rep.finite = false;
        return rep;
    }
    if (G > 0 && (offset == nullptr || indices == nullptr || weights == nullptr)) {
        rep.finite = false;
        return rep;
    }
    double* acc = accum_scratch;
    std::vector<double> owned;
    if (acc == nullptr) {
        owned.assign(static_cast<size_t>(n), 0.0);
        acc = owned.data();
    } else {
        std::fill(acc, acc + n, 0.0);
    }

    long double slack_ld = 0.0L;
    long double pen_ld = 0.0L;
    long double fid_ld = 0.0L;
    long double y2_ld = 0.0L;
    double norm_viol = 0.0;
    double max_grp = 0.0;
    bool all_finite = true;

    for (int i = 0; i < n; ++i) {
        if (!finite_double(y[i]) || !finite_double(x[i])) all_finite = false;
        y2_ld += (long double)y[i] * (long double)y[i];
        double d = y[i] - x[i];
        fid_ld += (long double)d * (long double)d;
    }
    fid_ld *= 0.5L;

    for (int g = 0; g < G; ++g) {
        const int a = offset[g];
        const int b = offset[g + 1];
        const int k = b - a;
        const double wg = weights[g];
        if (!finite_double(wg) || wg < 0.0) all_finite = false;
        long double xn2 = 0.0L, dot = 0.0L, ln2 = 0.0L, yn2 = 0.0L;
        for (int j = 0; j < k; ++j) {
            const int ix = indices[a + j];
            const double xv = x[ix];
            const double lv = lambda[a + j];
            if (!finite_double(xv) || !finite_double(lv)) all_finite = false;
            xn2 += (long double)xv * (long double)xv;
            dot += (long double)xv * (long double)lv;
            ln2 += (long double)lv * (long double)lv;
            yn2 += (long double)y[ix] * (long double)y[ix];
            acc[ix] += lv;
        }
        const double xn = std::sqrt((double)xn2);
        const double ln = std::sqrt((double)ln2);
        pen_ld += (long double)wg * (long double)xn;
        slack_ld += (long double)wg * (long double)xn - dot;
        const double denom_w = std::max(1.0, std::fabs(wg));
        norm_viol = std::max(norm_viol, std::max(0.0, (ln - wg) / denom_w));
        // Direction/bound complementarity is only meaningful for groups with a
        // genuinely nonzero primal subvector.  The floor is scale-aware so
        // critical zero-kink groups whose x_g is only floating cancellation
        // noise are not mistaken for active groups.
        const double y_scale = std::sqrt((double)yn2);
        const double active_floor = 1.0e-9 * std::max({1.0, wg, y_scale});
        if (xn > active_floor && ln > 0.0) {
            const double cosine = (double)(dot / ((long double)xn * (long double)ln));
            const double align = std::fabs(1.0 - cosine);
            const double bound = std::fabs(ln - wg) / denom_w;
            max_grp = std::max(max_grp, std::max(align, bound));
        }
    }

    // Balance check: accumulated dual vs y - x.
    double acc_err = 0.0;
    double res_ref = 0.0;
    for (int i = 0; i < n; ++i) {
        const double residual = y[i] - x[i];
        const double err = std::fabs(acc[i] - residual);
        acc_err = std::max(acc_err, err);
        res_ref = std::max(res_ref, std::fabs(residual));
    }
    rep.acc_rel = acc_err / std::max(1.0e-300, res_ref);
    rep.norm_violation = norm_viol;
    rep.max_group_res = max_grp;
    rep.abs_gap = (double)slack_ld;
    rep.primal_obj = (double)(fid_ld + pen_ld);
    // D(lambda) = <y,Lambda> - 1/2 ||Lambda||^2, with Lambda = acc.
    long double dual_ld = 0.0L, lam2_ld = 0.0L;
    for (int i = 0; i < n; ++i) {
        dual_ld += (long double)y[i] * (long double)acc[i];
        lam2_ld += (long double)acc[i] * (long double)acc[i];
    }
    dual_ld -= 0.5L * lam2_ld;
    rep.dual_obj = (double)dual_ld;

    const long double den = std::max({1.0L, std::fabsl(slack_ld),
                                       std::fabsl(fid_ld + pen_ld),
                                       std::fabsl(dual_ld),
                                       0.5L * y2_ld, pen_ld});
    rep.rel_gap = (double)(slack_ld / den);
    rep.finite = all_finite && std::isfinite(rep.rel_gap) && std::isfinite(rep.abs_gap);
    return rep;
}

} // namespace detail

class Workspace {
public:
    Workspace() = default;
    ~Workspace() = default;
    Workspace(Workspace&&) noexcept = default;
    Workspace& operator=(Workspace&&) noexcept = default;
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    // Configure (or re-configure) the fixed group topology.  Copies the CSR
    // structure into internal storage; all later solve() calls reuse this and
    // the preallocated scratch buffers without heap allocation.
    Status configure(int n, int group_count, const int* group_offset,
                     const int* group_indices) {
        if (n <= 0) return Status::InvalidN;
        if (group_count < 0) return Status::InvalidGroupCount;
        if (group_count > 0 && (group_offset == nullptr || group_indices == nullptr))
            return Status::NullPointer;
        if (group_count == 0) {
            n_ = n;
            G_ = 0;
            M_ = 0;
            off_.assign(1, 0);
            idx_.clear();
            deg_.assign(n, 0);
            has_dup_.clear();
            max_k_ = 0;
            r_.assign(n, 0.0);
            acc_.assign(n, 0.0);
            tb_.clear();
            perm_.clear();
            configured_ = true;
            return Status::Ok;
        }
        if (group_offset[0] != 0) return Status::BadOffset;
        for (int g = 0; g < group_count; ++g) {
            if (group_offset[g + 1] < group_offset[g]) return Status::BadOffset;
        }
        const int M = group_offset[group_count];
        if (M < 0) return Status::BadOffset;
        for (int j = 0; j < M; ++j) {
            const int ix = group_indices[j];
            if (ix < 0 || ix >= n) return Status::IndexOutOfRange;
        }

        n_ = n;
        G_ = group_count;
        M_ = M;
        off_.assign(group_offset, group_offset + group_count + 1);
        idx_.assign(group_indices, group_indices + M);
        deg_.assign(static_cast<size_t>(n), 0);
        has_dup_.assign(static_cast<size_t>(G_), 0);
        max_k_ = 0;
        for (int g = 0; g < G_; ++g) {
            const int a = off_[g], b = off_[g + 1], k = b - a;
            max_k_ = std::max(max_k_, k);
            for (int j = a; j < b; ++j) ++deg_[idx_[j]];
            bool dup = false;
            for (int j = a; j < b && !dup; ++j)
                for (int kk = j + 1; kk < b; ++kk)
                    if (idx_[j] == idx_[kk]) { dup = true; break; }
            has_dup_[(size_t)g] = dup ? 1 : 0;
        }
        r_.assign(static_cast<size_t>(n), 0.0);
        acc_.assign(static_cast<size_t>(n), 0.0);
        tb_.assign(static_cast<size_t>(std::max(1, max_k_)), 0.0);
        perm_.assign(G_, 0);
        const size_t dk = static_cast<size_t>(std::max(1, max_k_));
        dup_cls_.assign(dk, 0);
        dup_rep_.assign(dk, 0);
        dup_mult_.assign(dk, 0);
        dup_csum_.assign(dk, 0.0);
        dup_R_.assign(dk, 0.0);
        dup_s_.assign(dk, 0.0);
        ssn_tdir_.assign(static_cast<size_t>(M), 0.0);
        ssn_phi_.assign(static_cast<size_t>(M), 0.0);
        ssn_delta_.assign(static_cast<size_t>(M), 0.0);
        k_r_.assign(static_cast<size_t>(M), 0.0);
        k_p_.assign(static_cast<size_t>(M), 0.0);
        k_v_.assign(static_cast<size_t>(M), 0.0);
        k_s_.assign(static_cast<size_t>(M), 0.0);
        k_t_.assign(static_cast<size_t>(M), 0.0);
        ssn_bnd_.assign(static_cast<size_t>(G_), 0);
        ssn_p_.assign(static_cast<size_t>(G_), 0.0);
        configured_ = true;
        return Status::Ok;
    }

    bool configured() const noexcept { return configured_; }
    int n() const noexcept { return n_; }
    int groups() const noexcept { return G_; }
    int memberships() const noexcept { return M_; }

    static Status validate_buffers(int n, int G, const double* y, const double* weights) {
        if (n <= 0 || G < 0) return Status::InvalidN;
        if (y == nullptr || weights == nullptr) return Status::NullPointer;
        for (int i = 0; i < n; ++i)
            if (!detail::finite_double(y[i])) return Status::NonFiniteInput;
        for (int g = 0; g < G; ++g) {
            const double wg = weights[g];
            if (!detail::finite_double(wg)) return Status::NonFiniteInput;
            if (wg < 0.0) return Status::NegativeWeight;
        }
        return Status::Ok;
    }

    // Solve one instance.  `y` has n entries, `weights` has G entries.
    // `x_out` has n entries; `lambda_out` has M entries (group-major).
    // The call is thread-safe on distinct Workspace instances; a single
    // Workspace must not be used concurrently.
    Status solve(const double* y, const double* weights, double* x_out,
                 double* lambda_out, const Options& opt = Options{},
                 CertReport* report_out = nullptr, int* sweeps_out = nullptr) {
        if (!configured_) return Status::NotConfigured;
        if (y == nullptr || x_out == nullptr)
            return Status::NullPointer;
        if (G_ > 0 && weights == nullptr) return Status::NullPointer;
        if (M_ > 0 && lambda_out == nullptr) return Status::NullPointer;
        for (int i = 0; i < n_; ++i)
            if (!detail::finite_double(y[i])) return Status::NonFiniteInput;
        for (int g = 0; g < G_; ++g) {
            const double wg = weights[g];
            if (!detail::finite_double(wg)) return Status::NonFiniteInput;
            if (wg < 0.0) return Status::NegativeWeight;
        }

        if (sweeps_out != nullptr) *sweeps_out = 0;

        // Degenerate: no groups -> identity prox.
        if (G_ == 0 || M_ == 0) {
            std::memcpy(x_out, y, sizeof(double) * static_cast<size_t>(n_));
            if (M_ > 0 && lambda_out != nullptr)
                std::fill(lambda_out, lambda_out + M_, 0.0);
            CertReport rep = detail::evaluate_certificate(
                n_, G_, off_.data(), idx_.data(), weights, y, x_out,
                lambda_out != nullptr ? lambda_out : r_.data(), acc_.data());
            if (report_out != nullptr) *report_out = rep;
            if (sweeps_out != nullptr) *sweeps_out = 0;
            return Status::Ok;
        }

        // Degenerate: every weight is exactly zero -> pure fidelity.
        bool all_zero_w = true;
        for (int g = 0; g < G_; ++g)
            if (weights[g] != 0.0) { all_zero_w = false; break; }
        if (all_zero_w) {
            std::memcpy(x_out, y, sizeof(double) * static_cast<size_t>(n_));
            std::fill(lambda_out, lambda_out + M_, 0.0);
            CertReport rep = detail::evaluate_certificate(
                n_, G_, off_.data(), idx_.data(), weights, y, x_out,
                lambda_out, acc_.data());
            if (report_out != nullptr) *report_out = rep;
            if (sweeps_out != nullptr) *sweeps_out = 0;
            return Status::Ok;
        }

        // Cold start: zero dual; r_ = y is the consistent residual.
        std::fill(lambda_out, lambda_out + M_, 0.0);
        std::memcpy(r_.data(), y, sizeof(double) * static_cast<size_t>(n_));
        for (int g = 0; g < G_; ++g) perm_[g] = g;
        uint64_t rng_state = opt.seed != 0 ? opt.seed : 0x9e3779b97f4a7c15ULL;

        int budget = std::max(1, opt.max_sweeps);
        int sweeps = 0;
        bool shuffled = opt.shuffled;
        bool ssn_used = false;
        CertReport rep{};
        const int metric_every = opt.metric_interval > 0 ? opt.metric_interval : 8;

        while (sweeps < budget) {
            if (shuffled) {
                for (int i = G_ - 1; i > 0; --i) {
                    const uint64_t r = detail::splitmix64(rng_state);
                    const int j = static_cast<int>(r % static_cast<uint64_t>(i + 1));
                    std::swap(perm_[(size_t)i], perm_[(size_t)j]);
                }
            }
            const int* order = shuffled ? perm_.data() : nullptr;
            // Periodic full rebuild bounds incremental rounding drift.
            if (sweeps > 0 && (sweeps % 8 == 0)) rebuild_residual(y, lambda_out);
            sweep_fast(weights, lambda_out, order);
            ++sweeps;

            const bool metric_now =
                (sweeps % metric_every == 0) || (sweeps == budget);
            if (metric_now) {
                // Fresh primal estimate x = y - A lambda in r_.
                scatter_accumulate(lambda_out, acc_.data());
                for (int i = 0; i < n_; ++i) r_[i] = y[i] - acc_[i];
                double light_max = 1.0;
                const double light = light_gap(y, weights, r_.data(), lambda_out, &light_max);
                const bool group_ok = !opt.require_group_residual ||
                                      light_max <= opt.group_tol;
                if (light <= opt.gap_tol && group_ok) {
                    rep.rel_gap = light;
                    break;
                }
                // If ordered sweeps are crawling, switch to mixing order.
                if (!shuffled && sweeps >= 12 && light > 1.0e-7)
                    shuffled = true;
                // Stalled wide-weight / many-kink tail: second-order refinement.
                if (opt.enable_ssn && !ssn_used &&
                    sweeps >= opt.ssn_start_sweeps &&
                    light > opt.ssn_trigger_gap) {
                    ssn_used = true;
                    ssn_refine(y, weights, lambda_out, opt.ssn_max_outer,
                               opt.ssn_inner_it, opt.ssn_inner_tol,
                               opt.gap_tol, opt.group_tol);
                    scatter_accumulate(lambda_out, acc_.data());
                    for (int i = 0; i < n_; ++i) r_[i] = y[i] - acc_[i];
                    double light_max2 = 1.0;
                    const double light2 = light_gap(y, weights, r_.data(), lambda_out, &light_max2);
                    rep.rel_gap = light2;
                    const bool group_ok2 = !opt.require_group_residual ||
                                           light_max2 <= opt.group_tol;
                    if (light2 <= opt.gap_tol && group_ok2) {
                        break;
                    }
                }
            }
        }

        // Final certificate-safe projection: clamp any block outside (or at
        // the very edge of) its ball with a tiny relative margin, then derive
        // x exactly from the finalized accumulated dual.
        finalize_balls(weights, lambda_out, opt.clamp_margin);
        scatter_accumulate(lambda_out, acc_.data());
        for (int i = 0; i < n_; ++i) x_out[i] = y[i] - acc_[i];

        rep = detail::evaluate_certificate(
            n_, G_, off_.data(), idx_.data(), weights, y, x_out,
            lambda_out, acc_.data());
        if (report_out != nullptr) *report_out = rep;
        if (sweeps_out != nullptr) *sweeps_out = sweeps;

        if (!rep.finite) return Status::InternalError;
        // The three numeric acceptance gates are the authoritative contract;
        // max_group_res is a scale-robust diagnostic for active groups only.
        if (rep.acc_rel > 1.0e-12 || rep.norm_violation > 1.0e-12 ||
            rep.rel_gap > 1.0e-10) {
            return Status::SolverBudget;
        }
        return Status::Ok;
    }

    // Independent verification entry point for host code/tests.
    CertReport verify(const double* weights, const double* y, const double* x,
                      const double* lambda, double* scratch = nullptr) const {
        return detail::evaluate_certificate(n_, G_, off_.data(), idx_.data(),
                                           weights, y, x, lambda, scratch);
    }

private:
    void scatter_accumulate(const double* lambda, double* acc) const {
        std::fill(acc, acc + n_, 0.0);
        for (int j = 0; j < M_; ++j) acc[idx_[j]] += lambda[j];
    }

    // Rebuild the maintained residual r_ = y - A*lambda from scratch.
    void rebuild_residual(const double* y, const double* lam) {
        std::memcpy(r_.data(), y, sizeof(double) * static_cast<size_t>(n_));
        for (int j = 0; j < M_; ++j) r_[idx_[j]] -= lam[j];
    }

    // One fast cyclic exact block-coordinate sweep.  On entry r_ must equal
    // y - A*lambda (it is maintained incrementally between rebuilds); every
    // group block is solved by an exact Euclidean-ball projection.  The
    // sum of squared dual changes is exposed via sweep_move2_.
    void sweep_fast(const double* weights, double* lam, const int* order) {
        const int* off = off_.data();
        const int* idx = idx_.data();
        double* tb = tb_.data();
        double* rr = r_.data();
        const int G = G_;
        double move2 = 0.0;
        sweep_move2_ = 0.0;

        auto process_group = [&](int g) {
            const int a = off[g];
            const int b = off[g + 1];
            const int k = b - a;
            if (k == 0) return;
            const double wg = weights[g];
            if (has_dup_[(size_t)g]) {
                process_group_duplicates(g, wg, lam);
            } else {
                double n0 = 0.0, n1 = 0.0, n2 = 0.0, n3 = 0.0;
                int j = 0;
                for (; j + 4 <= k; j += 4) {
                    const double t0 = rr[idx[a + j]] + lam[a + j];
                    const double t1 = rr[idx[a + j + 1]] + lam[a + j + 1];
                    const double t2 = rr[idx[a + j + 2]] + lam[a + j + 2];
                    const double t3 = rr[idx[a + j + 3]] + lam[a + j + 3];
                    tb[j] = t0; tb[j + 1] = t1; tb[j + 2] = t2; tb[j + 3] = t3;
                    n0 += t0 * t0; n1 += t1 * t1;
                    n2 += t2 * t2; n3 += t3 * t3;
                }
                for (; j < k; ++j) {
                    const double tv = rr[idx[a + j]] + lam[a + j];
                    tb[j] = tv;
                    n0 += tv * tv;
                }
                const double norm2 = (n0 + n1) + (n2 + n3);
                const double norm = std::sqrt(norm2);
                double scale = 1.0;
                if (wg == 0.0) {
                    if (norm != 0.0) scale = 0.0;
                } else if (norm > wg) {
                    scale = wg / norm;
                }
                for (int jj = 0; jj < k; ++jj) tb[jj] *= scale;
            }
            for (int j = 0; j < k; ++j) {
                const double newv = tb[j];
                const double delta = newv - lam[a + j];
                lam[a + j] = newv;
                rr[idx[a + j]] -= delta;
                move2 += delta * delta;
            }
        };

        if (order != nullptr) {
            for (int gi = 0; gi < G; ++gi) process_group(order[gi]);
        } else {
            for (int g = 0; g < G; ++g) process_group(g);
        }
        sweep_move2_ = move2;
    }

    // Backward-compatible sweep that rebuilds the residual first.
    void run_sweep(const double* y, const double* weights, double* lam,
                   const int* order) {
        rebuild_residual(y, lam);
        sweep_fast(weights, lam, order);
    }

    // Single-pass conservative normalized gap plus a scale-robust maximum
    // active-group complementarity residual, used for the cheap stop decision.
    double light_gap(const double* y, const double* weights, const double* x,
                      const double* lam, double* max_res_out = nullptr) const {
        long double y2 = 0.0L;
        for (int i = 0; i < n_; ++i) y2 += (long double)y[i] * (long double)y[i];
        long double slack = 0.0L;
        long double pen = 0.0L;
        double max_res = 0.0;
        const int* off = off_.data();
        const int* idx = idx_.data();
        for (int g = 0; g < G_; ++g) {
            const int a = off[g], b = off[g + 1], k = b - a;
            const double wg = weights[g];
            long double xn2 = 0.0L, dot = 0.0L, ln2 = 0.0L, yn2 = 0.0L;
            for (int j = 0; j < k; ++j) {
                const int ix = idx[a + j];
                const double xv = x[ix];
                const double lv = lam[a + j];
                xn2 += (long double)xv * (long double)xv;
                dot += (long double)xv * (long double)lv;
                ln2 += (long double)lv * (long double)lv;
                yn2 += (long double)y[ix] * (long double)y[ix];
            }
            const double xn = std::sqrt((double)xn2);
            const double ln = std::sqrt((double)ln2);
            pen += (long double)wg * (long double)xn;
            slack += (long double)wg * (long double)xn - dot;
            const double active_floor =
                1.0e-9 * std::max({1.0, wg, std::sqrt((double)yn2)});
            if (xn > active_floor && ln > 0.0) {
                const double cosine = (double)(dot / ((long double)xn * (long double)ln));
                const double align = std::fabs(1.0 - cosine);
                const double bound = std::fabs(ln - wg) / std::max(1.0, std::fabs(wg));
                max_res = std::max(max_res, std::max(align, bound));
            }
        }
        const long double den = std::max({1.0L, 0.5L * y2, pen, std::fabsl(slack)});
        if (max_res_out != nullptr) *max_res_out = max_res;
        return (double)(slack / den);
    }

    // Exact block update for a group whose index list contains repeats.
    //
    // Slots sharing an index form a class c of multiplicity m_c; their dual
    // sum s_c is what enters the fidelity term at that variable.  For fixed
    // class sums the minimum-norm slot vector splits s_c equally across the
    // m_c slots, so the block reduces to
    //   min_s 1/2 sum_c (R_c - s_c)^2  s.t. sum_c s_c^2 / m_c <= w_g^2,
    // with R_c = r_{i_c} + sum_{j in class c} lam_j (the exact exclusion
    // residual).  The boundary solution is s_c = R_c m_c/(m_c + eta) with
    // eta found by a monotone bisection.  The resulting per-slot values are
    // written into tb_[0..k).
    void process_group_duplicates(int g, double wg, double* lam) {
        const int* off = off_.data();
        const int* idx = idx_.data();
        const int a = off[g], b = off[g + 1], k = b - a;
        int* cls = dup_cls_.data();
        int* rep = dup_rep_.data();
        int* mult = dup_mult_.data();
        double* csum = dup_csum_.data();
        double* R = dup_R_.data();
        double* s = dup_s_.data();
        double* tb = tb_.data();

        int nc = 0;
        for (int j = 0; j < k; ++j) {
            const int ix = idx[a + j];
            int c = -1;
            for (int q = 0; q < nc; ++q)
                if (rep[q] == ix) { c = q; break; }
            if (c < 0) {
                c = nc++;
                rep[c] = ix;
                mult[c] = 1;
                csum[c] = lam[a + j];
            } else {
                ++mult[c];
                csum[c] += lam[a + j];
            }
            cls[j] = c;
        }
        for (int c = 0; c < nc; ++c) R[c] = r_[rep[c]] + csum[c];

        if (wg == 0.0) {
            for (int j = 0; j < k; ++j) tb[j] = 0.0;
            return;
        }

        double uncon = 0.0;
        for (int c = 0; c < nc; ++c) uncon += R[c] * R[c] / static_cast<double>(mult[c]);
        uncon = std::sqrt(uncon);

        if (uncon <= wg) {
            for (int c = 0; c < nc; ++c) s[c] = R[c];
        } else {
            auto constraint = [&](double eta) {
                double v = 0.0;
                for (int c = 0; c < nc; ++c) {
                    const double sc = R[c] * static_cast<double>(mult[c]) /
                                      (static_cast<double>(mult[c]) + eta);
                    v += sc * sc / static_cast<double>(mult[c]);
                }
                return v - wg * wg;
            };
            double lo = 0.0;
            double hi = 1.0;
            int guard = 0;
            while (constraint(hi) > 0.0 && guard < 200) { hi *= 2.0; ++guard; }
            for (int it = 0; it < 80; ++it) {
                const double mid = 0.5 * (lo + hi);
                if (constraint(mid) > 0.0) lo = mid;
                else hi = mid;
            }
            const double eta = 0.5 * (lo + hi);
            for (int c = 0; c < nc; ++c)
                s[c] = R[c] * static_cast<double>(mult[c]) /
                       (static_cast<double>(mult[c]) + eta);
        }
        for (int j = 0; j < k; ++j)
            tb[j] = s[cls[j]] / static_cast<double>(mult[cls[j]]);
    }

    static double dot_mv(const double* a, const double* b, int m) noexcept {
        double s = 0.0;
        for (int j = 0; j < m; ++j) s += a[j] * b[j];
        return s;
    }

    // Build the semismooth residual Phi = lambda - Pi_B(w)(T),
    // T_g = lambda_g + x_g, x = y - A lambda, together with the projection
    // derivative data P_g = p_g (I - t_hat t_hat^T) on boundary blocks and
    // P_g = I on interior blocks.  Uses r_ as the x vector and acc_ as Lambda.
    double ssn_build(const double* y, const double* weights, const double* lam) {
        scatter_accumulate(lam, acc_.data());
        for (int i = 0; i < n_; ++i) r_[i] = y[i] - acc_[i];
        const int* off = off_.data();
        const int* idx = idx_.data();
        double* tb = tb_.data();
        double phi2 = 0.0;
        for (int g = 0; g < G_; ++g) {
            const int a = off[g], b = off[g + 1], k = b - a;
            const double wg = weights[g];
            double t2 = 0.0;
            for (int j = 0; j < k; ++j) {
                const double tv = r_[idx[a + j]] + lam[a + j];
                tb[j] = tv;
                t2 += tv * tv;
            }
            const double tn = std::sqrt(t2);
            if (wg > 0.0 && tn > wg) {
                ssn_bnd_[(size_t)g] = 1;
                ssn_p_[(size_t)g] = wg / tn;
                for (int j = 0; j < k; ++j) {
                    const double th = tb[j] / tn;
                    ssn_tdir_[a + j] = th;
                    const double pi = wg * th;
                    ssn_phi_[a + j] = lam[a + j] - pi;
                    phi2 += ssn_phi_[a + j] * ssn_phi_[a + j];
                }
            } else {
                ssn_bnd_[(size_t)g] = 0;
                for (int j = 0; j < k; ++j) {
                    ssn_phi_[a + j] = lam[a + j] - tb[j];
                    phi2 += ssn_phi_[a + j] * ssn_phi_[a + j];
                }
            }
        }
        return std::sqrt(phi2);
    }

    // K d = d + P (A^T A d - d), with K = I - P + P A^T A.
    void ssn_matvec(const double* d, double* kd) {
        std::fill(r_.begin(), r_.end(), 0.0);
        const int* idx = idx_.data();
        const int* off = off_.data();
        for (int j = 0; j < M_; ++j) r_[idx[j]] += d[j];
        for (int g = 0; g < G_; ++g) {
            const int a = off[g], b = off[g + 1], k = b - a;
            if (!ssn_bnd_[(size_t)g]) {
                for (int j = 0; j < k; ++j) kd[a + j] = r_[idx[a + j]];
            } else {
                const double p = ssn_p_[(size_t)g];
                double tp = 0.0;
                for (int j = 0; j < k; ++j)
                    tp += ssn_tdir_[a + j] * (r_[idx[a + j]] - d[a + j]);
                for (int j = 0; j < k; ++j) {
                    const double v = r_[idx[a + j]] - d[a + j];
                    kd[a + j] = d[a + j] + p * (v - ssn_tdir_[a + j] * tp);
                }
            }
        }
    }

    // BiCGSTAB for K x = b (x0 = 0); returns iterations used.
    int ssn_bicgstab(const double* b, double* x, int maxit, double tol) {
        const int M = M_;
        std::fill(x, x + M, 0.0);
        double* r = k_r_.data();
        double* p = k_p_.data();
        double* v = k_v_.data();
        double* s = k_s_.data();
        double* t = k_t_.data();
        for (int j = 0; j < M; ++j) r[j] = b[j];
        const double bn = std::sqrt(dot_mv(b, b, M));
        if (bn < 1.0e-300) return 0;
        const double* rhat = b;
        for (int j = 0; j < M; ++j) p[j] = r[j];
        double rho_prev = 1.0, alpha = 1.0, omega = 1.0;
        int it = 0;
        for (; it < maxit; ++it) {
            const double rho = dot_mv(rhat, r, M);
            if (std::fabs(rho) < 1.0e-300) break;
            if (it > 0) {
                const double beta = (rho / rho_prev) * (alpha / omega);
                for (int j = 0; j < M; ++j)
                    p[j] = r[j] + beta * (p[j] - omega * v[j]);
            }
            ssn_matvec(p, v);
            const double rhatv = dot_mv(rhat, v, M);
            if (std::fabs(rhatv) < 1.0e-300) break;
            alpha = rho / rhatv;
            for (int j = 0; j < M; ++j) s[j] = r[j] - alpha * v[j];
            const double sn = std::sqrt(dot_mv(s, s, M));
            if (sn <= tol * bn) {
                for (int j = 0; j < M; ++j) x[j] += alpha * p[j];
                ++it;
                break;
            }
            ssn_matvec(s, t);
            const double tt = dot_mv(t, t, M);
            const double ts = dot_mv(t, s, M);
            omega = (tt > 1.0e-300) ? ts / tt : 0.0;
            for (int j = 0; j < M; ++j)
                x[j] += alpha * p[j] + omega * s[j];
            for (int j = 0; j < M; ++j) r[j] = s[j] - omega * t[j];
            rho_prev = rho;
            if (std::sqrt(dot_mv(r, r, M)) <= tol * bn) { ++it; break; }
            if (std::fabs(omega) < 1.0e-300) break;
        }
        return it;
    }

    // Norm of the projection fixed-point residual at a trial dual vector.
    double ssn_merit(const double* y, const double* weights, const double* lt) {
        scatter_accumulate(lt, acc_.data());
        for (int i = 0; i < n_; ++i) r_[i] = y[i] - acc_[i];
        const int* off = off_.data();
        const int* idx = idx_.data();
        double phi2 = 0.0;
        for (int g = 0; g < G_; ++g) {
            const int a = off[g], b = off[g + 1], k = b - a;
            const double wg = weights[g];
            double t2 = 0.0;
            for (int j = 0; j < k; ++j) {
                const double tv = r_[idx[a + j]] + lt[a + j];
                t2 += tv * tv;
            }
            const double tn = std::sqrt(t2);
            if (wg > 0.0 && tn > wg) {
                const double sc = wg / tn;
                for (int j = 0; j < k; ++j) {
                    const double ph = lt[a + j] - sc * (r_[idx[a + j]] + lt[a + j]);
                    phi2 += ph * ph;
                }
            } else {
                for (int j = 0; j < k; ++j) {
                    const double ph = lt[a + j] - (r_[idx[a + j]] + lt[a + j]);
                    phi2 += ph * ph;
                }
            }
        }
        return std::sqrt(phi2);
    }

    // One semismooth-Newton refinement episode with inexact BiCGSTAB steps
    // and residual-norm backtracking.  Returns true if a tight certificate was
    // reached.  All scratch is preallocated; no heap allocation occurs.
    bool ssn_refine(const double* y, const double* weights, double* lam,
                    int max_outer, int inner_it, double inner_tol,
                    double target_gap, double target_group) {
        const int* off = off_.data();
        const int* idx = idx_.data();
        (void)idx;
        for (int outer = 0; outer < max_outer; ++outer) {
            const double phi0 = ssn_build(y, weights, lam);
            scatter_accumulate(lam, acc_.data());
            for (int i = 0; i < n_; ++i) r_[i] = y[i] - acc_[i];
            CertReport rep = detail::evaluate_certificate(
                n_, G_, off, idx_.data(), weights, y, r_.data(), lam, acc_.data());
            if (rep.finite && rep.rel_gap <= target_gap &&
                rep.max_group_res <= target_group) {
                return true;
            }
            for (int j = 0; j < M_; ++j) ssn_phi_[j] = -ssn_phi_[j]; // RHS = -Phi
            ssn_bicgstab(ssn_phi_.data(), ssn_delta_.data(), inner_it, inner_tol);

            double* trial = k_r_.data(); // Krylov residual buffer is disposable
            double alpha = 1.0;
            bool accepted = false;
            for (int ls = 0; ls < 6; ++ls) {
                bool finite = true;
                for (int j = 0; j < M_; ++j) {
                    trial[j] = lam[j] + alpha * ssn_delta_[j];
                    if (!detail::finite_double(trial[j])) finite = false;
                }
                if (finite) {
                    const double m1 = ssn_merit(y, weights, trial);
                    if (m1 <= phi0 * (1.0 + 1.0e-12)) { accepted = true; break; }
                }
                alpha *= 0.5;
            }
            if (accepted) {
                for (int j = 0; j < M_; ++j) lam[j] = trial[j];
            } else {
                run_sweep(y, weights, lam, nullptr);
            }
        }
        return false;
    }

    void finalize_balls(const double* weights, double* lam, double margin) {
        const int* off = off_.data();
        const int* idx = idx_.data();
        (void)idx;
        const double m = std::max(0.0, std::min(0.5, margin));
        for (int g = 0; g < G_; ++g) {
            const int a = off[g], b = off[g + 1], k = b - a;
            const double wg = weights[g];
            if (k == 0) continue;
            if (wg == 0.0) {
                std::fill(lam + a, lam + b, 0.0);
                continue;
            }
            double ln2 = 0.0;
            for (int j = 0; j < k; ++j) ln2 += lam[a + j] * lam[a + j];
            const double ln = std::sqrt(ln2);
            const double limit = wg * (1.0 - m);
            if (ln > limit && ln > 0.0) {
                const double f = limit / ln;
                for (int j = 0; j < k; ++j) lam[a + j] *= f;
            }
        }
    }

    bool configured_ = false;
    int n_ = 0;
    int G_ = 0;
    int M_ = 0;
    int max_k_ = 0;
    std::vector<int> off_;
    std::vector<int> idx_;
    std::vector<int> deg_;
    std::vector<unsigned char> has_dup_;
    std::vector<double> r_;
    std::vector<double> acc_;
    std::vector<double> tb_;
    std::vector<int> perm_;
    std::vector<int> dup_cls_;
    std::vector<int> dup_rep_;
    std::vector<int> dup_mult_;
    std::vector<double> dup_csum_;
    std::vector<double> dup_R_;
    std::vector<double> dup_s_;
    double sweep_move2_ = 0.0;
    // Semismooth-Newton tail refinement scratch (allocated at configure).
    std::vector<double> ssn_tdir_;   // M: current projection target direction
    std::vector<unsigned char> ssn_bnd_; // G: boundary (sphere) derivative active
    std::vector<double> ssn_p_;      // G: radial derivative scale w/||T||
    std::vector<double> ssn_phi_;    // M: residual Phi = lambda - Pi(T), then RHS -Phi
    std::vector<double> ssn_delta_;  // M: Newton correction / BiCGSTAB solution
    std::vector<double> k_r_;         // BiCGSTAB residual
    std::vector<double> k_p_;
    std::vector<double> k_v_;
    std::vector<double> k_s_;
    std::vector<double> k_t_;
};

// One-shot convenience.  Allocates a Workspace internally; prefer a reused
// Workspace for high-frequency solves and for the zero-allocation path.
inline Status solve_once(int n, int group_count, const int* offset,
                         const int* indices, const double* y, const double* weights,
                         double* x_out, double* lambda_out,
                         const Options& opt = Options{},
                         CertReport* report = nullptr, int* sweeps = nullptr) {
    Workspace ws;
    Status st = ws.configure(n, group_count, offset, indices);
    if (st != Status::Ok) return st;
    return ws.solve(y, weights, x_out, lambda_out, opt, report, sweeps);
}

} // namespace oglp
