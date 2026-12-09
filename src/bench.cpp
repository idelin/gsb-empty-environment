#include "tdr/tdr.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <queue>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace tdr {

namespace {

uint64_t splitmix64(uint64_t &state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

uint64_t hash64(uint64_t x) {
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed) {}
  uint64_t next() { return splitmix64(s); }
  double uniform01() { return static_cast<double>(next() >> 11) / static_cast<double>(1ULL << 53); }
  uint32_t range_u32(uint32_t lo, uint32_t hi_inclusive) {
    if (hi_inclusive <= lo) return lo;
    return lo + static_cast<uint32_t>(next() % static_cast<uint64_t>(hi_inclusive - lo + 1));
  }
  double range_double(double lo, double hi) { return lo + uniform01() * (hi - lo); }
};

// Strictly increasing knot times with dense clusters around rush peaks.
std::vector<double> make_knot_times(uint32_t k, Rng &rng, double horizon) {
  std::vector<double> t;
  t.reserve(k + 4);
  for (uint32_t j = 0; j < k; ++j)
    t.push_back(horizon * (static_cast<double>(j) + 0.05 + 0.9 * rng.uniform01()) /
                static_cast<double>(k));
  const double centers[2] = {9.0 * 3600.0, 17.0 * 3600.0};
  const double pc = centers[rng.range_u32(0, 1)] + rng.range_double(-1800.0, 1800.0);
  const double half_w = rng.range_double(120.0, 700.0);
  const uint32_t clustered = (k * 2) / 3;
  for (uint32_t j = 0; j < clustered; ++j)
    t.push_back(pc + rng.range_double(-half_w, half_w));
  std::sort(t.begin(), t.end());
  t.erase(std::unique(t.begin(), t.end()), t.end());
  for (std::size_t i = 1; i < t.size(); ++i) {
    if (!(t[i] > t[i - 1])) t[i] = t[i - 1] + 1.0;
    if (t[i] < 0.0) t[i] = 0.0;
    if (t[i] > horizon) t[i] = horizon;
  }
  if (t.front() < 0.0) t.front() = 0.0;
  return t;
}

// Build a non-negative continuous PL travel-time profile for one arc.
std::vector<double> make_tau_values(const std::vector<double> &t, double free_time,
                                     bool nonfifo, Rng &rng) {
  const std::size_t k = t.size();
  std::vector<double> tau(k);
  const double c1 = rng.range_double(0.0, 86400.0);
  const double c2 = rng.range_double(0.0, 86400.0);
  const double w1 = rng.range_double(900.0, 4000.0);
  const double w2 = rng.range_double(900.0, 4000.0);
  const double amp = rng.range_double(0.6, 3.2);
  double walk = rng.range_double(0.0, 0.6);
  for (std::size_t j = 0; j < k; ++j) {
    walk = 0.85 * walk + 0.15 * rng.uniform01();
    const double g1 = std::exp(-((t[j] - c1) * (t[j] - c1)) / (2.0 * w1 * w1));
    const double g2 = std::exp(-((t[j] - c2) * (t[j] - c2)) / (2.0 * w2 * w2));
    double v = free_time * (0.7 + amp * (0.8 * g1 + 0.8 * g2) + 0.5 * walk +
                            0.25 * rng.uniform01());
    tau[j] = std::max(0.5, v);
  }
  if (nonfifo && k >= 2) {
    // Inject a steep recovery on the tightest segment: travel time drops
    // faster than the clock advances, producing late-depart-early-arrival.
    std::size_t best = 0;
    double best_dt = std::numeric_limits<double>::infinity();
    for (std::size_t j = 0; j + 1 < k; ++j) {
      const double dt = t[j + 1] - t[j];
      if (dt < best_dt) { best_dt = dt; best = j; }
    }
    const double low = std::max(0.5, tau[best + 1] * 0.5);
    tau[best + 1] = low;
    tau[best] = low + best_dt + rng.range_double(20.0, 300.0);
  }
  return tau;
}

} // namespace

BenchWorkload generate_city_workload(const GenConfig &cfg) {
  BenchWorkload wl;
  Network &net = wl.net;
  Rng rng(cfg.seed);

  // Choose a square-ish grid divisor W*H == n when possible.
  std::uint32_t n = cfg.n;
  std::uint32_t W = static_cast<std::uint32_t>(std::sqrt(static_cast<double>(n)));
  while (W > 1 && n % W != 0) --W;
  std::uint32_t H = n / W;
  if (W * H != n) { W = 1; H = n; }

  const double horizon = cfg.horizon;
  const double grid_p = (n >= 100000) ? 0.68 : 0.55;

  // Planar grid coordinates: one cell = 100 m. These drive the admissible
  // coordinate heuristic in the Router.
  net.coord_x.resize(n);
  net.coord_y.resize(n);
  for (std::uint32_t id = 0; id < n; ++id) {
    net.coord_x[id] = static_cast<double>(id % W) * 100.0;
    net.coord_y[id] = static_cast<double>(id / W) * 100.0;
  }

  std::vector<std::uint32_t> tails;
  tails.reserve(cfg.m);
  net.out_to.reserve(cfg.m);
  net.bp0.reserve(cfg.m);
  net.bpk.reserve(cfg.m);
  net.bp_t.reserve(static_cast<size_t>(cfg.m) * 12);
  net.bp_tau.reserve(static_cast<size_t>(cfg.m) * 12);

  auto add_arc = [&](std::uint32_t u, std::uint32_t v, double free_time,
                     bool nonfifo) {
    // make_knot_times emits k base knots plus a dense peak cluster (~2k/3),
    // so k in [5,10] yields ~11-16 knots/arc and about 8-9M total points.
    const std::uint32_t k = rng.range_u32(5, 10);
    std::vector<double> tt = make_knot_times(k, rng, horizon);
    std::vector<double> uu = make_tau_values(tt, free_time, nonfifo, rng);
    // Physical floor: no arc is faster than a 40 m/s cap over its geometric
    // length, keeping the data-derived coordinate heuristic strong.
    const double len = std::hypot(net.coord_x[v] - net.coord_x[u],
                                  net.coord_y[v] - net.coord_y[u]);
    if (len > 0.0) {
      const double floor_tau = len / 40.0;
      for (double &tv : uu) tv = std::max(tv, floor_tau);
    }
    const std::uint32_t arc = static_cast<std::uint32_t>(tails.size());
    tails.push_back(u);
    net.out_to.push_back(v);
    net.bp0.push_back(static_cast<std::uint32_t>(net.bp_t.size()));
    net.bpk.push_back(static_cast<std::uint32_t>(tt.size()));
    for (std::size_t j = 0; j < tt.size(); ++j) {
      net.bp_t.push_back(tt[j]);
      net.bp_tau.push_back(uu[j]);
    }
    (void)arc;
  };

  // Bidirectional-ish sparse grid: each undirected adjacency is included with
  // probability grid_p and then both directed arcs are emitted.
  for (std::uint32_t y = 0; y < H; ++y) {
    for (std::uint32_t x = 0; x < W; ++x) {
      const std::uint32_t u = y * W + x;
      if (x + 1 < W) {
        const std::uint64_t h = hash64(
            rng.s ^ (static_cast<std::uint64_t>(u) * 0x9e3779b97f4a7c15ULL) ^
            0x12345);
        if ((h % 1000) < static_cast<std::uint64_t>(grid_p * 1000.0)) {
          const std::uint32_t v = u + 1;
          const double free = rng.range_double(3.0, 14.0);
          add_arc(u, v, free, rng.uniform01() < 0.12);
          add_arc(v, u, free * rng.range_double(0.9, 1.1), rng.uniform01() < 0.12);
        }
      }
      if (y + 1 < H) {
        const std::uint64_t h = hash64(
            rng.s ^ (static_cast<std::uint64_t>(u) * 0xbf58476d1ce4e5b9ULL) ^
            0x6789a);
        if ((h % 1000) < static_cast<std::uint64_t>(grid_p * 1000.0)) {
          const std::uint32_t v = u + W;
          const double free = rng.range_double(3.0, 14.0);
          add_arc(u, v, free, rng.uniform01() < 0.12);
          add_arc(v, u, free * rng.range_double(0.9, 1.1), rng.uniform01() < 0.12);
        }
      }
    }
  }

  // Fill to exactly M with long-range / random directed arcs (highways).
  while (tails.size() < cfg.m) {
    std::uint32_t u = rng.range_u32(0, n - 1);
    std::uint32_t v = rng.range_u32(0, n - 1);
    if (u == v) v = (v + 1) % n;
    const double len = std::hypot(net.coord_x[v] - net.coord_x[u],
                                  net.coord_y[v] - net.coord_y[u]);
    const double speed = rng.range_double(20.0, 35.0); // m/s highway speed
    const double free = std::max(10.0, len / speed);
    add_arc(u, v, free, rng.uniform01() < 0.10);
  }

  net.n = n;
  net.m = static_cast<std::uint32_t>(tails.size());
  std::vector<std::uint32_t> deg(n, 0);
  for (std::uint32_t u : tails) ++deg[u];
  net.out_off.assign(n + 1, 0);
  for (std::uint32_t u = 0; u < n; ++u) net.out_off[u + 1] = net.out_off[u] + deg[u];
  net.out_arc.resize(net.m);
  std::vector<std::uint32_t> cursor = net.out_off;
  for (std::uint32_t e = 0; e < net.m; ++e)
    net.out_arc[cursor[tails[e]]++] = e;
  net.wait_ok.assign(n, 1);

  Error err;
  if (!net.finalize(err)) {
    std::fprintf(stderr, "generator finalize failed: %s\n", err.message.c_str());
    std::abort();
  }
  wl.total_breakpoints = net.bp_t.size();

  // Largest SCC for guaranteed-reachable query endpoints.
  std::vector<std::uint32_t> tail_map = tails; // arc id -> tail
  std::vector<std::uint32_t> indeg(n, 0);
  for (std::uint32_t e = 0; e < net.m; ++e) ++indeg[net.out_to[e]];
  std::vector<std::uint32_t> rev_off(n + 1, 0);
  for (std::uint32_t v = 0; v < n; ++v) rev_off[v + 1] = rev_off[v] + indeg[v];
  std::vector<std::uint32_t> rev_arc(net.m);
  std::vector<std::uint32_t> rcursor = rev_off;
  for (std::uint32_t e = 0; e < net.m; ++e)
    rev_arc[rcursor[net.out_to[e]]++] = e;

  std::vector<unsigned char> vis(n, 0);
  std::vector<std::uint32_t> order;
  order.reserve(n);
  struct Frame { std::uint32_t v; std::uint32_t next; };
  std::vector<Frame> st;
  st.reserve(n);
  for (std::uint32_t s = 0; s < n; ++s) {
    if (vis[s]) continue;
    vis[s] = 1;
    st.push_back({s, net.out_off[s]});
    while (!st.empty()) {
      Frame &f = st.back();
      const std::uint32_t u = f.v;
      if (f.next < net.out_off[u + 1]) {
        const std::uint32_t e = net.out_arc[f.next++];
        const std::uint32_t w = net.out_to[e];
        if (!vis[w]) { vis[w] = 1; st.push_back({w, net.out_off[w]}); }
      } else { order.push_back(u); st.pop_back(); }
    }
  }

  std::vector<std::int32_t> comp(n, -1);
  std::vector<std::uint32_t> comp_size;
  std::vector<std::uint32_t> dfs;
  dfs.reserve(n);
  std::vector<std::uint32_t> best_scc;
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    const std::uint32_t s = *it;
    if (comp[s] != -1) continue;
    const std::int32_t cid = static_cast<std::int32_t>(comp_size.size());
    comp_size.push_back(0);
    std::vector<std::uint32_t> members;
    dfs.clear();
    dfs.push_back(s);
    comp[s] = cid;
    while (!dfs.empty()) {
      const std::uint32_t v = dfs.back();
      dfs.pop_back();
      ++comp_size[cid];
      members.push_back(v);
      for (std::uint32_t k = rev_off[v]; k < rev_off[v + 1]; ++k) {
        const std::uint32_t e = rev_arc[k];
        const std::uint32_t u = tail_map[e];
        if (comp[u] == -1) { comp[u] = cid; dfs.push_back(u); }
      }
    }
    if (members.size() > best_scc.size()) best_scc = std::move(members);
  }

  const double peak_centers[2] = {9.0 * 3600.0, 17.0 * 3600.0};
  std::vector<unsigned char> in_scc(n, 0);
  for (std::uint32_t v : best_scc) in_scc[v] = 1;
  auto sample_pair = [&](std::uint32_t &s, std::uint32_t &d) {
    for (int attempt = 0; attempt < 10; ++attempt) {
      s = best_scc[rng.next() % best_scc.size()];
      if (rng.uniform01() < cfg.local_fraction && W > 1) {
        const int sx = static_cast<int>(s % W);
        const int sy = static_cast<int>(s / W);
        const int rad = static_cast<int>(cfg.local_radius);
        const int dx = static_cast<int>(rng.next() % static_cast<std::uint64_t>(2 * rad + 1)) - rad;
        const int dy = static_cast<int>(rng.next() % static_cast<std::uint64_t>(2 * rad + 1)) - rad;
        const int tx = std::max(0, std::min<int>(static_cast<int>(W) - 1, sx + dx));
        const int ty = std::max(0, std::min<int>(static_cast<int>(H) - 1, sy + dy));
        d = static_cast<std::uint32_t>(ty) * W + tx;
        if (d != s && in_scc[d]) return;
      } else {
        d = best_scc[rng.next() % best_scc.size()];
        if (d != s) return;
      }
    }
    s = best_scc.front();
    d = best_scc.size() > 1 ? best_scc[1] : s;
  };
  wl.queries.reserve(cfg.queries);
  for (std::uint32_t qi = 0; qi < cfg.queries; ++qi) {
    QueryRequest q;
    sample_pair(q.src, q.dst);
    q.use_astar = true;
    q.landmark_count = static_cast<int>(cfg.landmarks);
    q.allow_wait = true;
    q.wait_at_origin = true;
    if (rng.uniform01() < cfg.interval_fraction) {
      q.type = QueryType::OptimalWindow;
      const double pc = peak_centers[rng.range_u32(0, 1)];
      const double width = rng.range_double(300.0, 3600.0);
      double lo = pc + rng.range_double(-1800.0, 1200.0) - width * 0.25;
      lo = std::max(0.0, std::min(lo, horizon - width));
      q.t0 = lo;
      q.t1 = lo + width;
    } else {
      q.type = QueryType::ExactDeparture;
      if (rng.uniform01() < 0.72) {
        const double pc = peak_centers[rng.range_u32(0, 1)];
        q.t0 = std::max(0.0, std::min(horizon, pc + rng.range_double(-3600.0, 3600.0)));
      } else {
        q.t0 = rng.range_double(0.0, horizon);
      }
    }
    wl.queries.push_back(q);
  }
  return wl;
}

namespace {

// Conventional reference envelope: enumerate d plus every breakpoint at or
// after d (a linear PL attains its segment minimum at intersection
// endpoints). O(K) per relaxation, deliberately simple.
void naive_envelope(const Network &net, std::uint32_t arc, double d,
                    bool allow_wait, double &arrival, double &depart) {
  if (!allow_wait) { depart = d; arrival = d + net.tau_at(arc, d); return; }
  const std::uint32_t p0 = net.bp0[arc];
  const std::uint32_t k = net.bpk[arc];
  double best_arr = d + net.tau_at(arc, d);
  double best_dep = d;
  for (std::uint32_t j = 0; j < k; ++j) {
    const double t = net.bp_t[p0 + j];
    if (t + 1e-12 < d) continue;
    const double arr = t + net.bp_tau[p0 + j];
    if (arr < best_arr || (arr == best_arr && t < best_dep)) {
      best_arr = arr;
      best_dep = t;
    }
  }
  arrival = best_arr;
  depart = best_dep;
}

RouteResult naive_one(const Network &net, const QueryRequest &q) {
  RouteResult r;
  r.src = q.src; r.dst = q.dst; r.type = QueryType::ExactDeparture;
  r.departure = q.t0;
  if (q.src >= net.n || q.dst >= net.n) { r.status = StatusCode::BadVertex; return r; }
  if (q.src == q.dst) { r.status = StatusCode::Ok; r.arrival = q.t0; r.duration = 0; return r; }
  const double INF = std::numeric_limits<double>::infinity();
  std::vector<double> dist(net.n, INF);
  using E = std::pair<double, std::uint32_t>;
  std::priority_queue<E, std::vector<E>, std::greater<E>> pq;
  dist[q.src] = q.t0;
  pq.push({q.t0, q.src});
  std::uint64_t settled = 0, relax = 0;
  bool found = false;
  while (!pq.empty()) {
    auto [du, u] = pq.top();
    pq.pop();
    if (du != dist[u]) continue;
    ++settled;
    if (u == q.dst) { found = true; break; }
    const bool wait_here = q.allow_wait && net.wait_ok[u];
    const bool is_source = (u == q.src);
    for (std::uint32_t kk = net.out_off[u]; kk < net.out_off[u + 1]; ++kk) {
      const std::uint32_t arc = net.out_arc[kk];
      const std::uint32_t w = net.out_to[arc];
      ++relax;
      double arr, dep;
      if (is_source && !q.wait_at_origin) {
        dep = q.t0; arr = q.t0 + net.tau_at(arc, q.t0);
      } else {
        naive_envelope(net, arc, du, wait_here, arr, dep);
      }
      (void)dep;
      if (arr < dist[w]) { dist[w] = arr; pq.push({arr, w}); }
    }
  }
  r.settled = settled; r.relaxations = relax;
  if (!found) { r.status = StatusCode::Unreachable; return r; }
  r.status = StatusCode::Ok;
  r.arrival = dist[q.dst];
  r.duration = dist[q.dst] - q.t0;
  return r;
}

} // namespace

std::vector<RouteResult> naive_batch(const Network &net,
                                     const std::vector<QueryRequest> &reqs) {
  std::vector<RouteResult> out;
  out.reserve(reqs.size());
  for (const QueryRequest &q : reqs) {
    QueryRequest qe = q;
    if (q.type == QueryType::OptimalWindow) {
      // Conventional scalar reference answers the window at its lower bound
      // for timing purposes; correctness cross-checks use exact queries.
      qe.type = QueryType::ExactDeparture;
      qe.t0 = q.t0;
    }
    out.push_back(naive_one(net, qe));
  }
  return out;
}

BenchReport run_benchmark(const GenConfig &cfg, bool run_naive, bool cross_check) {
  BenchReport rep;
  const double t_gen0 = now_ms();
  BenchWorkload wl = generate_city_workload(cfg);
  rep.generate_ms = now_ms() - t_gen0;
  rep.n = wl.net.n; rep.m = wl.net.m; rep.breakpoints = wl.total_breakpoints;
  rep.queries = static_cast<std::uint32_t>(wl.queries.size());
  for (const auto &q : wl.queries)
    if (q.type == QueryType::OptimalWindow) ++rep.window_queries;
  rep.exact_queries = rep.queries - rep.window_queries;
  std::fprintf(stderr, "[bench] generate done n=%u m=%u P=%llu q=%u (%.1f ms)\n",
               rep.n, rep.m, static_cast<unsigned long long>(rep.breakpoints),
               rep.queries, rep.generate_ms);
  std::fflush(stderr);

  Error ferr;
  const double tf0 = now_ms();
  wl.net.finalize(ferr);
  rep.finalize_ms = now_ms() - tf0;
  std::fprintf(stderr, "[bench] finalize %.1f ms\n", rep.finalize_ms); std::fflush(stderr);

  Router router(wl.net);
  const double tl0 = now_ms();
  router.build_landmarks(static_cast<int>(cfg.landmarks));
  rep.landmark_ms = now_ms() - tl0;
  std::fprintf(stderr, "[bench] landmarks k=%u %.1f ms\n", cfg.landmarks, rep.landmark_ms);
  std::fflush(stderr);

  const double tb0 = now_ms();
  std::vector<RouteResult> results = router.answer_batch(wl.queries);
  rep.batch_ms = now_ms() - tb0;
  rep.per_query_us = rep.batch_ms * 1000.0 / static_cast<double>(rep.queries);
  for (const auto &r : results) {
    rep.total_settled += r.settled;
    rep.total_relax += r.relaxations;
  }
  rep.peak_rss_mb = peak_rss_mb();
  double exact_ms = 0.0, window_ms = 0.0;
  std::uint32_t exact_n = 0, window_n = 0;
  for (std::size_t i = 0; i < results.size(); ++i) {
    if (wl.queries[i].type == QueryType::OptimalWindow) { window_ms += results[i].query_ms; ++window_n; }
    else { exact_ms += results[i].query_ms; ++exact_n; }
  }
  std::fprintf(stderr, "[bench] query-time split exact=%u %.1f ms (avg %.2f us) window=%u %.1f ms (avg %.2f us)\n",
               exact_n, exact_ms, exact_n ? exact_ms * 1000.0 / exact_n : 0.0,
               window_n, window_ms, window_n ? window_ms * 1000.0 / window_n : 0.0);
  std::fflush(stderr);
  std::fprintf(stderr, "[bench] optimized batch %.2f ms (%.1f us/q) settled=%llu relax=%llu rss=%.1f MiB\n",
               rep.batch_ms, rep.per_query_us,
               static_cast<unsigned long long>(rep.total_settled),
               static_cast<unsigned long long>(rep.total_relax), rep.peak_rss_mb);
  std::fflush(stderr);

  // Feasibility replay of every returned route.
  bool verify_ok = true;
  double worst_link = 0.0;
  for (std::size_t i = 0; i < results.size(); ++i) {
    VerifyReport vr = verify_route(wl.net, wl.queries[i], results[i], 1e-8);
    worst_link = std::max(worst_link, vr.max_link_error);
    if (!vr.feasible) {
      verify_ok = false;
      rep.notes = "verify failed at query " + std::to_string(i) + ": " + vr.detail;
      break;
    }
  }
  std::fprintf(stderr, "[bench] verify replay done ok=%d worst_link=%.3e\n",
               verify_ok ? 1 : 0, worst_link); std::fflush(stderr);

  // Pure Dijkstra (A* disabled) over the exact-departure queries for the
  // heuristic cross-check and the no-index timing. Window optimality is
  // covered by the differential PL-oracle tests; running the PL window
  // solver again without landmarks would dominate this comparison.
  std::vector<QueryRequest> exact_reqs;
  std::vector<std::size_t> exact_index;
  exact_reqs.reserve(wl.queries.size());
  exact_index.reserve(wl.queries.size());
  for (std::size_t i = 0; i < wl.queries.size(); ++i) {
    if (wl.queries[i].type != QueryType::ExactDeparture) continue;
    QueryRequest q = wl.queries[i];
    q.use_astar = false;
    q.landmark_count = 0;
    exact_reqs.push_back(q);
    exact_index.push_back(i);
  }
  double max_astar_err = 0.0;
  if (cross_check) {
    Router dijkstra_router(wl.net);
    const double td0 = now_ms();
    std::vector<RouteResult> dij = dijkstra_router.answer_batch(exact_reqs);
    rep.pure_dijkstra_batch_ms = now_ms() - td0;
    std::fprintf(stderr, "[bench] pure-dijkstra exact batch (%zu q) %.2f ms\n",
                 exact_reqs.size(), rep.pure_dijkstra_batch_ms); std::fflush(stderr);
    for (std::size_t j = 0; j < dij.size(); ++j) {
      const std::size_t i = exact_index[j];
      const RouteResult &a = results[i];
      const RouteResult &b = dij[j];
      if (!a.ok() || !b.ok()) {
        if (a.status != b.status) { verify_ok = false; rep.notes = "status mismatch A*/Dijkstra"; }
        continue;
      }
      max_astar_err = std::max(max_astar_err, std::fabs(a.arrival - b.arrival));
    }
  }
  rep.max_astar_vs_dijkstra_err = max_astar_err;
  rep.correctness_ok = verify_ok && (!cross_check || max_astar_err < 1e-6);

  if (run_naive) {
    const double tn0 = now_ms();
    std::vector<RouteResult> naive = naive_batch(wl.net, wl.queries);
    rep.naive_batch_ms = now_ms() - tn0;
    rep.speedup_vs_naive = rep.naive_batch_ms / std::max(1e-9, rep.batch_ms);
    std::fprintf(stderr, "[bench] naive batch %.2f ms speedup=%.1fx\n",
                 rep.naive_batch_ms, rep.speedup_vs_naive); std::fflush(stderr);
    double max_naive_err = 0.0;
    if (cross_check) {
      for (std::size_t i = 0; i < wl.queries.size(); ++i) {
        if (wl.queries[i].type != QueryType::ExactDeparture) continue;
        if (!results[i].ok() || !naive[i].ok()) continue;
        max_naive_err = std::max(max_naive_err,
                                 std::fabs(results[i].arrival - naive[i].arrival));
      }
      rep.max_naive_vs_router_err = max_naive_err;
      if (max_naive_err > 1e-6) rep.correctness_ok = false;
    }
    rep.peak_rss_mb = peak_rss_mb();
  }
  rep.peak_rss_mb = peak_rss_mb();
  return rep;
}

} // namespace tdr
