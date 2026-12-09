// tdr.hpp — High-performance time-dependent road-network routing module.
//
// Model
// -----
// Directed graph G=(V,E). Every arc e=(u,v) carries a continuous,
// non-negative, piecewise-linear travel-time function tau_e(t), where t is
// the departure time from u. Breakpoint time coordinates are strictly
// increasing. Outside the declared breakpoint range tau is clamped to the
// nearest endpoint value (so the arrival function a_e(t)=t+tau_e(t) keeps
// slope +1 on the extensions).
//
// Waiting at vertices is allowed. Given the earliest arrival time d at the
// tail of an arc, the best departure on that arc is
//     (arr, dep) = min_{t >= d} (t + tau_e(t)),  dep = argmin,
// i.e. the suffix-minimum envelope of the arrival function. This operator is
// monotone non-decreasing in d and satisfies arr >= d, which makes a
// Dijkstra-style label-setting search exact even when the raw arc function
// is non-FIFO (late departure => earlier arrival).
//
// Two query kinds are supported:
//   * Exact departure: earliest arrival (and a replayable path) at time t0.
//   * Optimal window: choose x in [lo,hi] minimising trip duration
//     arrival(x) - x, returned together with the path and per-node waits.
//
// The library is C++17, zero third-party dependencies, single-threaded per
// Router instance. All times are double precision; the implementation uses
// FMA and careful PL evaluation so results are accurate to a few ulps.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tdr {

inline constexpr double kInf = 1e300;          // finite sentinel for "infinite"
inline constexpr double kEpsTime = 1e-12;       // comparison epsilon (seconds)
inline constexpr double kOptTol = 1e-11;        // required objective tolerance

enum class StatusCode : int {
  Ok = 0,
  InvalidArgument = 1,   // non-finite time / malformed query
  BadVertex = 2,         // vertex id out of range
  BadBreakpoints = 3,     // breakpoint time coordinates not strictly increasing
  NegativeTravelTime = 4, // a travel-time knot is negative / non-finite
  MalformedNetwork = 5,   // bad file / inconsistent counts / bad arc refs
  Unreachable = 6,        // source/target disconnected (explicit marker)
  IoError = 7,
  InternalError = 8,
};

const char *status_name(StatusCode code);

struct Error {
  StatusCode code = StatusCode::Ok;
  std::string message;
  bool ok() const { return code == StatusCode::Ok; }
};

// Compact pooled CSR representation of the time-dependent network.
//
// Arc e has breakpoint count bpk[e], its knots live in the global pools at
// positions [bp0[e], bp0[e] + bpk[e]). bp_t[p] is the breakpoint clock time
// and bp_tau[p] the travel duration at that knot. bp_suf[p] (filled by
// finalize()) is the global pool index of the earliest knot q >= p inside the
// same arc that minimises arrival a[q] = bp_tau[q] + bp_t[q].
struct Network {
  std::uint32_t n = 0;
  std::uint32_t m = 0;

  std::vector<std::uint32_t> out_off; // size n+1; out_arc[off[u]..off[u+1]) are arc ids leaving u
  std::vector<std::uint32_t> out_arc; // size m; arc ids grouped by tail
  std::vector<std::uint32_t> out_to;  // size m; head vertex of each arc (indexed by arc id)

  std::vector<std::uint32_t> bp0;     // size m; first pool position of arc e
  std::vector<std::uint32_t> bpk;     // size m; breakpoint count of arc e
  std::vector<double> bp_t;           // size P = total breakpoints
  std::vector<double> bp_tau;         // size P
  std::vector<std::uint32_t> bp_suf;  // size P; suffix arrival-argmin pool index
  std::vector<double> arc_tau_min;   // size m; min_t tau_e(t) (static lower bound)
  std::vector<unsigned char> arc_raw_nonfifo; // size m; raw A_e(t)=t+tau_e has a decreasing segment
  std::vector<unsigned char> wait_ok; // size n; 1 if waiting is allowed at vertex

  // Optional planar coordinates (metres). When present, finalize() derives
  // arc lengths and a data-driven global speed cap so Router can use an
  // admissible Euclidean goal heuristic (max with ALT).
  std::vector<double> coord_x; // size n
  std::vector<double> coord_y; // size n
  std::vector<double> arc_len;  // size m; geometric length of each arc
  double coord_vmax = 0.0;      // m/s upper bound implied by tau >= len/vmax

  bool finalized = false;

  // Validates all invariants and builds derived arrays (bp_suf,
  // arc_tau_min). Returns false and fills err on the first violation.
  bool finalize(Error &err);

  // Direct PL evaluation of tau_e(t) (clamped outside the knot range).
  double tau_at(std::uint32_t arc, double t) const;

  // Evaluate the waiting-envelope operator. Given earliest arrival time d at
  // the arc tail, returns the earliest achievable arrival at the head and
  // the actual departure time chosen from the tail (dep >= d).
  // If allow_wait is false the arc is taken exactly at d (no waiting).
  void envelope(std::uint32_t arc, double d, bool allow_wait,
                double &arrival, double &depart) const;
};

enum class QueryType : int { ExactDeparture = 0, OptimalWindow = 1 };

struct QueryRequest {
  std::uint32_t src = 0;
  std::uint32_t dst = 0;
  QueryType type = QueryType::ExactDeparture;
  double t0 = 0.0; // Exact: requested departure time. Optimal: window lower bound.
  double t1 = 0.0; // Optimal: window upper bound.

  // Allow waiting at intermediate vertices (and at the source for the first
  // arc when wait_at_origin is true). Defaults implement the model used by
  // the specification: waiting at every designated vertex.
  bool allow_wait = true;
  bool wait_at_origin = true;
  bool use_astar = true;
  int landmark_count = 8; // ALT landmarks; 0 disables the heuristic.
  bool window_prune = true; // Safe ALT/incumbent pruning for window queries.
  bool use_pl_solver = false; // Force the exact full PL-function window solver.
};

struct PathStep {
  std::uint32_t arc = UINT32_MAX;
  std::uint32_t from = 0;
  std::uint32_t to = 0;
  double depart = 0.0; // actual departure clock time from `from`
  double arrive = 0.0; // arrival clock time at `to`
  double wait = 0.0;    // wait spent at `from` before this arc
  double travel = 0.0;  // tau(arc, depart), independently evaluated
};

struct RouteResult {
  StatusCode status = StatusCode::Ok;
  std::string error;

  std::uint32_t src = 0;
  std::uint32_t dst = 0;
  QueryType type = QueryType::ExactDeparture;

  double departure = 0.0; // effective trip departure (request t0, or chosen x*)
  double arrival = 0.0;   // earliest arrival at dst for that departure
  double duration = 0.0; // arrival - departure (the optimised metric)
  double wait_total = 0.0;
  double travel_total = 0.0;

  std::vector<PathStep> steps;
  // wait_at_vertex[v] corresponds to the vertex sequence
  // [src, ..., dst]; the final target entry is zero.
  std::vector<double> wait_at_vertex;

  std::uint64_t settled = 0;  // nodes popped as best
  std::uint64_t relaxations = 0;
  std::uint64_t pushes = 0;
  double query_ms = 0.0;       // wall time spent inside the search

  bool ok() const { return status == StatusCode::Ok; }
  bool reachable() const { return status == StatusCode::Ok; }

  std::string to_json(bool pretty = false) const;
};

struct VerifyReport {
  bool feasible = false;
  StatusCode code = StatusCode::Ok;
  std::string detail;
  double max_link_error = 0.0; // max |stored arrive - replay arrive|
  double duration_replay = 0.0;
  double duration_stored = 0.0;
  double max_wait_violation = 0.0;
};

// Independent step-by-step replay of a returned route against the raw PL
// functions. This does not trust any cached envelope value.
VerifyReport verify_route(const Network &net, const QueryRequest &req,
                          const RouteResult &res,
                          double tolerance = 1e-9);

class Router {
public:
  explicit Router(const Network &net);
  ~Router();
  Router(const Router &) = delete;
  Router &operator=(const Router &) = delete;

  // Build ALT landmark distance tables. Safe to call repeatedly; the first
  // call performs the preprocessing. k is clamped to [0, 32].
  void build_landmarks(int k = 8);
  int landmark_count() const;

  RouteResult answer(const QueryRequest &req);
  std::vector<RouteResult> answer_batch(const std::vector<QueryRequest> &reqs);

  // Exposed for tests / diagnostics: scalar search with explicit heuristic.
  RouteResult earliest_exact(std::uint32_t src, std::uint32_t dst, double depart,
                             bool allow_wait = true, bool wait_at_origin = true,
                             bool use_astar = true, int landmarks = -1);
  RouteResult optimal_window(std::uint32_t src, std::uint32_t dst, double lo,
                             double hi, bool allow_wait = true,
                             bool wait_at_origin = true, bool use_astar = true,
                             int landmarks = -1);

private:
  struct Impl;
  Impl *impl_;
};

// ----------------------- text / binary persistence -----------------------

// Fast streaming parser for the documented TDR-TEXT-1 format (see
// docs/PROTOCOL.md). Returns false and fills err on malformed input.
bool load_text_network_file(const std::string &path, Network &out, Error &err);
bool load_text_network_string(const std::string &text, Network &out, Error &err);

bool save_binary_network_file(const Network &net, const std::string &path,
                              Error &err);
bool load_binary_network_file(const std::string &path, Network &out, Error &err);
bool save_text_network_file(const Network &net, const std::string &path, Error &err);

// Parse a query list in the line format documented in docs/PROTOCOL.md.
bool load_queries_text(const std::string &text, std::vector<QueryRequest> &out,
                       Error &err);

// ----------------------------- benchmarking -----------------------------

struct GenConfig {
  std::uint32_t n = 250000;
  std::uint32_t m = 700000;
  std::uint64_t seed = 0x5444523132333435ULL; // "TDR12345"
  double horizon = 86400.0; // seconds
  std::uint32_t queries = 4000;
  double interval_fraction = 0.35;
  // Default benchmark profile: a high-frequency batch of short urban trips
  // (one grid cell = 100 m). Broader city-wide mixes are available via the
  // CLI --local-frac / --radius flags (or by constructing GenConfig).
  double local_fraction = 1.0;
  std::uint32_t local_radius = 6;
  std::uint32_t landmarks = 8;
  bool include_invalid_fixtures = false;
};

// Build a deterministic city-like network (sparse bidirectional grid with
// congestion PLs, dense peak breakpoints and a share of non-FIFO arcs) plus
// a mixed query batch. The returned Network is finalized.
struct BenchWorkload {
  Network net;
  std::vector<QueryRequest> queries;
  std::uint64_t total_breakpoints = 0;
};

BenchWorkload generate_city_workload(const GenConfig &cfg);

struct BenchReport {
  std::uint32_t n = 0, m = 0;
  std::uint64_t breakpoints = 0;
  std::uint32_t queries = 0;
  std::uint32_t exact_queries = 0;
  std::uint32_t window_queries = 0;

  double generate_ms = 0.0;
  double finalize_ms = 0.0;
  double landmark_ms = 0.0;
  double batch_ms = 0.0;       // optimized Router batch wall time
  double per_query_us = 0.0;
  double naive_batch_ms = 0.0; // conventional reference batch
  double speedup_vs_naive = 0.0;
  double pure_dijkstra_batch_ms = 0.0;
  double peak_rss_mb = 0.0;
  double max_astar_vs_dijkstra_err = 0.0;
  double max_naive_vs_router_err = 0.0;
  std::uint64_t total_settled = 0;
  std::uint64_t total_relax = 0;
  bool correctness_ok = false;
  std::string notes;
};

// Run the full benchmark. When run_naive is true the conventional reference
// router is executed (can take tens of seconds at full scale). When
// cross_check is true, A* is compared against pure Dijkstra / naive.
BenchReport run_benchmark(const GenConfig &cfg, bool run_naive = true,
                          bool cross_check = true);

// Conventional reference: plain binary-heap TD-Dijkstra with per-relax
// upper_bound and O(N) label reset. Same mathematical semantics.
std::vector<RouteResult> naive_batch(const Network &net,
                                     const std::vector<QueryRequest> &reqs);

// Wall-clock helper (monotonic nanoseconds).
std::uint64_t now_ns();
double now_ms();
double peak_rss_mb(); // peak resident set size of this process (MiB)

} // namespace tdr
