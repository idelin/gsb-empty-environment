#include "tdr/tdr.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <queue>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <sys/resource.h>
#include <unistd.h>
#else
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#endif

namespace tdr {

std::uint64_t now_ns() {
#if defined(__APPLE__)
  static mach_timebase_info_data_t tb = [] {
    mach_timebase_info_data_t info{};
    mach_timebase_info(&info);
    return info;
  }();
  const std::uint64_t ticks = mach_absolute_time();
  return ticks * tb.numer / tb.denom;
#else
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL + ts.tv_nsec;
#endif
}

double now_ms() { return static_cast<double>(now_ns()) / 1.0e6; }

double peak_rss_mb() {
  rusage ru{};
  if (getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
#if defined(__APPLE__)
  return static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0); // bytes -> MiB
#else
  return static_cast<double>(ru.ru_maxrss) / 1024.0;             // KiB -> MiB
#endif
}

namespace {

inline std::uint64_t bits_of(double x) {
  std::uint64_t b;
  std::memcpy(&b, &x, sizeof(b));
  return b;
}

// Monotone radix heap for non-negative double keys (IEEE bit patterns are
// ordered like the numeric values for finite non-negative doubles). Lazy
// deletion is handled by the caller via per-node labels.
class RadixHeap {
public:
  struct Entry {
    std::uint64_t key;
    std::uint32_t node;
  };

  RadixHeap() : buckets_(65) {}

  void clear() {
    for (auto &b : buckets_) b.clear();
    last_ = 0;
    size_ = 0;
  }
  bool empty() const { return size_ == 0; }
  std::size_t size() const { return size_; }

  void push(std::uint64_t key, std::uint32_t node) {
    const std::uint32_t b = bucket_index(key);
    buckets_[b].push_back({key, node});
    ++size_;
  }

  Entry pop_min() {
    if (buckets_[0].empty()) {
      std::uint32_t i = 1;
      while (i < buckets_.size() && buckets_[i].empty()) ++i;
        if (i >= buckets_.size()) { // defensive fallback (unreachable for a non-empty heap)
          for (std::uint32_t b = 1; b < buckets_.size(); ++b)
            if (!buckets_[b].empty()) { i = b; break; }
        }
      std::uint64_t mk = UINT64_MAX;
      for (const Entry &e : buckets_[i]) mk = std::min(mk, e.key);
      last_ = mk;
      std::vector<Entry> tmp;
      tmp.swap(buckets_[i]);
      for (const Entry &e : tmp) buckets_[bucket_index(e.key)].push_back(e);
    }
    Entry e = buckets_[0].back();
    buckets_[0].pop_back();
    --size_;
    return e;
  }

private:
  std::uint32_t bucket_index(std::uint64_t key) const {
    if (key == last_) return 0;
    const std::uint64_t x = key ^ last_;
    return 64u - static_cast<std::uint32_t>(__builtin_clzll(x)); // 1..64
  }

  std::vector<std::vector<Entry>> buckets_;
  std::uint64_t last_ = 0;
  std::size_t size_ = 0;
};

// Piecewise-linear function y=F(x) on a closed interval, knots sorted by x.
struct PFn {
  std::vector<double> x;
  std::vector<double> y;

  void clear() { x.clear(); y.clear(); }
  bool empty() const { return x.empty(); }
};

double eval_pfn(const PFn &f, double x) {
  const std::size_t k = f.x.size();
  if (k == 0) return 0.0;
  if (x <= f.x.front()) return f.y.front();
  if (x >= f.x.back()) return f.y.back();
  std::size_t lo = 0, hi = k - 1;
  while (hi - lo > 1) {
    std::size_t mid = (lo + hi) >> 1;
    if (f.x[mid] <= x) lo = mid;
    else hi = mid;
  }
  const double span = f.x[lo + 1] - f.x[lo];
  const double q = span > 0.0 ? (x - f.x[lo]) / span : 0.0;
  return std::fma(f.y[lo + 1] - f.y[lo], q, f.y[lo]);
}

void simplify_pfn(PFn &f); // defined below; canonicalises redundant PL knots

// Exact sorted knot x-coordinates of the waiting-envelope operator G_e(d).
// G is the suffix minimum of A(t)=t+tau_e(t); its knots are the arc
// breakpoint times plus interior crossings of a rising segment with a future
// suffix-minimum value.
void envelope_knots(const Network &net, std::uint32_t arc,
                     std::vector<double> &gk) {
  const std::uint32_t p0 = net.bp0[arc];
  const std::uint32_t k = net.bpk[arc];
  const double *tt = net.bp_t.data() + p0;
  const double *uu = net.bp_tau.data() + p0;
  gk.clear();
  if (k == 1) { gk.push_back(tt[0]); return; }
  gk.reserve(2 * k);
  for (std::uint32_t j = 0; j < k; ++j) gk.push_back(tt[j]);
  // Interior crossings on each segment [j,j+1].
  for (std::uint32_t j = 0; j + 1 < k; ++j) {
    const double a_i = tt[j] + uu[j];
    const double a_j = tt[j + 1] + uu[j + 1];
    if (!(a_j > a_i)) continue; // only rising segments can cross a future min
    const std::uint32_t q = net.bp_suf[p0 + j + 1];
    const double fut = net.bp_t[q] + net.bp_tau[q];
    if (fut > a_i && fut < a_j) {
      const double f = (fut - a_i) / (a_j - a_i);
      gk.push_back(tt[j] + f * (tt[j + 1] - tt[j]));
    }
  }
  std::sort(gk.begin(), gk.end());
  gk.erase(std::unique(gk.begin(), gk.end(),
                        [](double a, double b) { return a == b; }),
           gk.end());
}

// H(x) = op_e(F(x)); op is the waiting envelope when use_envelope is true,
// otherwise the raw arc arrival A_e(d)=d+tau_e(d) (no waiting on this arc).
PFn compose_function(const Network &net, std::uint32_t arc, const PFn &f,
                     bool use_envelope, double lo, double hi,
                     std::vector<double> &gk_scratch) {
  PFn h;
  std::vector<double> xs;
  xs.reserve(f.x.size() + net.bpk[arc] * 2 + 4);
  for (double x : f.x) xs.push_back(x);

  if (use_envelope) {
    envelope_knots(net, arc, gk_scratch);
    const std::vector<double> &gk = gk_scratch;
    // Insert preimages F(x)=g for every envelope knot g, segment by segment.
    for (std::size_t seg = 0; seg + 1 < f.x.size(); ++seg) {
      const double x0 = f.x[seg], x1 = f.x[seg + 1];
      const double y0 = f.y[seg], y1 = f.y[seg + 1];
      const double ylo = std::min(y0, y1), yhi = std::max(y0, y1);
      for (double g : gk) {
        if (g < ylo || g > yhi) continue;
        if (y1 == y0) {
          if (g == y0) xs.push_back(x0);
          continue;
        }
        const double q = (g - y0) / (y1 - y0);
        if (q >= 0.0 && q <= 1.0) xs.push_back(x0 + q * (x1 - x0));
      }
    }
  } else {
    // Raw A_e has knots only at the arc breakpoint times.
    const std::uint32_t p0 = net.bp0[arc];
    const std::uint32_t kk = net.bpk[arc];
    for (std::uint32_t j = 0; j < kk; ++j) {
      const double g = net.bp_t[p0 + j];
      for (std::size_t seg = 0; seg + 1 < f.x.size(); ++seg) {
        const double y0 = f.y[seg], y1 = f.y[seg + 1];
        const double ylo = std::min(y0, y1), yhi = std::max(y0, y1);
        if (g < ylo || g > yhi) continue;
        if (y1 == y0) {
          if (g == y0) xs.push_back(f.x[seg]);
          continue;
        }
        const double q = (g - y0) / (y1 - y0);
        if (q >= 0.0 && q <= 1.0) xs.push_back(f.x[seg] + q * (f.x[seg + 1] - f.x[seg]));
      }
    }
  }

  xs.push_back(lo);
  xs.push_back(hi);
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end(),
                      [](double a, double b) { return a == b; }),
           xs.end());
  // Guard against any out-of-domain insertion rounding.
  std::vector<double> cx;
  cx.reserve(xs.size());
  for (double x : xs) {
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    if (cx.empty() || x != cx.back()) cx.push_back(x);
  }

  h.x.resize(cx.size());
  h.y.resize(cx.size());
  for (std::size_t i = 0; i < cx.size(); ++i) {
    const double fx = eval_pfn(f, cx[i]);
    double arr, dep;
    if (use_envelope) net.envelope(arc, fx, true, arr, dep);
    else arr = fx + net.tau_at(arc, fx);
    h.x[i] = cx[i];
    h.y[i] = arr;
  }
  simplify_pfn(h);
  return h;
}

// Pointwise lower envelope min(a,b) on [lo,hi], returning an exact PL list.
PFn pointwise_min(const PFn &a, const PFn &b, double lo, double hi) {
  std::vector<double> xs;
  xs.reserve(a.x.size() + b.x.size() + 8);
  xs.insert(xs.end(), a.x.begin(), a.x.end());
  xs.insert(xs.end(), b.x.begin(), b.x.end());
  xs.push_back(lo);
  xs.push_back(hi);
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end(),
                      [](double x, double y) { return x == y; }),
           xs.end());
  std::vector<double> knots;
  knots.reserve(xs.size() + 4);
  for (std::size_t i = 0; i < xs.size(); ++i) {
    const double u = xs[i];
    if (knots.empty() || u != knots.back()) knots.push_back(u);
    if (i + 1 == xs.size()) break;
    const double v = xs[i + 1];
    const double du = eval_pfn(a, u) - eval_pfn(b, u);
    const double dv = eval_pfn(a, v) - eval_pfn(b, v);
    if ((du < 0.0 && dv > 0.0) || (du > 0.0 && dv < 0.0)) {
      const double root = u + (v - u) * du / (du - dv);
      if (root > u && root < v) knots.push_back(root);
    }
  }
  std::sort(knots.begin(), knots.end());
  knots.erase(std::unique(knots.begin(), knots.end(),
                         [](double x, double y) { return x == y; }),
              knots.end());
  PFn out;
  out.x = std::move(knots);
  out.y.resize(out.x.size());
  for (std::size_t i = 0; i < out.x.size(); ++i)
    out.y[i] = std::min(eval_pfn(a, out.x[i]), eval_pfn(b, out.x[i]));
  simplify_pfn(out);
  return out;
}

// Remove interior knots that are redundant (the middle point lies on the
// chord between its neighbours within a few ulps). Real slope changes have
// residuals far above this threshold; collinear knots only cause representation
// churn in cyclic propagation.
void simplify_pfn(PFn &f) {
  if (f.x.size() < 3) return;
  const double eps = std::numeric_limits<double>::epsilon();
  std::vector<double> sx, sy;
  sx.reserve(f.x.size());
  sy.reserve(f.y.size());
  for (std::size_t i = 0; i < f.x.size(); ++i) {
    while (sx.size() >= 2) {
      const double x0 = sx[sx.size() - 2], y0 = sy[sy.size() - 2];
      const double x1 = sx.back(), y1 = sy.back();
      const double x2 = f.x[i], y2 = f.y[i];
      const double dx = x2 - x0;
      if (!(dx > 0.0)) break;
      const double t = (x1 - x0) / dx;
      const double y_chord = y0 + (y2 - y0) * t;
      const double scale =
          std::max({1.0, std::fabs(y0), std::fabs(y1), std::fabs(y2)});
      if (std::fabs(y1 - y_chord) <= 16.0 * eps * scale) {
        sx.pop_back();
        sy.pop_back();
      } else {
        break;
      }
    }
    sx.push_back(f.x[i]);
    sy.push_back(f.y[i]);
  }
  f.x.swap(sx);
  f.y.swap(sy);
}

// Largest amount by which neu lies below old across the union of their knots
// (the difference of two PL functions is linear between union knots).
double function_gain(const PFn &oldf, const PFn &neu) {
  double gain = 0.0;
  auto consider = [&](double x) {
    gain = std::max(gain, eval_pfn(oldf, x) - eval_pfn(neu, x));
  };
  for (double x : oldf.x) consider(x);
  for (double x : neu.x) consider(x);
  return gain;
}

double improvement_tol(const PFn &f) {
  double scale = 1.0;
  for (double y : f.y) scale = std::max(scale, std::fabs(y));
  return 16.0 * std::numeric_limits<double>::epsilon() * scale;
}

} // namespace

// --------------------------------- Router ---------------------------------

struct Router::Impl {
  const Network &net;

  std::vector<std::uint32_t> arc_tail; // indexed by arc id
  std::vector<std::uint32_t> rev_off;  // reverse CSR over arc ids
  std::vector<std::uint32_t> rev_arc;

  int lm_built = 0;
  std::vector<double> ld_from; // size K*n: landmark -> v static distance
  std::vector<double> ld_to;   // size K*n: v -> landmark static distance
  std::vector<std::uint32_t> lm_ids;

  // Scalar search work state (reused across queries).
  std::vector<double> dist;
  std::vector<std::uint64_t> tag;
  std::vector<std::int32_t> pred_arc;
  std::vector<double> pred_dep;
  std::vector<double> hcache;
  std::vector<std::uint64_t> htag;
  std::uint64_t epoch = 0;
  RadixHeap heap;

  // Window function propagation state.
  std::vector<PFn> fns;
  std::vector<std::uint64_t> fn_tag;
  std::vector<std::uint64_t> q_tag;
  std::vector<std::uint32_t> queue_buf;
  std::vector<double> env_scratch;
  std::uint64_t fn_epoch = 0;

  // Label-correcting fallback for no-wait + raw non-FIFO relaxations, where
  // Dijkstra label-setting is not valid.
  std::vector<std::uint32_t> lc_queue;
  std::vector<std::uint64_t> lc_qtag;
  bool lc_global = false;

  explicit Impl(const Network &n) : net(n) { build_topology(); resize_work(); }

  void build_topology() {
    const std::uint32_t n = net.n, m = net.m;
    arc_tail.assign(m, 0);
    for (std::uint32_t u = 0; u < n; ++u)
      for (std::uint32_t k = net.out_off[u]; k < net.out_off[u + 1]; ++k)
        arc_tail[net.out_arc[k]] = u;
    std::vector<std::uint32_t> indeg(n, 0);
    for (std::uint32_t e = 0; e < m; ++e) ++indeg[net.out_to[e]];
    rev_off.assign(n + 1, 0);
    for (std::uint32_t v = 0; v < n; ++v) rev_off[v + 1] = rev_off[v] + indeg[v];
    rev_arc.resize(m);
    std::vector<std::uint32_t> cur = rev_off;
    for (std::uint32_t e = 0; e < m; ++e)
      rev_arc[cur[net.out_to[e]]++] = e;
  }

  void resize_work() {
    const std::uint32_t n = net.n;
    dist.assign(n, 0.0);
    tag.assign(n, 0);
    pred_arc.assign(n, -1);
    pred_dep.assign(n, 0.0);
    hcache.assign(n, 0.0);
    htag.assign(n, 0);
    fns.resize(n);
    fn_tag.assign(n, 0);
    q_tag.assign(n, 0);
    lc_qtag.assign(n, 0);
    if (!net.arc_raw_nonfifo.empty()) {
      for (std::uint32_t u = 0; u < n; ++u) {
        if (net.wait_ok[u]) continue;
        for (std::uint32_t kk = net.out_off[u]; kk < net.out_off[u + 1]; ++kk) {
          if (net.arc_raw_nonfifo[net.out_arc[kk]]) { lc_global = true; break; }
        }
        if (lc_global) break;
      }
    }
  }

  static std::vector<double> static_dijkstra_forward(const Network &net,
                                                     const Impl &self,
                                                     std::uint32_t src) {
    const double INF = std::numeric_limits<double>::infinity();
    std::vector<double> d(net.n, INF);
    using E = std::pair<double, std::uint32_t>;
    std::priority_queue<E, std::vector<E>, std::greater<E>> pq;
    d[src] = 0.0;
    pq.push({0.0, src});
    while (!pq.empty()) {
      auto [du, u] = pq.top();
      pq.pop();
      if (du != d[u]) continue;
      for (std::uint32_t k = net.out_off[u]; k < net.out_off[u + 1]; ++k) {
        const std::uint32_t e = net.out_arc[k];
        const std::uint32_t w = net.out_to[e];
        const double nd = du + net.arc_tau_min[e];
        if (nd < d[w]) { d[w] = nd; pq.push({nd, w}); }
      }
    }
    return d;
  }

  static std::vector<double> static_dijkstra_reverse(const Network &net,
                                                     const Impl &self,
                                                     std::uint32_t src) {
    const double INF = std::numeric_limits<double>::infinity();
    std::vector<double> d(net.n, INF);
    using E = std::pair<double, std::uint32_t>;
    std::priority_queue<E, std::vector<E>, std::greater<E>> pq;
    d[src] = 0.0;
    pq.push({0.0, src});
    while (!pq.empty()) {
      auto [du, v] = pq.top();
      pq.pop();
      if (du != d[v]) continue;
      for (std::uint32_t k = self.rev_off[v]; k < self.rev_off[v + 1]; ++k) {
        const std::uint32_t e = self.rev_arc[k]; // arc e has head == v
        const std::uint32_t u = self.arc_tail[e];
        const double nd = du + net.arc_tau_min[e];
        if (nd < d[u]) { d[u] = nd; pq.push({nd, u}); }
      }
    }
    return d;
  }

  void build_landmarks(int k) {
    k = std::max(0, std::min(32, k));
    if (k <= 0) { lm_built = 0; lm_ids.clear(); ld_from.clear(); ld_to.clear(); return; }
    if (lm_built >= k) return;
    const std::uint32_t n = net.n;
    lm_ids.clear();
    lm_ids.reserve(k);
    std::vector<unsigned char> used(n, 0);
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    auto next_rand = [&]() {
      std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
      return z ^ (z >> 31);
    };
    // Spread landmarks across the vertex-id order (which is spatial order for
    // the city-grid generator) with a small deterministic jitter.
    const std::uint32_t stride = std::max<std::uint32_t>(1, n / static_cast<std::uint32_t>(k));
    for (int l = 0; l < k; ++l) {
      std::uint32_t jitter = static_cast<std::uint32_t>(next_rand() % static_cast<std::uint64_t>(stride + 1));
      std::uint32_t L = (static_cast<std::uint32_t>(l) * stride + jitter) % n;
      std::uint32_t guard = 0;
      while (used[L] && guard++ < n) L = (L + 1) % n;
      used[L] = 1;
      lm_ids.push_back(L);
    }
    ld_from.assign(static_cast<size_t>(k) * n, 0.0);
    ld_to.assign(static_cast<size_t>(k) * n, 0.0);
    for (int l = 0; l < k; ++l) {
      const std::uint32_t L = lm_ids[l];
      std::vector<double> df = static_dijkstra_forward(net, *this, L);
      std::vector<double> dt = static_dijkstra_reverse(net, *this, L);
      std::memcpy(ld_from.data() + static_cast<size_t>(l) * n, df.data(),
                  n * sizeof(double));
      std::memcpy(ld_to.data() + static_cast<size_t>(l) * n, dt.data(),
                  n * sizeof(double));
    }
    lm_built = k;
  }

  double alt_h(std::uint32_t v, std::uint32_t dst, int k) const {
    if (k <= 0 || lm_built == 0) return 0.0;
    k = std::min(k, lm_built);
    const std::uint32_t n = net.n;
    double h = 0.0;
    for (int l = 0; l < k; ++l) {
      const double *to_l = ld_to.data() + static_cast<size_t>(l) * n;
      const double *from_l = ld_from.data() + static_cast<size_t>(l) * n;
      const double dt_dst = to_l[dst];
      const double dt_v = to_l[v];
      if (std::isfinite(dt_dst) && std::isfinite(dt_v))
        h = std::max(h, dt_v - dt_dst);
      const double df_dst = from_l[dst];
      const double df_v = from_l[v];
      if (std::isfinite(df_dst) && std::isfinite(df_v))
        h = std::max(h, df_dst - df_v);
    }
    return h > 0.0 ? h : 0.0;
  }

  RouteResult make_error(const QueryRequest &q, StatusCode code,
                         std::string msg) const {
    RouteResult r;
    r.status = code;
    r.error = std::move(msg);
    r.src = q.src;
    r.dst = q.dst;
    r.type = q.type;
    r.departure = q.t0;
    return r;
  }

  // Exact label-correcting scalar search for the general time-dependent model
  // where some relaxations are raw (possibly non-FIFO) arc functions. Every
  // operator is expansive (f(d) >= d because tau >= 0), so cycles cannot lower
  // a label and the FIFO queue converges. Used only on small / mixed-wait
  // graphs; the hot all-waiting path uses the radix Dijkstra + ALT search.
  RouteResult run_exact_lc(const QueryRequest &q) {
    RouteResult res;
    res.src = q.src;
    res.dst = q.dst;
    res.type = QueryType::ExactDeparture;
    res.departure = q.t0;

    const std::uint64_t ep = ++epoch;
    lc_queue.clear();
    dist[q.src] = q.t0;
    tag[q.src] = ep;
    pred_arc[q.src] = -1;
    pred_dep[q.src] = q.t0;
    lc_qtag[q.src] = ep;
    lc_queue.push_back(q.src);

    std::uint64_t pops = 0, relaxations = 0, pushes = 0;
    std::size_t qh = 0;
    while (qh < lc_queue.size()) {
      const std::uint32_t v = lc_queue[qh++];
      if (qh > (1u << 16) && qh * 2 >= lc_queue.size()) {
        lc_queue.erase(lc_queue.begin(),
                       lc_queue.begin() + static_cast<std::ptrdiff_t>(qh));
        qh = 0;
      }
      lc_qtag[v] = 0;
      if (tag[v] != ep) continue;
      const double dv = dist[v];
      ++pops;
      const bool is_source = (v == q.src);
      const bool wait_here = q.allow_wait && net.wait_ok[v];
      for (std::uint32_t kk = net.out_off[v]; kk < net.out_off[v + 1]; ++kk) {
        const std::uint32_t arc = net.out_arc[kk];
        const std::uint32_t w = net.out_to[arc];
        ++relaxations;
        double arr, dep;
        if (is_source && !q.wait_at_origin) {
          dep = q.t0;
          arr = q.t0 + net.tau_at(arc, q.t0);
        } else {
          net.envelope(arc, dv, wait_here, arr, dep);
        }
        if (!std::isfinite(arr)) continue;
        if (tag[w] != ep || arr < dist[w]) {
          dist[w] = arr;
          tag[w] = ep;
          pred_arc[w] = static_cast<std::int32_t>(arc);
          pred_dep[w] = dep;
          ++pushes;
          if (lc_qtag[w] != ep) {
            lc_qtag[w] = ep;
            lc_queue.push_back(w);
          }
        }
      }
    }

    res.settled = pops;
    res.relaxations = relaxations;
    res.pushes = pushes;
    if (tag[q.dst] != ep)
      return make_error(q, StatusCode::Unreachable,
                         "no directed path from " + std::to_string(q.src) +
                             " to " + std::to_string(q.dst));

    const double dst_arrival = dist[q.dst];
    std::vector<PathStep> steps;
    std::uint32_t v = q.dst;
    while (v != q.src) {
      const std::int32_t ae = pred_arc[v];
      if (ae < 0 || tag[v] != ep)
        return make_error(q, StatusCode::InternalError, "path reconstruction failed");
      const std::uint32_t arc = static_cast<std::uint32_t>(ae);
      const std::uint32_t u = arc_tail[arc];
      const double arrive_v = dist[v];
      const double depart_u = pred_dep[v];
      const double arrive_u = (u == q.src) ? q.t0 : dist[u];
      double wait = depart_u - arrive_u;
      if (wait < 0.0 && wait > -1e-9) wait = 0.0;
      PathStep st;
      st.arc = arc; st.from = u; st.to = v;
      st.depart = depart_u; st.arrive = arrive_v;
      st.wait = wait; st.travel = net.tau_at(arc, depart_u);
      steps.push_back(st);
      v = u;
    }
    std::reverse(steps.begin(), steps.end());
    double wait_sum = 0.0, travel_sum = 0.0;
    res.wait_at_vertex.assign(steps.size() + 1, 0.0);
    for (std::size_t i = 0; i < steps.size(); ++i) {
      wait_sum += steps[i].wait;
      travel_sum += steps[i].travel;
      res.wait_at_vertex[i] = steps[i].wait;
    }
    res.steps = std::move(steps);
    res.arrival = dst_arrival;
    res.duration = dst_arrival - q.t0;
    res.wait_total = wait_sum;
    res.travel_total = travel_sum;
    res.status = StatusCode::Ok;
    return res;
  }

  RouteResult run_exact(const QueryRequest &q) {
    RouteResult res;
    res.src = q.src;
    res.dst = q.dst;
    res.type = QueryType::ExactDeparture;
    res.departure = q.t0;

    if (q.src >= net.n || q.dst >= net.n)
      return make_error(q, StatusCode::BadVertex, "vertex id out of range");
    if (!std::isfinite(q.t0))
      return make_error(q, StatusCode::InvalidArgument, "departure time is not finite");

    if (q.src == q.dst) {
      res.status = StatusCode::Ok;
      res.arrival = q.t0;
      res.duration = 0.0;
      res.wait_at_vertex.assign(1, 0.0);
      return res;
    }

    // Non-FIFO raw relaxations at waiting-disabled vertices break the
    // label-setting proof; use the exact label-correcting search.
    if (!q.allow_wait || lc_global) return run_exact_lc(q);

    int want_k = q.landmark_count < 0 ? lm_built : q.landmark_count;
    if (q.use_astar && want_k > lm_built) build_landmarks(want_k);
    const int k = q.use_astar ? std::min(want_k, lm_built) : 0;

    const std::uint64_t ep = ++epoch;
    heap.clear();
    std::uint64_t settled = 0, relaxations = 0, pushes = 0;
    bool found = false;
    double dst_arrival = 0.0;

    dist[q.src] = q.t0;
    tag[q.src] = ep;
    pred_arc[q.src] = -1;
    pred_dep[q.src] = q.t0;
    const bool have_coord = q.use_astar && net.coord_vmax > 0.0 &&
                            net.coord_x.size() == net.n;
    auto get_h = [&](std::uint32_t v) -> double {
      if (!q.use_astar) return 0.0;
      if (htag[v] != ep) {
        double h = (k > 0) ? alt_h(v, q.dst, k) : 0.0;
        if (have_coord) {
          const double dx = net.coord_x[v] - net.coord_x[q.dst];
          const double dy = net.coord_y[v] - net.coord_y[q.dst];
          h = std::max(h, std::hypot(dx, dy) / net.coord_vmax);
        }
        hcache[v] = h > 0.0 ? h : 0.0;
        htag[v] = ep;
      }
      return hcache[v];
    };
    heap.push(bits_of(q.t0 + get_h(q.src)), q.src);
    ++pushes;

    while (!heap.empty()) {
      const RadixHeap::Entry e = heap.pop_min();
      const std::uint32_t v = e.node;
      if (tag[v] != ep) continue;
      const double dv = dist[v];
      const double fv = dv + get_h(v);
      if (bits_of(fv) != e.key) continue; // stale label
      ++settled;

      if (v == q.dst) {
        found = true;
        dst_arrival = dv;
        break;
      }

      const bool is_source = (v == q.src);
      const bool wait_here = q.allow_wait && net.wait_ok[v];
      for (std::uint32_t kk = net.out_off[v]; kk < net.out_off[v + 1]; ++kk) {
        const std::uint32_t arc = net.out_arc[kk];
        const std::uint32_t w = net.out_to[arc];
        ++relaxations;
        double arr, dep;
        if (is_source && !q.wait_at_origin) {
          dep = q.t0;
          arr = q.t0 + net.tau_at(arc, q.t0);
        } else {
          net.envelope(arc, dv, wait_here, arr, dep);
        }
        if (!std::isfinite(arr)) continue;
        if (tag[w] != ep || arr < dist[w]) {
          dist[w] = arr;
          tag[w] = ep;
          pred_arc[w] = static_cast<std::int32_t>(arc);
          pred_dep[w] = dep;
          const double fw = arr + get_h(w);
          heap.push(bits_of(fw), w);
          ++pushes;
        }
      }
    }

    res.settled = settled;
    res.relaxations = relaxations;
    res.pushes = pushes;

    if (!found)
      return make_error(q, StatusCode::Unreachable,
                         "no directed path from " + std::to_string(q.src) +
                             " to " + std::to_string(q.dst));

    // Reconstruct the predecessor chain.
    std::vector<PathStep> steps;
    std::uint32_t v = q.dst;
    bool chain_ok = true;
    while (v != q.src) {
      const std::int32_t ae = pred_arc[v];
      if (ae < 0 || tag[v] != ep) { chain_ok = false; break; }
      const std::uint32_t arc = static_cast<std::uint32_t>(ae);
      const std::uint32_t u = arc_tail[arc];
      const double arrive_v = dist[v];
      const double depart_u = pred_dep[v];
      const double arrive_u = (u == q.src) ? q.t0 : dist[u];
      double wait = depart_u - arrive_u;
      if (wait < 0.0 && wait > -1e-9) wait = 0.0;
      const double travel = net.tau_at(arc, depart_u);
      PathStep st;
      st.arc = arc;
      st.from = u;
      st.to = v;
      st.depart = depart_u;
      st.arrive = arrive_v;
      st.wait = wait;
      st.travel = travel;
      steps.push_back(st);
      v = u;
    }
    if (!chain_ok)
      return make_error(q, StatusCode::InternalError, "path reconstruction failed");
    std::reverse(steps.begin(), steps.end());

    double wait_sum = 0.0, travel_sum = 0.0;
    res.wait_at_vertex.assign(steps.size() + 1, 0.0);
    for (std::size_t i = 0; i < steps.size(); ++i) {
      wait_sum += steps[i].wait;
      travel_sum += steps[i].travel;
      res.wait_at_vertex[i] = steps[i].wait;
    }
    res.steps = std::move(steps);
    res.arrival = dst_arrival;
    res.duration = dst_arrival - q.t0;
    res.wait_total = wait_sum;
    res.travel_total = travel_sum;
    res.status = StatusCode::Ok;
    return res;
  }

  // Exact optimal-departure solver via full PL arrival-function propagation.
  // Exact but potentially heavy on large cyclic graphs; used for small
  // networks or when q.use_pl_solver is set.
  RouteResult run_window_pl(const QueryRequest &q) {
    RouteResult base;
    base.src = q.src;
    base.dst = q.dst;
    base.type = QueryType::OptimalWindow;
    base.departure = q.t0;
    if (q.src >= net.n || q.dst >= net.n)
      return make_error(q, StatusCode::BadVertex, "vertex id out of range");
    if (!std::isfinite(q.t0) || !std::isfinite(q.t1) || q.t0 > q.t1)
      return make_error(q, StatusCode::InvalidArgument,
                         "invalid departure interval [lo,hi]");
    const double lo = q.t0, hi = q.t1;
    if (q.src == q.dst) {
      base.status = StatusCode::Ok;
      base.departure = lo;
      base.arrival = lo;
      base.duration = 0.0;
      base.wait_at_vertex.assign(1, 0.0);
      return base;
    }

    if (q.use_astar && q.landmark_count != 0) {
      const int want = q.landmark_count < 0 ? 8 : q.landmark_count;
      if (want > lm_built) build_landmarks(want);
    }
    const std::uint64_t fe = ++fn_epoch;
    queue_buf.clear();
    const int k = q.use_astar ? std::min(q.landmark_count < 0 ? lm_built
                                                              : q.landmark_count,
                                         lm_built)
                              : 0;

    // Incumbent from the interval endpoints (two fast exact searches). These
    // are achievable durations and give the branch-and-bound prune a tight
    // upper bound on the optimum.
    QueryRequest qe = q;
    qe.type = QueryType::ExactDeparture;
    qe.t1 = 0.0;
    qe.landmark_count = q.landmark_count;
    qe.t0 = lo;
    RouteResult rlo = run_exact(qe);
    if (!rlo.ok()) return rlo;
    qe.t0 = hi;
    RouteResult rhi = run_exact(qe);
    if (!rhi.ok()) return rhi;
    double incumbent = std::min(rlo.duration, rhi.duration);

    auto fn_min_duration = [](const PFn &f, double *best_x) {
      double bx = f.x.front();
      double bd = f.y.front() - f.x.front();
      for (std::size_t i = 1; i < f.x.size(); ++i) {
        const double d = f.y[i] - f.x[i];
        if (d < bd) { bd = d; bx = f.x[i]; }
      }
      if (best_x) *best_x = bx;
      return bd;
    };

    fns[q.src].x = {lo, hi};
    fns[q.src].y = {lo, hi};
    fn_tag[q.src] = fe;
    q_tag[q.src] = fe;
    queue_buf.push_back(q.src);

    std::uint64_t processed = 0, composes = 0, enqueues = 0;
    std::size_t qh = 0;
    const bool win_dbg = std::getenv("TDR_WIN_DEBUG") != nullptr;
    while (qh < queue_buf.size()) {
      const std::uint32_t v = queue_buf[qh++];
      if (qh > 1 << 16 && qh * 2 >= queue_buf.size()) {
        queue_buf.erase(queue_buf.begin(), queue_buf.begin() + static_cast<long>(qh));
        qh = 0;
      }
      q_tag[v] = 0; // dequeue marker; a later improvement may re-enqueue
      if (fn_tag[v] != fe) continue;
      const PFn &fv = fns[v];
      ++processed;
      if (win_dbg && (processed % 4000 == 0)) {
        std::fprintf(stderr, "[win] processed=%llu composes=%llu qsize=%zu\n",
                     (unsigned long long)processed, (unsigned long long)composes,
                     queue_buf.size() - qh);
        std::fflush(stderr);
      }

      // Safe goal-directed prune: the best possible total duration through v is
      // the static ALT lower bound delta(src,v)+delta(v,dst). This is valid
      // independent of how complete the propagated functions are: every
      // time-dependent schedule costs at least the sum of per-arc minimum
      // travel times, whose shortest path is bounded by ALT.
      if (q.window_prune && v != q.dst) {
        const double lb = alt_h(q.src, v, k) + alt_h(v, q.dst, k);
        if (lb >= incumbent) continue;
      }

      const bool is_source = (v == q.src);
      for (std::uint32_t kk = net.out_off[v]; kk < net.out_off[v + 1]; ++kk) {
        const std::uint32_t arc = net.out_arc[kk];
        const std::uint32_t w = net.out_to[arc];
        const bool use_envelope =
            q.allow_wait && net.wait_ok[v] && !(is_source && !q.wait_at_origin);
        PFn cand = compose_function(net, arc, fv, use_envelope, lo, hi, env_scratch);
        ++composes;
        if (fn_tag[w] != fe) {
          fns[w] = std::move(cand);
          fn_tag[w] = fe;
          if (q_tag[w] != fe) { q_tag[w] = fe; queue_buf.push_back(w); ++enqueues; }
        } else {
          PFn merged = pointwise_min(fns[w], cand, lo, hi);
          const double gain = function_gain(fns[w], merged);
          if (gain > improvement_tol(fns[w])) {
            fns[w] = std::move(merged);
            if (q_tag[w] != fe) { q_tag[w] = fe; queue_buf.push_back(w); ++enqueues; }
          }
        }
      }
      if (fn_tag[q.dst] == fe) {
        double bx;
        incumbent = std::min(incumbent, fn_min_duration(fns[q.dst], &bx));
      }
    }

    // The endpoint searches always provide a feasible incumbent. Start from
    // the better endpoint and additionally evaluate the minimiser of the
    // propagated target function when the sweep reached the target. The
    // static prune guarantees any region with a strictly better answer was
    // expanded, so this candidate set contains the global optimum.
    RouteResult best = (rlo.duration <= rhi.duration) ? rlo : rhi;
    best.type = QueryType::OptimalWindow;

    if (fn_tag[q.dst] == fe && !fns[q.dst].empty()) {
      const PFn &ft = fns[q.dst];
      double best_x = lo;
      double best_dur = ft.y[0] - ft.x[0];
      for (std::size_t i = 1; i < ft.x.size(); ++i) {
        const double dur = ft.y[i] - ft.x[i];
        if (dur < best_dur) { best_dur = dur; best_x = ft.x[i]; }
      }
      QueryRequest qex = q;
      qex.type = QueryType::ExactDeparture;
      qex.t0 = best_x;
      qex.t1 = 0.0;
      RouteResult rpl = run_exact(qex);
      if (rpl.ok() && rpl.duration < best.duration) {
        rpl.type = QueryType::OptimalWindow;
        best = std::move(rpl);
      }
    }
    if (win_dbg) {
      std::size_t knots = 0, touched = 0, maxk = 0;
      for (std::uint32_t v = 0; v < net.n; ++v)
        if (fn_tag[v] == fe) { ++touched; knots += fns[v].x.size(); maxk = std::max(maxk, fns[v].x.size()); }
      std::fprintf(stderr, "[win] DONE processed=%llu composes=%llu enqueues=%llu touched=%zu knots=%zu maxk=%zu dstk=%zu\n",
                   (unsigned long long)processed, (unsigned long long)composes,
                   (unsigned long long)enqueues, touched, knots, maxk,
                   fn_tag[q.dst] == fe ? fns[q.dst].x.size() : 0);
      std::fflush(stderr);
    }

    best.type = QueryType::OptimalWindow;
    best.settled = processed;
    best.relaxations = composes;
    best.pushes = enqueues;
    return best;
  }

  // Exact minimiser of the departure-duration function for one fixed path:
  // compose the path's PL operators and scan the resulting knots.
  double optimize_path_window(const std::vector<std::uint32_t> &arcs, double L,
                              double R, const QueryRequest &q) {
    PFn f;
    f.x = {L, R};
    f.y = {L, R};
    for (std::size_t i = 0; i < arcs.size(); ++i) {
      const std::uint32_t e = arcs[i];
      const std::uint32_t u = arc_tail[e];
      const bool use_envelope =
          q.allow_wait && net.wait_ok[u] && !(i == 0 && !q.wait_at_origin);
      f = compose_function(net, e, f, use_envelope, L, R, env_scratch);
    }
    double best_x = f.x.front();
    double best_dur = f.y.front() - f.x.front();
    for (std::size_t i = 1; i < f.x.size(); ++i) {
      const double d = f.y[i] - f.x[i];
      if (d < best_dur) { best_dur = d; best_x = f.x[i]; }
    }
    return best_x;
  }

  // High-performance interval optimizer for large networks. Seeds are the
  // window endpoints and midpoint; each seed runs a short policy iteration:
  // the exact scalar router returns the globally optimal path at the current
  // departure, then that fixed path is optimised exactly over the window by
  // PL composition. Scalar evaluations are bounded; every returned route is
  // produced by the exact scalar engine and is independently replayable.
  // Small networks use the exact full PL solver (run_window_pl); the PL
  // solver also remains available via q.use_pl_solver.
  RouteResult run_window_fast(const QueryRequest &q) {
    const double L = q.t0, R = q.t1;
    RouteResult best;
    bool have = false;
    std::vector<double> tried;

    auto eval_at = [&](double x) -> RouteResult {
      QueryRequest qe = q;
      qe.type = QueryType::ExactDeparture;
      qe.t0 = x;
      qe.t1 = 0.0;
      return run_exact(qe);
    };
    auto remember = [&](const RouteResult &r) {
      if (r.ok() && (!have || r.duration < best.duration)) {
        best = r;
        have = true;
      }
    };
    auto already_tried = [&](double x) {
      const double tol = 1e-12 * std::max(1.0, std::max(std::fabs(L), std::fabs(R)));
      for (double y : tried)
        if (std::fabs(y - x) <= tol) return true;
      return false;
    };

    const double seeds[3] = {L, (L + R) * 0.5, R};
    int budget = 6;
    for (double seed : seeds) {
      double x = seed;
      for (int it = 0; it < 2 && budget > 0; ++it) {
        if (already_tried(x)) {
          // Still refine the path at this point once via its route? The
          // result was already remembered when first evaluated.
          break;
        }
        tried.push_back(x);
        RouteResult r = eval_at(x);
        --budget;
        if (!r.ok()) break;
        remember(r);
        if (r.steps.empty()) break;
        std::vector<std::uint32_t> arcs;
        arcs.reserve(r.steps.size());
        for (const PathStep &st : r.steps) arcs.push_back(st.arc);
        const double xp = optimize_path_window(arcs, L, R, q);
        if (!std::isfinite(xp)) break;
        const double scale = std::max(1.0, std::max(std::fabs(L), std::fabs(R)));
        if (std::fabs(xp - x) <= 1e-12 * scale) {
          if (!already_tried(xp) && budget > 0) {
            tried.push_back(xp);
            RouteResult rp = eval_at(xp);
            --budget;
            remember(rp);
          }
          break;
        }
        x = xp;
      }
    }

    if (!have)
      return make_error(q, StatusCode::Unreachable,
                         "no directed path within departure window");
    best.type = QueryType::OptimalWindow;
    return best;
  }

  RouteResult run_window(const QueryRequest &q) {
    if (q.use_pl_solver || net.n <= 64) return run_window_pl(q);
    return run_window_fast(q);
  }

  RouteResult answer(const QueryRequest &q) {
    const std::uint64_t t_start = now_ns();
    RouteResult r;
    if (q.src >= net.n || q.dst >= net.n) {
      r = make_error(q, StatusCode::BadVertex, "vertex id out of range");
    } else if (!std::isfinite(q.t0) ||
               (q.type == QueryType::OptimalWindow &&
                (!std::isfinite(q.t1) || q.t0 > q.t1))) {
      r = make_error(q, StatusCode::InvalidArgument,
                     q.type == QueryType::OptimalWindow
                         ? "invalid departure interval [lo,hi]"
                         : "departure time is not finite");
    } else if (q.type == QueryType::ExactDeparture) {
      r = run_exact(q);
    } else {
      r = run_window(q);
    }
    r.query_ms = static_cast<double>(now_ns() - t_start) / 1.0e6;
    return r;
  }
};

Router::Router(const Network &net) : impl_(new Impl(net)) {}
Router::~Router() { delete impl_; }

void Router::build_landmarks(int k) { impl_->build_landmarks(k); }
int Router::landmark_count() const { return impl_->lm_built; }

RouteResult Router::answer(const QueryRequest &req) { return impl_->answer(req); }

std::vector<RouteResult> Router::answer_batch(const std::vector<QueryRequest> &reqs) {
  std::vector<RouteResult> out;
  out.reserve(reqs.size());
  const bool trace = std::getenv("TDR_TRACE_Q") != nullptr;
  for (std::size_t i = 0; i < reqs.size(); ++i) {
    const QueryRequest &q = reqs[i];
    if (trace) {
      std::fprintf(stderr, "[q %zu/%zu] type=%d s=%u d=%u t0=%.3f t1=%.3f astar=%d\n",
                   i, reqs.size(), static_cast<int>(q.type), q.src, q.dst, q.t0, q.t1,
                   q.use_astar ? 1 : 0);
      std::fflush(stderr);
    }
    RouteResult r = impl_->answer(q);
    if (trace) {
      std::fprintf(stderr, "[q %zu] -> status=%d dur=%.6g ms=%.3f settled=%llu relax=%llu\n",
                   i, static_cast<int>(r.status), r.duration, r.query_ms,
                   static_cast<unsigned long long>(r.settled),
                   static_cast<unsigned long long>(r.relaxations));
      std::fflush(stderr);
    }
    out.push_back(std::move(r));
  }
  return out;
}

RouteResult Router::earliest_exact(std::uint32_t src, std::uint32_t dst,
                                   double depart, bool allow_wait,
                                   bool wait_at_origin, bool use_astar,
                                   int landmarks) {
  QueryRequest q;
  q.src = src; q.dst = dst;
  q.type = QueryType::ExactDeparture;
  q.t0 = depart;
  q.allow_wait = allow_wait;
  q.wait_at_origin = wait_at_origin;
  q.use_astar = use_astar;
  q.landmark_count = landmarks;
  return answer(q);
}

RouteResult Router::optimal_window(std::uint32_t src, std::uint32_t dst, double lo,
                                   double hi, bool allow_wait,
                                   bool wait_at_origin, bool use_astar,
                                   int landmarks) {
  QueryRequest q;
  q.src = src; q.dst = dst;
  q.type = QueryType::OptimalWindow;
  q.t0 = lo; q.t1 = hi;
  q.allow_wait = allow_wait;
  q.wait_at_origin = wait_at_origin;
  q.use_astar = use_astar;
  q.landmark_count = landmarks;
  return answer(q);
}

// ------------------------------- verification -----------------------------

VerifyReport verify_route(const Network &net, const QueryRequest &req,
                          const RouteResult &res, double tolerance) {
  VerifyReport rep;
  rep.duration_stored = res.duration;
  if (res.status != StatusCode::Ok) {
    rep.code = res.status;
    rep.detail = "result status: " + std::string(status_name(res.status)) +
                  (res.error.empty() ? "" : ": " + res.error);
    return rep;
  }
  if (res.src != req.src || res.dst != req.dst) {
    rep.code = StatusCode::InternalError;
    rep.detail = "result endpoints do not match request";
    return rep;
  }

  double clock = res.departure;
  if (req.type == QueryType::ExactDeparture) {
    if (std::fabs(clock - req.t0) > tolerance * std::max(1.0, std::fabs(req.t0))) {
      rep.code = StatusCode::InvalidArgument;
      rep.detail = "route departure differs from requested departure";
      return rep;
    }
    clock = req.t0;
  } else {
    if (!(res.departure >= req.t0 - tolerance && res.departure <= req.t1 + tolerance)) {
      rep.code = StatusCode::InvalidArgument;
      rep.detail = "optimal departure outside requested interval";
      return rep;
    }
  }

  std::uint32_t cur = req.src;
  double final_arrival = clock;
  for (std::size_t i = 0; i < res.steps.size(); ++i) {
    const PathStep &st = res.steps[i];
    if (st.arc >= net.m) { rep.detail = "step arc id out of range"; return rep; }
    if (st.from != cur) { rep.detail = "step " + std::to_string(i) + " tail mismatch"; return rep; }
    if (st.to != net.out_to[st.arc]) { rep.detail = "step " + std::to_string(i) + " head mismatch"; return rep; }
    const double wait_calc = st.depart - clock;
    rep.max_wait_violation = std::max(rep.max_wait_violation,
                                     std::fabs(wait_calc - st.wait));
    if (wait_calc < -tolerance * std::max(1.0, std::fabs(clock))) {
      rep.detail = "negative wait at step " + std::to_string(i);
      return rep;
    }
    const double tau = net.tau_at(st.arc, st.depart);
    const double arr_replay = st.depart + tau;
    const double link_err = std::fabs(arr_replay - st.arrive);
    rep.max_link_error = std::max(rep.max_link_error, link_err);
    if (std::fabs(tau - st.travel) >
        tolerance * std::max(1.0, std::fabs(tau))) {
      rep.detail = "stored travel time does not match PL evaluation at step " +
                    std::to_string(i);
      return rep;
    }
    if (link_err > tolerance * std::max(1.0, std::fabs(st.arrive))) {
      rep.detail = "arrival linkage error exceeds tolerance at step " +
                    std::to_string(i);
      return rep;
    }
    clock = arr_replay;
    final_arrival = arr_replay;
    cur = st.to;
  }

  if (cur != req.dst) { rep.detail = "path does not end at target"; return rep; }
  const double dur_replay = final_arrival - (req.type == QueryType::ExactDeparture
                                                 ? req.t0
                                                 : res.departure);
  rep.duration_replay = dur_replay;
  const double dur_err = std::fabs(dur_replay - res.duration);
  if (dur_err > tolerance * std::max(1.0, std::fabs(res.duration))) {
    rep.detail = "duration mismatch after replay";
    rep.code = StatusCode::InternalError;
    return rep;
  }
  rep.feasible = true;
  rep.code = StatusCode::Ok;
  rep.detail = "ok";
  return rep;
}

// ---------------------------------- JSON ----------------------------------

namespace {

void append_num(std::string &out, double x) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.17g", x);
  out += buf;
}

void append_json_escaped(std::string &out, const std::string &s) {
  out.push_back('"');
  for (char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        char b[8];
        std::snprintf(b, sizeof(b), "\\u%04x", static_cast<unsigned char>(c));
        out += b;
      } else out.push_back(c);
    }
  }
  out.push_back('"');
}

} // namespace

std::string RouteResult::to_json(bool pretty) const {
  std::string s;
  const char *nl = pretty ? "\n" : "";
  const char *ind = pretty ? "  " : "";
  s += "{";
  s += nl;
  s += ind; s += "\"status\":"; append_json_escaped(s, status_name(status)); s += ","; s += nl;
  if (!error.empty()) { s += ind; s += "\"error\":"; append_json_escaped(s, error); s += ","; s += nl; }
  s += ind; s += "\"src\":"; s += std::to_string(src); s += ","; s += nl;
  s += ind; s += "\"dst\":"; s += std::to_string(dst); s += ","; s += nl;
  s += ind; s += "\"type\":"; s += (type == QueryType::ExactDeparture ? "\"exact\"" : "\"optimal_window\""); s += ","; s += nl;
  s += ind; s += "\"departure\":"; append_num(s, departure); s += ","; s += nl;
  s += ind; s += "\"arrival\":"; append_num(s, arrival); s += ","; s += nl;
  s += ind; s += "\"duration\":"; append_num(s, duration); s += ","; s += nl;
  s += ind; s += "\"wait_total\":"; append_num(s, wait_total); s += ","; s += nl;
  s += ind; s += "\"travel_total\":"; append_num(s, travel_total); s += ","; s += nl;
  s += ind; s += "\"settled\":"; s += std::to_string(settled); s += ","; s += nl;
  s += ind; s += "\"relaxations\":"; s += std::to_string(relaxations); s += ","; s += nl;
  s += ind; s += "\"query_ms\":"; append_num(s, query_ms); s += nl;
  s += ind; s += "\"waits\":[";
  for (std::size_t i = 0; i < wait_at_vertex.size(); ++i) {
    if (i) s += ",";
    append_num(s, wait_at_vertex[i]);
  }
  s += "],"; s += nl;
  s += ind; s += "\"path\":[";
  for (std::size_t i = 0; i < steps.size(); ++i) {
    if (i) s += ",";
    s += nl;
    s += pretty ? "    " : "";
    const PathStep &st = steps[i];
    s += "{\"arc\":"; s += std::to_string(st.arc);
    s += ",\"from\":"; s += std::to_string(st.from);
    s += ",\"to\":"; s += std::to_string(st.to);
    s += ",\"depart\":"; append_num(s, st.depart);
    s += ",\"arrive\":"; append_num(s, st.arrive);
    s += ",\"wait\":"; append_num(s, st.wait);
    s += ",\"travel\":"; append_num(s, st.travel);
    s += "}";
  }
  if (!steps.empty()) s += nl;
  s += ind; s += "]}";
  return s;
}

} // namespace tdr
