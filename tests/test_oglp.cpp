// Comprehensive contract + correctness tests for the oglp component.
#include "oglp/oglp.hpp"
#include "oglp/oglp_c.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace oglp;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        double va_ = static_cast<double>(a);                                   \
        double vb_ = static_cast<double>(b);                                   \
        double sc_ = std::max(1.0, std::max(std::fabs(va_), std::fabs(vb_))); \
        ++g_checks;                                                            \
        if (!std::isfinite(va_) || !std::isfinite(vb_) ||                       \
            std::fabs(va_ - vb_) > (tol) * sc_) {                              \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d: %s ~ %s (diff %.3e, tol %.1e)\n",         \
                        __FILE__, __LINE__, #a, #b,                            \
                        std::fabs(va_ - vb_), (tol) * sc_);                    \
        }                                                                      \
    } while (0)

static uint64_t rng = 0x123456789abcdef0ULL;
static double u01() {
    uint64_t z = (rng += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return static_cast<double>((z ^ (z >> 31)) >> 11) * (1.0 / 9007199254740992.0);
}

struct Problem {
    int n = 0, G = 0, M = 0;
    std::vector<int> off, idx;
    std::vector<double> w, y;
};

static Problem make_random(int n, int G, uint64_t seed, int kmin, int kmax,
                          double wlo, double whi, double yscale,
                          bool distinct_per_group = true) {
    rng = seed;
    Problem p;
    p.n = n; p.G = G;
    p.off.assign(G + 1, 0);
    p.w.resize(G);
    p.y.resize(n);
    for (int g = 0; g < G; ++g) {
        int k = kmin + static_cast<int>(u01() * static_cast<double>(kmax - kmin + 1));
        std::vector<int> ids;
        ids.reserve(k);
        for (int j = 0; j < k; ++j) ids.push_back(static_cast<int>(u01() * n));
        if (distinct_per_group) {
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        }
        for (int v : ids) p.idx.push_back(v);
        p.off[g + 1] = static_cast<int>(p.idx.size());
        double e = std::log10(wlo) + u01() * (std::log10(whi) - std::log10(wlo));
        p.w[g] = std::pow(10.0, e);
    }
    p.M = static_cast<int>(p.idx.size());
    for (int i = 0; i < n; ++i)
        p.y[i] = (u01() * 2.0 - 1.0) * yscale * std::pow(10.0, -1.0 + 2.0 * u01());
    return p;
}

// Test-side independent certificate accounting with the exact acceptance constants.
struct IndependentReport {
    double acc_rel = 1, norm_viol = 0, gap_norm = 1, max_align = 0;
    double P = 0, D = 0, slack = 0;
};

static IndependentReport independent_check(const Problem& p,
                                            const std::vector<double>& x,
                                            const std::vector<double>& lam) {
    IndependentReport r;
    std::vector<double> acc(p.n, 0.0);
    long double slack = 0, P = 0, D = 0, y2 = 0;
    for (int i = 0; i < p.n; ++i) {
        double d = p.y[i] - x[i];
        P += 0.5L * (long double)d * d;
        y2 += (long double)p.y[i] * p.y[i];
    }
    for (int g = 0; g < p.G; ++g) {
        int a = p.off[g], b = p.off[g + 1];
        long double xn2 = 0, dot = 0, ln2 = 0, yn2 = 0;
        for (int j = a; j < b; ++j) {
            int ix = p.idx[j];
            double xv = x[ix], lv = lam[j];
            xn2 += (long double)xv * xv;
            dot += (long double)xv * lv;
            ln2 += (long double)lv * lv;
            yn2 += (long double)p.y[ix] * p.y[ix];
            acc[ix] += lv;
        }
        double xn = std::sqrt((double)xn2), ln = std::sqrt((double)ln2);
        P += (long double)p.w[g] * xn;
        slack += (long double)p.w[g] * xn - dot;
        r.norm_viol = std::max(r.norm_viol, std::max(0.0, (ln - p.w[g]) / std::max(1.0, std::fabs(p.w[g]))));
        double active_floor = 1e-9 * std::max({1.0, p.w[g], std::sqrt((double)yn2)});
        if (xn > active_floor && ln > 0)
            r.max_align = std::max(r.max_align, std::fabs(1.0 - (double)(dot / ((long double)xn * ln))));
    }
    long double lam2 = 0, yl = 0;
    for (int i = 0; i < p.n; ++i) {
        yl += (long double)p.y[i] * acc[i];
        lam2 += (long double)acc[i] * acc[i];
    }
    D = yl - 0.5L * lam2;
    r.slack = (double)slack;
    r.P = (double)P; r.D = (double)D;
    double acc_err = 0, res_ref = 0;
    for (int i = 0; i < p.n; ++i) {
        double res = p.y[i] - x[i];
        acc_err = std::max(acc_err, std::fabs(acc[i] - res));
        res_ref = std::max(res_ref, std::fabs(res));
    }
    r.acc_rel = acc_err / std::max(1e-300, res_ref);
    double den = std::max({1.0, std::fabs((double)P), std::fabs((double)D),
                           0.5 * (double)y2, (double)P});
    r.gap_norm = (double)(slack / (long double)den);
    return r;
}

static Options tight_options() {
    Options o;
    o.max_sweeps = 8000;
    o.gap_tol = 1e-12;
    o.group_tol = 1e-11;
    o.metric_interval = 4;
    o.shuffled = false; // ordered exact-block sweep is the reliable default
    o.seed = 0xabcdef1234567890ULL;
    o.clamp_margin = 1e-13;
    o.enable_ssn = false; // contract tests exercise the deterministic BCD core
    o.require_group_residual = true;
    return o;
}

static void assert_acceptance(const Problem& p, const std::vector<double>& x,
                             const std::vector<double>& lam, const char* tag) {
    IndependentReport r = independent_check(p, x, lam);
    std::printf("  [%s] acc=%.2e normV=%.2e gap=%.2e align=%.2e P=%.3e D=%.3e\n",
                tag, r.acc_rel, r.norm_viol, r.gap_norm, r.max_align, r.P, r.D);
    CHECK(r.acc_rel <= 1e-12);
    CHECK(r.norm_viol <= 1e-12);
    CHECK(r.gap_norm <= 1e-10);
    CHECK(r.max_align <= 1e-8);
    for (double v : x) CHECK(std::isfinite(v));
    for (double v : lam) CHECK(std::isfinite(v));
}

// Independent ADMM reference (different algorithm) for cross-validation.
static std::vector<double> admm_reference(const Problem& p, int iters = 4000) {
    int n = p.n, M = p.M, G = p.G;
    std::vector<int> deg(n, 0);
    for (int j = 0; j < M; ++j) ++deg[p.idx[j]];
    std::vector<double> z(M, 0), q(M, 0), x(n), acc(n), dacc(n), tb(256);
    double rho = 1.0;
    for (int it = 0; it < iters; ++it) {
        std::fill(acc.begin(), acc.end(), 0.0);
        for (int j = 0; j < M; ++j) acc[p.idx[j]] += q[j] + rho * z[j];
        for (int i = 0; i < n; ++i) x[i] = (p.y[i] + acc[i]) / (1.0 + rho * deg[i]);
        std::fill(dacc.begin(), dacc.end(), 0.0);
        double rp2 = 0;
        for (int g = 0; g < G; ++g) {
            int a = p.off[g], b = p.off[g + 1], k = b - a;
            double v2 = 0;
            for (int j = 0; j < k; ++j) {
                double t = 1.6 * x[p.idx[a + j]] + (1.0 - 1.6) * z[a + j];
                double v = t - q[a + j] / rho;
                tb[j] = v; v2 += v * v;
            }
            double vn = std::sqrt(v2), thr = p.w[g] / rho;
            double sc = (vn > thr) ? (1.0 - thr / vn) : 0.0;
            for (int j = 0; j < k; ++j) {
                double znew = sc * tb[j];
                double t = 1.6 * x[p.idx[a + j]] + (1.0 - 1.6) * z[a + j];
                double rpri = znew - t;
                rp2 += rpri * rpri;
                dacc[p.idx[a + j]] += znew - z[a + j];
                q[a + j] += rho * rpri;
                z[a + j] = znew;
            }
        }
        double rd2 = 0;
        for (int i = 0; i < n; ++i) rd2 += dacc[i] * dacc[i];
        double rp = std::sqrt(rp2), rd = rho * std::sqrt(rd2);
        if ((it + 1) % 5 == 0) {
            if (rp > 10 * rd) rho *= 2;
            else if (rd > 10 * rp) rho /= 2;
        }
    }
    return x;
}

static void test_disjoint_analytic() {
    std::printf("test_disjoint_analytic\n");
    Problem p;
    p.n = 6; p.G = 3;
    std::vector<std::vector<int>> groups = {{0, 1}, {2, 3}, {4, 5}};
    p.off.assign(4, 0);
    p.w = {2.0, 0.5, 10.0};
    p.y = {1.0, 2.0, 0.1, -0.2, 3.0, -4.0};
    for (auto& g : groups) for (int v : g) p.idx.push_back(v);
    for (int g = 0; g < 3; ++g) p.off[g + 1] = p.off[g] + (int)groups[g].size();
    p.M = (int)p.idx.size();
    Workspace ws;
    CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
    std::vector<double> x(p.n), lam(p.M);
    CertReport rep;
    int sweeps = 0;
    Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data(),
                         tight_options(), &rep, &sweeps);
    CHECK(st == Status::Ok);
    // Analytic per-group prox.
    for (int g = 0; g < 3; ++g) {
        int a = p.off[g], k = 2;
        double nrm = std::sqrt(p.y[p.idx[a]] * p.y[p.idx[a]] +
                               p.y[p.idx[a + 1]] * p.y[p.idx[a + 1]]);
        double s = (nrm > p.w[g]) ? p.w[g] / nrm : 1.0;
        for (int j = 0; j < k; ++j) {
            double expected_lam = p.y[p.idx[a + j]] * s;
            double expected_x = p.y[p.idx[a + j]] - expected_lam;
            CHECK_NEAR(lam[a + j], expected_lam, 1e-12);
            CHECK_NEAR(x[p.idx[a + j]], expected_x, 1e-12);
        }
    }
    assert_acceptance(p, x, lam, "disjoint");
}

static void test_random_contracts() {
    std::printf("test_random_contracts\n");
    for (int seed = 1; seed <= 12; ++seed) {
        Problem p = make_random(400, 120, 1000 + seed, 2, 24, 1e-2, 1e2, 5.0);
        Workspace ws;
        Status cs = ws.configure(p.n, p.G, p.off.data(), p.idx.data());
        CHECK(cs == Status::Ok);
        std::vector<double> x(p.n), lam(p.M);
        CertReport rep;
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data(),
                             tight_options(), &rep);
        if (st != Status::Ok)
            std::printf("  seed %d status=%d (%s) repGap=%.2e\n", seed, (int)st,
                        status_message(st), rep.rel_gap);
        CHECK(st == Status::Ok);
        assert_acceptance(p, x, lam, ("rand" + std::to_string(seed)).c_str());
        // Cross-validate primal against independent ADMM on a few seeds.
        if (seed <= 4) {
            std::vector<double> xa = admm_reference(p, 2500);
            double maxdiff = 0, scale = 0;
            for (int i = 0; i < p.n; ++i) {
                maxdiff = std::max(maxdiff, std::fabs(x[i] - xa[i]));
                scale = std::max(scale, std::fabs(x[i]));
            }
            CHECK(maxdiff <= 1e-6 * std::max(1.0, scale));
        }
    }
}

static void test_degeneracies() {
    std::printf("test_degeneracies\n");
    // G == 0: identity.
    {
        Problem p; p.n = 5; p.G = 0; p.M = 0; p.off = {0};
        p.y = {1, 2, 3, 4, 5};
        Workspace ws;
        CHECK(ws.configure(p.n, 0, p.off.data(), nullptr) == Status::Ok);
        std::vector<double> x(5), lam;
        CertReport rep;
        Status st = ws.solve(p.y.data(), nullptr, x.data(), nullptr, Options{}, &rep);
        CHECK(st == Status::Ok);
        for (int i = 0; i < 5; ++i) CHECK_NEAR(x[i], p.y[i], 0.0);
    }
    // All-zero weights -> identity + zero dual.
    {
        Problem p = make_random(50, 20, 77, 2, 8, 1.0, 1.0, 3.0);
        std::fill(p.w.begin(), p.w.end(), 0.0);
        Workspace ws;
        CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
        std::vector<double> x(p.n), lam(p.M, 123.0);
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data());
        CHECK(st == Status::Ok);
        for (int i = 0; i < p.n; ++i) CHECK_NEAR(x[i], p.y[i], 0.0);
        for (double v : lam) CHECK(v == 0.0);
    }
    // Large weights -> global zero (disjoint partition, w >> y group norm).
    {
        Problem p; p.n = 8; p.G = 4;
        p.off.assign(5, 0);
        for (int g = 0; g < 4; ++g) { p.idx.push_back(2 * g); p.idx.push_back(2 * g + 1); p.off[g + 1] = p.off[g] + 2; }
        p.M = 8; p.w = {1e6, 1e7, 1e8, 1e9};
        p.y = {1, -2, 0.5, 0.5, -1, 1, 2, -2};
        Workspace ws;
        CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
        std::vector<double> x(p.n), lam(p.M);
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data());
        CHECK(st == Status::Ok);
        double mx = 0; for (double v : x) mx = std::max(mx, std::fabs(v));
        CHECK(mx <= 1e-12);
        assert_acceptance(p, x, lam, "largew-zero");
    }
    // Completely non-overlapping partition covering all variables.
    {
        Problem p; p.n = 12; p.G = 4; p.off.assign(5, 0);
        for (int g = 0; g < 4; ++g)
            for (int j = 0; j < 3; ++j) { p.idx.push_back(3 * g + j); }
        for (int g = 0; g < 4; ++g) p.off[g + 1] = p.off[g] + 3;
        p.M = 12; p.w = {0.1, 1.0, 10.0, 100.0};
        rng = 5; for (int i = 0; i < 12; ++i) p.y.push_back((u01() * 2 - 1) * 10);
        Workspace ws;
        CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
        std::vector<double> x(p.n), lam(p.M);
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data(), tight_options());
        CHECK(st == Status::Ok);
        assert_acceptance(p, x, lam, "partition");
    }
    // Full-coverage overlap: every group lists every variable.
    {
        Problem p; p.n = 5; p.G = 6; p.off.assign(7, 0);
        for (int g = 0; g < 6; ++g) {
            for (int i = 0; i < 5; ++i) p.idx.push_back(i);
            p.off[g + 1] = p.off[g] + 5;
            p.w.push_back(std::pow(10.0, -2.0 + 4.0 * (g / 5.0)));
        }
        p.M = 30; p.y = {1.0, -2.0, 0.3, 4.0, -0.5};
        Workspace ws;
        CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
        std::vector<double> x(p.n), lam(p.M);
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data(), tight_options());
        CHECK(st == Status::Ok);
        assert_acceptance(p, x, lam, "full-cover");
    }
    // Empty groups interspersed.
    {
        Problem p = make_random(30, 8, 99, 2, 6, 1e-2, 1e2, 4.0);
        // Insert empty groups by rebuilding offset/idx with two empty groups.
        Problem q; q.n = p.n; q.G = p.G + 2; q.w = p.w; q.y = p.y;
        q.off.assign(q.G + 1, 0); q.idx.clear();
        q.w.assign(q.G, 1.0);
        int srcg = 0;
        for (int g = 0; g < q.G; ++g) {
            if (g == 1 || g == 5) { q.off[g + 1] = q.off[g]; continue; }
            int a = p.off[srcg], b = p.off[srcg + 1];
            for (int j = a; j < b; ++j) q.idx.push_back(p.idx[j]);
            q.off[g + 1] = q.off[g] + (b - a);
            q.w[g] = p.w[srcg];
            ++srcg;
        }
        q.M = (int)q.idx.size();
        Workspace ws;
        CHECK(ws.configure(q.n, q.G, q.off.data(), q.idx.data()) == Status::Ok);
        std::vector<double> x(q.n), lam(q.M);
        Status st = ws.solve(q.y.data(), q.w.data(), x.data(), lam.data(), tight_options());
        CHECK(st == Status::Ok);
        assert_acceptance(q, x, lam, "empty-groups");
    }
    // Duplicate indices inside a group (occurrence semantics).
    {
        Problem p; p.n = 4; p.G = 3;
        std::vector<std::vector<int>> groups = {{0, 0, 1}, {0, 1, 2}, {2, 3, 3}};
        p.off.assign(4, 0);
        p.w = {1.0, 0.4, 2.0};
        p.y = {1.5, -0.8, 0.6, -1.2};
        for (auto& g : groups) for (int v : g) p.idx.push_back(v);
        for (int g = 0; g < 3; ++g) p.off[g + 1] = p.off[g] + (int)groups[g].size();
        p.M = (int)p.idx.size();
        Workspace ws;
        CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
        std::vector<double> x(p.n), lam(p.M);
        Status st = ws.solve(p.y.data(), p.w.data(), x.data(), lam.data(), tight_options());
        CHECK(st == Status::Ok);
        assert_acceptance(p, x, lam, "duplicate-index");
    }
}

static void test_input_validation() {
    std::printf("test_input_validation\n");
    Problem p = make_random(20, 4, 5, 2, 5, 1.0, 2.0, 1.0);
    Workspace ws;
    CHECK(ws.configure(p.n, p.G, p.off.data(), p.idx.data()) == Status::Ok);
    std::vector<double> x(p.n), lam(p.M);
    // Negative weight.
    {
        std::vector<double> w = p.w; w[0] = -0.1;
        Status st = ws.solve(p.y.data(), w.data(), x.data(), lam.data());
        CHECK(st == Status::NegativeWeight);
    }
    // NaN / Inf observation.
    for (double bad : {std::nan(""), std::numeric_limits<double>::infinity(),
                       -std::numeric_limits<double>::infinity()}) {
        std::vector<double> y = p.y; y[3] = bad;
        Status st = ws.solve(y.data(), p.w.data(), x.data(), lam.data());
        CHECK(st == Status::NonFiniteInput);
    }
    // Non-finite weight.
    {
        std::vector<double> w = p.w; w[1] = std::numeric_limits<double>::quiet_NaN();
        Status st = ws.solve(p.y.data(), w.data(), x.data(), lam.data());
        CHECK(st == Status::NonFiniteInput);
    }
    // Out-of-range index at configure.
    {
        std::vector<int> off = p.off, idx = p.idx; idx[2] = p.n + 1;
        Workspace ws2;
        CHECK(ws2.configure(p.n, p.G, off.data(), idx.data()) == Status::IndexOutOfRange);
    }
    // Bad offsets.
    {
        std::vector<int> off = p.off; off[0] = 1;
        Workspace ws2;
        CHECK(ws2.configure(p.n, p.G, off.data(), p.idx.data()) == Status::BadOffset);
    }
    {
        std::vector<int> off = p.off; off[2] = off[1] - 1;
        Workspace ws2;
        CHECK(ws2.configure(p.n, p.G, off.data(), p.idx.data()) == Status::BadOffset);
    }
    // Null pointers.
    CHECK(ws.solve(nullptr, p.w.data(), x.data(), lam.data()) == Status::NullPointer);
    CHECK(ws.solve(p.y.data(), nullptr, x.data(), lam.data()) == Status::NullPointer);
    CHECK(ws.solve(p.y.data(), p.w.data(), nullptr, lam.data()) == Status::NullPointer);
    // C API validation.
    {
        int st = -1;
        oglp_workspace* h = oglp_create(p.n, p.G, p.off.data(), p.idx.data(), &st);
        CHECK(h != nullptr); CHECK(st == OGLP_OK);
        std::vector<double> w = p.w; w[0] = -3.0;
        oglp_report rep; oglp_report_zero(&rep);
        int rc = oglp_solve(h, p.y.data(), w.data(), x.data(), lam.data(), nullptr, &rep);
        CHECK(rc == OGLP_NEGATIVE_WEIGHT);
        oglp_destroy(h);
        CHECK(oglp_create(0, 0, nullptr, nullptr, &st) == nullptr);
    }
}

static void test_reuse_and_capi() {
    std::printf("test_reuse_and_capi\n");
    Problem p = make_random(300, 60, 4242, 2, 20, 1e-2, 1e4, 8.0);
    oglp_options opt; oglp_options_default(&opt);
    opt.max_sweeps = 3000; opt.gap_tol = 1e-13; opt.group_tol = 1e-11;
    opt.metric_interval = 2; opt.shuffled = 1; opt.seed = 7;
    int st = 0;
    oglp_workspace* h = oglp_create(p.n, p.G, p.off.data(), p.idx.data(), &st);
    CHECK(h != nullptr && st == OGLP_OK);
    CHECK(oglp_n(h) == p.n); CHECK(oglp_groups(h) == p.G);
    CHECK(oglp_memberships(h) == p.M);
    std::vector<double> x1(p.n), l1(p.M), x2(p.n), l2(p.M);
    oglp_report r1, r2; oglp_report_zero(&r1); oglp_report_zero(&r2);
    int rc1 = oglp_solve(h, p.y.data(), p.w.data(), x1.data(), l1.data(), &opt, &r1);
    CHECK(rc1 == OGLP_OK);
    CHECK(r1.acc_rel <= 1e-12); CHECK(r1.norm_violation <= 1e-12);
    CHECK(r1.rel_gap <= 1e-10);
    // Reuse with a different observation and different weights.
    Problem p2 = make_random(300, 60, 999, 2, 20, 1e-4, 1e5, 20.0);
    // Same topology required by the workspace; reuse p's topology but new y/w.
    std::vector<double> y2(p.n), w2(p.G);
    rng = 31337;
    for (int i = 0; i < p.n; ++i) y2[i] = (u01() * 2 - 1) * 30;
    for (int g = 0; g < p.G; ++g) w2[g] = std::pow(10.0, -4 + 9 * u01());
    int rc2 = oglp_solve(h, y2.data(), w2.data(), x2.data(), l2.data(), &opt, &r2);
    CHECK(rc2 == OGLP_OK);
    CHECK(r2.acc_rel <= 1e-12); CHECK(r2.norm_violation <= 1e-12);
    CHECK(r2.rel_gap <= 1e-10);
    // oglp_verify independently.
    oglp_report rv; oglp_report_zero(&rv);
    int rcv = oglp_verify(p.n, p.G, p.off.data(), p.idx.data(), w2.data(),
                           y2.data(), x2.data(), l2.data(), &rv);
    CHECK(rcv == OGLP_OK);
    CHECK(rv.rel_gap <= 1e-10);
    // One-shot C API.
    std::vector<double> x3(p.n), l3(p.M);
    oglp_report r3; oglp_report_zero(&r3);
    int rc3 = oglp_solve_once(p.n, p.G, p.off.data(), p.idx.data(), p.y.data(),
                              p.w.data(), x3.data(), l3.data(), &opt, &r3);
    CHECK(rc3 == OGLP_OK);
    CHECK(r3.rel_gap <= 1e-10);
    oglp_destroy(h);
}

int main() {
    test_disjoint_analytic();
    test_random_contracts();
    test_degeneracies();
    test_input_validation();
    test_reuse_and_capi();
    std::printf("\n==== oglp tests: %d checks, %d failures ====\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
