// Compact dependency-free test suite for tdr. Run via ctest or directly.
#include "tdr/tdr.hpp"
#include "tdr/tdr_c.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace tdr;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                      \
  do {                                                                                   \
    ++g_checks;                                                                          \
    if (!(cond)) {                                                                       \
      std::printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
      ++g_failures;                                                                     \
    }                                                                                    \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                             \
  do {                                                                                   \
    double _va = static_cast<double>(a), _vb = static_cast<double>(b);                  \
    double _tol = static_cast<double>(tol);                                              \
    ++g_checks;                                                                          \
    if (!std::isfinite(_va) || !std::isfinite(_vb) || std::fabs(_va - _vb) > _tol) {     \
      std::printf("CHECK_NEAR FAILED %s:%d: %s=%.17g %s=%.17g tol=%.3g\n", __FILE__,    \
                 __LINE__, #a, _va, #b, _vb, _tol);                                      \
      ++g_failures;                                                                      \
    }                                                                                    \
  } while (0)

struct TArc {
  std::uint32_t u, v;
  std::vector<double> t, tau;
};

static Network build_network(std::uint32_t n, const std::vector<TArc> &arcs,
                              std::vector<std::uint32_t> *tails_out = nullptr) {
  Network net;
  net.n = n;
  net.m = static_cast<std::uint32_t>(arcs.size());
  net.out_to.resize(net.m);
  net.bp0.resize(net.m);
  net.bpk.resize(net.m);
  net.out_arc.resize(net.m);
  std::vector<std::uint32_t> tail(net.m), deg(n, 0);
  for (std::uint32_t e = 0; e < net.m; ++e) {
    tail[e] = arcs[e].u;
    net.out_to[e] = arcs[e].v;
    net.bp0[e] = static_cast<std::uint32_t>(net.bp_t.size());
    net.bpk[e] = static_cast<std::uint32_t>(arcs[e].t.size());
    for (std::size_t j = 0; j < arcs[e].t.size(); ++j) {
      net.bp_t.push_back(arcs[e].t[j]);
      net.bp_tau.push_back(arcs[e].tau[j]);
    }
    ++deg[arcs[e].u];
  }
  net.out_off.assign(n + 1, 0);
  for (std::uint32_t u = 0; u < n; ++u) net.out_off[u + 1] = net.out_off[u] + deg[u];
  std::vector<std::uint32_t> cur = net.out_off;
  for (std::uint32_t e = 0; e < net.m; ++e) net.out_arc[cur[tail[e]]++] = e;
  net.wait_ok.assign(n, 1);
  Error err;
  if (!net.finalize(err)) {
    std::fprintf(stderr, "test network finalize failed: %s\n", err.message.c_str());
    std::abort();
  }
  if (tails_out) *tails_out = tail;
  return net;
}

// Independent exact envelope via exhaustive candidate knots (simple O(K)).
static void ref_envelope(const Network &net, std::uint32_t e, double d,
                         bool allow_wait, double &arr, double &dep) {
  if (!allow_wait) { dep = d; arr = d + net.tau_at(e, d); return; }
  const std::uint32_t p0 = net.bp0[e], k = net.bpk[e];
  double best_arr = d + net.tau_at(e, d);
  double best_dep = d;
  for (std::uint32_t j = 0; j < k; ++j) {
    const double t = net.bp_t[p0 + j];
    if (t < d) continue;
    const double a = t + net.bp_tau[p0 + j];
    if (a < best_arr || (a == best_arr && t < best_dep)) {
      best_arr = a; best_dep = t;
    }
  }
  arr = best_arr; dep = best_dep;
}

// Exhaustive simple-path scalar oracle at a fixed departure.
static double oracle_exact(const Network &net,
                           const std::vector<std::uint32_t> &tail,
                           std::uint32_t s, std::uint32_t d, double dep,
                           bool allow_wait, bool wait_at_origin,
                           bool &reachable) {
  reachable = false;
  double best = std::numeric_limits<double>::infinity();
  const std::uint32_t n = net.n;
  std::vector<std::uint32_t> path_arcs;
  std::vector<unsigned char> vis(n, 0);
  std::function<void(std::uint32_t, std::uint32_t)> dfs = [&](std::uint32_t u,
                                                                std::uint32_t mask) {
    if (u == d) {
      reachable = true;
      double clock = dep;
      for (std::size_t i = 0; i < path_arcs.size(); ++i) {
        const std::uint32_t e = path_arcs[i];
        const std::uint32_t tu = tail[e];
        const bool wait_here = allow_wait && net.wait_ok[tu];
        double arr, dp;
        if (i == 0 && !wait_at_origin) arr = clock + net.tau_at(e, clock);
        else ref_envelope(net, e, clock, wait_here, arr, dp);
        clock = arr;
      }
      best = std::min(best, clock);
      return;
    }
    for (std::uint32_t kk = net.out_off[u]; kk < net.out_off[u + 1]; ++kk) {
      const std::uint32_t e = net.out_arc[kk];
      const std::uint32_t w = net.out_to[e];
      if (vis[w]) continue;
      vis[w] = 1;
      path_arcs.push_back(e);
      dfs(w, mask | (1u << w));
      path_arcs.pop_back();
      vis[w] = 0;
    }
  };
  vis[s] = 1;
  dfs(s, 1u << s);
  return best;
}

// Minimal independent PL function for the window oracle.
struct OFn { std::vector<double> x, y; };
static double oeval(const OFn &f, double x) {
  if (x <= f.x.front()) return f.y.front();
  if (x >= f.x.back()) return f.y.back();
  std::size_t lo = 0, hi = f.x.size() - 1;
  while (hi - lo > 1) { std::size_t m = (lo + hi) / 2; if (f.x[m] <= x) lo = m; else hi = m; }
  double q = (x - f.x[lo]) / (f.x[lo + 1] - f.x[lo]);
  return f.y[lo] + (f.y[lo + 1] - f.y[lo]) * q;
}

static std::vector<double> ref_env_knots(const Network &net, std::uint32_t e) {
  const std::uint32_t p0 = net.bp0[e], k = net.bpk[e];
  std::vector<double> g;
  for (std::uint32_t j = 0; j < k; ++j) g.push_back(net.bp_t[p0 + j]);
  for (std::uint32_t j = 0; j + 1 < k; ++j) {
    const double ai = net.bp_t[p0 + j] + net.bp_tau[p0 + j];
    const double aj = net.bp_t[p0 + j + 1] + net.bp_tau[p0 + j + 1];
    if (!(aj > ai)) continue;
    double fut = std::numeric_limits<double>::infinity();
    for (std::uint32_t q = j + 1; q < k; ++q)
      fut = std::min(fut, net.bp_t[p0 + q] + net.bp_tau[p0 + q]);
    if (fut > ai && fut < aj) {
      double f = (fut - ai) / (aj - ai);
      g.push_back(net.bp_t[p0 + j] + f * (net.bp_t[p0 + j + 1] - net.bp_t[p0 + j]));
    }
  }
  std::sort(g.begin(), g.end());
  g.erase(std::unique(g.begin(), g.end(), [](double a, double b) { return a == b; }), g.end());
  return g;
}

static OFn ocompose(const Network &net, std::uint32_t e, const OFn &f, bool env) {
  const double L = f.x.front(), R = f.x.back();
  std::vector<double> xs = f.x;
  std::vector<double> gk;
  if (env) gk = ref_env_knots(net, e);
  else for (std::uint32_t j = 0; j < net.bpk[e]; ++j) gk.push_back(net.bp_t[net.bp0[e] + j]);
  for (std::size_t seg = 0; seg + 1 < f.x.size(); ++seg) {
    double y0 = f.y[seg], y1 = f.y[seg + 1];
    double yl = std::min(y0, y1), yh = std::max(y0, y1);
    for (double g : gk) {
      if (g < yl || g > yh) continue;
      if (y1 == y0) { if (g == y0) xs.push_back(f.x[seg]); continue; }
      double q = (g - y0) / (y1 - y0);
      if (q >= 0 && q <= 1) xs.push_back(f.x[seg] + q * (f.x[seg + 1] - f.x[seg]));
    }
  }
  xs.push_back(L); xs.push_back(R);
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end(), [](double a, double b) { return a == b; }), xs.end());
  OFn h;
  for (double x : xs) {
    double fx = oeval(f, x);
    double arr, dep;
    if (env) ref_envelope(net, e, fx, true, arr, dep);
    else arr = fx + net.tau_at(e, fx);
    h.x.push_back(x); h.y.push_back(arr);
  }
  return h;
}

// Exact window optimum over one path.
static double oracle_path_window(const Network &net,
                                 const std::vector<std::uint32_t> &tail,
                                 const std::vector<std::uint32_t> &parcs,
                                 double L, double R, bool allow_wait,
                                 bool wait_at_origin) {
  OFn f{{L, R}, {L, R}};
  for (std::size_t i = 0; i < parcs.size(); ++i) {
    const std::uint32_t e = parcs[i];
    const std::uint32_t tu = tail[e];
    bool env = allow_wait && net.wait_ok[tu] && !(i == 0 && !wait_at_origin);
    f = ocompose(net, e, f, env);
  }
  double best = f.y[0] - f.x[0];
  for (std::size_t i = 1; i < f.x.size(); ++i) best = std::min(best, f.y[i] - f.x[i]);
  return best;
}

static double oracle_window(const Network &net,
                           const std::vector<std::uint32_t> &tail,
                           std::uint32_t s, std::uint32_t d, double L, double R,
                           bool allow_wait, bool wait_at_origin,
                           bool &reachable) {
  reachable = false;
  double best = std::numeric_limits<double>::infinity();
  std::vector<std::uint32_t> parcs;
  std::vector<unsigned char> vis(net.n, 0);
  std::function<void(std::uint32_t)> dfs = [&](std::uint32_t u) {
    if (u == d) {
      reachable = true;
      best = std::min(best, oracle_path_window(net, tail, parcs, L, R, allow_wait,
                                               wait_at_origin));
      return;
    }
    for (std::uint32_t kk = net.out_off[u]; kk < net.out_off[u + 1]; ++kk) {
      const std::uint32_t e = net.out_arc[kk];
      const std::uint32_t w = net.out_to[e];
      if (vis[w]) continue;
      vis[w] = 1; parcs.push_back(e);
      dfs(w);
      parcs.pop_back(); vis[w] = 0;
    }
  };
  vis[s] = 1;
  dfs(s);
  return best;
}

static std::uint64_t rng_state = 123456789ULL;
static double rnd01() {
  std::uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return static_cast<double>((z ^ (z >> 31)) >> 11) / (1ULL << 53);
}
static double rr(double lo, double hi) { return lo + rnd01() * (hi - lo); }
static std::uint32_t ru(std::uint32_t n) { return static_cast<std::uint32_t>(rnd01() * n); }

static void test_envelope_hand() {
  // Non-FIFO arc: A(t)=t+tau drops from 110 at t=10 to 21 at t=20.
  Network net = build_network(2, {TArc{0, 1, {0, 10, 20}, {100, 100, 1}}});
  double arr, dep;
  net.envelope(0, 0.0, true, arr, dep);
  CHECK_NEAR(arr, 21.0, 1e-12);
  CHECK_NEAR(dep, 20.0, 1e-12);
  net.envelope(0, 15.0, true, arr, dep);
  CHECK_NEAR(arr, 21.0, 1e-12);
  CHECK_NEAR(dep, 20.0, 1e-12);
  // At d=20 exactly: segment boundary; suffix min knot at 20 => arr 21 dep 20.
  net.envelope(0, 20.0, true, arr, dep);
  CHECK_NEAR(arr, 21.0, 1e-12);
  CHECK_NEAR(dep, 20.0, 1e-12);
  // No waiting: direct A(15) interpolates tau between 100 and 1:
  // tau(15)=50.5, arr=65.5.
  net.envelope(0, 15.0, false, arr, dep);
  CHECK_NEAR(arr, 65.5, 1e-12);
  CHECK_NEAR(dep, 15.0, 1e-12);
  // Monotone rising function with a later valley never chosen when d is past
  // the valley? Here valley at t=20 is global; d=25 is in clamped tail?
  // k=3 last t=20; d=25 >= tlast -> clamp tau=1 => arr=26 dep=25.
  net.envelope(0, 25.0, true, arr, dep);
  CHECK_NEAR(arr, 26.0, 1e-12);
  CHECK_NEAR(dep, 25.0, 1e-12);
}

static void test_validation() {
  Network net;
  net.n = 2; net.m = 1;
  net.out_off = {0, 1, 1}; net.out_arc = {0}; net.out_to = {1};
  net.bp0 = {0}; net.bpk = {3};
  net.bp_t = {0, 10, 5}; net.bp_tau = {1, 2, 3};
  net.wait_ok = {1, 1};
  Error err;
  CHECK(!net.finalize(err));
  CHECK(err.code == StatusCode::BadBreakpoints);

  Network neg;
  neg.n = 2; neg.m = 1;
  neg.out_off = {0, 1, 1}; neg.out_arc = {0}; neg.out_to = {1};
  neg.bp0 = {0}; neg.bpk = {2};
  neg.bp_t = {0, 10}; neg.bp_tau = {1, -0.5};
  neg.wait_ok = {1, 1};
  Error err2;
  CHECK(!neg.finalize(err2));
  CHECK(err2.code == StatusCode::NegativeTravelTime);

  Network ok = build_network(2, {TArc{0, 1, {0, 10}, {1, 2}}});
  Router r(ok);
  RouteResult rb = r.earliest_exact(0, 9, 0.0, true, true, false, 0);
  CHECK(rb.status == StatusCode::BadVertex);
  RouteResult ri = r.optimal_window(0, 1, 10.0, 5.0);
  CHECK(ri.status == StatusCode::InvalidArgument);
  RouteResult rn = r.earliest_exact(0, 1, std::nan(""), true, true, false, 0);
  CHECK(rn.status == StatusCode::InvalidArgument);

  // Disconnected components => explicit Unreachable.
  Network disc = build_network(4, {TArc{0, 1, {0, 1}, {1, 1}},
                                   TArc{2, 3, {0, 1}, {1, 1}}});
  Router rd(disc);
  RouteResult ru = rd.earliest_exact(0, 3, 0.0, true, true, false, 0);
  CHECK(ru.status == StatusCode::Unreachable);
  RouteResult ru2 = rd.optimal_window(0, 3, 0.0, 10.0, true, true, false, 0);
  CHECK(ru2.status == StatusCode::Unreachable);
}

static void test_random_scalar_and_window() {
  for (int iter = 0; iter < 120; ++iter) {
    const std::uint32_t n = static_cast<std::uint32_t>(3 + ru(5));
    const std::uint32_t m = n + static_cast<std::uint32_t>(ru(3 * n));
    std::vector<TArc> arcs;
    for (std::uint32_t e = 0; e < m; ++e) {
      TArc a;
      a.u = ru(n); a.v = ru(n);
      const std::uint32_t k = 1 + ru(4);
      std::vector<double> tt;
      for (std::uint32_t j = 0; j < k; ++j) tt.push_back(rr(0.0, 30.0));
      std::sort(tt.begin(), tt.end());
      tt.erase(std::unique(tt.begin(), tt.end()), tt.end());
      for (std::size_t j = 1; j < tt.size(); ++j)
        if (!(tt[j] > tt[j - 1])) tt[j] = tt[j - 1] + 0.01;
      a.t = tt;
      for (std::size_t j = 0; j < tt.size(); ++j) a.tau.push_back(rr(0.2, 40.0));
      arcs.push_back(std::move(a));
    }
    Network net = build_network(n, arcs);
    Error eerr;
    CHECK(net.finalize(eerr)); // idempotent rebuild of derived arrays
    std::vector<std::uint32_t> tail;
    // Rebuild tail map from CSR.
    tail.assign(net.m, 0);
    for (std::uint32_t u = 0; u < n; ++u)
      for (std::uint32_t kk = net.out_off[u]; kk < net.out_off[u + 1]; ++kk)
        tail[net.out_arc[kk]] = u;

    Router router(net);
    // The specified model permits waiting at every vertex; the envelope
    // operator makes the earliest-arrival label sufficient even for non-FIFO
    // arcs. The exhaustive oracle uses the same model independently.
    const bool allow_wait = true;
    const bool wait_origin = true;
    for (int q = 0; q < 6; ++q) {
      const std::uint32_t s = ru(n), d = ru(n);
      const double dep = rr(0.0, 30.0);
      bool reach = false;
      double oracle = oracle_exact(net, tail, s, d, dep, allow_wait, wait_origin, reach);
      RouteResult got = router.earliest_exact(s, d, dep, allow_wait, wait_origin,
                                             false, 0);
      if (!reach) {
        CHECK(got.status == StatusCode::Unreachable);
        continue;
      }
      CHECK(got.ok());
      CHECK_NEAR(got.arrival, oracle, 1e-8);
      if (std::fabs(got.arrival - oracle) > 1e-8) {
        std::fprintf(stderr,
                     "[SCALAR_MISMATCH] iter=%d q=%d n=%u m=%u s=%u d=%u dep=%.17g "
                     "allow_wait=%d wait_origin=%d got=%.17g oracle=%.17g\n",
                     iter, q, n, net.m, s, d, dep, allow_wait ? 1 : 0,
                     wait_origin ? 1 : 0, got.arrival, oracle);
        std::string dir = std::getenv("TMPDIR") ? std::string(std::getenv("TMPDIR")) : ".";
        Error de;
        save_text_network_file(net, dir + "/scalar_mismatch.txt", de);
        FILE *qf = std::fopen((dir + "/scalar_mismatch.q").c_str(), "w");
        if (qf) { std::fprintf(qf, "E %u %u %.17g\n", s, d, dep); std::fclose(qf); }
        std::fflush(stderr);
      }
      QueryRequest vq;
      vq.src = s; vq.dst = d; vq.type = QueryType::ExactDeparture; vq.t0 = dep;
      vq.allow_wait = allow_wait; vq.wait_at_origin = wait_origin;
      VerifyReport vr = verify_route(net, vq, got, 1e-8);
      CHECK(vr.feasible);

      // A* with landmarks must agree with pure Dijkstra.
      RouteResult ast = router.earliest_exact(s, d, dep, allow_wait, wait_origin,
                                              true, 8);
      CHECK(ast.ok());
      CHECK_NEAR(ast.arrival, oracle, 1e-7);
    }

    // Window queries vs exhaustive path PL oracle.
    for (int q = 0; q < 4; ++q) {
      const std::uint32_t s = ru(n), d = ru(n);
      double L = rr(0.0, 20.0);
      double R = L + rr(0.5, 10.0);
      bool reach = false;
      double orac = oracle_window(net, tail, s, d, L, R, allow_wait, wait_origin, reach);
      if (!reach) {
        RouteResult got = router.optimal_window(s, d, L, R, allow_wait, wait_origin,
                                               false, 0);
        CHECK(got.status == StatusCode::Unreachable);
        continue;
      }
      RouteResult got = router.optimal_window(s, d, L, R, allow_wait, wait_origin,
                                              false, 0);
      CHECK(got.ok());
      CHECK_NEAR(got.duration, orac, 1e-7);
      CHECK(got.departure >= L - 1e-9 && got.departure <= R + 1e-9);
      QueryRequest wq;
      wq.src = s; wq.dst = d; wq.type = QueryType::OptimalWindow; wq.t0 = L; wq.t1 = R;
      wq.allow_wait = allow_wait; wq.wait_at_origin = wait_origin;
      VerifyReport vr = verify_route(net, wq, got, 1e-7);
      CHECK(vr.feasible);
      // Re-evaluate J at the reported x with the scalar engine: must match.
      RouteResult re = router.earliest_exact(s, d, got.departure, allow_wait,
                                             wait_origin, false, 0);
      CHECK(re.ok());
      CHECK_NEAR(re.duration, got.duration, 1e-7);
    }
  }
}

static void test_io_roundtrip() {
  Network net = build_network(5, {TArc{0, 1, {0, 5, 10}, {2, 1, 3}},
                                  TArc{1, 2, {0, 10}, {4, 4}},
                                  TArc{2, 4, {1, 2, 3, 4}, {1, 0.2, 0.2, 2}},
                                  TArc{4, 3, {0, 100}, {10, 1}},
                                  TArc{3, 0, {0, 7}, {3, 3}}});
  const char *tmp = std::getenv("TMPDIR");
  std::string dir = tmp ? tmp : ".";
  std::string txt = dir + "/tdr_test_net.txt";
  std::string bin = dir + "/tdr_test_net.bin";
  Error err;
  CHECK(save_text_network_file(net, txt, err));
  Network t2;
  CHECK(load_text_network_file(txt, t2, err));
  CHECK(t2.n == net.n && t2.m == net.m);
  CHECK(t2.bp_t.size() == net.bp_t.size());
  Router r1(t2);
  RouteResult a = r1.earliest_exact(0, 3, 0.0, true, true, false, 0);
  CHECK(a.ok());

  CHECK(save_binary_network_file(net, bin, err));
  Network b2;
  CHECK(load_binary_network_file(bin, b2, err));
  Router r2(b2);
  RouteResult b = r2.earliest_exact(0, 3, 0.0, true, true, false, 0);
  CHECK(b.ok());
  CHECK_NEAR(b.arrival, a.arrival, 1e-12);

  std::string qtext = "E 0 3 0\nO 0 3 0 50\n";
  std::vector<QueryRequest> qs;
  CHECK(load_queries_text(qtext, qs, err));
  CHECK(qs.size() == 2);
  CHECK(qs[0].type == QueryType::ExactDeparture);
  CHECK(qs[1].type == QueryType::OptimalWindow);
  std::remove(txt.c_str());
  std::remove(bin.c_str());
}

static void test_c_api() {
  const char *tmp = std::getenv("TMPDIR");
  std::string dir = tmp ? tmp : ".";
  std::string path = dir + "/tdr_c_api_net.txt";
  Network net = build_network(2, {TArc{0, 1, {0, 100, 200}, {1000, 1000, 1}}});
  Error err;
  CHECK(save_text_network_file(net, path, err));
  char eb[256] = {};
  tdr_router *h = tdr_router_load(path.c_str(), eb, sizeof(eb));
  CHECK(h != nullptr);
  if (h) {
    double arr = -1, dur = -1, x = -1, wdur = -1;
    char json[4096];
    int rc = tdr_earliest(h, 0, 1, 0.0, &arr, &dur, json, sizeof(json));
    CHECK(rc == 0);
    CHECK_NEAR(arr, 201.0, 1e-9);
    CHECK(std::strstr(json, "\"path\"") != nullptr);
    rc = tdr_optimal(h, 0, 1, 0.0, 200.0, &x, &wdur, json, sizeof(json));
    CHECK(rc == 0);
    CHECK_NEAR(wdur, 1.0, 1e-8);
    CHECK_NEAR(x, 200.0, 1e-8);
    char *batch = tdr_batch_text_alloc(h, "E 0 1 0\nO 0 1 0 200\n", 20);
    CHECK(batch != nullptr);
    if (batch) { CHECK(batch[0] == '['); tdr_free(batch); }
    tdr_router_destroy(h);
  }
  std::remove(path.c_str());
  CHECK(std::strcmp(tdr_version(), "tdr-1.0.0") == 0);
}

static void test_bench_small() {
  GenConfig cfg;
  cfg.n = 4000; cfg.m = 12000; cfg.queries = 120; cfg.interval_fraction = 0.4;
  cfg.landmarks = 4; cfg.seed = 999;
  BenchReport rep = run_benchmark(cfg, true, true);
  CHECK(rep.n == 4000);
  CHECK(rep.m == 12000);
  CHECK(rep.breakpoints >= static_cast<std::uint64_t>(12000) * 6);
  CHECK(rep.queries == 120);
  CHECK(rep.correctness_ok);
  CHECK(rep.max_astar_vs_dijkstra_err < 1e-6);
  CHECK(rep.max_naive_vs_router_err < 1e-6);
  CHECK(rep.batch_ms > 0.0);
  CHECK(rep.peak_rss_mb > 0.0);
}

static void test_window_fast_vs_pl() {
  // The large-network fast policy optimizer must agree with the exact PL
  // function solver on medium random graphs (n > 64 uses the fast path).
  for (int iter = 0; iter < 24; ++iter) {
    const std::uint32_t n = static_cast<std::uint32_t>(70 + ru(90));
    const std::uint32_t m = n + static_cast<std::uint32_t>(ru(3 * n));
    std::vector<TArc> arcs;
    for (std::uint32_t e = 0; e < m; ++e) {
      TArc a;
      a.u = ru(n); a.v = ru(n);
      const std::uint32_t k = 1 + ru(5);
      std::vector<double> tt;
      for (std::uint32_t j = 0; j < k; ++j) tt.push_back(rr(0.0, 100.0));
      std::sort(tt.begin(), tt.end());
      tt.erase(std::unique(tt.begin(), tt.end()), tt.end());
      for (std::size_t j = 1; j < tt.size(); ++j)
        if (!(tt[j] > tt[j - 1])) tt[j] = tt[j - 1] + 0.01;
      a.t = tt;
      for (std::size_t j = 0; j < tt.size(); ++j) a.tau.push_back(rr(0.2, 60.0));
      arcs.push_back(std::move(a));
    }
    Network net = build_network(n, arcs);
    Router router(net);
    router.build_landmarks(8);
    for (int q = 0; q < 2; ++q) {
      const std::uint32_t s = ru(n), d = ru(n);
      double L = rr(0.0, 60.0);
      double R = L + rr(1.0, 25.0);
      QueryRequest qf;
      qf.src = s; qf.dst = d; qf.type = QueryType::OptimalWindow;
      qf.t0 = L; qf.t1 = R; qf.landmark_count = 8;
      RouteResult fast = router.answer(qf);
      QueryRequest qp = qf;
      qp.use_pl_solver = true;
      RouteResult pl = router.answer(qp);
      if (!fast.ok() || !pl.ok()) {
        CHECK(fast.status == pl.status);
        continue;
      }
      const double tol = 1e-6 * std::max(1.0, std::fabs(pl.duration));
      CHECK_NEAR(fast.duration, pl.duration, tol);
      VerifyReport vr = verify_route(net, qf, fast, 1e-8);
      CHECK(vr.feasible);
      if (std::fabs(fast.duration - pl.duration) > tol) {
        std::fprintf(stderr, "[FAST_VS_PL] iter=%d s=%u d=%u L=%.3f R=%.3f fast=%.12g pl=%.12g\n",
                     iter, s, d, L, R, fast.duration, pl.duration);
      }
    }
  }
}

int main() {
  std::fprintf(stderr, "[test] envelope_hand...\n"); std::fflush(stderr);
  test_envelope_hand();
  std::fprintf(stderr, "[test] validation...\n"); std::fflush(stderr);
  test_validation();
  std::fprintf(stderr, "[test] random scalar/window...\n"); std::fflush(stderr);
  test_random_scalar_and_window();
  std::fprintf(stderr, "[test] io roundtrip...\n"); std::fflush(stderr);
  test_io_roundtrip();
  std::fprintf(stderr, "[test] c api...\n"); std::fflush(stderr);
  test_c_api();
  std::fprintf(stderr, "[test] bench small...\n"); std::fflush(stderr);
  test_bench_small();
  std::fprintf(stderr, "[test] window fast-vs-pl...\n"); std::fflush(stderr);
  test_window_fast_vs_pl();
  std::fprintf(stderr, "[test] done\n"); std::fflush(stderr);
  std::printf("\ntdr tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
