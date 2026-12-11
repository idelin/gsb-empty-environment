#include "geodesic/geodesic.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace geodesic {
namespace {

constexpr std::uint32_t kInvalid = std::numeric_limits<std::uint32_t>::max();
constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kInf = std::numeric_limits<double>::infinity();

struct Vec2 {
  double x = 0.0;
  double y = 0.0;
};

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, double s) { return {a.x * s, a.y * s}; }
inline double dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline double cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
inline double norm2(Vec2 a) { return dot(a, a); }
inline double norm(Vec2 a) { return std::sqrt(norm2(a)); }

inline Vec3 operator+(Vec3 a, Vec3 b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Vec3 operator-(Vec3 a, Vec3 b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline Vec3 operator*(Vec3 a, double s) {
  return {a.x * s, a.y * s, a.z * s};
}
inline double dot(Vec3 a, Vec3 b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
          a.x * b.y - a.y * b.x};
}
inline double norm2(Vec3 a) { return dot(a, a); }
inline double norm(Vec3 a) { return std::sqrt(norm2(a)); }

inline bool finite(Vec3 p) {
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

inline double clamp(double x, double lo, double hi) {
  return x < lo ? lo : (x > hi ? hi : x);
}

struct EdgeFrame {
  Vec2 a;
  Vec2 xdir;
  Vec2 ydir;
};

struct TriGeom {
  std::array<Vec2, 3> uv{};
  Vec3 origin{};
  Vec3 ex{};
  Vec3 ey{};
};

struct Edge {
  std::uint32_t v0 = 0;
  std::uint32_t v1 = 0;
  std::uint32_t tri[2] = {kInvalid, kInvalid};
  std::uint8_t slot[2] = {0, 0};
  std::uint8_t count = 0;
  double length = 0.0;
};

struct MeshData {
  std::vector<Vec3> vertices;
  std::vector<Triangle> triangles;
  std::vector<TriGeom> triGeom;
  std::vector<Edge> edges;
  std::vector<std::array<std::uint32_t, 3>> triEdges;
  std::vector<std::array<std::uint8_t, 3>> triEdgeSides;
  std::vector<std::array<EdgeFrame, 3>> triFrames;
  std::vector<std::vector<std::uint32_t>> vertexTriangles;
  std::vector<int32_t> triangleComponent;
  std::vector<int32_t> vertexComponent;
  std::vector<double> angleSum;
  std::vector<std::uint8_t> boundaryVertex;
  Vec3 shift;
};

inline std::uint64_t edgeKey(std::uint32_t a, std::uint32_t b) {
  const std::uint32_t lo = std::min(a, b);
  const std::uint32_t hi = std::max(a, b);
  return (static_cast<std::uint64_t>(lo) << 32) | hi;
}

int findLocalVertex(const Triangle& t, std::uint32_t v) {
  if (t.a == v) return 0;
  if (t.b == v) return 1;
  if (t.c == v) return 2;
  return -1;
}

int edgeLocalSlot(const Triangle& t, std::uint32_t a, std::uint32_t b) {
  const int ia = findLocalVertex(t, a);
  const int ib = findLocalVertex(t, b);
  if (ia < 0 || ib < 0) return -1;
  for (int s = 0; s < 3; ++s) {
    const int s0 = s;
    const int s1 = (s + 1) % 3;
    if ((ia == s0 && ib == s1) || (ia == s1 && ib == s0)) return s;
  }
  return -1;
}

int thirdLocal(int slot) { return (slot + 2) % 3; }

std::uint32_t localVertex(const Triangle& t, int i) {
  return i == 0 ? t.a : (i == 1 ? t.b : t.c);
}

bool pointInTriangle(const std::array<Vec2, 3>& uv, Vec2 p, double eps,
                     int* onEdge = nullptr) {
  if (onEdge) *onEdge = -1;
  const double c0 = cross(uv[1] - uv[0], p - uv[0]);
  const double c1 = cross(uv[2] - uv[1], p - uv[1]);
  const double c2 = cross(uv[0] - uv[2], p - uv[2]);
  const double scale =
      std::max({1.0, norm(uv[1] - uv[0]), norm(uv[2] - uv[1]),
                norm(uv[0] - uv[2])});
  const double e = eps * scale * scale;
  const bool inside = c0 >= -e && c1 >= -e && c2 >= -e;
  if (!inside) return false;
  if (onEdge) {
    if (std::abs(c0) <= e) *onEdge = 2;
    else if (std::abs(c1) <= e) *onEdge = 0;
    else if (std::abs(c2) <= e) *onEdge = 1;
  }
  return true;
}

Vec3 barycentricPoint(const Vec3& a, const Vec3& b, const Vec3& c, double b0,
                      double b1, double b2) {
  return a * b0 + b * b1 + c * b2;
}

}  // namespace

const char* statusMessage(Status status) {
  switch (status) {
    case Status::ok:
      return "ok";
    case Status::invalid_argument:
      return "invalid argument";
    case Status::invalid_vertex_index:
      return "invalid vertex index";
    case Status::invalid_face_index:
      return "invalid face index";
    case Status::non_manifold_edge:
      return "non-manifold edge or vertex";
    case Status::non_orientable:
      return "mesh is not orientable";
    case Status::degenerate_triangle:
      return "degenerate zero-area triangle";
    case Status::invalid_source:
      return "invalid source point";
    case Status::invalid_query:
      return "invalid query point";
    case Status::resource_limit:
      return "window resource limit exceeded";
    case Status::numeric_failure:
      return "numeric failure";
    case Status::unreachable:
      return "unreachable";
  }
  return "unknown status";
}

PointOnSurface PointOnSurface::fromVertex(std::uint32_t v) {
  PointOnSurface p;
  p.vertex = v;
  return p;
}

PointOnSurface PointOnSurface::fromBarycentric(std::uint32_t f, double b0,
                                               double b1, double b2) {
  PointOnSurface p;
  p.face = f;
  p.b0 = b0;
  p.b1 = b1;
  p.b2 = b2;
  return p;
}

namespace {

bool buildMesh(std::vector<Vec3> inputVertices,
               std::vector<Triangle> inputTriangles,
               const GeodesicOptions& options, MeshData& mesh,
               Status& status, std::string& message) {
  status = Status::ok;
  message.clear();

  if (inputVertices.empty() || inputTriangles.empty()) {
    status = Status::invalid_argument;
    message = "mesh must contain at least one vertex and one triangle";
    return false;
  }
  if (inputVertices.size() > kInvalid || inputTriangles.size() > kInvalid) {
    status = Status::invalid_argument;
    message = "mesh is too large for 32-bit indices";
    return false;
  }

  Vec3 lo = inputVertices.front();
  Vec3 hi = inputVertices.front();
  for (const Vec3& p : inputVertices) {
    if (!finite(p)) {
      status = Status::invalid_argument;
      message = "mesh contains a non-finite vertex";
      return false;
    }
    lo.x = std::min(lo.x, p.x);
    lo.y = std::min(lo.y, p.y);
    lo.z = std::min(lo.z, p.z);
    hi.x = std::max(hi.x, p.x);
    hi.y = std::max(hi.y, p.y);
    hi.z = std::max(hi.z, p.z);
  }

  mesh.shift = lo;
  mesh.vertices.resize(inputVertices.size());
  for (std::size_t i = 0; i < inputVertices.size(); ++i) {
    mesh.vertices[i] = inputVertices[i] - lo;
  }
  mesh.triangles = std::move(inputTriangles);

  const std::uint32_t nv =
      static_cast<std::uint32_t>(mesh.vertices.size());
  for (const Triangle& t : mesh.triangles) {
    if (t.a >= nv || t.b >= nv || t.c >= nv) {
      status = Status::invalid_vertex_index;
      message = "triangle references an out-of-range vertex";
      return false;
    }
    if (t.a == t.b || t.b == t.c || t.c == t.a) {
      status = Status::degenerate_triangle;
      message = "triangle has repeated vertex indices";
      return false;
    }
  }

  mesh.triGeom.resize(mesh.triangles.size());
  mesh.triEdges.resize(mesh.triangles.size());
  mesh.triEdgeSides.resize(mesh.triangles.size());
  mesh.triFrames.resize(mesh.triangles.size());

  for (std::size_t ti = 0; ti < mesh.triangles.size(); ++ti) {
    const Triangle& t = mesh.triangles[ti];
    const Vec3 p0 = mesh.vertices[t.a];
    const Vec3 p1 = mesh.vertices[t.b];
    const Vec3 p2 = mesh.vertices[t.c];
    const Vec3 ab = p1 - p0;
    const Vec3 ac = p2 - p0;
    const Vec3 bc = p2 - p1;
    const double l0 = norm2(ab);
    const double l1 = norm2(bc);
    const double l2 = norm2(ac);
    const double maxLen2 = std::max({l0, l1, l2});
    const double minLen2 = std::min({l0, l1, l2});
    const double area2 = norm(cross(ab, ac));
    if (!(maxLen2 > 0.0) || !(minLen2 > 0.0) ||
        !(area2 > options.degenerateAreaEpsilon * maxLen2)) {
      status = Status::degenerate_triangle;
      message = "triangle " + std::to_string(ti) +
                " has zero area or a zero-length edge";
      return false;
    }

    // Use the longest edge as the local 2D baseline. This keeps the height as
    // large as possible for a slender triangle.
    int ia = 0;
    int ib = 1;
    int ic = 2;
    if (l1 >= l0 && l1 >= l2) {
      ia = 1;
      ib = 2;
      ic = 0;
    } else if (l2 >= l0 && l2 >= l1) {
      ia = 2;
      ib = 0;
      ic = 1;
    }
    const Vec3 a = localVertex(t, ia) == t.a
                       ? p0
                       : (localVertex(t, ia) == t.b ? p1 : p2);
    const Vec3 b = localVertex(t, ib) == t.a
                       ? p0
                       : (localVertex(t, ib) == t.b ? p1 : p2);
    const Vec3 c = localVertex(t, ic) == t.a
                       ? p0
                       : (localVertex(t, ic) == t.b ? p1 : p2);
    const double baseLen = norm(b - a);
    const Vec3 dir3 = (b - a) * (1.0 / baseLen);
    const Vec3 rel = c - a;
    const double cx = dot(rel, dir3);
    // Compute the height from the cross product. Reconstructing it as
    // sqrt(|rel|^2 - cx^2) loses all precision for slender triangles.
    const double cy = norm(cross(b - a, rel)) / baseLen;
    if (!(baseLen > 0.0) || !(cy > 0.0)) {
      status = Status::degenerate_triangle;
      message = "triangle " + std::to_string(ti) +
                " cannot be embedded in 2D";
      return false;
    }
    mesh.triGeom[ti].uv[ia] = {0.0, 0.0};
    mesh.triGeom[ti].uv[ib] = {baseLen, 0.0};
    mesh.triGeom[ti].uv[ic] = {cx, cy};
    mesh.triGeom[ti].origin = a;
    mesh.triGeom[ti].ex = dir3;
    const Vec3 normal = cross(b - a, c - a);
    const double normalLen = norm(normal);
    const Vec3 n = normal * (1.0 / normalLen);
    mesh.triGeom[ti].ey = cross(n, dir3);
  }

  std::unordered_map<std::uint64_t, std::uint32_t> edgeMap;
  edgeMap.reserve(mesh.triangles.size() * 3);
  mesh.edges.reserve(mesh.triangles.size() * 3 / 2);

  for (std::size_t ti = 0; ti < mesh.triangles.size(); ++ti) {
    const Triangle& t = mesh.triangles[ti];
    const std::uint32_t tv[3] = {t.a, t.b, t.c};
    for (int slot = 0; slot < 3; ++slot) {
      const std::uint32_t a = tv[slot];
      const std::uint32_t b = tv[(slot + 1) % 3];
      const std::uint64_t key = edgeKey(a, b);
      auto it = edgeMap.find(key);
      std::uint32_t eid;
      if (it == edgeMap.end()) {
        eid = static_cast<std::uint32_t>(mesh.edges.size());
        Edge e;
        e.v0 = std::min(a, b);
        e.v1 = std::max(a, b);
        e.length = norm(mesh.vertices[e.v1] - mesh.vertices[e.v0]);
        mesh.edges.push_back(e);
        edgeMap.emplace(key, eid);
      } else {
        eid = it->second;
      }
      Edge& e = mesh.edges[eid];
      if (e.count >= 2) {
        status = Status::non_manifold_edge;
        message = "edge is incident to more than two triangles";
        return false;
      }
      e.tri[e.count] = static_cast<std::uint32_t>(ti);
      e.slot[e.count] = static_cast<std::uint8_t>(slot);
      ++e.count;
      mesh.triEdges[ti][slot] = eid;
    }
  }
  edgeMap.clear();
  edgeMap.rehash(0);

  for (std::size_t ei = 0; ei < mesh.edges.size(); ++ei) {
    const Edge& e = mesh.edges[ei];
    for (int side = 0; side < e.count; ++side) {
      const std::uint32_t ti = e.tri[side];
      const int slot = e.slot[side];
      const Triangle& t = mesh.triangles[ti];
      const int i0 = findLocalVertex(t, e.v0);
      const int i1 = findLocalVertex(t, e.v1);
      const int i2 = 3 - i0 - i1;
      if (i0 < 0 || i1 < 0 || i2 < 0) {
        status = Status::numeric_failure;
        message = "internal edge/vertex mapping failure";
        return false;
      }
      const Vec2 a = mesh.triGeom[ti].uv[i0];
      const Vec2 b = mesh.triGeom[ti].uv[i1];
      const Vec2 c = mesh.triGeom[ti].uv[i2];
      Vec2 xdir = (b - a) * (1.0 / e.length);
      Vec2 ydir{-xdir.y, xdir.x};
      if (dot(c - a, ydir) < 0.0) ydir = ydir * -1.0;
      mesh.triFrames[ti][slot] = {a, xdir, ydir};
      mesh.triEdgeSides[ti][slot] = static_cast<std::uint8_t>(side);
    }
  }

  // Check that all triangles can be given a globally consistent orientation.
  // This is independent of the winding supplied by the caller.
  {
    std::vector<int8_t> orientation(mesh.triangles.size(), -1);
    std::vector<std::uint32_t> stack;
    for (std::size_t seed = 0; seed < mesh.triangles.size(); ++seed) {
      if (orientation[seed] >= 0) continue;
      orientation[seed] = 0;
      stack.push_back(static_cast<std::uint32_t>(seed));
      while (!stack.empty()) {
        const std::uint32_t ti = stack.back();
        stack.pop_back();
        const Triangle& t = mesh.triangles[ti];
        for (int slot = 0; slot < 3; ++slot) {
          const std::uint32_t eid = mesh.triEdges[ti][slot];
          const Edge& e = mesh.edges[eid];
          if (e.count != 2) continue;
          const std::uint32_t other = e.tri[0] == ti ? e.tri[1] : e.tri[0];
          const std::uint32_t a = localVertex(t, slot);
          const std::uint32_t b = localVertex(t, (slot + 1) % 3);
          const int8_t sign = (a == e.v0 && b == e.v1) ? 1 : -1;
          const Triangle& ot = mesh.triangles[other];
          const int oslot = edgeLocalSlot(ot, a, b);
          const std::uint32_t oa = localVertex(ot, oslot);
          const std::uint32_t ob = localVertex(ot, (oslot + 1) % 3);
          const int8_t osign = (oa == e.v0 && ob == e.v1) ? 1 : -1;
          const int8_t want = static_cast<int8_t>(
              (orientation[ti] ^ (sign == osign ? 1 : 0)));
          if (orientation[other] < 0) {
            orientation[other] = want;
            stack.push_back(other);
          } else if (orientation[other] != want) {
            status = Status::non_orientable;
            message = "mesh has no consistent orientation";
            return false;
          }
        }
      }
    }
  }

  mesh.vertexTriangles.resize(mesh.vertices.size());
  for (std::size_t ti = 0; ti < mesh.triangles.size(); ++ti) {
    const Triangle& t = mesh.triangles[ti];
    mesh.vertexTriangles[t.a].push_back(static_cast<std::uint32_t>(ti));
    mesh.vertexTriangles[t.b].push_back(static_cast<std::uint32_t>(ti));
    mesh.vertexTriangles[t.c].push_back(static_cast<std::uint32_t>(ti));
  }

  // A manifold vertex has one connected fan of incident triangles.
  {
    std::vector<std::uint8_t> seen(mesh.triangles.size(), 0);
    for (std::size_t v = 0; v < mesh.vertices.size(); ++v) {
      const auto& inc = mesh.vertexTriangles[v];
      if (inc.empty()) continue;
      std::vector<std::uint32_t> stack;
      stack.push_back(inc.front());
      seen[inc.front()] = 1;
      std::size_t visited = 0;
      while (!stack.empty()) {
        const std::uint32_t ti = stack.back();
        stack.pop_back();
        ++visited;
        const Triangle& t = mesh.triangles[ti];
        for (int slot = 0; slot < 3; ++slot) {
          const std::uint32_t a = localVertex(t, slot);
          const std::uint32_t b = localVertex(t, (slot + 1) % 3);
          if (a != v && b != v) continue;
          const Edge& e = mesh.edges[mesh.triEdges[ti][slot]];
          if (e.count != 2) continue;
          const std::uint32_t other = e.tri[0] == ti ? e.tri[1] : e.tri[0];
          if (!seen[other]) {
            seen[other] = 1;
            stack.push_back(other);
          }
        }
      }
      for (const std::uint32_t ti : inc) seen[ti] = 0;
      if (visited != inc.size()) {
        status = Status::non_manifold_edge;
        message = "vertex has more than one incident triangle fan";
        return false;
      }
    }
  }

  mesh.angleSum.assign(mesh.vertices.size(), 0.0);
  mesh.boundaryVertex.assign(mesh.vertices.size(), 0);
  for (std::size_t ti = 0; ti < mesh.triangles.size(); ++ti) {
    const Triangle& t = mesh.triangles[ti];
    const auto& uv = mesh.triGeom[ti].uv;
    for (int i = 0; i < 3; ++i) {
      const Vec2 a = uv[(i + 1) % 3] - uv[i];
      const Vec2 b = uv[(i + 2) % 3] - uv[i];
      const double angle = std::atan2(std::abs(cross(a, b)), dot(a, b));
      const std::uint32_t v = localVertex(t, i);
      mesh.angleSum[v] += angle;
    }
  }
  for (const Edge& e : mesh.edges) {
    if (e.count == 1) {
      mesh.boundaryVertex[e.v0] = 1;
      mesh.boundaryVertex[e.v1] = 1;
    }
  }

  mesh.triangleComponent.assign(mesh.triangles.size(), -1);
  mesh.vertexComponent.assign(mesh.vertices.size(), -1);
  {
    int32_t comp = 0;
    std::vector<std::uint32_t> stack;
    for (std::size_t seed = 0; seed < mesh.triangles.size(); ++seed) {
      if (mesh.triangleComponent[seed] >= 0) continue;
      mesh.triangleComponent[seed] = comp;
      stack.push_back(static_cast<std::uint32_t>(seed));
      while (!stack.empty()) {
        const std::uint32_t ti = stack.back();
        stack.pop_back();
        for (int slot = 0; slot < 3; ++slot) {
          const Edge& e = mesh.edges[mesh.triEdges[ti][slot]];
          for (int side = 0; side < e.count; ++side) {
            const std::uint32_t other = e.tri[side];
            if (mesh.triangleComponent[other] < 0) {
              mesh.triangleComponent[other] = comp;
              stack.push_back(other);
            }
          }
        }
      }
      ++comp;
    }
    for (std::size_t v = 0; v < mesh.vertices.size(); ++v) {
      if (!mesh.vertexTriangles[v].empty()) {
        mesh.vertexComponent[v] =
            mesh.triangleComponent[mesh.vertexTriangles[v].front()];
      }
    }
  }

  return true;
}

struct Origin {
  std::uint32_t triangle = kInvalid;
  Vec2 source{};
  double base = 0.0;
  std::int32_t vertex = -1;
  std::uint32_t sourceId = 0;
  Vec3 point{};
};

struct Piece {
  std::uint32_t edge = 0;
  std::uint8_t side = 0;
  std::int32_t origin = -1;
  double l = 0.0;
  double r = 0.0;
  double px = 0.0;
  double py = 0.0;
  double base = 0.0;
  std::uint32_t version = 0;
  bool active = true;
  bool processed = false;
};

struct EnvSeg {
  std::int32_t piece = -1;
  double l = 0.0;
  double r = 0.0;
};

struct Event {
  double key = 0.0;
  std::uint8_t kind = 0;
  std::int32_t id = -1;
  std::uint32_t version = 0;
  bool operator>(const Event& other) const { return key > other.key; }
};

inline double functionValue(const Piece& p, double x) {
  const double dx = x - p.px;
  return p.base + std::sqrt(dx * dx + p.py * p.py);
}

inline double functionValue(double px, double py, double base, double x) {
  const double dx = x - px;
  return base + std::sqrt(dx * dx + py * py);
}

inline double pieceKey(const Piece& p) {
  double d;
  if (p.px >= p.l && p.px <= p.r) {
    d = std::abs(p.py);
  } else {
    d = std::min(std::hypot(p.l - p.px, p.py),
                 std::hypot(p.r - p.px, p.py));
  }
  return p.base + d;
}

inline double coordEpsFor(double scale) {
  return std::numeric_limits<double>::epsilon() * 128.0 *
         std::max(1.0, scale);
}

class Solver {
 public:
  Solver(const MeshData& mesh, const GeodesicOptions& options,
         bool fullEnvelopes = false)
      : mesh_(mesh),
        options_(options),
        fullEnvelopes_(fullEnvelopes) {}

  const MeshData& mesh_;
  const GeodesicOptions& options_;
  bool fullEnvelopes_ = false;
  bool mergeEquivalent_ = true;
  std::vector<Origin> origins_;
  std::vector<Piece> pieces_;
  std::vector<std::vector<EnvSeg>> envelope_;
  std::vector<double> best_;
  std::vector<std::int32_t> nearest_;
  std::vector<std::uint8_t> vertexFinalized_;
  std::vector<double> queuedVertex_;
  std::size_t finiteCount_ = 0;
  std::size_t expectedFinite_ = 0;
  std::size_t finalizedCount_ = 0;
  double stopUpper_ = kInf;
  std::priority_queue<Event, std::vector<Event>, std::greater<Event>> queue_;
  Status status_ = Status::ok;
  std::string message_;

  Vec2 toFrame(std::uint32_t edge, std::uint32_t tri, Vec2 p) const {
    const Edge& e = mesh_.edges[edge];
    const int side = e.tri[0] == tri ? 0 : 1;
    const int slot = e.slot[side];
    const EdgeFrame& f = mesh_.triFrames[tri][slot];
    const Vec2 d = p - f.a;
    return {dot(d, f.xdir), dot(d, f.ydir)};
  }

  Vec2 fromFrame(std::uint32_t edge, std::uint32_t tri, Vec2 p) const {
    const Edge& e = mesh_.edges[edge];
    const int side = e.tri[0] == tri ? 0 : 1;
    const int slot = e.slot[side];
    const EdgeFrame& f = mesh_.triFrames[tri][slot];
    return f.a + f.xdir * p.x + f.ydir * p.y;
  }

  Vec2 projectToTriangle(std::uint32_t tri, Vec3 p) const {
    const TriGeom& g = mesh_.triGeom[tri];
    const Vec3 d = p - g.origin;
    return {dot(d, g.ex), dot(d, g.ey)};
  }

  void addRoots(double p1, double h1, double b1, double p2, double h2,
                double b2, double lo, double hi,
                std::vector<double>& roots) const {
    if (!(hi > lo)) return;
    const long double c =
        static_cast<long double>(b2) - static_cast<long double>(b1);
    const long double xc = 0.5L * (static_cast<long double>(lo) + hi);
    const long double scale =
        std::max<long double>(1.0L, std::abs(xc) +
                                       std::abs(static_cast<long double>(p1)) +
                                       std::abs(static_cast<long double>(p2)));
    const long double rootEps = 2.0e-14L * scale;

    auto consider = [&](long double x) {
      if (!(x >= static_cast<long double>(lo) - rootEps &&
            x <= static_cast<long double>(hi) + rootEps))
        return;
      const long double dx1 = x - static_cast<long double>(p1);
      const long double dx2 = x - static_cast<long double>(p2);
      const long double s1 = std::sqrt(dx1 * dx1 +
                                       static_cast<long double>(h1) * h1);
      const long double s2 = std::sqrt(dx2 * dx2 +
                                       static_cast<long double>(h2) * h2);
      const long double err = std::abs((s1 - s2) - c);
      const long double tol =
          2.0e-12L * (1.0L + std::abs(s1) + std::abs(s2) + std::abs(c));
      if (err <= tol) {
        const double xd = static_cast<double>(x);
        if (xd > lo && xd < hi) roots.push_back(xd);
      }
    };

    if (c == 0.0L) {
      const long double aa =
          2.0L * (static_cast<long double>(p2) - p1);
      const long double bb =
          static_cast<long double>(p1) * p1 -
          static_cast<long double>(p2) * p2 +
          static_cast<long double>(h1) * h1 -
          static_cast<long double>(h2) * h2;
      if (std::abs(aa) > rootEps) consider(-bb / aa);
      return;
    }

    const long double aa =
        2.0L * (static_cast<long double>(p2) - p1);
    const long double bb =
        static_cast<long double>(p1) * p1 -
        static_cast<long double>(p2) * p2 +
        static_cast<long double>(h1) * h1 -
        static_cast<long double>(h2) * h2;
    const long double c2 = c * c;
    const long double qa = aa * aa - 4.0L * c2;
    const long double qb =
        2.0L * aa * (bb + c2) + 8.0L * c2 * static_cast<long double>(p1);
    const long double qc =
        (bb + c2) * (bb + c2) -
        4.0L * c2 * (static_cast<long double>(p1) * p1 +
                     static_cast<long double>(h1) * h1);

    const long double qscale =
        std::max({1.0L, std::abs(qa), std::abs(qb), std::abs(qc)});
    if (std::abs(qa) <= 1.0e-18L * qscale) {
      if (std::abs(qb) > 1.0e-18L * qscale) consider(-qc / qb);
      return;
    }
    long double disc = qb * qb - 4.0L * qa * qc;
    const long double discTol = 2.0e-14L * (qb * qb + std::abs(4.0L * qa * qc));
    if (disc < -discTol) return;
    if (disc < 0.0L) disc = 0.0L;
    const long double sd = std::sqrt(disc);
    if (sd == 0.0L) {
      consider(-qb / (2.0L * qa));
    } else {
      const long double q = -0.5L * (qb + std::copysign(sd, qb));
      if (q != 0.0L) {
        consider(q / qa);
        consider(qc / q);
      } else {
        consider(-qb / (2.0L * qa));
      }
    }
  }

  int findSegment(const std::vector<EnvSeg>& env, double x) const {
    if (env.empty()) return -1;
    auto it = std::upper_bound(
        env.begin(), env.end(), x,
        [](double value, const EnvSeg& s) { return value < s.l; });
    if (it == env.begin()) return -1;
    --it;
    if (x >= it->l && x <= it->r) return static_cast<int>(it - env.begin());
    return -1;
  }

  void updateVertex(std::uint32_t v, double d, std::uint32_t sourceId);

  int createPiece(std::uint32_t edge, std::uint8_t side, double l, double r,
                  double px, double py, double base, std::int32_t origin);

  void evaluatePieceVertices(const Piece& p);

  bool insertWindow(std::uint32_t edge, std::uint8_t side, double l, double r,
                    double px, double py, double base, std::int32_t origin);

  void propagatePiece(Piece p);

  bool equivalent(const Piece& p, double px, double py, double base) const {
    const double scale =
        std::max({1.0, std::abs(p.px), std::abs(px), std::abs(p.py),
                  std::abs(py), std::abs(p.base), std::abs(base)});
    const double tol = 2.0e-14 * scale;
    return std::abs(p.px - px) <= tol && std::abs(p.py - py) <= tol &&
           std::abs(p.base - base) <= tol;
  }

  void requeuePiece(std::int32_t id);

  void extendPieceDomain(std::int32_t id, double a, double b) {
    if (id < 0 || static_cast<std::size_t>(id) >= pieces_.size()) return;
    Piece& p = pieces_[id];
    const double eps = 1.0e-14 * std::max(1.0, std::max(p.r - p.l, b - a));
    if (a < p.l - eps || b > p.r + eps) {
      p.l = std::min(p.l, a);
      p.r = std::max(p.r, b);
      requeuePiece(id);
    }
  }

  void seedOrigin(std::int32_t originId);

  void seedVertexEvent(std::uint32_t vertex, double distance,
                       std::uint32_t sourceId);

  void seedSources(const std::vector<Origin>& sources,
                   const std::vector<std::uint32_t>& sourceIds);

  bool run(const std::vector<Origin>& sources,
           const std::vector<std::uint32_t>& sourceIds);
};

void Solver::updateVertex(std::uint32_t v, double d,
                          std::uint32_t sourceId) {
  if (!(d >= 0.0) || !std::isfinite(d)) return;
  const double old = best_[v];
  const double tol =
      std::isfinite(old)
          ? options_.vertexTolerance * std::max(1.0, std::abs(old))
          : 0.0;
  if (std::isfinite(old) && d >= old - tol) return;
  best_[v] = d;
  if (!std::isfinite(old)) ++finiteCount_;
  nearest_[v] = static_cast<std::int32_t>(sourceId);
  if (d + tol < queuedVertex_[v]) {
    queuedVertex_[v] = d;
    queue_.push({d, 1, static_cast<std::int32_t>(v)});
  }
  if (stopUpper_ == kInf && expectedFinite_ > 0 &&
      finiteCount_ >= expectedFinite_) {
    double upper = 0.0;
    for (double value : best_) {
      if (std::isfinite(value)) upper = std::max(upper, value);
    }
    stopUpper_ = upper;
  }
}

int Solver::createPiece(std::uint32_t edge, std::uint8_t side, double l,
                        double r, double px, double py, double base,
                        std::int32_t origin) {
  if (status_ != Status::ok) return -1;
  const double len = mesh_.edges[edge].length;
  const double eps = std::numeric_limits<double>::epsilon() * 64.0 *
                     std::max(1.0, len);
  if (!(r - l > eps) || !std::isfinite(px) || !std::isfinite(py) ||
      !std::isfinite(base)) {
    return -1;
  }
  if (pieces_.size() >= options_.maxWindows) {
    status_ = Status::resource_limit;
    message_ = "window limit exceeded";
    return -1;
  }
  Piece p;
  p.edge = edge;
  p.side = side;
  p.origin = origin;
  p.l = l;
  p.r = r;
  p.px = px;
  p.py = py;
  p.base = base;
  const int id = static_cast<int>(pieces_.size());
  pieces_.push_back(p);
  evaluatePieceVertices(p);
  queue_.push({pieceKey(p), 0, id, 0});
  return id;
}

void Solver::requeuePiece(std::int32_t id) {
  if (id < 0 || static_cast<std::size_t>(id) >= pieces_.size()) return;
  Piece& p = pieces_[id];
  p.processed = false;
  ++p.version;
  queue_.push({pieceKey(p), 0, id, p.version});
}

void Solver::evaluatePieceVertices(const Piece& p) {
  const Edge& e = mesh_.edges[p.edge];
  if (p.side >= e.count) return;
  const std::uint32_t tri = e.tri[p.side];
  const int slot = e.slot[p.side];
  const Triangle& t = mesh_.triangles[tri];
  const std::uint32_t sourceId = origins_[p.origin].sourceId;

  const double h = -p.py;
  if (p.l <= 0.0 && 0.0 <= p.r) {
    updateVertex(e.v0, p.base + std::hypot(p.px, p.py), sourceId);
  }
  if (p.l <= e.length && e.length <= p.r) {
    updateVertex(e.v1, p.base + std::hypot(p.px - e.length, p.py), sourceId);
  }

  const int cidx = thirdLocal(slot);
  const std::uint32_t cv = localVertex(t, cidx);
  const Vec2 c2 = mesh_.triGeom[tri].uv[cidx];
  const Vec2 cf = toFrame(p.edge, tri, c2);
  if (cf.y >= 0.0 && h + cf.y > 0.0) {
    const double xc = p.px + h * (cf.x - p.px) / (cf.y + h);
    if (xc >= p.l && xc <= p.r) {
      updateVertex(cv,
                   p.base + std::hypot(cf.x - p.px, cf.y - p.py), sourceId);
    }
  }
}

bool Solver::insertWindow(std::uint32_t edge, std::uint8_t side, double l,
                          double r, double px, double py, double base,
                          std::int32_t origin) {
  if (status_ != Status::ok) return false;
  const Edge& e = mesh_.edges[edge];
  if (side >= e.count) return false;
  const double len = e.length;
  const double eps = std::numeric_limits<double>::epsilon() * 64.0 *
                     std::max(1.0, len);
  l = std::max(0.0, l);
  r = std::min(len, r);
  if (!(r - l > eps)) return false;
  if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(base)) {
    status_ = Status::numeric_failure;
    message_ = "non-finite window source";
    return false;
  }

  const std::size_t idx = static_cast<std::size_t>(edge) * 2 + side;
  const std::vector<EnvSeg>& old = envelope_[idx];
  std::vector<double> points;
  points.reserve(old.size() * 2 + 8);
  points.push_back(l);
  points.push_back(r);
  for (const EnvSeg& s : old) {
    if (s.r <= l || s.l >= r) continue;
    points.push_back(std::max(l, s.l));
    points.push_back(std::min(r, s.r));
    const Piece& op = pieces_[s.piece];
    std::vector<double> roots;
    addRoots(px, std::abs(py), base, op.px, std::abs(op.py), op.base,
             std::max(l, s.l), std::min(r, s.r), roots);
    for (double x : roots) points.push_back(x);
  }
  std::sort(points.begin(), points.end());
  const double coordEps =
      std::numeric_limits<double>::epsilon() * 128.0 * std::max(1.0, len);
  points.erase(std::unique(points.begin(), points.end(),
                           [&](double a, double b) {
                             return std::abs(a - b) <= coordEps;
                           }),
               points.end());

  struct Run {
    bool isNew = false;
    std::int32_t piece = -1;
    double l = 0.0;
    double r = 0.0;
  };
  std::vector<Run> runs;
  auto appendRun = [&](bool isNew, std::int32_t pieceId, double a, double b) {
    if (!(b - a > coordEps)) return;
    if (!runs.empty() && runs.back().isNew == isNew &&
        runs.back().piece == pieceId &&
        std::abs(runs.back().r - a) <= coordEps) {
      runs.back().r = b;
    } else {
      runs.push_back({isNew, pieceId, a, b});
    }
  };

  for (std::size_t i = 0; i + 1 < points.size(); ++i) {
    const double a = points[i];
    const double b = points[i + 1];
    if (!(b - a > coordEps)) continue;
    const double mid = 0.5 * (a + b);
    const int oi = findSegment(old, mid);
    bool useNew = true;
    if (oi >= 0) {
      const Piece& op = pieces_[old[oi].piece];
      const double dold = functionValue(op, mid);
      const double dnew = functionValue(px, py, base, mid);
      const double tol =
          options_.envelopeTolerance *
          std::max({1.0, std::abs(dold), std::abs(dnew)});
      if (dold <= dnew + tol) {
        useNew = false;
        appendRun(false, old[oi].piece, a, b);
      }
    }
    if (useNew) appendRun(true, -1, a, b);
  }

  for (Run& run : runs) {
    if (!run.isNew) continue;
    std::int32_t leftPiece = -1;
    std::int32_t rightPiece = -1;
    if (mergeEquivalent_) {
      for (const EnvSeg& s : old) {
        if (std::abs(s.r - run.l) <= coordEps &&
            equivalent(pieces_[s.piece], px, py, base)) {
          leftPiece = s.piece;
          break;
        }
        if (std::abs(s.l - run.r) <= coordEps &&
            equivalent(pieces_[s.piece], px, py, base)) {
          rightPiece = s.piece;
          break;
        }
      }
    }
    if (leftPiece >= 0) {
      run.piece = leftPiece;
      extendPieceDomain(leftPiece, run.l, run.r);
    } else if (rightPiece >= 0) {
      run.piece = rightPiece;
      extendPieceDomain(rightPiece, run.l, run.r);
    } else {
      run.piece = createPiece(edge, side, run.l, run.r, px, py, base, origin);
    }
    if (run.piece < 0) return false;
  }

  std::vector<EnvSeg> next;
  next.reserve(old.size() + runs.size() + 2);
  for (const EnvSeg& s : old) {
    if (s.r <= l) {
      next.push_back(s);
    } else if (s.l < l) {
      next.push_back({s.piece, s.l, l});
    }
  }
  for (const Run& run : runs) {
    if (run.isNew) {
      next.push_back({run.piece, run.l, run.r});
    } else {
      next.push_back({run.piece, run.l, run.r});
    }
  }
  for (const EnvSeg& s : old) {
    if (s.l >= r) {
      next.push_back(s);
    } else if (s.r > r) {
      next.push_back({s.piece, r, s.r});
    }
  }

  std::vector<EnvSeg> merged;
  merged.reserve(next.size());
  for (const EnvSeg& s : next) {
    if (!(s.r - s.l > coordEps)) continue;
    if (!merged.empty() && merged.back().piece == s.piece &&
        std::abs(merged.back().r - s.l) <= coordEps) {
      merged.back().r = s.r;
    } else if (mergeEquivalent_ && !merged.empty() &&
               std::abs(merged.back().r - s.l) <= coordEps &&
               equivalent(pieces_[merged.back().piece], pieces_[s.piece].px,
                          pieces_[s.piece].py, pieces_[s.piece].base)) {
      extendPieceDomain(merged.back().piece, merged.back().l, s.r);
      merged.back().r = s.r;
    } else {
      merged.push_back(s);
    }
  }
  envelope_[idx] = std::move(merged);
  return true;
}

void Solver::propagatePiece(Piece p) {
  const Edge& e = mesh_.edges[p.edge];
  if (p.side >= e.count) return;
  const std::uint32_t tri = e.tri[p.side];
  const int eSlot = e.slot[p.side];
  const double h = -p.py;
  if (!(h > std::numeric_limits<double>::epsilon() *
                64.0 * std::max(1.0, e.length))) {
    return;
  }

  for (int gslot = 0; gslot < 3; ++gslot) {
    if (gslot == eSlot) continue;
    const std::uint32_t gid = mesh_.triEdges[tri][gslot];
    const Edge& g = mesh_.edges[gid];
    if (g.count < 2) continue;
    const std::uint8_t gside =
        g.tri[0] == tri ? static_cast<std::uint8_t>(1)
                        : static_cast<std::uint8_t>(0);
    const Vec2 q0 = toFrame(p.edge, tri, mesh_.triFrames[tri][gslot].a);
    const Vec2 q1 =
        toFrame(p.edge, tri,
                mesh_.triFrames[tri][gslot].a +
                    mesh_.triFrames[tri][gslot].xdir * g.length);
    const double glen = g.length;
    const double dx = (q1.x - q0.x) / glen;
    const double dy = (q1.y - q0.y) / glen;
    const double denom0 = q0.y + h;
    if (!(denom0 > 0.0)) continue;

    auto xcross = [&](double s) {
      const double qx = q0.x + dx * s;
      const double qy = q0.y + dy * s;
      return p.px + h * (qx - p.px) / (qy + h);
    };
    auto rootFor = [&](double c, double& out) {
      const double coef = (c - p.px) * dy - h * dx;
      const double constant =
          (c - p.px) * (q0.y + h) - h * (q0.x - p.px);
      const double scale =
          std::max({1.0, std::abs(coef), std::abs(constant),
                    std::abs(c - p.px)});
      if (std::abs(coef) <=
          std::numeric_limits<double>::epsilon() * 128.0 * scale)
        return false;
      out = -constant / coef;
      return true;
    };

    std::vector<double> cuts;
    cuts.push_back(0.0);
    cuts.push_back(glen);
    double sl, sr;
    if (rootFor(p.l, sl) && sl > 0.0 && sl < glen) cuts.push_back(sl);
    if (rootFor(p.r, sr) && sr > 0.0 && sr < glen) cuts.push_back(sr);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end(),
                           [&](double a, double b) {
                             return std::abs(a - b) <=
                                    std::numeric_limits<double>::epsilon() *
                                        128.0 * glen;
                           }),
               cuts.end());

    double bestL = 0.0;
    double bestR = 0.0;
    bool have = false;
    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
      const double a = cuts[i];
      const double b = cuts[i + 1];
      if (!(b - a > 0.0)) continue;
      const double mid = 0.5 * (a + b);
      const double xm = xcross(mid);
      if (xm >= p.l - coordEpsFor(glen) && xm <= p.r + coordEpsFor(glen)) {
        if (!have) {
          bestL = a;
          bestR = b;
          have = true;
        } else {
          bestR = b;
        }
      }
    }
    if (!have) continue;

    const double eps = coordEpsFor(glen);
    bestL = clamp(bestL, 0.0, glen);
    bestR = clamp(bestR, 0.0, glen);
    if (!(bestR - bestL > eps)) continue;

    const Vec2 p2 = fromFrame(p.edge, tri, {p.px, p.py});
    Vec2 pg = toFrame(gid, tri, p2);
    if (pg.y < -1.0e-12 * std::max(1.0, glen)) continue;
    if (pg.y < 0.0) pg.y = 0.0;
    const double childPx = pg.x;
    const double childPy = -pg.y;
    insertWindow(gid, gside, bestL, bestR, childPx, childPy, p.base, p.origin);
  }
}

void Solver::seedOrigin(std::int32_t originId) {
  if (originId < 0 ||
      static_cast<std::size_t>(originId) >= origins_.size())
    return;
  const Origin& origin = origins_[originId];
  if (origin.triangle >= mesh_.triangles.size()) return;
  const std::uint32_t tri = origin.triangle;
  const Triangle& t = mesh_.triangles[tri];

  for (int i = 0; i < 3; ++i) {
    const std::uint32_t vid = localVertex(t, i);
    double d = origin.base + norm(mesh_.triGeom[tri].uv[i] - origin.source);
    if (origin.base == 0.0 &&
        norm(mesh_.vertices[vid] - origin.point) <=
            1.0e-14 * std::max(1.0, norm(origin.point))) {
      d = 0.0;
    }
    updateVertex(vid, d, origin.sourceId);
  }

  for (int slot = 0; slot < 3; ++slot) {
    const std::uint32_t eid = mesh_.triEdges[tri][slot];
    const Edge& e = mesh_.edges[eid];
    if (e.count < 2) continue;
    const std::uint8_t otherSide =
        e.tri[0] == tri ? static_cast<std::uint8_t>(1)
                        : static_cast<std::uint8_t>(0);
    const Vec2 inTriFrame = toFrame(eid, tri, origin.source);
    if (inTriFrame.y <=
        std::numeric_limits<double>::epsilon() * 128.0 *
            std::max(1.0, e.length))
      continue;
    const double px = inTriFrame.x;
    const double py = -inTriFrame.y;
    insertWindow(eid, otherSide, 0.0, e.length, px, py, origin.base, originId);
  }
}

void Solver::seedVertexEvent(std::uint32_t vertex, double distance,
                             std::uint32_t sourceId) {
  for (const std::uint32_t tri : mesh_.vertexTriangles[vertex]) {
    Origin o;
    o.triangle = tri;
    o.source = projectToTriangle(tri, mesh_.vertices[vertex]);
    o.base = distance;
    o.vertex = static_cast<std::int32_t>(vertex);
    o.sourceId = sourceId;
    o.point = mesh_.vertices[vertex];
    const std::int32_t oid = static_cast<std::int32_t>(origins_.size());
    origins_.push_back(o);
    seedOrigin(oid);
  }
}

void Solver::seedSources(const std::vector<Origin>& sources,
                         const std::vector<std::uint32_t>& sourceIds) {
  (void)sourceIds;
  for (const Origin& o : sources) {
    const std::int32_t oid = static_cast<std::int32_t>(origins_.size());
    origins_.push_back(o);
    seedOrigin(oid);
  }
}

bool Solver::run(const std::vector<Origin>& sources,
                 const std::vector<std::uint32_t>& sourceIds) {
  envelope_.assign(mesh_.edges.size() * 2, {});
  best_.assign(mesh_.vertices.size(), kInf);
  nearest_.assign(mesh_.vertices.size(), -1);
  vertexFinalized_.assign(mesh_.vertices.size(), 0);
  queuedVertex_.assign(mesh_.vertices.size(), kInf);
  finiteCount_ = 0;
  expectedFinite_ = 0;
  finalizedCount_ = 0;
  stopUpper_ = kInf;
  while (!queue_.empty()) queue_.pop();
  status_ = Status::ok;
  message_.clear();

  seedSources(sources, sourceIds);
  if (status_ != Status::ok) return false;

  int32_t maxComponent = -1;
  for (int32_t c : mesh_.triangleComponent) maxComponent = std::max(maxComponent, c);
  std::vector<std::uint8_t> componentHasSource(
      maxComponent >= 0 ? static_cast<std::size_t>(maxComponent + 1) : 0, 0);
  for (const Origin& origin : origins_) {
    if (origin.triangle < mesh_.triangleComponent.size()) {
      const int32_t c = mesh_.triangleComponent[origin.triangle];
      if (c >= 0 && static_cast<std::size_t>(c) < componentHasSource.size()) {
        componentHasSource[static_cast<std::size_t>(c)] = 1;
      }
    }
  }
  for (std::size_t v = 0; v < mesh_.vertices.size(); ++v) {
    const int32_t c = mesh_.vertexComponent[v];
    if (c >= 0 && static_cast<std::size_t>(c) < componentHasSource.size() &&
        componentHasSource[static_cast<std::size_t>(c)]) {
      ++expectedFinite_;
    }
  }
  if (stopUpper_ == kInf && expectedFinite_ > 0 &&
      finiteCount_ >= expectedFinite_) {
    double upper = 0.0;
    for (double value : best_) {
      if (std::isfinite(value)) upper = std::max(upper, value);
    }
    stopUpper_ = upper;
  }

  while (!queue_.empty()) {
    if (status_ != Status::ok) return false;
    if (!fullEnvelopes_ && std::isfinite(stopUpper_) &&
        queue_.top().key >= stopUpper_)
      break;
    const Event ev = queue_.top();
    queue_.pop();
    if (ev.kind == 0) {
      if (ev.id < 0 || static_cast<std::size_t>(ev.id) >= pieces_.size())
        continue;
      Piece& stored = pieces_[ev.id];
      if (!stored.active || stored.processed ||
          stored.version != ev.version)
        continue;
      stored.processed = true;
      const Piece p = stored;
      propagatePiece(p);
    } else {
      const std::uint32_t v = static_cast<std::uint32_t>(ev.id);
      if (v >= best_.size() || !std::isfinite(best_[v])) continue;
      const double tol =
          options_.vertexTolerance * std::max(1.0, std::abs(best_[v]));
      if (ev.key > best_[v] + tol) continue;
      if (vertexFinalized_[v]) {
        if (ev.key + tol >= best_[v]) continue;
        vertexFinalized_[v] = 0;
      }
      vertexFinalized_[v] = 1;
      ++finalizedCount_;
      if (!fullEnvelopes_ && finalizedCount_ >= expectedFinite_) {
        return true;
      }
      const double threshold =
          (mesh_.boundaryVertex[v] ? kPi : 2.0 * kPi);
      if (options_.handleSaddleVertices &&
          mesh_.angleSum[v] > threshold + 1.0e-10) {
        seedVertexEvent(v, best_[v],
                        nearest_[v] >= 0
                            ? static_cast<std::uint32_t>(nearest_[v])
                            : 0);
      }
    }
  }
  return true;
}

struct SurfaceLocation {
  std::vector<std::uint32_t> triangles;
  Vec3 point;
  std::int32_t component = -1;
  bool isVertex = false;
};

}  // namespace

struct SurfaceGeodesic::Impl {
  MeshData mesh;
  GeodesicOptions options;
  Status status = Status::ok;
  std::string message;

  Impl(std::vector<Vec3> vertices, std::vector<Triangle> triangles,
       GeodesicOptions opts)
      : options(opts) {
    buildMesh(std::move(vertices), std::move(triangles), options, mesh,
              status, message);
  }

  bool resolve(const PointOnSurface& p, SurfaceLocation& out, Status& error,
               std::string& why) const {
    out = {};
    if (p.vertex != kInvalid) {
      if (p.vertex >= mesh.vertices.size()) {
        error = Status::invalid_vertex_index;
        why = "surface point references an invalid vertex";
        return false;
      }
      out.point = mesh.vertices[p.vertex];
      out.triangles = mesh.vertexTriangles[p.vertex];
      out.component = mesh.vertexComponent[p.vertex];
      out.isVertex = true;
      return true;
    }

    if (p.face == kInvalid || p.face >= mesh.triangles.size()) {
      error = Status::invalid_face_index;
      why = "surface point references an invalid face";
      return false;
    }
    if (!std::isfinite(p.b0) || !std::isfinite(p.b1) ||
        !std::isfinite(p.b2)) {
      error = Status::invalid_query;
      why = "barycentric coordinates are not finite";
      return false;
    }
    const double sum = p.b0 + p.b1 + p.b2;
    if (!(sum > 0.0)) {
      error = Status::invalid_query;
      why = "barycentric coordinates sum to zero";
      return false;
    }
    double b0 = p.b0 / sum;
    double b1 = p.b1 / sum;
    double b2 = p.b2 / sum;
    const double baryEps = 1.0e-10;
    if (b0 < -baryEps || b1 < -baryEps || b2 < -baryEps ||
        b0 > 1.0 + baryEps || b1 > 1.0 + baryEps ||
        b2 > 1.0 + baryEps) {
      error = Status::invalid_query;
      why = "barycentric coordinates lie outside the triangle";
      return false;
    }
    b0 = std::max(0.0, b0);
    b1 = std::max(0.0, b1);
    b2 = std::max(0.0, b2);
    const double normSum = b0 + b1 + b2;
    b0 /= normSum;
    b1 /= normSum;
    b2 /= normSum;

    const Triangle& t = mesh.triangles[p.face];
    out.point = barycentricPoint(mesh.vertices[t.a], mesh.vertices[t.b],
                                 mesh.vertices[t.c], b0, b1, b2);
    out.component = mesh.triangleComponent[p.face];
    out.triangles.push_back(p.face);

    const double onEps = 1.0e-12;
    int zeroCount = 0;
    int zeroIndex = -1;
    for (int i = 0; i < 3; ++i) {
      const double b = i == 0 ? b0 : (i == 1 ? b1 : b2);
      if (b <= onEps) {
        ++zeroCount;
        zeroIndex = i;
      }
    }

    if (zeroCount >= 2) {
      const int vi = (b0 >= b1 && b0 >= b2) ? 0 : (b1 >= b2 ? 1 : 2);
      const std::uint32_t v = localVertex(t, vi);
      out.triangles = mesh.vertexTriangles[v];
      out.isVertex = true;
      return true;
    }
    if (zeroCount == 1) {
      // The zero barycentric coordinate belongs to the vertex opposite the
      // edge on which the point lies.
      const int slot = zeroIndex;
      const std::uint32_t eid = mesh.triEdges[p.face][slot];
      const Edge& e = mesh.edges[eid];
      if (e.count == 2) {
        out.triangles.push_back(e.tri[0] == p.face ? e.tri[1] : e.tri[0]);
      }
    }
    error = Status::ok;
    return true;
  }

  Vec3 toOriginal(Vec3 p) const {
    return {p.x + mesh.shift.x, p.y + mesh.shift.y, p.z + mesh.shift.z};
  }

  Vec3 edgePoint(std::uint32_t edge, double x) const {
    const Edge& e = mesh.edges[edge];
    const double t = e.length > 0.0 ? clamp(x / e.length, 0.0, 1.0) : 0.0;
    return mesh.vertices[e.v0] * (1.0 - t) + mesh.vertices[e.v1] * t;
  }
};

SurfaceGeodesic::SurfaceGeodesic(std::vector<Vec3> vertices,
                                 std::vector<Triangle> triangles,
                                 GeodesicOptions options)
    : impl_(std::make_unique<Impl>(std::move(vertices),
                                   std::move(triangles), options)) {}

SurfaceGeodesic::~SurfaceGeodesic() = default;
SurfaceGeodesic::SurfaceGeodesic(SurfaceGeodesic&&) noexcept = default;
SurfaceGeodesic& SurfaceGeodesic::operator=(SurfaceGeodesic&&) noexcept =
    default;

Status SurfaceGeodesic::status() const noexcept { return impl_->status; }

const std::string& SurfaceGeodesic::message() const noexcept {
  return impl_->message;
}

std::size_t SurfaceGeodesic::vertexCount() const noexcept {
  return impl_->mesh.vertices.size();
}

std::size_t SurfaceGeodesic::triangleCount() const noexcept {
  return impl_->mesh.triangles.size();
}

Vec3 SurfaceGeodesic::pointPosition(const PointOnSurface& point) const {
  SurfaceLocation loc;
  Status error = Status::ok;
  std::string why;
  if (!impl_->resolve(point, loc, error, why)) return {};
  return impl_->toOriginal(loc.point);
}

DistanceResult SurfaceGeodesic::computeDistances(
    const std::vector<Source>& sources) const {
  DistanceResult result;
  result.distances.assign(impl_->mesh.vertices.size(), kInf);
  result.reachable.assign(impl_->mesh.vertices.size(), 0);
  result.nearestSource.assign(impl_->mesh.vertices.size(), -1);
  result.component = impl_->mesh.vertexComponent;
  if (impl_->status != Status::ok) {
    result.status = impl_->status;
    result.message = impl_->message;
    return result;
  }
  if (sources.empty()) {
    result.status = Status::invalid_source;
    result.message = "at least one source is required";
    return result;
  }

  std::vector<Origin> origins;
  std::vector<std::uint32_t> ids;
  for (const Source& source : sources) {
    SurfaceLocation loc;
    Status error = Status::ok;
    std::string why;
    if (!impl_->resolve(source.point, loc, error, why)) {
      result.status = Status::invalid_source;
      result.message = why;
      return result;
    }
    const std::uint32_t sourceId = source.id;
    ids.push_back(sourceId);
    for (const std::uint32_t tri : loc.triangles) {
      Origin o;
      o.triangle = tri;
      const TriGeom& g = impl_->mesh.triGeom[tri];
      const Vec3 d = loc.point - g.origin;
      o.source = {dot(d, impl_->mesh.triGeom[tri].ex),
                  dot(d, impl_->mesh.triGeom[tri].ey)};
      o.base = 0.0;
      o.sourceId = sourceId;
      o.point = loc.point;
      if (loc.isVertex) {
        o.vertex = static_cast<std::int32_t>(source.point.vertex);
      }
      origins.push_back(o);
    }
  }

  Solver solver(impl_->mesh, impl_->options);
  if (!solver.run(origins, ids)) {
    result.status = solver.status_;
    result.message = solver.message_;
    return result;
  }
  result.distances = std::move(solver.best_);
  result.nearestSource = std::move(solver.nearest_);
  for (std::size_t i = 0; i < result.distances.size(); ++i) {
    result.reachable[i] = std::isfinite(result.distances[i]) ? 1 : 0;
  }
  result.status = Status::ok;
  return result;
}

DistanceResult SurfaceGeodesic::computeDistancesFromVertices(
    const std::vector<std::uint32_t>& sourceVertices) const {
  std::vector<Source> sources;
  sources.reserve(sourceVertices.size());
  for (std::size_t i = 0; i < sourceVertices.size(); ++i) {
    Source s;
    s.point = PointOnSurface::fromVertex(sourceVertices[i]);
    s.id = static_cast<std::uint32_t>(i);
    sources.push_back(s);
  }
  return computeDistances(sources);
}

namespace {

struct PathCandidate {
  double distance = kInf;
  std::int32_t piece = -1;
  std::int32_t origin = -1;
  std::uint32_t triangle = kInvalid;
  Vec2 target2{};
};

struct GeoTrace {
  const Solver& solver;
  const MeshData& mesh;
  Vec3 source;
  std::vector<Vec3> revPoints;
  std::vector<std::uint32_t> revSegments;
  int steps = 0;
  std::string error;

  bool isSourcePoint(Vec3 p) const {
    const double eps = 1e-11 * std::max({1.0, norm(source), norm(p)});
    return norm(p - source) <= eps;
  }

  bool append(Vec3 p, std::int32_t segmentTriangle) {
    const double scale = std::max(1.0, norm(p));
    if (!revPoints.empty()) {
      const double eps = 1e-13 * std::max({1.0, scale, norm(revPoints.back())});
      if (norm(revPoints.back() - p) <= eps) return false;
    }
    revPoints.push_back(p);
    if (segmentTriangle >= 0) {
      revSegments.push_back(static_cast<std::uint32_t>(segmentTriangle));
    }
    return true;
  }

  bool finishAtSource(std::int32_t segmentTriangle) {
    append(source, segmentTriangle);
    return true;
  }

  bool traceAtVertex(std::uint32_t vertex, double distance) {
    if (++steps > 200000) {
      error = "geodesic tracing exceeded its depth limit";
      return false;
    }
    const Vec3 v3 = mesh.vertices[vertex];
    if (isSourcePoint(v3) && distance <= 1e-10) return finishAtSource(-1);
    double best = kInf;
    int bestPiece = -1;
    int bestOrigin = -1;
    std::uint32_t bestEdge = kInvalid;
    std::uint32_t bestTri = kInvalid;
    double bestCross = 0.0;
    double bestPrevDistance = 0.0;

    for (const std::uint32_t tri : mesh.vertexTriangles[vertex]) {
      const Triangle& t = mesh.triangles[tri];
      const int local = findLocalVertex(t, vertex);
      if (local < 0) continue;
      const Vec2 v2 = mesh.triGeom[tri].uv[local];

      for (const Origin& o : solver.origins_) {
        if (o.triangle != tri) continue;
        if (norm(o.point - v3) <=
                1e-13 * std::max(1.0, norm(v3)) &&
            std::abs(o.base - distance) <=
                1e-12 * std::max(1.0, distance))
          continue;
        const double d = o.base + norm(v2 - o.source);
        if (d < best) {
          best = d;
          bestPiece = -1;
          bestOrigin = static_cast<std::int32_t>(&o - solver.origins_.data());
          bestTri = tri;
        }
      }

      for (int slot = 0; slot < 3; ++slot) {
        const std::uint32_t eid = mesh.triEdges[tri][slot];
        const Edge& e = mesh.edges[eid];
        const int side = e.tri[0] == tri ? 0 : 1;
        if (side >= e.count) continue;
        const Vec2 vf = solver.toFrame(eid, tri, v2);
        for (const EnvSeg& seg :
             solver.envelope_[static_cast<std::size_t>(eid) * 2 + side]) {
          const Piece& p = solver.pieces_[seg.piece];
          const double h = -p.py;
          if (h + vf.y <= 0.0) continue;
          const double xc = p.px + h * (vf.x - p.px) / (vf.y + h);
          const double tol = 1e-12 * std::max({1.0, e.length, std::abs(xc)});
          if (xc < seg.l - tol || xc > seg.r + tol) continue;
          const double d =
              p.base + norm(v2 - solver.fromFrame(eid, tri, {p.px, p.py}));
          if (d < best) {
            best = d;
            bestPiece = seg.piece;
            bestOrigin = -1;
            bestEdge = eid;
            bestTri = tri;
            bestCross = clamp(xc, 0.0, e.length);
            bestPrevDistance =
                p.base + std::hypot(bestCross - p.px, p.py);
          }
        }
      }
    }

    const double tol = 1e-9 * std::max(1.0, std::abs(distance));
    if (!std::isfinite(best) || std::abs(best - distance) > tol) {
      error = "could not trace a predecessor at a vertex";
      return false;
    }
    if (bestPiece >= 0) {
      const Vec3 x3 = mesh.vertices[mesh.edges[bestEdge].v0] *
                          (1.0 - bestCross / mesh.edges[bestEdge].length) +
                      mesh.vertices[mesh.edges[bestEdge].v1] *
                          (bestCross / mesh.edges[bestEdge].length);
      append(x3, static_cast<std::int32_t>(bestTri));
      return traceAtEdge(bestEdge, bestCross, bestPrevDistance, bestTri);
    }
    const Origin& o = solver.origins_[bestOrigin];
    append(o.point, static_cast<std::int32_t>(bestTri));
    if (isSourcePoint(o.point) && o.base <= 1e-10) return true;
    if (o.vertex >= 0) {
      return traceAtVertex(static_cast<std::uint32_t>(o.vertex), o.base);
    }
    error = "predecessor origin is not attached to a vertex";
    return false;
  }

  bool traceAtEdge(std::uint32_t edge, double x, double distance,
                   std::uint32_t incomingTri) {
    if (++steps > 200000) {
      error = "geodesic tracing exceeded its depth limit";
      return false;
    }
    const Edge& e = mesh.edges[edge];
    const Vec3 x3 = mesh.vertices[e.v0] * (1.0 - x / e.length) +
                    mesh.vertices[e.v1] * (x / e.length);
    if (distance <= 1e-10 && isSourcePoint(x3)) return finishAtSource(-1);
    if (e.count < 2) {
      error = "geodesic crosses a boundary edge";
      return false;
    }
    const std::uint32_t tri = e.tri[0] == incomingTri ? e.tri[1] : e.tri[0];
    if (tri == incomingTri) {
      error = "could not find the opposite triangle";
      return false;
    }
    const Vec2 q2 = solver.fromFrame(edge, tri, {x, 0.0});
    double best = kInf;
    int bestPiece = -1;
    int bestOrigin = -1;
    std::uint32_t bestEdge = kInvalid;
    std::uint32_t bestTri = tri;
    double bestCross = 0.0;
    double bestPrevDistance = 0.0;

    for (const Origin& o : solver.origins_) {
      if (o.triangle != tri) continue;
      const double d = o.base + norm(q2 - o.source);
      if (d < best) {
        best = d;
        bestPiece = -1;
        bestOrigin = static_cast<std::int32_t>(&o - solver.origins_.data());
      }
    }

    for (int slot = 0; slot < 3; ++slot) {
      const std::uint32_t eid = mesh.triEdges[tri][slot];
      if (eid == edge) continue;
      const Edge& f = mesh.edges[eid];
      const int side = f.tri[0] == tri ? 0 : 1;
      if (side >= f.count) continue;
      const Vec2 qf = solver.toFrame(eid, tri, q2);
      for (const EnvSeg& seg :
           solver.envelope_[static_cast<std::size_t>(eid) * 2 + side]) {
        const Piece& p = solver.pieces_[seg.piece];
        const double h = -p.py;
        if (h + qf.y <= 0.0) continue;
        const double xf = p.px + h * (qf.x - p.px) / (qf.y + h);
        const double tol = 1e-12 * std::max({1.0, f.length, std::abs(xf)});
        if (xf < seg.l - tol || xf > seg.r + tol) continue;
        const double d =
            p.base + norm(q2 - solver.fromFrame(eid, tri, {p.px, p.py}));
        if (d < best) {
          best = d;
          bestPiece = seg.piece;
          bestOrigin = -1;
          bestEdge = eid;
          bestTri = tri;
          bestCross = clamp(xf, 0.0, f.length);
          bestPrevDistance = p.base + std::hypot(bestCross - p.px, p.py);
        }
      }
    }

    const double tol = 1e-9 * std::max(1.0, std::abs(distance));
    if (!std::isfinite(best) || std::abs(best - distance) > tol) {
      error = "could not trace a predecessor at an edge";
      return false;
    }
    if (bestPiece >= 0) {
      const Vec3 xf3 = mesh.vertices[mesh.edges[bestEdge].v0] *
                           (1.0 - bestCross / mesh.edges[bestEdge].length) +
                       mesh.vertices[mesh.edges[bestEdge].v1] *
                           (bestCross / mesh.edges[bestEdge].length);
      append(xf3, static_cast<std::int32_t>(bestTri));
      return traceAtEdge(bestEdge, bestCross, bestPrevDistance, bestTri);
    }
    const Origin& o = solver.origins_[bestOrigin];
    append(o.point, static_cast<std::int32_t>(bestTri));
    if (isSourcePoint(o.point) && o.base <= 1e-10) return true;
    if (o.vertex >= 0) {
      return traceAtVertex(static_cast<std::uint32_t>(o.vertex), o.base);
    }
    error = "predecessor origin is not attached to a vertex";
    return false;
  }
};

}  // namespace

PathResult SurfaceGeodesic::shortestPath(const PointOnSurface& from,
                                         const PointOnSurface& to) const {
  PathResult result;
  if (impl_->status != Status::ok) {
    result.status = impl_->status;
    result.message = impl_->message;
    return result;
  }

  SurfaceLocation sourceLoc;
  SurfaceLocation targetLoc;
  Status error = Status::ok;
  std::string why;
  if (!impl_->resolve(from, sourceLoc, error, why)) {
    result.status = Status::invalid_source;
    result.message = why;
    return result;
  }
  if (!impl_->resolve(to, targetLoc, error, why)) {
    result.status = Status::invalid_query;
    result.message = why;
    return result;
  }

  const double pointEps =
      1e-13 * std::max({1.0, norm(sourceLoc.point), norm(targetLoc.point)});
  if (norm(sourceLoc.point - targetLoc.point) <= pointEps) {
    result.status = Status::ok;
    result.length = 0.0;
    result.points.push_back(impl_->toOriginal(sourceLoc.point));
    return result;
  }
  if (sourceLoc.component != targetLoc.component) {
    result.status = Status::unreachable;
    result.message = statusMessage(Status::unreachable);
    return result;
  }

  std::vector<Origin> origins;
  for (const std::uint32_t tri : sourceLoc.triangles) {
    Origin o;
    o.triangle = tri;
    const TriGeom& g = impl_->mesh.triGeom[tri];
    const Vec3 d = sourceLoc.point - g.origin;
    o.source = {dot(d, g.ex), dot(d, g.ey)};
    o.base = 0.0;
    o.sourceId = 0;
    o.point = sourceLoc.point;
    origins.push_back(o);
  }
  std::vector<std::uint32_t> ids{0};
  Solver solver(impl_->mesh, impl_->options, true);
  if (!solver.run(origins, ids)) {
    result.status = solver.status_;
    result.message = solver.message_;
    return result;
  }

  PathCandidate best;
  // A path can stay inside one incident triangle without crossing an edge.
  for (std::size_t oi = 0; oi < solver.origins_.size(); ++oi) {
    const Origin& o = solver.origins_[oi];
    bool contains = false;
    for (const std::uint32_t tri : targetLoc.triangles) {
      if (tri == o.triangle) {
        contains = true;
        break;
      }
    }
    if (!contains) continue;
    Vec2 q2 = solver.projectToTriangle(o.triangle, targetLoc.point);
    const auto& uv = impl_->mesh.triGeom[o.triangle].uv;
    if (!pointInTriangle(uv, q2, 1e-10)) continue;
    const double d = o.base + norm(q2 - o.source);
    if (d < best.distance) {
      best.distance = d;
      best.origin = static_cast<std::int32_t>(oi);
      best.piece = -1;
      best.triangle = o.triangle;
      best.target2 = q2;
    }
  }

  for (const std::uint32_t tri : targetLoc.triangles) {
    const Vec2 q2 = solver.projectToTriangle(tri, targetLoc.point);
    const auto& uv = impl_->mesh.triGeom[tri].uv;
    if (!pointInTriangle(uv, q2, 1e-9)) continue;
    for (int slot = 0; slot < 3; ++slot) {
      const std::uint32_t eid = impl_->mesh.triEdges[tri][slot];
      const Edge& e = impl_->mesh.edges[eid];
      const int side = e.tri[0] == tri ? 0 : 1;
      if (side >= e.count) continue;
      const std::vector<EnvSeg>& env =
          solver.envelope_[static_cast<std::size_t>(eid) * 2 + side];
      if (env.empty()) continue;
      const Vec2 qf = solver.toFrame(eid, tri, q2);
      for (const EnvSeg& seg : env) {
        const Piece& p = solver.pieces_[seg.piece];
        const double h = -p.py;
        if (h < 0.0) continue;
        double xcross;
        if (qf.y + h > 0.0) {
          xcross = p.px + h * (qf.x - p.px) / (qf.y + h);
        } else if (std::abs(qf.y) <= 1e-12) {
          xcross = qf.x;
        } else {
          continue;
        }
        const double tol =
            1e-12 * std::max({1.0, std::abs(xcross), e.length});
        if (xcross < seg.l - tol || xcross > seg.r + tol) continue;
        const double d = p.base + norm(q2 - solver.fromFrame(
                                             eid, tri, {p.px, p.py}));
        if (d < best.distance) {
          best.distance = d;
          best.piece = seg.piece;
          best.origin = p.origin;
          best.triangle = tri;
          best.target2 = q2;
        }
      }
    }
  }

  if (!std::isfinite(best.distance)) {
    result.status = Status::unreachable;
    result.message = statusMessage(Status::unreachable);
    return result;
  }

  GeoTrace trace{solver, impl_->mesh, sourceLoc.point, {}, {}, 0, {}};
  trace.revPoints.push_back(targetLoc.point);
  bool traced = false;
  if (best.piece < 0) {
    const Origin& o = solver.origins_[best.origin];
    trace.append(o.point, static_cast<std::int32_t>(best.triangle));
    if (trace.isSourcePoint(o.point) && o.base <= 1e-10) {
      traced = true;
    } else if (o.vertex >= 0) {
      traced =
          trace.traceAtVertex(static_cast<std::uint32_t>(o.vertex), o.base);
    } else {
      trace.error = "target predecessor is not attached to a vertex";
    }
  } else {
    const Piece& p = solver.pieces_[best.piece];
    const Vec2 qf = solver.toFrame(p.edge, best.triangle, best.target2);
    const double h = -p.py;
    const double xc = h + qf.y > 0.0
                          ? p.px + h * (qf.x - p.px) / (qf.y + h)
                          : qf.x;
    const double xcl = clamp(xc, 0.0, impl_->mesh.edges[p.edge].length);
    const Vec3 x3 = impl_->edgePoint(p.edge, xcl);
    trace.append(x3, static_cast<std::int32_t>(best.triangle));
    const double dprev = p.base + std::hypot(xcl - p.px, p.py);
    traced = trace.traceAtEdge(p.edge, xcl, dprev, best.triangle);
  }
  if (!traced) {
    result.status = Status::numeric_failure;
    result.message = trace.error.empty() ? "path tracing failed"
                                         : trace.error;
    return result;
  }
  std::vector<Vec3>& revPoints = trace.revPoints;
  std::vector<std::uint32_t>& revSegments = trace.revSegments;

  std::reverse(revPoints.begin(), revPoints.end());
  std::reverse(revSegments.begin(), revSegments.end());
  if (revSegments.size() + 1 != revPoints.size()) {
    result.status = Status::numeric_failure;
    result.message = "constructed path has inconsistent topology";
    return result;
  }

  result.points.reserve(revPoints.size());
  double length = 0.0;
  for (std::size_t i = 0; i < revPoints.size(); ++i) {
    result.points.push_back(impl_->toOriginal(revPoints[i]));
    if (i > 0) length += norm(revPoints[i] - revPoints[i - 1]);
  }
  result.segmentTriangles = std::move(revSegments);
  result.length = length;
  result.status = Status::ok;
  return result;
}

std::vector<PathResult> SurfaceGeodesic::shortestPaths(
    const std::vector<std::pair<PointOnSurface, PointOnSurface>>& queries)
    const {
  std::vector<PathResult> out;
  out.reserve(queries.size());
  for (const auto& q : queries) out.push_back(shortestPath(q.first, q.second));
  return out;
}

}  // namespace geodesic
