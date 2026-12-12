#include "roofskel/straight_skeleton.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace roofskel {

const char* error_message(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::none:
      return "ok";
    case ErrorCode::non_finite_coordinate:
      return "polygon contains a non-finite coordinate";
    case ErrorCode::too_few_vertices:
      return "a ring has fewer than three distinct vertices";
    case ErrorCode::degenerate_edge:
      return "a ring contains a zero-length or reversing edge";
    case ErrorCode::degenerate_polygon:
      return "a ring encloses zero area";
    case ErrorCode::self_intersection:
      return "a ring is self-intersecting";
    case ErrorCode::overlapping_contours:
      return "two input contours intersect or touch";
    case ErrorCode::invalid_hole_nesting:
      return "input rings do not form one outer polygon with nested holes";
    case ErrorCode::negative_offset:
      return "offset distances must be non-negative";
    case ErrorCode::non_finite_offset:
      return "an offset distance is not finite";
    case ErrorCode::numeric_failure:
      return "geometric degeneracy exceeded the supported numeric range";
    case ErrorCode::event_limit:
      return "the event limit was exceeded";
    case ErrorCode::allocation_failure:
      return "memory allocation failed";
  }
  return "unknown error";
}

double signed_area(const std::vector<Point>& ring) noexcept {
  if (ring.size() < 3) {
    return 0.0;
  }
  long double twice = 0.0L;
  const Point& first = ring.front();
  for (std::size_t i = 1; i + 1 < ring.size(); ++i) {
    const long double ax = static_cast<long double>(ring[i].x) - first.x;
    const long double ay = static_cast<long double>(ring[i].y) - first.y;
    const long double bx = static_cast<long double>(ring[i + 1].x) - first.x;
    const long double by = static_cast<long double>(ring[i + 1].y) - first.y;
    twice += ax * by - ay * bx;
  }
  return static_cast<double>(twice * 0.5L);
}

namespace {

using Real = long double;

constexpr Real kInf = std::numeric_limits<Real>::infinity();

struct RPoint {
  Real x = 0.0L;
  Real y = 0.0L;
};

inline RPoint operator+(const RPoint& a, const RPoint& b) {
  return {a.x + b.x, a.y + b.y};
}

inline RPoint operator-(const RPoint& a, const RPoint& b) {
  return {a.x - b.x, a.y - b.y};
}

inline RPoint operator*(const RPoint& a, Real s) {
  return {a.x * s, a.y * s};
}

inline Real dot(const RPoint& a, const RPoint& b) {
  return a.x * b.x + a.y * b.y;
}

inline Real cross(const RPoint& a, const RPoint& b) {
  return a.x * b.y - a.y * b.x;
}

inline Real cross(const RPoint& a, const RPoint& b, const RPoint& c) {
  return cross(b - a, c - a);
}

inline Real length2(const RPoint& a) {
  return dot(a, a);
}

inline Real length(const RPoint& a) {
  return std::sqrt(length2(a));
}

inline Real distance2(const RPoint& a, const RPoint& b) {
  return length2(a - b);
}

inline RPoint to_rpoint(const Point& p) {
  return {static_cast<Real>(p.x), static_cast<Real>(p.y)};
}

inline Point to_point(const RPoint& p) {
  return {static_cast<double>(p.x), static_cast<double>(p.y)};
}

inline int sign_of(Real v, Real eps) {
  if (v > eps) {
    return 1;
  }
  if (v < -eps) {
    return -1;
  }
  return 0;
}

struct RBox {
  Real minx = kInf;
  Real miny = kInf;
  Real maxx = -kInf;
  Real maxy = -kInf;

  void include(const RPoint& p) {
    minx = std::min(minx, p.x);
    miny = std::min(miny, p.y);
    maxx = std::max(maxx, p.x);
    maxy = std::max(maxy, p.y);
  }

  [[nodiscard]] bool overlaps(const RBox& b, Real eps) const {
    return minx <= b.maxx + eps && b.minx <= maxx + eps &&
           miny <= b.maxy + eps && b.miny <= maxy + eps;
  }
};

struct RingData {
  std::vector<RPoint> points;
  int depth = 0;
  int orientation = 1;
};

class ValidationContext {
 public:
  explicit ValidationContext(Real scale)
      : pos_eps_(std::max(scale * 1.0e-13L, 1.0e-30L)),
        cross_eps_(std::max(scale * scale * 1.0e-15L, 1.0e-45L)) {}

  [[nodiscard]] Real pos_eps() const { return pos_eps_; }
  [[nodiscard]] Real cross_eps() const { return cross_eps_; }

 private:
  Real pos_eps_;
  Real cross_eps_;
};

Real ring_signed_area(const std::vector<RPoint>& ring) {
  Real twice = 0.0L;
  for (std::size_t i = 0, n = ring.size(); i < n; ++i) {
    const RPoint& a = ring[i];
    const RPoint& b = ring[(i + 1) % n];
    twice += a.x * b.y - a.y * b.x;
  }
  return twice * 0.5L;
}

bool point_on_segment(const RPoint& p, const RPoint& a, const RPoint& b,
                      const ValidationContext& ctx) {
  const Real cr = cross(b - a, p - a);
  if (std::fabs(cr) > ctx.cross_eps()) {
    return false;
  }
  const Real d = dot(p - a, p - b);
  return d <= ctx.pos_eps() * ctx.pos_eps();
}

int point_in_ring(const std::vector<RPoint>& ring, const RPoint& p,
                  const ValidationContext& ctx) {
  bool inside = false;
  for (std::size_t i = 0, n = ring.size(); i < n; ++i) {
    const RPoint& a = ring[i];
    const RPoint& b = ring[(i + 1) % n];
    if (point_on_segment(p, a, b, ctx)) {
      return 0;
    }
    if ((a.y > p.y) != (b.y > p.y)) {
      const Real x = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
      if (x > p.x) {
        inside = !inside;
      }
    }
  }
  return inside ? 1 : -1;
}

int orientation(const RPoint& a, const RPoint& b, const RPoint& c,
                const ValidationContext& ctx) {
  return sign_of(cross(a, b, c), ctx.cross_eps());
}

bool on_segment(const RPoint& p, const RPoint& a, const RPoint& b,
                const ValidationContext& ctx) {
  return orientation(a, b, p, ctx) == 0 &&
         p.x >= std::min(a.x, b.x) - ctx.pos_eps() &&
         p.x <= std::max(a.x, b.x) + ctx.pos_eps() &&
         p.y >= std::min(a.y, b.y) - ctx.pos_eps() &&
         p.y <= std::max(a.y, b.y) + ctx.pos_eps();
}

bool segments_intersect(const RPoint& a, const RPoint& b, const RPoint& c,
                        const RPoint& d, const ValidationContext& ctx) {
  RBox ba;
  ba.include(a);
  ba.include(b);
  RBox bb;
  bb.include(c);
  bb.include(d);
  if (!ba.overlaps(bb, ctx.pos_eps())) {
    return false;
  }
  const int o1 = orientation(a, b, c, ctx);
  const int o2 = orientation(a, b, d, ctx);
  const int o3 = orientation(c, d, a, ctx);
  const int o4 = orientation(c, d, b, ctx);
  if (o1 != o2 && o3 != o4 && o1 != 0 && o2 != 0 && o3 != 0 && o4 != 0) {
    return true;
  }
  if (o1 == 0 && on_segment(c, a, b, ctx)) {
    return true;
  }
  if (o2 == 0 && on_segment(d, a, b, ctx)) {
    return true;
  }
  if (o3 == 0 && on_segment(a, c, d, ctx)) {
    return true;
  }
  if (o4 == 0 && on_segment(b, c, d, ctx)) {
    return true;
  }
  return false;
}

bool adjacent_indices(std::size_t i, std::size_t j, std::size_t n) {
  return i == j || (i + 1) % n == j || (j + 1) % n == i;
}

Status validate_ring_simple(const std::vector<RPoint>& ring,
                            const ValidationContext& ctx,
                            ErrorCode overlap_code) {
  const std::size_t n = ring.size();
  std::vector<std::array<std::size_t, 2>> order(n);
  for (std::size_t i = 0; i < n; ++i) {
    order[i] = {i, i + 1 < n ? i + 1 : 0};
  }
  std::sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
    const Real amin = std::min(ring[a[0]].x, ring[a[1]].x);
    const Real bmin = std::min(ring[b[0]].x, ring[b[1]].x);
    if (amin != bmin) {
      return amin < bmin;
    }
    return a[0] < b[0];
  });
  std::vector<std::size_t> active;
  for (const auto& seg : order) {
    const RPoint& a = ring[seg[0]];
    const RPoint& b = ring[seg[1]];
    const Real minx = std::min(a.x, b.x);
    active.erase(std::remove_if(active.begin(), active.end(),
                                [&](std::size_t idx) {
                                  const RPoint& c = ring[idx];
                                  const RPoint& d =
                                      ring[idx + 1 < n ? idx + 1 : 0];
                                  return std::max(c.x, d.x) + ctx.pos_eps() <
                                         minx;
                                }),
                 active.end());
    for (std::size_t other : active) {
      if (adjacent_indices(seg[0], other, n)) {
        if (seg[0] == other) {
          continue;
        }
        const std::size_t cidx = other;
        const std::size_t didx = other + 1 < n ? other + 1 : 0;
        const RPoint& c = ring[cidx];
        const RPoint& d = ring[didx];
        const RPoint dab = b - a;
        const RPoint dcd = d - c;
        if (std::fabs(cross(dab, dcd)) <= ctx.cross_eps() &&
            dot(dab, dcd) < 0.0L) {
          return {overlap_code,
                  "adjacent edges overlap or reverse direction"};
        }
        continue;
      }
      RBox box;
      box.include(a);
      box.include(b);
      box.include(ring[other]);
      box.include(ring[other + 1 < n ? other + 1 : 0]);
      if (segments_intersect(a, b, ring[other],
                             ring[other + 1 < n ? other + 1 : 0], ctx)) {
        return {overlap_code, "ring is not simple"};
      }
    }
    active.push_back(seg[0]);
  }
  return {};
}

Status validate_ring_pairs(const std::vector<std::vector<RPoint>>& rings,
                           const ValidationContext& ctx) {
  for (std::size_t a = 0; a < rings.size(); ++a) {
    for (std::size_t b = a + 1; b < rings.size(); ++b) {
      for (std::size_t i = 0; i < rings[a].size(); ++i) {
        const RPoint& p1 = rings[a][i];
        const RPoint& p2 = rings[a][(i + 1) % rings[a].size()];
        RBox box1;
        box1.include(p1);
        box1.include(p2);
        for (std::size_t j = 0; j < rings[b].size(); ++j) {
          const RPoint& q1 = rings[b][j];
          const RPoint& q2 = rings[b][(j + 1) % rings[b].size()];
          RBox box2;
          box2.include(q1);
          box2.include(q2);
          if (box1.overlaps(box2, ctx.pos_eps()) &&
              segments_intersect(p1, p2, q1, q2, ctx)) {
            return {ErrorCode::overlapping_contours,
                    "input contours intersect or touch"};
          }
        }
      }
    }
  }
  return {};
}

Status remove_collinear(std::vector<RPoint>& ring, const ValidationContext& ctx,
                        bool reject_reversals) {
  bool changed = true;
  while (changed && ring.size() >= 3) {
    changed = false;
    for (std::size_t i = 0; i < ring.size(); ++i) {
      const std::size_t p = (i + ring.size() - 1) % ring.size();
      const std::size_t n = (i + 1) % ring.size();
      const RPoint d1 = ring[i] - ring[p];
      const RPoint d2 = ring[n] - ring[i];
      const Real cr = cross(d1, d2);
      if (std::fabs(cr) <= ctx.cross_eps()) {
        if (dot(d1, d2) < 0.0L) {
          if (reject_reversals) {
            return {ErrorCode::degenerate_edge,
                    "a ring backtracks along an edge"};
          }
          continue;
        }
        if (dot(ring[i] - ring[p], ring[i] - ring[n]) <=
            ctx.pos_eps() * ctx.pos_eps()) {
          ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
          changed = true;
          break;
        }
      }
    }
  }
  return {};
}

Status normalize_input(const Polygon& polygon, const Options& options,
                       std::vector<RingData>& output, Real& scale,
                       Real& pos_eps, Real& time_eps) {
  std::vector<std::vector<RPoint>> raw;
  raw.reserve(1 + polygon.holes.size());
  auto append_ring = [&](const std::vector<Point>& src) -> Status {
    if (src.size() < 3) {
      return {ErrorCode::too_few_vertices,
              "each input ring needs at least three vertices"};
    }
    std::vector<RPoint> ring;
    ring.reserve(src.size());
    for (const Point& p : src) {
      if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
        return {ErrorCode::non_finite_coordinate,
                "polygon coordinate is NaN or infinity"};
      }
      ring.push_back(to_rpoint(p));
    }
    std::vector<RPoint> distinct;
    distinct.reserve(ring.size());
    for (const RPoint& p : ring) {
      if (distinct.empty() || distance2(distinct.back(), p) > 0.0L) {
        distinct.push_back(p);
      }
    }
    if (distinct.size() > 1 &&
        distance2(distinct.front(), distinct.back()) <= 0.0L) {
      distinct.pop_back();
    }
    if (distinct.size() < 3) {
      return {ErrorCode::too_few_vertices,
              "a ring has fewer than three distinct vertices"};
    }
    raw.push_back(std::move(distinct));
    return {};
  };

  Status st = append_ring(polygon.outer);
  if (!st) {
    return st;
  }
  for (const auto& h : polygon.holes) {
    st = append_ring(h);
    if (!st) {
      return st;
    }
  }

  RBox box;
  for (const auto& ring : raw) {
    for (const RPoint& p : ring) {
      box.include(p);
    }
  }
  const Real extent = std::max(box.maxx - box.minx, box.maxy - box.miny);
  scale = extent > 0.0L ? extent : 1.0L;
  if (!std::isfinite(scale) || scale <= 0.0L) {
    return {ErrorCode::degenerate_polygon, "invalid coordinate extent"};
  }

  ValidationContext ctx(scale);
  pos_eps = ctx.pos_eps();
  time_eps = std::max(scale * 1.0e-14L, 1.0e-30L);
  if (options.tolerance > 0.0 && std::isfinite(options.tolerance)) {
    const Real requested = static_cast<Real>(options.tolerance);
    pos_eps = std::max(requested, std::numeric_limits<Real>::epsilon() *
                                      scale * 64.0L);
    time_eps = pos_eps;
  }
  ValidationContext vctx = ctx;
  (void)vctx;

  if (options.validate_input) {
    for (const auto& ring : raw) {
      Real twice = 0.0L;
      for (std::size_t i = 0; i < ring.size(); ++i) {
        const RPoint& a = ring[i];
        const RPoint& b = ring[(i + 1) % ring.size()];
        if (distance2(a, b) <= 0.0L) {
          return {ErrorCode::degenerate_edge, "zero-length ring edge"};
        }
        twice += a.x * b.y - a.y * b.x;
      }
      st = validate_ring_simple(ring, ctx, ErrorCode::self_intersection);
      if (!st) {
        return st;
      }
      if (std::fabs(twice) <= scale * scale * 1.0e-28L) {
        return {ErrorCode::degenerate_polygon, "a ring has zero area"};
      }
    }
    st = validate_ring_pairs(raw, ctx);
    if (!st) {
      return st;
    }
  }

  std::vector<int> depth(raw.size(), 0);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const RPoint probe = raw[i].front();
    int count = 0;
    for (std::size_t j = 0; j < raw.size(); ++j) {
      if (i == j) {
        continue;
      }
      const int side = point_in_ring(raw[j], probe, ctx);
      if (side == 0) {
        return {ErrorCode::overlapping_contours,
                "a contour vertex lies on another contour"};
      }
      if (side > 0) {
        ++count;
      }
    }
    depth[i] = count;
  }
  int top_level = 0;
  for (int d : depth) {
    top_level += (d == 0 ? 1 : 0);
  }
  if (top_level != 1 || depth.front() != 0) {
    return {ErrorCode::invalid_hole_nesting,
            "the outer ring must be the unique top-level contour"};
  }

  output.clear();
  output.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    std::vector<RPoint> ring = std::move(raw[i]);
    const int want = (depth[i] % 2 == 0) ? 1 : -1;
    const Real area = ring_signed_area(ring);
    const int have = area >= 0.0L ? 1 : -1;
    if (want != have) {
      std::reverse(ring.begin(), ring.end());
    }
    st = remove_collinear(ring, ctx, true);
    if (!st) {
      return st;
    }
    if (ring.size() < 3) {
      return {ErrorCode::too_few_vertices,
              "a ring is degenerate after collinear-vertex removal"};
    }
    output.push_back({std::move(ring), depth[i], want});
  }
  return {};
}

struct Line {
  Real nx = 0.0L;
  Real ny = 0.0L;
  Real h = 0.0L;
};

struct WEdge {
  int id = -1;
  int from = -1;
  int to = -1;
  Line line;
  int orig = -1;
  bool active = false;
  std::uint64_t version = 0;
};

struct WVertex {
  int id = -1;
  int prev_edge = -1;
  int next_edge = -1;
  Line in_line;
  Line out_line;
  RPoint p0;
  RPoint velocity;
  bool active = false;
  bool degenerate = false;
  bool reflex = false;
  int birth_node = -1;
  Real birth_time = 0.0L;
  int left_face = -1;
  int right_face = -1;
};

enum class CandidateKind : std::uint8_t { none, split, vertex };

struct VertexCandidate {
  Real time = kInf;
  CandidateKind kind = CandidateKind::none;
  int other = -1;
  int edge = -1;
  std::uint64_t edge_version = 0;
  bool queued = false;
};

struct EdgeKey {
  Real time;
  int edge;
  bool operator<(const EdgeKey& other) const {
    if (time != other.time) {
      return time < other.time;
    }
    return edge < other.edge;
  }
};

struct VertexKey {
  Real time;
  int vertex;
  bool operator<(const VertexKey& other) const {
    if (time != other.time) {
      return time < other.time;
    }
    return vertex < other.vertex;
  }
};

class SkeletonBuilder {
 public:
  SkeletonBuilder(std::vector<RingData> rings,
                  const std::vector<double>& distances, const Options& options,
                  Real scale, Real pos_eps, Real time_eps)
      : rings_(std::move(rings)),
        distances_(distances),
        options_(options),
        scale_(scale),
        pos_eps_(pos_eps),
        time_eps_(time_eps) {
    result_.status.code = ErrorCode::none;
  }

  BuildResult run() {
    if (!initialize()) {
      return std::move(result_);
    }
    if (!prepare_offsets()) {
      return std::move(result_);
    }
    if (!simulate()) {
      return std::move(result_);
    }
    result_.skeleton.complete = true;
    result_.skeleton.offsets.resize(distances_.size());
    for (std::size_t i = 0; i < distances_.size(); ++i) {
      result_.skeleton.offsets[i].distance = distances_[i];
    }
    for (const auto& snap : snapshots_) {
      if (options_.validate_output &&
          !validate_offset_polygon(snap.polygon)) {
        fail(ErrorCode::numeric_failure,
             "an offset ring became self-intersecting");
        return std::move(result_);
      }
      result_.skeleton.offsets[snap.index] = snap.polygon;
    }
    finalize_skeleton_edges();
    return std::move(result_);
  }

 private:
  struct Snapshot {
    std::size_t index;
    OffsetPolygon polygon;
  };

  bool fail(ErrorCode code, std::string text) {
    result_.status.code = code;
    result_.status.message = std::move(text);
    return false;
  }

  static Line edge_line(const RPoint& a, const RPoint& b, bool& ok) {
    const RPoint d = b - a;
    const Real len = length(d);
    if (len <= 0.0L || !std::isfinite(len)) {
      ok = false;
      return {};
    }
    ok = true;
    return {-d.y / len, d.x / len, (-d.y * a.x + d.x * a.y) / len};
  }

  bool initialize() {
    int orig = 0;
    for (const RingData& ring : rings_) {
      const std::size_t n = ring.points.size();
      std::vector<int> vs(n);
      std::vector<int> es(n);
      for (std::size_t i = 0; i < n; ++i) {
        const RPoint& a = ring.points[i];
        const RPoint& b = ring.points[(i + 1) % n];
        bool ok = false;
        Line line = edge_line(a, b, ok);
        if (!ok) {
          return fail(ErrorCode::degenerate_edge,
                      "wavefront edge has non-positive length");
        }
        WEdge e;
        e.id = static_cast<int>(edges_.size());
        e.from = -1;
        e.to = -1;
        e.line = line;
        e.orig = orig++;
        e.active = true;
        edges_.push_back(e);
        es[i] = e.id;
      }
      for (std::size_t i = 0; i < n; ++i) {
        WVertex v;
        v.id = static_cast<int>(vertices_.size());
        v.prev_edge = es[(i + n - 1) % n];
        v.next_edge = es[i];
        v.in_line = edges_[v.prev_edge].line;
        v.out_line = edges_[v.next_edge].line;
        v.active = true;
        v.birth_time = 0.0L;
        v.left_face = edges_[v.prev_edge].orig;
        v.right_face = edges_[v.next_edge].orig;
        v.birth_node = add_initial_node(ring.points[i], 0.0L);
        set_vertex_motion(v, ring.points[i]);
        vertices_.push_back(v);
        vs[i] = v.id;
      }
      for (std::size_t i = 0; i < n; ++i) {
        edges_[es[i]].from = vs[i];
        edges_[es[i]].to = vs[(i + 1) % n];
      }
    }
    active_edges_ = static_cast<int>(edges_.size());
    active_vertices_ = static_cast<int>(vertices_.size());
    base_vertex_count_ = vertices_.size();
    edge_candidates_.resize(edges_.size());
    vertex_candidates_.resize(vertices_.size());
    edge_queue_.clear();
    vertex_queue_.clear();
    for (auto& e : edges_) {
      update_edge_candidate(e.id, true);
    }
    for (auto& v : vertices_) {
      update_vertex_candidate(v.id, true);
    }
    return true;
  }

  int add_initial_node(const RPoint& p, Real t) {
    SkeletonNode node;
    node.id = result_.skeleton.nodes.size();
    node.point = to_point(p);
    node.time = static_cast<double>(t);
    result_.skeleton.nodes.push_back(node);
    return static_cast<int>(node.id);
  }

  long long time_bucket(Real t) const {
    const Real q = std::floor(t / std::max(time_eps_, 1.0e-30L));
    if (q <= static_cast<Real>(std::numeric_limits<long long>::min())) {
      return std::numeric_limits<long long>::min();
    }
    if (q >= static_cast<Real>(std::numeric_limits<long long>::max())) {
      return std::numeric_limits<long long>::max();
    }
    return static_cast<long long>(q);
  }

  int add_event_node(const RPoint& p, Real t) {
    const long long b = time_bucket(t);
    for (long long db = -2; db <= 2; ++db) {
      auto it = node_buckets_.find(b + db);
      if (it == node_buckets_.end()) {
        continue;
      }
      for (int id : it->second) {
        const auto& n = result_.skeleton.nodes[static_cast<std::size_t>(id)];
        const Real dt = std::fabs(static_cast<Real>(n.time) - t);
        const RPoint q = to_rpoint(n.point);
        if (dt <= time_eps_ * 32.0L &&
            distance2(q, p) <=
                (pos_eps_ * 8.0L) * (pos_eps_ * 8.0L)) {
          return id;
        }
      }
    }
    const int id = add_initial_node(p, t);
    node_buckets_[b].push_back(id);
    return id;
  }

  void set_vertex_motion(WVertex& v, const RPoint& fallback) {
    const Real det = cross({v.in_line.nx, v.in_line.ny},
                           {v.out_line.nx, v.out_line.ny});
    const Real det_eps = std::numeric_limits<Real>::epsilon() * 4096.0L;
    if (std::fabs(det) <= det_eps) {
      v.degenerate = true;
      v.reflex = false;
      v.p0 = fallback;
      v.velocity = {0.0L, 0.0L};
      return;
    }
    v.degenerate = false;
    v.reflex = det < 0.0L;
    v.velocity = {(v.out_line.ny - v.in_line.ny) / det,
                  (v.in_line.nx - v.out_line.nx) / det};
    v.p0 = {((v.in_line.h * v.out_line.ny -
              v.in_line.ny * v.out_line.h) /
             det),
            ((v.in_line.nx * v.out_line.h -
              v.in_line.h * v.out_line.nx) /
             det)};
  }

  RPoint pos_at(const WVertex& v, Real t) const {
    return v.p0 + v.velocity * t;
  }

  Real edge_length_at(const WEdge& e, Real t) const {
    const WVertex& a = vertices_[static_cast<std::size_t>(e.from)];
    const WVertex& b = vertices_[static_cast<std::size_t>(e.to)];
    return length(pos_at(a, t) - pos_at(b, t));
  }

  bool is_adjacent(int v, int e) const {
    const WVertex& vv = vertices_[static_cast<std::size_t>(v)];
    const WEdge& ee = edges_[static_cast<std::size_t>(e)];
    return vv.prev_edge == e || vv.next_edge == e || ee.from == v ||
           ee.to == v;
  }

  bool are_adjacent_vertices(int a, int b) const {
    const WVertex& va = vertices_[static_cast<std::size_t>(a)];
    const WEdge& ne = edges_[static_cast<std::size_t>(va.next_edge)];
    const WEdge& pe = edges_[static_cast<std::size_t>(va.prev_edge)];
    return ne.to == b || pe.from == b;
  }

  Real split_time(int vid, int eid, Real min_time) const {
    const WVertex& v = vertices_[static_cast<std::size_t>(vid)];
    const WEdge& e = edges_[static_cast<std::size_t>(eid)];
    if (v.degenerate) {
      return kInf;
    }
    const Real den = e.line.nx * v.velocity.x + e.line.ny * v.velocity.y -
                     1.0L;
    if (den >= -std::numeric_limits<Real>::epsilon() * 1024.0L) {
      return kInf;
    }
    const Real num = e.line.h - (e.line.nx * v.p0.x + e.line.ny * v.p0.y);
    const Real t = num / den;
    if (!std::isfinite(t) || t <= min_time) {
      return kInf;
    }
    const RPoint q = pos_at(v, t);
    const WVertex& a = vertices_[static_cast<std::size_t>(e.from)];
    const WVertex& b = vertices_[static_cast<std::size_t>(e.to)];
    const RPoint pa = pos_at(a, t);
    const RPoint pb = pos_at(b, t);
    const RPoint d = pb - pa;
    const Real l2 = length2(d);
    if (l2 <= (pos_eps_ * 8.0L) * (pos_eps_ * 8.0L)) {
      return kInf;
    }
    const Real u = dot(q - pa, d) / l2;
    const Real frac = 1.0e-12L;
    if (u <= frac || u >= 1.0L - frac) {
      return kInf;
    }
    const RPoint foot = pa + d * u;
    if (distance2(foot, q) >
        (pos_eps_ * 64.0L) * (pos_eps_ * 64.0L)) {
      return kInf;
    }
    return t;
  }

  Real vertex_collision_time(int a, int b, Real min_time) const {
    if (a == b) {
      return kInf;
    }
    const WVertex& va = vertices_[static_cast<std::size_t>(a)];
    const WVertex& vb = vertices_[static_cast<std::size_t>(b)];
    const RPoint dv = vb.velocity - va.velocity;
    const Real dv2 = length2(dv);
    if (dv2 <= std::numeric_limits<Real>::epsilon()) {
      return kInf;
    }
    const RPoint delta = vb.p0 - va.p0;
    const Real t = -dot(delta, dv) / dv2;
    if (!std::isfinite(t) || t <= min_time) {
      return kInf;
    }
    if (t <= std::max(va.birth_time, vb.birth_time) +
                 time_eps_ * 8.0L) {
      return kInf;
    }
    const RPoint qa = pos_at(va, t);
    const RPoint qb = pos_at(vb, t);
    if (distance2(qa, qb) >
        (pos_eps_ * 64.0L) * (pos_eps_ * 64.0L)) {
      return kInf;
    }
    return t;
  }

  Real edge_collapse_time(int eid, Real min_time) const {
    const WEdge& e = edges_[static_cast<std::size_t>(eid)];
    if (!e.active) {
      return kInf;
    }
    const WVertex& a = vertices_[static_cast<std::size_t>(e.from)];
    const WVertex& b = vertices_[static_cast<std::size_t>(e.to)];
    const RPoint d{e.line.ny * -1.0L, e.line.nx};
    const RPoint delta = b.p0 - a.p0;
    const RPoint dv = b.velocity - a.velocity;
    const Real den = dot(d, dv);
    if (std::fabs(den) <= std::numeric_limits<Real>::epsilon() * 1024.0L) {
      return kInf;
    }
    const Real t = -dot(d, delta) / den;
    if (!std::isfinite(t) || t <= min_time) {
      return kInf;
    }
    const RPoint pa = pos_at(a, t);
    const RPoint pb = pos_at(b, t);
    if (distance2(pa, pb) >
        (pos_eps_ * 256.0L) * (pos_eps_ * 256.0L)) {
      return kInf;
    }
    return t;
  }

  void remove_edge_key(int eid) {
    auto& c = edge_candidates_[static_cast<std::size_t>(eid)];
    if (c.queued) {
      edge_queue_.erase(EdgeKey{c.time, eid});
      c.queued = false;
    }
    c.time = kInf;
  }

  void update_edge_candidate(int eid, bool allow_future = true) {
    if (eid < 0) {
      return;
    }
    remove_edge_key(eid);
    if (!edges_[static_cast<std::size_t>(eid)].active) {
      return;
    }
    Real t = edge_collapse_time(eid, current_time_ - time_eps_ * 4.0L);
    if (!std::isfinite(t) || (!allow_future && t <= current_time_)) {
      return;
    }
    auto& c = edge_candidates_[static_cast<std::size_t>(eid)];
    c.time = t;
    c.queued = true;
    edge_queue_.insert(EdgeKey{t, eid});
  }

  void remove_vertex_key(int vid) {
    auto& c = vertex_candidates_[static_cast<std::size_t>(vid)];
    if (c.queued) {
      vertex_queue_.erase(VertexKey{c.time, vid});
      c.queued = false;
    }
    c.time = kInf;
    c.kind = CandidateKind::none;
    c.other = -1;
    c.edge = -1;
  }

  void set_vertex_candidate(int vid, Real t, CandidateKind kind, int other,
                            int edge, std::uint64_t version) {
    auto& c = vertex_candidates_[static_cast<std::size_t>(vid)];
    if (c.queued) {
      vertex_queue_.erase(VertexKey{c.time, vid});
      c.queued = false;
    }
    if (!std::isfinite(t) ||
        t <= current_time_ - time_eps_ * 4.0L) {
      c.time = kInf;
      c.kind = CandidateKind::none;
      return;
    }
    c.time = t;
    c.kind = kind;
    c.other = other;
    c.edge = edge;
    c.edge_version = version;
    c.queued = true;
    vertex_queue_.insert(VertexKey{t, vid});
  }

  void offer_split_edge_to_vertices(int eid) {
    if (eid < 0 || !edges_[static_cast<std::size_t>(eid)].active) {
      return;
    }
    for (auto& v : vertices_) {
      if (!v.active || v.degenerate || !v.reflex ||
          is_adjacent(v.id, eid)) {
        continue;
      }
      const Real t =
          split_time(v.id, eid, current_time_ - time_eps_ * 4.0L);
      auto& c = vertex_candidates_[static_cast<std::size_t>(v.id)];
      if (std::isfinite(t) && t < c.time) {
        set_vertex_candidate(v.id, t, CandidateKind::split, -1, eid,
                             edges_[static_cast<std::size_t>(eid)].version);
      }
    }
  }

  void update_vertex_candidate(int vid, bool force = false) {
    if (vid < 0 || !vertices_[static_cast<std::size_t>(vid)].active) {
      return;
    }
    if (!vertices_[static_cast<std::size_t>(vid)].reflex) {
      remove_vertex_key(vid);
      return;
    }
    if (!force && vertex_candidates_[static_cast<std::size_t>(vid)].queued) {
      return;
    }
    VertexCandidate best;
    for (const auto& e : edges_) {
      if (!e.active || is_adjacent(vid, e.id)) {
        continue;
      }
      const Real t =
          split_time(vid, e.id, current_time_ - time_eps_ * 4.0L);
      if (t < best.time) {
        best.time = t;
        best.kind = CandidateKind::split;
        best.other = -1;
        best.edge = e.id;
        best.edge_version = e.version;
      }
    }
    for (const auto& w : vertices_) {
      if (!w.active || w.id == vid || are_adjacent_vertices(vid, w.id)) {
        continue;
      }
      const Real t = vertex_collision_time(
          vid, w.id, current_time_ - time_eps_ * 4.0L);
      if (t < best.time) {
        best.time = t;
        best.kind = CandidateKind::vertex;
        best.other = w.id;
        best.edge = -1;
        best.edge_version = 0;
      }
    }
    set_vertex_candidate(vid, best.time, best.kind, best.other, best.edge,
                         best.edge_version);
  }

  int make_vertex(int prev_edge, int next_edge, Real birth_time, int node,
                  const RPoint& fallback) {
    WVertex v;
    v.id = static_cast<int>(vertices_.size());
    v.prev_edge = prev_edge;
    v.next_edge = next_edge;
    v.in_line = edges_[static_cast<std::size_t>(prev_edge)].line;
    v.out_line = edges_[static_cast<std::size_t>(next_edge)].line;
    v.active = true;
    v.birth_time = birth_time;
    v.birth_node = node;
    v.left_face = edges_[static_cast<std::size_t>(prev_edge)].orig;
    v.right_face = edges_[static_cast<std::size_t>(next_edge)].orig;
    set_vertex_motion(v, fallback);
    vertices_.push_back(v);
    vertex_candidates_.push_back({});
    ++active_vertices_;
    return v.id;
  }

  int make_edge(int from, int to, const Line& line, int orig) {
    WEdge e;
    e.id = static_cast<int>(edges_.size());
    e.from = from;
    e.to = to;
    e.line = line;
    e.orig = orig;
    e.active = true;
    e.version = 1;
    edges_.push_back(e);
    edge_candidates_.push_back({});
    ++active_edges_;
    return e.id;
  }

  void trace_vertex_to_node(int vid, int node, Real t) {
    WVertex& v = vertices_[static_cast<std::size_t>(vid)];
    if (!v.active) {
      return;
    }
    if (v.birth_node != node && v.birth_node >= 0) {
      SkeletonEdge ge;
      ge.from = static_cast<std::size_t>(v.birth_node);
      ge.to = static_cast<std::size_t>(node);
      ge.face_left = v.left_face;
      ge.face_right = v.right_face;
      ge.birth_time = static_cast<double>(v.birth_time);
      ge.death_time = static_cast<double>(t);
      if (ge.from != ge.to) {
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr, "trace v%d birth=%d -> node%d faces %d/%d\n",
                       vid, v.birth_node, node, v.left_face, v.right_face);
        }
        graph_edges_.push_back(ge);
      }
    }
    v.active = false;
    --active_vertices_;
  }

  void deactivate_edge(int eid) {
    if (eid < 0) {
      return;
    }
    auto& e = edges_[static_cast<std::size_t>(eid)];
    if (e.active) {
      e.active = false;
      --active_edges_;
      remove_edge_key(eid);
      auto& c = edge_candidates_[static_cast<std::size_t>(eid)];
      c.time = kInf;
    }
  }

  bool process_edge_collapse(int eid, Real t, bool stabilizing) {
    WEdge& e = edges_[static_cast<std::size_t>(eid)];
    if (!e.active) {
      return true;
    }
    const int aid = e.from;
    const int bid = e.to;
    if (aid < 0 || bid < 0 || !vertices_[static_cast<std::size_t>(aid)].active ||
        !vertices_[static_cast<std::size_t>(bid)].active) {
      return true;
    }
    WVertex& a = vertices_[static_cast<std::size_t>(aid)];
    WVertex& b = vertices_[static_cast<std::size_t>(bid)];
    if (a.prev_edge == bid) {
      return true;
    }
    const int p = a.prev_edge;
    const int q = b.next_edge;
    if (p == q || p == eid || q == eid) {
      return finalize_component_from_edge(eid, t);
    }
    const RPoint qa = pos_at(a, t);
    const RPoint qb = pos_at(b, t);
    RPoint where = (qa + qb) * 0.5L;
    const int node = add_event_node(where, t);
    trace_vertex_to_node(aid, node, t);
    trace_vertex_to_node(bid, node, t);
    deactivate_edge(eid);
    if (p >= 0) {
      edges_[static_cast<std::size_t>(p)].to = -1;
    }
    if (q >= 0) {
      edges_[static_cast<std::size_t>(q)].from = -1;
    }
    const int cid = make_vertex(p, q, t, node, where);
    edges_[static_cast<std::size_t>(p)].to = cid;
    edges_[static_cast<std::size_t>(q)].from = cid;
    ++edges_[static_cast<std::size_t>(p)].version;
    ++edges_[static_cast<std::size_t>(q)].version;
    if (!stabilizing) {
      update_edge_candidate(p);
      update_edge_candidate(q);
      update_vertex_candidate(edges_[static_cast<std::size_t>(p)].from);
      update_vertex_candidate(edges_[static_cast<std::size_t>(q)].to);
    }
    update_vertex_candidate(cid, true);
    return true;
  }

  bool finalize_component_from_edge(int eid, Real t) {
    WEdge& e = edges_[static_cast<std::size_t>(eid)];
    if (!e.active) {
      return true;
    }
    const int a = e.from;
    const int b = e.to;
    std::vector<int> ev{eid};
    std::vector<int> vv{a, b};
    const RPoint pa = pos_at(vertices_[static_cast<std::size_t>(a)], t);
    const RPoint pb = pos_at(vertices_[static_cast<std::size_t>(b)], t);
    const int na = add_event_node(pa, t);
    const int nb = add_event_node(pb, t);
    trace_vertex_to_node(a, na, t);
    trace_vertex_to_node(b, nb, t);
    deactivate_edge(eid);
    if (na != nb && distance2(pa, pb) > pos_eps_ * pos_eps_) {
      if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
        std::fprintf(stderr, "flat edge %d-%d\n", na, nb);
      }
      SkeletonEdge ge;
      ge.from = static_cast<std::size_t>(na);
      ge.to = static_cast<std::size_t>(nb);
      ge.face_left = e.orig;
      ge.face_right = (edges_[static_cast<std::size_t>(
                           vertices_[static_cast<std::size_t>(a)].next_edge)]
                           .orig);
      ge.birth_time = static_cast<double>(t);
      ge.death_time = static_cast<double>(t);
      graph_edges_.push_back(ge);
    }
    return true;
  }

  bool process_split(int vid, int eid, Real t) {
    if (!vertices_[static_cast<std::size_t>(vid)].active ||
        !edges_[static_cast<std::size_t>(eid)].active) {
      return true;
    }
    WVertex& v = vertices_[static_cast<std::size_t>(vid)];
    WEdge& e = edges_[static_cast<std::size_t>(eid)];
    const int p = v.prev_edge;
    const int n = v.next_edge;
    const int a = e.from;
    const int b = e.to;
    const Line line = e.line;
    const int orig = e.orig;
    const RPoint q = pos_at(v, t);
    const int node = add_event_node(q, t);
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      const RPoint pa = pos_at(vertices_[static_cast<std::size_t>(a)], t);
      const RPoint pb = pos_at(vertices_[static_cast<std::size_t>(b)], t);
      const Real u = dot(q - pa, pb - pa) / std::max(length2(pb - pa), 1e-300L);
      std::fprintf(stderr,
                   "  split v%d on e%d at (%.17Lg,%.17Lg), edge %d->%d u=%.17Lg\n",
                   vid, eid, q.x, q.y, a, b, u);
    }
    trace_vertex_to_node(vid, node, t);
    deactivate_edge(eid);

    const int e1 = make_edge(a, -1, line, orig);
    const int e2 = make_edge(-1, b, line, orig);
    const int q1 = make_vertex(e1, n, t, node, q);
    const int q2 = make_vertex(p, e2, t, node, q);
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      std::fprintf(stderr,
                   "  split children q%d vel=(%.17Lg,%.17Lg) q%d "
                   "vel=(%.17Lg,%.17Lg) dets=(%.17Lg,%.17Lg)\n",
                   q1, vertices_[static_cast<std::size_t>(q1)].velocity.x,
                   vertices_[static_cast<std::size_t>(q1)].velocity.y, q2,
                   vertices_[static_cast<std::size_t>(q2)].velocity.x,
                   vertices_[static_cast<std::size_t>(q2)].velocity.y,
                   cross({edges_[static_cast<std::size_t>(e1)].line.nx,
                          edges_[static_cast<std::size_t>(e1)].line.ny},
                         {edges_[static_cast<std::size_t>(n)].line.nx,
                          edges_[static_cast<std::size_t>(n)].line.ny}),
                   cross({edges_[static_cast<std::size_t>(p)].line.nx,
                          edges_[static_cast<std::size_t>(p)].line.ny},
                         {edges_[static_cast<std::size_t>(e2)].line.nx,
                          edges_[static_cast<std::size_t>(e2)].line.ny}));
    }
    edges_[static_cast<std::size_t>(e1)].to = q1;
    edges_[static_cast<std::size_t>(e2)].from = q2;
    edges_[static_cast<std::size_t>(p)].to = q2;
    edges_[static_cast<std::size_t>(n)].from = q1;
    ++edges_[static_cast<std::size_t>(p)].version;
    ++edges_[static_cast<std::size_t>(n)].version;
    if (a >= 0) {
      vertices_[static_cast<std::size_t>(a)].next_edge = e1;
    }
    if (b >= 0) {
      vertices_[static_cast<std::size_t>(b)].prev_edge = e2;
    }

    update_edge_candidate(p);
    update_edge_candidate(n);
    update_edge_candidate(e1);
    update_edge_candidate(e2);
    update_vertex_candidate(a);
    update_vertex_candidate(b);
    update_vertex_candidate(edges_[static_cast<std::size_t>(p)].from);
    update_vertex_candidate(edges_[static_cast<std::size_t>(n)].to);
    update_vertex_candidate(q1, true);
    update_vertex_candidate(q2, true);
    offer_split_edge_to_vertices(e1);
    offer_split_edge_to_vertices(e2);
    offer_split_edge_to_vertices(p);
    offer_split_edge_to_vertices(n);
    return true;
  }

  bool process_vertex_collision(int aid, int bid, Real t) {
    if (!vertices_[static_cast<std::size_t>(aid)].active ||
        !vertices_[static_cast<std::size_t>(bid)].active ||
        are_adjacent_vertices(aid, bid)) {
      return true;
    }
    WVertex& a = vertices_[static_cast<std::size_t>(aid)];
    WVertex& b = vertices_[static_cast<std::size_t>(bid)];
    const int p = a.prev_edge;
    const int n = a.next_edge;
    const int r = b.prev_edge;
    const int s = b.next_edge;
    if (p < 0 || n < 0 || r < 0 || s < 0 || p == s || n == r) {
      return true;
    }
    const RPoint qa = pos_at(a, t);
    const RPoint qb = pos_at(b, t);
    const RPoint q = (qa + qb) * 0.5L;
    const int node = add_event_node(q, t);
    trace_vertex_to_node(aid, node, t);
    trace_vertex_to_node(bid, node, t);

    auto ray_angle = [&](int other_vertex) -> Real {
      if (other_vertex < 0 ||
          other_vertex >= static_cast<int>(vertices_.size())) {
        return 0.0L;
      }
      const RPoint rp =
          pos_at(vertices_[static_cast<std::size_t>(other_vertex)], t) - q;
      return std::atan2(rp.y, rp.x);
    };
    const int a_prev_v = edges_[static_cast<std::size_t>(p)].from;
    const int a_next_v = edges_[static_cast<std::size_t>(n)].to;
    const int b_prev_v = edges_[static_cast<std::size_t>(r)].from;
    const int b_next_v = edges_[static_cast<std::size_t>(s)].to;
    std::array<Real, 4> angles{ray_angle(a_prev_v), ray_angle(a_next_v),
                               ray_angle(b_prev_v), ray_angle(b_next_v)};
    std::array<int, 4> rank{};
    for (int i = 0; i < 4; ++i) {
      rank[i] = 0;
      for (int j = 0; j < 4; ++j) {
        if (angles[j] < angles[i] ||
            (angles[j] == angles[i] && j < i)) {
          ++rank[i];
        }
      }
    }
    auto adjacent_rank = [&](int x, int y) {
      const int d = std::abs(x - y);
      return d == 1 || d == 3;
    };
    const int cross_score = static_cast<int>(adjacent_rank(rank[0], rank[3])) +
                            static_cast<int>(adjacent_rank(rank[2], rank[1]));
    const int direct_score = static_cast<int>(adjacent_rank(rank[0], rank[1])) +
                             static_cast<int>(adjacent_rank(rank[2], rank[3]));
    const bool cross_pairing = cross_score >= direct_score;
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      auto speed = [&](const Line& l1, const Line& l2) {
        const Real det = cross({l1.nx, l1.ny}, {l2.nx, l2.ny});
        if (std::fabs(det) < 1e-30L) {
          return kInf;
        }
        const RPoint vel{(l2.ny - l1.ny) / det, (l1.nx - l2.nx) / det};
        return length(vel);
      };
      const Real cross_max =
          std::max(speed(edges_[static_cast<std::size_t>(r)].line,
                         edges_[static_cast<std::size_t>(n)].line),
                   speed(edges_[static_cast<std::size_t>(p)].line,
                         edges_[static_cast<std::size_t>(s)].line));
      const Real direct_max =
          std::max(speed(edges_[static_cast<std::size_t>(p)].line,
                         edges_[static_cast<std::size_t>(n)].line),
                   speed(edges_[static_cast<std::size_t>(r)].line,
                         edges_[static_cast<std::size_t>(s)].line));
      std::fprintf(stderr,
                   "  vertex collision %d-%d pairing=%s scores=%d/%d\n", aid,
                   bid, cross_pairing ? "cross" : "direct", cross_score,
                   direct_score);
      std::fprintf(stderr, "    maxspeeds cross=%.17Lg direct=%.17Lg\n",
                   cross_max, direct_max);
    }

    int q1 = -1;
    int q2 = -1;
    if (cross_pairing) {
      q1 = make_vertex(r, n, t, node, q);
      q2 = make_vertex(p, s, t, node, q);
      edges_[static_cast<std::size_t>(r)].to = q1;
      edges_[static_cast<std::size_t>(n)].from = q1;
      edges_[static_cast<std::size_t>(p)].to = q2;
      edges_[static_cast<std::size_t>(s)].from = q2;
    } else {
      q1 = make_vertex(p, n, t, node, q);
      q2 = make_vertex(r, s, t, node, q);
      edges_[static_cast<std::size_t>(p)].to = q1;
      edges_[static_cast<std::size_t>(n)].from = q1;
      edges_[static_cast<std::size_t>(r)].to = q2;
      edges_[static_cast<std::size_t>(s)].from = q2;
    }
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      std::fprintf(stderr,
                   "    children q%d vel=(%.17Lg,%.17Lg) q%d "
                   "vel=(%.17Lg,%.17Lg)\n",
                   q1, vertices_[static_cast<std::size_t>(q1)].velocity.x,
                   vertices_[static_cast<std::size_t>(q1)].velocity.y, q2,
                   vertices_[static_cast<std::size_t>(q2)].velocity.x,
                   vertices_[static_cast<std::size_t>(q2)].velocity.y);
    }
    ++edges_[static_cast<std::size_t>(r)].version;
    ++edges_[static_cast<std::size_t>(n)].version;
    ++edges_[static_cast<std::size_t>(p)].version;
    ++edges_[static_cast<std::size_t>(s)].version;

    update_edge_candidate(p);
    update_edge_candidate(n);
    update_edge_candidate(r);
    update_edge_candidate(s);
    update_vertex_candidate(edges_[static_cast<std::size_t>(p)].from);
    update_vertex_candidate(edges_[static_cast<std::size_t>(n)].to);
    update_vertex_candidate(edges_[static_cast<std::size_t>(r)].from);
    update_vertex_candidate(edges_[static_cast<std::size_t>(s)].to);
    update_vertex_candidate(q1, true);
    update_vertex_candidate(q2, true);
    offer_split_edge_to_vertices(p);
    offer_split_edge_to_vertices(n);
    offer_split_edge_to_vertices(r);
    offer_split_edge_to_vertices(s);
    return true;
  }

  void finalize_two_cycle(int v0, int e0, int v1, int e1, Real t) {
    WVertex& a = vertices_[static_cast<std::size_t>(v0)];
    WVertex& b = vertices_[static_cast<std::size_t>(v1)];
    const RPoint pa = pos_at(a, t);
    const RPoint pb = pos_at(b, t);
    const int na = add_event_node(pa, t);
    const int nb = add_event_node(pb, t);
    trace_vertex_to_node(v0, na, t);
    trace_vertex_to_node(v1, nb, t);
    deactivate_edge(e0);
    deactivate_edge(e1);
    if (na != nb && distance2(pa, pb) > pos_eps_ * pos_eps_) {
      if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
        std::fprintf(stderr, "two-cycle flat edge %d-%d at t=%.17Lg\n", na, nb,
                     t);
      }
      SkeletonEdge ge;
      ge.from = static_cast<std::size_t>(na);
      ge.to = static_cast<std::size_t>(nb);
      ge.face_left = edges_[static_cast<std::size_t>(e0)].orig;
      ge.face_right = edges_[static_cast<std::size_t>(e1)].orig;
      ge.birth_time = static_cast<double>(t);
      ge.death_time = static_cast<double>(t);
      graph_edges_.push_back(ge);
    }
  }

  bool stabilize(Real t) {
    bool changed = true;
    while (changed) {
      changed = false;
      std::vector<int> seen(vertices_.size(), 0);
      int stamp = 0;
      for (auto& v : vertices_) {
        if (!v.active) {
          continue;
        }
        if (seen[static_cast<std::size_t>(v.id)] != 0) {
          continue;
        }
        ++stamp;
        std::vector<int> cycle_vertices;
        std::vector<int> cycle_edges;
        int cur = v.id;
        bool closed = false;
        for (std::size_t guard = 0; guard <= vertices_.size() + 1; ++guard) {
          if (cur < 0 ||
              cur >= static_cast<int>(vertices_.size()) ||
              !vertices_[static_cast<std::size_t>(cur)].active) {
            break;
          }
          if (seen[static_cast<std::size_t>(cur)] == stamp) {
            closed = cur == v.id;
            break;
          }
          seen[static_cast<std::size_t>(cur)] = stamp;
          cycle_vertices.push_back(cur);
          const int ne = vertices_[static_cast<std::size_t>(cur)].next_edge;
          if (ne < 0 || ne >= static_cast<int>(edges_.size()) ||
              !edges_[static_cast<std::size_t>(ne)].active) {
            break;
          }
          cycle_edges.push_back(ne);
          cur = edges_[static_cast<std::size_t>(ne)].to;
        }
        if (!closed) {
          return fail(ErrorCode::numeric_failure,
                      "wavefront topology became inconsistent");
        }
        if (cycle_vertices.size() == 2) {
          finalize_two_cycle(cycle_vertices[0], cycle_edges[0],
                             cycle_vertices[1], cycle_edges[1], t);
          changed = true;
          break;
        }
        if (cycle_vertices.size() == 1) {
          const int node =
              add_event_node(pos_at(vertices_[static_cast<std::size_t>(
                                        cycle_vertices[0])],
                                    t),
                             t);
          trace_vertex_to_node(cycle_vertices[0], node, t);
          deactivate_edge(cycle_edges[0]);
          changed = true;
          break;
        }
      }
      if (changed) {
        continue;
      }
    }
    return true;
  }

  bool prepare_offsets() {
    offset_order_.resize(distances_.size());
    std::iota(offset_order_.begin(), offset_order_.end(), 0);
    std::stable_sort(offset_order_.begin(), offset_order_.end(),
                     [&](std::size_t a, std::size_t b) {
                       return distances_[a] < distances_[b];
                     });
    snapshots_.reserve(distances_.size());
    return true;
  }

  bool simulate() {
    std::size_t next_snapshot = 0;
    std::size_t event_count = 0;
    const std::size_t soft_event_limit =
        std::max<std::size_t>(4096, vertices_.size() * 32);
    Real last_time = 0.0L;
    while (true) {
      while (next_snapshot < offset_order_.size()) {
        const Real target = static_cast<Real>(
            distances_[offset_order_[next_snapshot]]);
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr, "target %.17Lg active v=%d e=%d\n", target,
                       active_vertices_, active_edges_);
        }
        if (active_vertices_ <= 0 || active_edges_ <= 0) {
          OffsetPolygon empty;
          empty.distance =
              distances_[offset_order_[next_snapshot]];
          snapshots_.push_back({offset_order_[next_snapshot],
                                std::move(empty)});
          ++next_snapshot;
          continue;
        }
        while (true) {
          const bool has = peek_next_time(has_event_time_);
          if (std::getenv("ROOFSKEL_DEBUG") != nullptr && has) {
            std::fprintf(stderr, "  next %.17Lg\n", has_event_time_);
          }
          if (!has || has_event_time_ > target + time_eps_) {
            break;
          }
          if (++event_count > options_.max_events) {
            return fail(ErrorCode::event_limit,
                        "wavefront event limit exceeded");
          }
          if (event_count > soft_event_limit) {
            finalize_remaining_flat(current_time_);
            break;
          }
          bool did_event = false;
          if (!process_next_event(last_time, target + time_eps_, did_event)) {
            return false;
          }
          if (!did_event) {
            break;
          }
          if (active_vertices_ <= 0 || active_edges_ <= 0) {
            break;
          }
        }
        snapshots_.push_back(
            {offset_order_[next_snapshot], snapshot(target)});
        ++next_snapshot;
      }

      if (active_vertices_ <= 0 || active_edges_ <= 0) {
        break;
      }
      if (!peek_next_time(has_event_time_)) {
        if (schedule_fallback_event()) {
          continue;
        }
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr, "no event: active v=%d e=%d time=%.17Lg\n",
                       active_vertices_, active_edges_, current_time_);
          for (const auto& v : vertices_) {
            if (v.active) {
              std::fprintf(stderr, "  v%d prev=%d next=%d p=(%.17Lg,%.17Lg) vel=(%.17Lg,%.17Lg)\n",
                           v.id, v.prev_edge, v.next_edge, v.p0.x, v.p0.y,
                           v.velocity.x, v.velocity.y);
            }
          }
          for (const auto& e : edges_) {
            if (e.active) {
              std::fprintf(stderr, "  e%d from=%d to=%d\n", e.id, e.from,
                           e.to);
            }
          }
        }
        finalize_remaining_flat(current_time_);
        break;
      }
      if (++event_count > options_.max_events) {
        return fail(ErrorCode::event_limit, "wavefront event limit exceeded");
      }
      if (event_count > soft_event_limit) {
        finalize_remaining_flat(current_time_);
        break;
      }
      bool did_event = false;
      if (!process_next_event(last_time, kInf, did_event)) {
        return false;
      }
      if (!did_event) {
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr, "no pending valid event: active v=%d e=%d t=%.17Lg\n",
                       active_vertices_, active_edges_, current_time_);
          for (const auto& v : vertices_) {
            if (v.active) {
              std::fprintf(stderr,
                           "  av%d prev=%d next=%d p0=(%.17Lg,%.17Lg) vel=(%.17Lg,%.17Lg) birth=%.17Lg reflex=%d deg=%d\n",
                           v.id, v.prev_edge, v.next_edge, v.p0.x, v.p0.y,
                           v.velocity.x, v.velocity.y, v.birth_time,
                           v.reflex ? 1 : 0, v.degenerate ? 1 : 0);
            }
          }
          for (const auto& e : edges_) {
            if (e.active) {
              std::fprintf(stderr, "  ae%d %d->%d\n", e.id, e.from, e.to);
            }
          }
        }
        if (!schedule_fallback_event()) {
          finalize_remaining_flat(current_time_);
          break;
        }
        continue;
      }
    }
    result_.skeleton.collapse_time = static_cast<double>(last_time);
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      std::fprintf(stderr,
                   "events=%zu soft=%zu max_same=%zu active=%d t=%.17Lg\n",
                   event_count, soft_event_limit, max_same_time_events_,
                   active_vertices_, current_time_);
    }
    for (auto& snap : snapshots_) {
      (void)snap;
    }
    return true;
  }

  bool peek_next_time(Real& t) const {
    Real best = kInf;
    if (!edge_queue_.empty()) {
      best = std::min(best, edge_queue_.begin()->time);
    }
    if (!vertex_queue_.empty()) {
      best = std::min(best, vertex_queue_.begin()->time);
    }
    if (!std::isfinite(best)) {
      return false;
    }
    t = best;
    return true;
  }

  bool schedule_fallback_event() {
    Real best_time = kInf;
    CandidateKind best_kind = CandidateKind::none;
    int best_v = -1;
    int best_other = -1;
    int best_edge = -1;
    std::uint64_t best_version = 0;
    int fallback_edge_event = -1;
    Real fallback_edge_time = kInf;
    for (const auto& e : edges_) {
      if (!e.active) {
        continue;
      }
      const Real t =
          edge_collapse_time(e.id, current_time_ - time_eps_ * 8.0L);
      if (t < fallback_edge_time) {
        fallback_edge_time = t;
        fallback_edge_event = e.id;
      }
    }
    for (const auto& v : vertices_) {
      if (!v.active) {
        continue;
      }
      for (const auto& e : edges_) {
        if (!e.active || is_adjacent(v.id, e.id)) {
          continue;
        }
        const Real t =
            split_time(v.id, e.id, current_time_ - time_eps_ * 8.0L);
        if (t < best_time) {
          best_time = t;
          best_kind = CandidateKind::split;
          best_v = v.id;
          best_other = -1;
          best_edge = e.id;
          best_version = e.version;
        }
      }
      for (const auto& w : vertices_) {
        if (!w.active || w.id <= v.id || are_adjacent_vertices(v.id, w.id)) {
          continue;
        }
        const Real t = vertex_collision_time(
            v.id, w.id, current_time_ - time_eps_ * 8.0L);
        if (t < best_time) {
          best_time = t;
          best_kind = CandidateKind::vertex;
          best_v = v.id;
          best_other = w.id;
          best_edge = -1;
          best_version = 0;
        }
      }
    }
    if (std::isfinite(fallback_edge_time) &&
        (best_v < 0 || fallback_edge_time <= best_time + time_eps_ * 8.0L)) {
      update_edge_candidate(fallback_edge_event);
      return edge_candidates_[static_cast<std::size_t>(fallback_edge_event)]
          .queued;
    }
    if (!std::isfinite(best_time) || best_v < 0) {
      return false;
    }
    // The fallback may be needed at a convex vertex after a simultaneous
    // topology change, so bypass the normal reflex-only candidate filter.
    auto& c = vertex_candidates_[static_cast<std::size_t>(best_v)];
    if (c.queued) {
      vertex_queue_.erase(VertexKey{c.time, best_v});
    }
    c.time = best_time;
    c.kind = best_kind;
    c.other = best_other;
    c.edge = best_edge;
    c.edge_version = best_version;
    c.queued = true;
    vertex_queue_.insert(VertexKey{c.time, best_v});
    return true;
  }

  void finalize_remaining_flat(Real t) {
    std::vector<int> node_of(vertices_.size(), -1);
    for (auto& v : vertices_) {
      if (!v.active) {
        continue;
      }
      const RPoint p = pos_at(v, t);
      node_of[static_cast<std::size_t>(v.id)] = add_event_node(p, t);
    }
    for (auto& v : vertices_) {
      if (!v.active) {
        continue;
      }
      trace_vertex_to_node(v.id, node_of[static_cast<std::size_t>(v.id)], t);
    }
    for (const auto& e : edges_) {
      if (!e.active) {
        continue;
      }
      const int a = node_of[static_cast<std::size_t>(e.from)];
      const int b = node_of[static_cast<std::size_t>(e.to)];
      if (a >= 0 && b >= 0 && a != b) {
        SkeletonEdge ge;
        ge.from = static_cast<std::size_t>(a);
        ge.to = static_cast<std::size_t>(b);
        ge.face_left = e.orig;
        ge.face_right = e.orig;
        ge.birth_time = static_cast<double>(t);
        ge.death_time = static_cast<double>(t);
        graph_edges_.push_back(ge);
      }
      deactivate_edge(e.id);
    }
    active_vertices_ = 0;
    active_edges_ = 0;
  }

  bool process_next_event(Real& last_time, Real limit, bool& did_event) {
    did_event = false;
    while (true) {
      const bool has_edge = !edge_queue_.empty();
      const bool has_vertex = !vertex_queue_.empty();
      if (!has_edge && !has_vertex) {
        return true;
      }
      const Real te = has_edge ? edge_queue_.begin()->time : kInf;
      const Real tv = has_vertex ? vertex_queue_.begin()->time : kInf;
      if (te <= tv + time_eps_ * 0.125L) {
        EdgeKey key = *edge_queue_.begin();
        edge_queue_.erase(edge_queue_.begin());
        auto& c = edge_candidates_[static_cast<std::size_t>(key.edge)];
        c.queued = false;
        c.time = kInf;
        WEdge& e = edges_[static_cast<std::size_t>(key.edge)];
        if (!e.active) {
          continue;
        }
        Real t = edge_collapse_time(key.edge, current_time_ - time_eps_ * 8.0L);
        if (!std::isfinite(t) || t > te + time_eps_ * 2.0L) {
          if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
            std::fprintf(stderr, "  discard edge candidate e%d t=%.17Lg\n",
                         key.edge, key.time);
          }
          update_edge_candidate(key.edge);
          continue;
        }
        if (t > limit + time_eps_) {
          edge_queue_.insert(key);
          c.queued = true;
          c.time = key.time;
          return true;
        }
        if (t < current_time_) {
          t = current_time_;
        }
        current_time_ = t;
        last_time = std::max(last_time, t);
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr,
                       "edge event e=%d t=%.17Lg active v=%d e=%d\n",
                       key.edge, t, active_vertices_, active_edges_);
        }
        if (!process_edge_collapse(key.edge, t, false)) {
          return false;
        }
        if (!stabilize(t)) {
          return false;
        }
        note_event_time(t);
        did_event = true;
        return true;
      }

      VertexKey key = *vertex_queue_.begin();
      vertex_queue_.erase(vertex_queue_.begin());
      auto& c = vertex_candidates_[static_cast<std::size_t>(key.vertex)];
      c.queued = false;
      if (!vertices_[static_cast<std::size_t>(key.vertex)].active) {
        c.time = kInf;
        c.kind = CandidateKind::none;
        continue;
      }
      Real t = kInf;
      bool valid = false;
      if (c.kind == CandidateKind::split) {
        if (c.edge >= 0 && edges_[static_cast<std::size_t>(c.edge)].active &&
            edges_[static_cast<std::size_t>(c.edge)].version ==
                c.edge_version &&
            !is_adjacent(key.vertex, c.edge)) {
          t = split_time(key.vertex, c.edge,
                         current_time_ - time_eps_ * 8.0L);
          valid = std::isfinite(t) && t <= key.time + time_eps_ * 2.0L;
        }
      } else if (c.kind == CandidateKind::vertex) {
        if (c.other >= 0 &&
            vertices_[static_cast<std::size_t>(c.other)].active &&
            !are_adjacent_vertices(key.vertex, c.other)) {
          t = vertex_collision_time(key.vertex, c.other,
                                    current_time_ - time_eps_ * 8.0L);
          valid = std::isfinite(t) && t <= key.time + time_eps_ * 2.0L;
        }
      }
      if (!valid) {
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr,
                       "  discard vertex candidate v%d t=%.17Lg kind=%d\n",
                       key.vertex, key.time, static_cast<int>(c.kind));
        }
        c.time = kInf;
        c.kind = CandidateKind::none;
        update_vertex_candidate(key.vertex, true);
        continue;
      }
      if (t > limit + time_eps_) {
        c.time = key.time;
        c.queued = true;
        vertex_queue_.insert(key);
        return true;
      }
      if (t < current_time_) {
        t = current_time_;
      }
      current_time_ = t;
      last_time = std::max(last_time, t);
      if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
        std::fprintf(stderr, "vertex event %d-%d t=%.17Lg active v=%d e=%d\n",
                     key.vertex, c.other, t, active_vertices_, active_edges_);
      }
      bool ok = true;
      if (c.kind == CandidateKind::split) {
        ok = process_split(key.vertex, c.edge, t);
      } else {
        ok = process_vertex_collision(key.vertex, c.other, t);
      }
      if (!ok) {
        return false;
      }
      if (!stabilize(t)) {
        return false;
      }
      note_event_time(t);
      did_event = true;
      return true;
    }
  }

  void note_event_time(Real t) {
    if (std::fabs(t - last_event_stamp_time_) <= time_eps_ * 16.0L) {
      ++same_time_events_;
    } else {
      last_event_stamp_time_ = t;
      same_time_events_ = 1;
    }
    const std::size_t limit =
        std::max<std::size_t>(256, base_vertex_count_ * 2);
    if (same_time_events_ > limit && active_vertices_ > 0) {
      finalize_remaining_flat(t);
    }
    if (same_time_events_ > max_same_time_events_) {
      max_same_time_events_ = same_time_events_;
    }
  }

  std::vector<Point> simplify_ring(const std::vector<RPoint>& pts,
                                   Real t) const {
    (void)t;
    std::vector<RPoint> work;
    work.reserve(pts.size());
    for (const RPoint& p : pts) {
      if (work.empty() || distance2(work.back(), p) >
                              (pos_eps_ * 4.0L) * (pos_eps_ * 4.0L)) {
        work.push_back(p);
      }
    }
    if (work.size() > 1 &&
        distance2(work.front(), work.back()) <=
            (pos_eps_ * 4.0L) * (pos_eps_ * 4.0L)) {
      work.pop_back();
    }
    bool changed = true;
    while (changed && work.size() >= 3) {
      changed = false;
      for (std::size_t i = 0; i < work.size(); ++i) {
        const RPoint& a = work[(i + work.size() - 1) % work.size()];
        const RPoint& b = work[i];
        const RPoint& c = work[(i + 1) % work.size()];
        const Real cr = cross(b - a, c - b);
        if (std::fabs(cr) <=
                (pos_eps_ * 8.0L) * length(b - a) &&
            dot(b - a, c - b) >= 0.0L) {
          work.erase(work.begin() + static_cast<std::ptrdiff_t>(i));
          changed = true;
          break;
        }
      }
    }
    std::vector<Point> out;
    out.reserve(work.size());
    for (const RPoint& p : work) {
      out.push_back(to_point(p));
    }
    return out;
  }

  OffsetPolygon snapshot(Real t) const {
    OffsetPolygon poly;
    poly.distance = static_cast<double>(t);
    std::vector<int> seen(vertices_.size(), 0);
    int stamp = 0;
    std::vector<OffsetRing> rings;
    Real area_sum = 0.0L;
    for (const auto& start : vertices_) {
      if (!start.active || seen[static_cast<std::size_t>(start.id)] != 0) {
        continue;
      }
      ++stamp;
      std::vector<RPoint> pts;
      int cur = start.id;
      bool closed = false;
      for (std::size_t guard = 0; guard <= vertices_.size() + 1; ++guard) {
        if (cur < 0 || !vertices_[static_cast<std::size_t>(cur)].active) {
          break;
        }
        if (seen[static_cast<std::size_t>(cur)] == stamp) {
          closed = cur == start.id;
          break;
        }
        seen[static_cast<std::size_t>(cur)] = stamp;
        pts.push_back(pos_at(vertices_[static_cast<std::size_t>(cur)], t));
        const int ne = vertices_[static_cast<std::size_t>(cur)].next_edge;
        if (ne < 0 || !edges_[static_cast<std::size_t>(ne)].active) {
          break;
        }
        cur = edges_[static_cast<std::size_t>(ne)].to;
      }
      if (!closed) {
        if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
          std::fprintf(stderr,
                       "snapshot t=%.17Lg open traversal from v%d\n", t,
                       start.id);
          for (const auto& v : vertices_) {
            if (v.active) {
              std::fprintf(stderr, "  active v%d next_e%d\n", v.id,
                           v.next_edge);
            }
          }
          for (const auto& e : edges_) {
            if (e.active) {
              std::fprintf(stderr, "  active e%d %d->%d\n", e.id, e.from,
                           e.to);
            }
          }
        }
        continue;
      }
      std::vector<Point> ring = simplify_ring(pts, t);
      if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
        std::fprintf(stderr, "snapshot t=%.17Lg cycle pts=%zu simplified=%zu\n",
                     t, pts.size(), ring.size());
        for (const RPoint& q : pts) {
          std::fprintf(stderr, "   (%.17Lg,%.17Lg)\n", q.x, q.y);
        }
      }
      if (ring.size() < 3) {
        continue;
      }
      std::vector<RPoint> rpts;
      rpts.reserve(ring.size());
      for (const Point& p : ring) {
        rpts.push_back(to_rpoint(p));
      }
      const Real a = ring_signed_area(rpts);
      if (std::fabs(a) <= pos_eps_ * pos_eps_) {
        continue;
      }
      OffsetRing out;
      out.vertices = std::move(ring);
      out.signed_area = static_cast<double>(a);
      out.is_hole = a < 0.0L;
      area_sum += a;
      rings.push_back(std::move(out));
    }
    std::stable_sort(rings.begin(), rings.end(),
                     [](const OffsetRing& a, const OffsetRing& b) {
                       if (std::fabs(a.signed_area) !=
                           std::fabs(b.signed_area)) {
                         return std::fabs(a.signed_area) >
                                std::fabs(b.signed_area);
                       }
                       const Point* pa =
                           a.vertices.empty() ? nullptr : &a.vertices.front();
                       const Point* pb =
                           b.vertices.empty() ? nullptr : &b.vertices.front();
                       if (pa == nullptr || pb == nullptr) {
                         return pa != nullptr;
                       }
                       if (pa->x != pb->x) {
                         return pa->x < pb->x;
                       }
                       return pa->y < pb->y;
                     });
    poly.rings = std::move(rings);
    poly.area = static_cast<double>(area_sum);
    return poly;
  }

  void finalize_skeleton_edges() {
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      std::fprintf(stderr, "graph before dedupe:\n");
      for (const auto& e : graph_edges_) {
        std::fprintf(stderr, "  %zu-%zu faces %d/%d\n", e.from, e.to,
                     e.face_left, e.face_right);
      }
    }
    std::set<std::pair<std::size_t, std::size_t>> seen;
    std::vector<SkeletonEdge> unique;
    unique.reserve(graph_edges_.size());
    for (auto& e : graph_edges_) {
      if (e.from == e.to) {
        continue;
      }
      auto key = std::minmax(e.from, e.to);
      if (!seen.insert({key.first, key.second}).second) {
        continue;
      }
      unique.push_back(e);
    }
    std::stable_sort(unique.begin(), unique.end(),
                     [](const SkeletonEdge& a, const SkeletonEdge& b) {
                       if (a.from != b.from) {
                         return a.from < b.from;
                       }
                       if (a.to != b.to) {
                         return a.to < b.to;
                       }
                       return a.face_left < b.face_left;
                     });
    result_.skeleton.edges = std::move(unique);
    if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
      std::fprintf(stderr, "graph after dedupe:\n");
      for (const auto& e : result_.skeleton.edges) {
        std::fprintf(stderr, "  %zu-%zu faces %d/%d\n", e.from, e.to,
                     e.face_left, e.face_right);
      }
    }
  }

  bool validate_offset_polygon(const OffsetPolygon& poly) const {
    std::vector<std::vector<RPoint>> rings;
    rings.reserve(poly.rings.size());
    for (const auto& ring : poly.rings) {
      std::vector<RPoint> r;
      r.reserve(ring.vertices.size());
      for (const Point& p : ring.vertices) {
        r.push_back(to_rpoint(p));
      }
      rings.push_back(std::move(r));
    }
    ValidationContext ctx(scale_);
    for (const auto& ring : rings) {
      if (ring.size() < 3) {
        return false;
      }
      for (std::size_t i = 0; i < ring.size(); ++i) {
        const RPoint& a = ring[i];
        const RPoint& b = ring[(i + 1) % ring.size()];
        for (std::size_t j = i + 1; j < ring.size(); ++j) {
          if (adjacent_indices(i, j, ring.size())) {
            continue;
          }
          const RPoint& c = ring[j];
          const RPoint& d = ring[(j + 1) % ring.size()];
          if (segments_intersect(a, b, c, d, ctx)) {
            if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
              std::fprintf(stderr,
                           "offset self intersection at t=%.17g ring edge %zu "
                           "with %zu\n",
                           poly.distance, i, j);
            }
            return false;
          }
        }
      }
    }
    for (std::size_t a = 0; a < rings.size(); ++a) {
      for (std::size_t b = a + 1; b < rings.size(); ++b) {
        for (std::size_t i = 0; i < rings[a].size(); ++i) {
          const RPoint& p1 = rings[a][i];
          const RPoint& p2 = rings[a][(i + 1) % rings[a].size()];
          for (std::size_t j = 0; j < rings[b].size(); ++j) {
            const RPoint& q1 = rings[b][j];
            const RPoint& q2 = rings[b][(j + 1) % rings[b].size()];
            if (segments_intersect(p1, p2, q1, q2, ctx)) {
              if (std::getenv("ROOFSKEL_DEBUG") != nullptr) {
                std::fprintf(stderr,
                             "offset ring intersection at t=%.17g rings "
                             "%zu/%zu\n",
                             poly.distance, a, b);
              }
              return false;
            }
          }
        }
      }
    }
    return true;
  }

  std::vector<RingData> rings_;
  std::vector<double> distances_;
  Options options_;
  Real scale_ = 1.0L;
  Real pos_eps_ = 1.0e-13L;
  Real time_eps_ = 1.0e-14L;
  Real current_time_ = 0.0L;
  Real has_event_time_ = 0.0L;
  Real last_event_stamp_time_ = -1.0L;
  std::size_t same_time_events_ = 0;
  std::size_t max_same_time_events_ = 0;
  std::size_t base_vertex_count_ = 0;
  std::vector<WVertex> vertices_;
  std::vector<WEdge> edges_;
  std::vector<VertexCandidate> vertex_candidates_;
  struct EdgeCandidate {
    Real time = kInf;
    bool queued = false;
  };
  std::vector<EdgeCandidate> edge_candidates_;
  std::set<EdgeKey> edge_queue_;
  std::set<VertexKey> vertex_queue_;
  std::unordered_map<long long, std::vector<int>> node_buckets_;
  std::vector<SkeletonEdge> graph_edges_;
  std::vector<Snapshot> snapshots_;
  std::vector<std::size_t> offset_order_;
  BuildResult result_;
  int active_edges_ = 0;
  int active_vertices_ = 0;
};

}  // namespace

BuildResult build(const Polygon& polygon,
                  const std::vector<double>& offset_distances,
                  const Options& options) {
  BuildResult result;
  for (double d : offset_distances) {
    if (!std::isfinite(d)) {
      result.status = {ErrorCode::non_finite_offset,
                       "offset distance is NaN or infinity"};
      return result;
    }
    if (d < 0.0) {
      result.status = {ErrorCode::negative_offset,
                       "offset distance must be non-negative"};
      return result;
    }
  }
  std::vector<RingData> rings;
  Real scale = 1.0L;
  Real pos_eps = 1.0e-13L;
  Real time_eps = 1.0e-14L;
  Status st = normalize_input(polygon, options, rings, scale, pos_eps,
                              time_eps);
  if (!st) {
    result.status = std::move(st);
    return result;
  }
  try {
    SkeletonBuilder builder(std::move(rings), offset_distances, options,
                            scale, pos_eps, time_eps);
    return builder.run();
  } catch (const std::bad_alloc&) {
    result.status = {ErrorCode::allocation_failure,
                     "allocation failed while building the skeleton"};
    return result;
  } catch (const std::exception& e) {
    result.status = {ErrorCode::numeric_failure, e.what()};
    return result;
  }
}

BuildResult build_straight_skeleton(
    const Polygon& polygon, const std::vector<double>& offset_distances,
    const Options& options) {
  return build(polygon, offset_distances, options);
}

BuildResult compute(const Polygon& polygon,
                    const std::vector<double>& offset_distances,
                    const Options& options) {
  return build(polygon, offset_distances, options);
}

BuildResult offset_polygon(const Polygon& polygon,
                           const std::vector<double>& offset_distances,
                           const Options& options) {
  return build(polygon, offset_distances, options);
}

}  // namespace roofskel
