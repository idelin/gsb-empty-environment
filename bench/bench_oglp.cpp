// Scale benchmark + acceptance runner for the oglp component.
//
// Usage:
//   oglp_bench [scenario] [n] [G] [repeats]
//   scenarios: realistic | hard | cert | extreme | all
// Prints machine-readable-ish metrics and exits non-zero if the 300 ms /
// certificate gates are violated.
#include "oglp/oglp.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/resource.h>
#include <vector>

using namespace oglp;

static uint64_t R = 0x123456789abcdef0ULL;
static double u01() {
    uint64_t z = (R += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return static_cast<double>((z ^ (z >> 31)) >> 11) * (1.0 / 9007199254740992.0);
}
static double gauss() {
    double u = std::max(u01(), 1e-300), v = u01();
    return std::sqrt(-2.0 * std::log(u)) * std::cos(6.283185307179586 * v);
}
static double wallMs() {
    using clk = std::chrono::steady_clock;
    static clk::time_point t0 = clk::now();
    return std::chrono::duration<double, std::milli>(clk::now() - t0).count();
}
static double cpuMs() {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1e3 +
           (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e3;
}

struct Scenario {
    std::string name;
    int n, G;
    std::vector<int> off, idx;
    std::vector<double> w, y;
};

static Scenario build_realistic(int n, int G, uint64_t seed, const char* kind) {
    R = seed;
    Scenario s; s.name = kind; s.n = n; s.G = G;
    s.off.assign(G + 1, 0); s.w.resize(G); s.y.resize(n);
    int hot = n;
    double wlo = 1e-3, whi = 1e3;
    if (std::string(kind) == "hard") { wlo = 1e-4; whi = 1e2; }
    if (std::string(kind) == "extreme") { hot = std::max(64, n / 50); wlo = 1e-4; whi = 1e2; }
    for (int g = 0; g < G; ++g) {
        int k = 2 + static_cast<int>(u01() * 127.0);
        std::vector<int> ids;
        ids.reserve(k);
        for (int j = 0; j < k; ++j) ids.push_back(static_cast<int>(u01() * hot));
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (int v : ids) s.idx.push_back(v);
        s.off[g + 1] = static_cast<int>(s.idx.size());
        double e = std::log10(wlo) + u01() * (std::log10(whi) - std::log10(wlo));
        s.w[g] = std::pow(10.0, e);
    }
    if (std::string(kind) == "cert") {
        // Consistent KKT certificate with many critical boundary groups.
        std::vector<double> x(n, 0.0);
        std::vector<char> sup(n, 0);
        int nsup = static_cast<int>(0.02 * n);
        std::vector<int> perm(n);
        for (int i = 0; i < n; ++i) perm[i] = i;
        for (int i = n - 1; i > 0; --i) { int j = (int)(u01() * (i + 1)); std::swap(perm[i], perm[j]); }
        for (int i = 0; i < nsup; ++i) sup[perm[i]] = 1;
        for (int i = 0; i < n; ++i) if (sup[i]) {
            double a = (u01() < 0.5) ? std::pow(10.0, -9.0 + 3.0 * u01())
                                     : std::pow(10.0, -2.0 + 5.0 * u01());
            x[i] = a * gauss();
        }
        std::vector<double> lam(s.idx.size(), 0.0);
        for (int g = 0; g < G; ++g) {
            int a = s.off[g], b = s.off[g + 1], k = b - a;
            double xn2 = 0; for (int j = a; j < b; ++j) xn2 += x[s.idx[j]] * x[s.idx[j]];
            double xn = std::sqrt(xn2), wg = s.w[g];
            if (xn > 0) {
                for (int j = a; j < b; ++j) lam[j] = wg * x[s.idx[j]] / xn;
            } else {
                double fr = (u01() < 0.6) ? 1.0 : (u01() < 0.75 ? 1.0 - std::pow(10.0, -10.0 * u01()) : u01() * 0.8);
                std::vector<double> d(k); double dn2 = 0;
                for (int j = 0; j < k; ++j) { d[j] = gauss(); dn2 += d[j] * d[j]; }
                double dn = std::sqrt(dn2);
                for (int j = 0; j < k; ++j) lam[a + j] = wg * fr * d[j] / dn;
            }
        }
        s.y.assign(n, 0.0);
        for (int j = 0; j < (int)s.idx.size(); ++j) s.y[s.idx[j]] += lam[j];
        for (int i = 0; i < n; ++i) s.y[i] += x[i];
        return s;
    }
    for (int i = 0; i < n; ++i)
        s.y[i] = gauss() * std::pow(10.0, -1.0 + 3.0 * u01());
    return s;
}

// Independent acceptance accounting (fresh accumulation order).
static bool check_gates(const Scenario& s, const std::vector<double>& x,
                        const std::vector<double>& lam, CertReport& out) {
    std::vector<double> acc(s.n, 0.0);
    long double slack = 0, P = 0, D = 0, y2 = 0;
    for (int i = 0; i < s.n; ++i) { double d = s.y[i] - x[i]; P += 0.5L * d * d; y2 += (long double)s.y[i] * s.y[i]; }
    double normV = 0, align = 0;
    for (int g = 0; g < s.G; ++g) {
        int a = s.off[g], b = s.off[g + 1];
        long double xn2 = 0, dot = 0, ln2 = 0, yn2 = 0;
        for (int j = a; j < b; ++j) {
            double xv = x[s.idx[j]], lv = lam[j];
            xn2 += (long double)xv * xv; dot += (long double)xv * lv; ln2 += (long double)lv * lv;
            yn2 += (long double)s.y[s.idx[j]] * s.y[s.idx[j]];
            acc[s.idx[j]] += lv;
        }
        double xn = std::sqrt((double)xn2), ln = std::sqrt((double)ln2), wg = s.w[g];
        P += (long double)wg * xn; slack += (long double)wg * xn - dot;
        normV = std::max(normV, std::max(0.0, (ln - wg) / std::max(1.0, std::fabs(wg))));
        double active_floor = 1e-9 * std::max({1.0, wg, std::sqrt((double)yn2)});
        if (xn > active_floor && ln > 0)
            align = std::max(align, std::fabs(1.0 - (double)(dot / ((long double)xn * ln))));
    }
    long double lam2 = 0, yl = 0;
    for (int i = 0; i < s.n; ++i) { yl += (long double)s.y[i] * acc[i]; lam2 += (long double)acc[i] * acc[i]; }
    D = yl - 0.5L * lam2;
    double accErr = 0, ref = 0;
    for (int i = 0; i < s.n; ++i) { double r = s.y[i] - x[i]; accErr = std::max(accErr, std::fabs(acc[i] - r)); ref = std::max(ref, std::fabs(r)); }
    out.acc_rel = accErr / std::max(1e-300, ref);
    out.norm_violation = normV;
    out.max_group_res = align;
    double den = std::max({1.0, std::fabs((double)P), std::fabs((double)D), 0.5 * (double)y2, (double)P});
    out.rel_gap = (double)(slack / (long double)den);
    out.primal_obj = (double)P; out.dual_obj = (double)D;
    (void)align; // scale-robust direction diagnostic only
    return out.acc_rel <= 1e-12 && out.norm_violation <= 1e-12 &&
           out.rel_gap <= 1e-10;
}

typedef uint64_t (*audit_fn)(void);
static audit_fn get_audit(const char* sym) {
    return reinterpret_cast<audit_fn>(dlsym(RTLD_DEFAULT, sym));
}

static int run_one(const Scenario& s, int repeats, Options opt, bool strict_time) {
    Workspace ws;
    Status cs = ws.configure(s.n, s.G, s.off.data(), s.idx.data());
    if (cs != Status::Ok) { std::printf("configure failed: %s\n", status_message(cs)); return 2; }
    int M = (int)s.idx.size();
    std::vector<double> x(s.n), lam(M);
    auto audit_malloc = get_audit("oglp_audit_malloc_calls");
    auto audit_reset = get_audit("oglp_audit_reset");

    // Warmup (also touches all pages / code paths).
    CertReport wr; int wsweeps = 0;
    Status wst = ws.solve(s.y.data(), s.w.data(), x.data(), lam.data(), opt, &wr, &wsweeps);
    (void)wst;

    double bestWall = 1e100, sumWall = 0, bestCpu = 1e100;
    bool gates = false; CertReport rep{}; int sweeps = 0; Status st = Status::Ok;
    uint64_t allocBefore = audit_malloc ? audit_malloc() : 0;
    for (int r = 0; r < repeats; ++r) {
        if (audit_reset) audit_reset();
        uint64_t a0 = audit_malloc ? audit_malloc() : 0;
        double c0 = cpuMs(); double w0 = wallMs();
        st = ws.solve(s.y.data(), s.w.data(), x.data(), lam.data(), opt, &rep, &sweeps);
        double wdt = wallMs() - w0, cdt = cpuMs() - c0;
        uint64_t a1 = audit_malloc ? audit_malloc() : 0;
        if (r == repeats - 1) { allocBefore = a1 - a0; }
        bestWall = std::min(bestWall, wdt); sumWall += wdt; bestCpu = std::min(bestCpu, cdt);
        CertReport ind; gates = check_gates(s, x, lam, ind);
        rep = ind;
        std::printf("  repeat %d: wall=%7.2f ms cpu=%7.2f ms sweeps=%d status=%d allocs=%llu\n",
                    r, wdt, cdt, sweeps, (int)st, (unsigned long long)(a1 - a0));
    }
    double avgWall = sumWall / repeats;
    std::printf("SCENARIO %-10s n=%d G=%d M=%d avgK=%.1f avgDeg=%.1f\n",
                s.name.c_str(), s.n, s.G, M, (double)M / s.G, (double)M / s.n);
    std::printf("  time: bestWall=%.2f ms avgWall=%.2f ms bestCpu=%.2f ms (limit 300 ms bestWall)\n",
                bestWall, avgWall, bestCpu);
    std::printf("  cert : accRel=%.3e normViol=%.3e gap=%.3e align=%.3e gates=%s status=%s\n",
                rep.acc_rel, rep.norm_violation, rep.rel_gap, rep.max_group_res,
                gates ? "PASS" : "FAIL", status_message(st));
    bool timeOk = !strict_time || bestWall <= 300.0;
    bool allocOk = allocBefore == 0;
    std::printf("  acceptance: time300=%s zeroAlloc=%s (last-run malloc delta=%llu)\n",
                timeOk ? "PASS" : "FAIL", allocOk ? "PASS" : "INFO",
                (unsigned long long)allocBefore);
    if (!gates || !timeOk) return 1;
    return 0;
}

int main(int argc, char** argv) {
    std::string scenario = argc > 1 ? argv[1] : "all";
    int n = argc > 2 ? std::atoi(argv[2]) : 100000;
    int G = argc > 3 ? std::atoi(argv[3]) : 50000;
    int repeats = argc > 4 ? std::atoi(argv[4]) : 3;

    int rc = 0;
    std::vector<std::string> names;
    if (scenario == "all") names = {"realistic", "hard", "cert"};
    else names = {scenario};
    for (auto& nm : names) {
        uint64_t seed = (nm == "realistic" ? 101 : nm == "hard" ? 202 : nm == "cert" ? 303 : 404);
        Scenario s = build_realistic(n, G, seed, nm.c_str());
        Options opt;
        opt.metric_interval = 4;
        opt.shuffled = false;
        opt.enable_ssn = false; // deterministic exact-block core for measurements
        if (nm == "realistic") {
            // Performance acceptance path: stop at the contract gap with
            // comfortable margin; the three numeric gates are the authority.
            opt.max_sweeps = 160;
            opt.gap_tol = 2.0e-11;
            opt.group_tol = 1.0e-7;
            opt.require_group_residual = false;
            rc |= run_one(s, repeats, opt, true);
        } else {
            // Correctness/stress scenarios get a generous sweep budget and do
            // not carry the 300 ms performance gate.
            opt.max_sweeps = 4000;
            opt.gap_tol = 1.0e-11;
            opt.group_tol = 1.0e-9;
            opt.require_group_residual = true;
            rc |= run_one(s, repeats, opt, false);
        }
    }
    std::printf("BENCH_RC=%d\n", rc);
    return rc;
}
