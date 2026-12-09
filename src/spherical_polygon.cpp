#include "spherical_geometry/spherical_polygon.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <utility>

namespace spherical {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kFourPi = 4.0 * kPi;
constexpr double kUnitTolerance = 2.0e-9;
constexpr double kPointTolerance = 2.0e-12;
constexpr double kArcTolerance = 5.0e-12;
constexpr double kPlaneTolerance = 2.0e-12;
constexpr double kSampleOffset = 1.0e-10;

bool finitePoint(const Vec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

double clampUnit(double v) {
    if (v > 1.0) return 1.0;
    if (v < -1.0) return -1.0;
    return v;
}

double distance(const Vec3& a, const Vec3& b) {
    const Vec3 d = a - b;
    return std::sqrt(dot(d, d));
}

double principalArea(double area) {
    area = std::fmod(area, kFourPi);
    if (area <= -kTwoPi) area += kFourPi;
    if (area > kTwoPi) area -= kFourPi;
    return area;
}

double triangleArea(const Vec3& a, const Vec3& b, const Vec3& c) {
    const double determinant = dot(a, cross(b, c));
    const double denominator =
        1.0 + dot(a, b) + dot(b, c) + dot(c, a);
    return 2.0 * std::atan2(determinant, denominator);
}

Vec3 anyPerpendicular(const Vec3& v) {
    if (std::abs(v.x) <= std::abs(v.y) &&
        std::abs(v.x) <= std::abs(v.z)) {
        return normalized(cross(v, Vec3(1.0, 0.0, 0.0)));
    }
    if (std::abs(v.y) <= std::abs(v.z)) {
        return normalized(cross(v, Vec3(0.0, 1.0, 0.0)));
    }
    return normalized(cross(v, Vec3(0.0, 0.0, 1.0)));
}

struct Arc {
    Vec3 a;
    Vec3 b;
    Vec3 normal;
    Vec3 tangent;
    double angle = 0.0;
};

bool makeArc(const Vec3& a, const Vec3& b, Arc* arc) {
    const double cosine = clampUnit(dot(a, b));
    const Vec3 plane_normal = cross(a, b);
    const double sine = norm(plane_normal);
    const double angle = std::atan2(sine, cosine);
    if (!(angle > 1.0e-14) || !(angle < kPi - 1.0e-12)) return false;

    if (!(sine > 1.0e-15)) return false;
    const Vec3 n = plane_normal / sine;
    Vec3 v = (b - a * cosine) / sine;
    const double vlen = norm(v);
    if (!(vlen > 1.0e-15)) return false;
    v = v / vlen;

    if (arc) {
        arc->a = a;
        arc->b = b;
        arc->normal = n;
        arc->tangent = v;
        arc->angle = angle;
    }
    return true;
}

Vec3 arcPoint(const Arc& arc, double t) {
    return normalized(arc.a * std::cos(t) + arc.tangent * std::sin(t));
}

Vec3 arcLeftDirection(const Arc& arc, const Vec3& midpoint) {
    Vec3 direction = cross(arc.normal, midpoint);
    if (norm(direction) < 1.0e-15) {
        direction = arc.tangent;
    } else {
        direction = normalized(direction);
    }
    return normalized(cross(midpoint, direction));
}

bool arcParameter(const Arc& arc, const Vec3& p, double* t, double tolerance) {
    if (std::abs(dot(arc.normal, p)) > std::max(2.0e-12, tolerance)) {
        return false;
    }
    const double tn = std::atan2(dot(arc.tangent, p), dot(arc.a, p));
    double value = tn;
    if (value < 0.0) value += kTwoPi;
    if (value > arc.angle + tolerance && value < arc.angle + kPi) {
        // The point may be exactly the opposite end; normalize below.
    }
    if (value > arc.angle + tolerance) {
        if (std::abs(value - kTwoPi) <= tolerance) value = 0.0;
    }
    if (value < -tolerance) return false;
    if (value > arc.angle + tolerance) return false;
    if (t) *t = std::min(arc.angle, std::max(0.0, value));
    return true;
}

bool onArc(const Arc& arc, const Vec3& p, double tolerance = kArcTolerance) {
    double t = 0.0;
    return arcParameter(arc, p, &t, tolerance);
}

struct Box {
    Vec3 lo{std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::infinity()};
    Vec3 hi{-std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity()};
};

void includePoint(Box& box, const Vec3& p) {
    box.lo.x = std::min(box.lo.x, p.x);
    box.lo.y = std::min(box.lo.y, p.y);
    box.lo.z = std::min(box.lo.z, p.z);
    box.hi.x = std::max(box.hi.x, p.x);
    box.hi.y = std::max(box.hi.y, p.y);
    box.hi.z = std::max(box.hi.z, p.z);
}

Box arcBox(const Arc& arc) {
    Box box;
    includePoint(box, arc.a);
    includePoint(box, arc.b);
    for (int axis = 0; axis < 3; ++axis) {
        const double av =
            axis == 0 ? arc.a.x : (axis == 1 ? arc.a.y : arc.a.z);
        const double vv =
            axis == 0 ? arc.tangent.x
                      : (axis == 1 ? arc.tangent.y : arc.tangent.z);
        const double base = std::atan2(vv, av);
        for (double candidate : {base, base + kPi, base - kPi}) {
            if (candidate >= 0.0 && candidate <= arc.angle) {
                includePoint(box, arcPoint(arc, candidate));
            }
        }
    }
    const double pad = 2.0e-14;
    box.lo = box.lo - Vec3(pad, pad, pad);
    box.hi = box.hi + Vec3(pad, pad, pad);
    return box;
}

bool boxesOverlap(const Box& a, const Box& b) {
    return a.lo.x <= b.hi.x && b.lo.x <= a.hi.x &&
           a.lo.y <= b.hi.y && b.lo.y <= a.hi.y &&
           a.lo.z <= b.hi.z && b.lo.z <= a.hi.z;
}

struct BvhNode {
    Box box;
    int left = -1;
    int right = -1;
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
};

class ArcBvh {
public:
    void build(const std::vector<Arc>& arcs, const std::vector<Box>& boxes) {
        arcs_ = &arcs;
        boxes_ = &boxes;
        order_.resize(arcs.size());
        for (std::size_t i = 0; i < order_.size(); ++i) {
            order_[i] = static_cast<std::uint32_t>(i);
        }
        nodes_.clear();
        nodes_.reserve(arcs.size() * 2);
        if (!order_.empty()) buildNode(0, static_cast<std::uint32_t>(order_.size()));
    }

    template <typename Callback>
    void query(const Box& query_box, Callback&& callback) const {
        if (nodes_.empty()) return;
        queryNode(0, query_box, callback);
    }

private:
    static int longestAxis(const Box& box) {
        const double dx = box.hi.x - box.lo.x;
        const double dy = box.hi.y - box.lo.y;
        const double dz = box.hi.z - box.lo.z;
        if (dx >= dy && dx >= dz) return 0;
        if (dy >= dz) return 1;
        return 2;
    }

    static double centerOnAxis(const Box& box, int axis) {
        if (axis == 0) return 0.5 * (box.lo.x + box.hi.x);
        if (axis == 1) return 0.5 * (box.lo.y + box.hi.y);
        return 0.5 * (box.lo.z + box.hi.z);
    }

    int buildNode(std::uint32_t begin, std::uint32_t end) {
        const int node = static_cast<int>(nodes_.size());
        nodes_.push_back(BvhNode{});
        BvhNode& current = nodes_.back();
        current.begin = begin;
        current.end = end;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Box& box = (*boxes_)[order_[i]];
            includePoint(current.box, box.lo);
            includePoint(current.box, box.hi);
        }
        if (end - begin <= 8) return node;

        const int axis = longestAxis(current.box);
        const std::size_t count = end - begin;
        const std::size_t middle = begin + count / 2;
        std::nth_element(
            order_.begin() + begin, order_.begin() + middle,
            order_.begin() + end,
            [&](std::uint32_t lhs, std::uint32_t rhs) {
                return centerOnAxis((*boxes_)[lhs], axis) <
                       centerOnAxis((*boxes_)[rhs], axis);
            });
        const int left = buildNode(begin, static_cast<std::uint32_t>(middle));
        const int right = buildNode(static_cast<std::uint32_t>(middle), end);
        nodes_[node].left = left;
        nodes_[node].right = right;
        return node;
    }

    template <typename Callback>
    void queryNode(int node, const Box& query_box, Callback& callback) const {
        const BvhNode& current = nodes_[node];
        if (!boxesOverlap(current.box, query_box)) return;
        if (current.left < 0) {
            for (std::uint32_t i = current.begin; i < current.end; ++i) {
                callback(order_[i]);
            }
            return;
        }
        queryNode(current.left, query_box, callback);
        queryNode(current.right, query_box, callback);
    }

    const std::vector<Arc>* arcs_ = nullptr;
    const std::vector<Box>* boxes_ = nullptr;
    std::vector<std::uint32_t> order_;
    std::vector<BvhNode> nodes_;
};

bool coplanarArcsOverlap(const Arc& a, const Arc& b) {
    if (onArc(a, b.a) || onArc(a, b.b) ||
        onArc(b, a.a) || onArc(b, a.b)) {
        return true;
    }
    return false;
}

bool arcsCross(const Arc& a, const Arc& b,
               Vec3* intersection = nullptr,
               double* ta = nullptr, double* tb = nullptr) {
    const double planes = norm(cross(a.normal, b.normal));
    if (planes < 1.0e-13) {
        const double offset = std::abs(dot(a.normal, b.a));
        if (offset > kPlaneTolerance) return false;
        return coplanarArcsOverlap(a, b);
    }

    const Vec3 line = normalized(cross(a.normal, b.normal));
    for (const Vec3& candidate : {line, -1.0 * line}) {
        double pa = 0.0;
        double pb = 0.0;
        if (arcParameter(a, candidate, &pa, 2.0e-10) &&
            arcParameter(b, candidate, &pb, 2.0e-10)) {
            if (intersection) *intersection = candidate;
            if (ta) *ta = pa;
            if (tb) *tb = pb;
            return true;
        }
    }
    return false;
}

bool ringSelfIntersects(const std::vector<Vec3>& vertices) {
    const std::size_t n = vertices.size();
    if (n < 3) return true;
    std::vector<Arc> arcs(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& a = vertices[i];
        const Vec3& b = vertices[(i + 1) % n];
        if (!makeArc(a, b, &arcs[i])) return true;
    }
    bool bad = false;
    if (n <= 10) {
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i + 1; j < n; ++j) {
                const bool adjacent =
                    j == i + 1 || (i == 0 && j + 1 == n);
                if (adjacent) continue;
                if (arcsCross(arcs[i], arcs[j], nullptr, nullptr, nullptr)) {
                    bad = true;
                }
            }
        }
    } else {
        std::vector<Box> boxes(n);
        for (std::size_t i = 0; i < n; ++i) {
            boxes[i] = arcBox(arcs[i]);
        }
        ArcBvh bvh;
        bvh.build(arcs, boxes);
        for (std::size_t i = 0; i < n; ++i) {
            bvh.query(boxes[i], [&](std::uint32_t j) {
                if (j <= i) return;
                const bool adjacent =
                    j == i + 1 || (i == 0 && j + 1 == n);
                if (adjacent) return;
                if (arcsCross(arcs[i], arcs[j], nullptr, nullptr, nullptr)) {
                    bad = true;
                }
            });
        }
    }
    if (bad) return true;

    // Collinear backtracking on adjacent edges is also illegal even though
    // it is not reported by the non-adjacent pair test.
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = (i + 1) % n;
        if (arcs[i].angle < 1.0e-4 || arcs[j].angle < 1.0e-4) {
            continue;
        }
        const Vec3& a = vertices[i];
        const Vec3& b = vertices[j];
        const Vec3& c = vertices[(j + 1) % n];
        if (onArc(arcs[i], c, 2.0e-12) && distance(c, b) > 1.0e-12) {
            return true;
        }
        if (onArc(arcs[j], a, 2.0e-12) && distance(a, b) > 1.0e-12) {
            return true;
        }
    }
    return false;
}

bool cleanRing(const Ring& input, std::vector<Vec3>* output,
               Status* status, std::string* message,
               bool validate_self_intersection) {
    output->clear();
    output->reserve(input.vertices.size());
    for (const Vec3& raw : input.vertices) {
        if (!finitePoint(raw)) {
            *status = Status::invalid_input;
            *message = "coordinate is not finite";
            return false;
        }
        const double length = norm(raw);
        if (!std::isfinite(length) || std::abs(length - 1.0) > kUnitTolerance) {
            *status = Status::non_unit_direction;
            *message = "all vertices must be unit direction vectors";
            return false;
        }
        const Vec3 p = raw / length;
        if (!output->empty() && distance((*output)[0], p) <= 1.0e-14) {
            continue;
        }
        if (!output->empty() && distance(output->back(), p) <= 1.0e-13) {
            continue;
        }
        output->push_back(p);
    }
    while (output->size() >= 2 &&
           distance(output->front(), output->back()) <= 1.0e-13) {
        output->pop_back();
    }
    if (output->empty()) return true;
    if (output->size() < 3) {
        *status = Status::invalid_input;
        *message = "a ring must contain at least three distinct vertices";
        return false;
    }

    for (std::size_t i = 0; i < output->size(); ++i) {
        const Vec3& a = (*output)[i];
        const Vec3& b = (*output)[(i + 1) % output->size()];
        if (dot(a, b) <= -1.0 + 1.0e-12) {
            *status = Status::degenerate_arc;
            *message = "adjacent vertices are antipodal or nearly antipodal";
            return false;
        }
    }
    if (validate_self_intersection && ringSelfIntersects(*output)) {
        *status = Status::self_intersection;
        *message = "ring self-intersects or overlaps itself";
        return false;
    }
    return true;
}

double signedRingArea(const std::vector<Vec3>& vertices) {
    if (vertices.size() < 3) return 0.0;
    Vec3 sum(0.0, 0.0, 0.0);
    for (const Vec3& p : vertices) sum = sum + p;
    Vec3 reference;
    if (norm(sum) > 1.0e-10) {
        reference = normalized(sum);
    } else {
        reference = normalized(cross(vertices[0], vertices[1]));
        if (norm(reference) < 1.0e-15) reference = vertices[0];
    }
    double area = 0.0;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        area += triangleArea(reference, vertices[i],
                             vertices[(i + 1) % vertices.size()]);
    }
    return principalArea(area);
}

void reverseRing(std::vector<Vec3>* vertices) {
    std::reverse(vertices->begin(), vertices->end());
}

double sideOffsetForArea(double area) {
    const double small_area =
        std::min(std::abs(area), std::max(1.0e-15, kFourPi - std::abs(area)));
    const double radius = std::sqrt(small_area / kPi);
    return std::min(0.05, std::max(1.0e-10, 0.15 * radius));
}

}  // namespace

double norm(const Vec3& v) {
    return std::sqrt(dot(v, v));
}

Vec3 normalized(const Vec3& v, double* original_norm) {
    const double length = norm(v);
    if (original_norm) *original_norm = length;
    if (!(length > 0.0) || !std::isfinite(length)) {
        return Vec3(0.0, 0.0, 0.0);
    }
    return v / length;
}

Vec3 fromLonLatDegrees(double longitude_degrees, double latitude_degrees) {
    const double lon = longitude_degrees * kPi / 180.0;
    const double lat = latitude_degrees * kPi / 180.0;
    const double cl = std::cos(lat);
    return Vec3(cl * std::cos(lon), cl * std::sin(lon), std::sin(lat));
}

GeoPoint toLonLatDegrees(const Vec3& unit_direction) {
    const Vec3 p = normalized(unit_direction);
    GeoPoint result;
    result.latitude_degrees =
        std::asin(clampUnit(p.z)) * 180.0 / kPi;
    result.longitude_degrees =
        std::atan2(p.y, p.x) * 180.0 / kPi;
    return result;
}

Polygon makePolygon(const std::vector<GeoPoint>& exterior,
                    const std::vector<std::vector<GeoPoint>>& holes) {
    Polygon polygon;
    polygon.exterior.vertices.reserve(exterior.size());
    for (const GeoPoint& p : exterior) {
        polygon.exterior.vertices.push_back(
            fromLonLatDegrees(p.longitude_degrees, p.latitude_degrees));
    }
    polygon.holes.resize(holes.size());
    for (std::size_t i = 0; i < holes.size(); ++i) {
        polygon.holes[i].vertices.reserve(holes[i].size());
        for (const GeoPoint& p : holes[i]) {
            polygon.holes[i].vertices.push_back(
                fromLonLatDegrees(p.longitude_degrees, p.latitude_degrees));
        }
    }
    return polygon;
}

const char* statusMessage(Status status) {
    switch (status) {
        case Status::ok:
            return "ok";
        case Status::empty:
            return "empty";
        case Status::invalid_input:
            return "invalid input";
        case Status::non_unit_direction:
            return "non-unit direction";
        case Status::degenerate_arc:
            return "degenerate great-circle arc";
        case Status::self_intersection:
            return "self-intersecting ring";
        case Status::numerically_unsupported:
            return "numerically unsupported geometry";
    }
    return "unknown";
}

namespace {

Vec3 chooseStereographicPole(const std::vector<Vec3>& vertices,
                             const std::vector<Arc>& arcs,
                             const Vec3* preferred) {
    Vec3 mean(0.0, 0.0, 0.0);
    for (const Vec3& p : vertices) mean = mean + p;

    std::vector<Vec3> candidates;
    if (preferred && norm(*preferred) > 0.5) {
        candidates.push_back(normalized(*preferred));
    }
    if (norm(mean) > 1.0e-12) {
        candidates.push_back(normalized(-1.0 * mean));
        candidates.push_back(normalized(mean));
    }
    const double inv = 1.0 / std::sqrt(3.0);
    for (const Vec3& axis : {Vec3(0.0, 0.0, 1.0), Vec3(1.0, 0.0, 0.0),
                             Vec3(0.0, 1.0, 0.0), Vec3(inv, inv, inv),
                             Vec3(inv, inv, -inv), Vec3(inv, -inv, inv),
                             Vec3(-inv, inv, inv), Vec3(inv, -inv, -inv),
                             Vec3(-inv, inv, -inv), Vec3(-inv, -inv, inv),
                             Vec3(-inv, -inv, -inv)}) {
        candidates.push_back(axis);
        candidates.push_back(-1.0 * axis);
    }

    Vec3 best;
    double best_score = -std::numeric_limits<double>::infinity();
    for (const Vec3& candidate_raw : candidates) {
        const Vec3 candidate = normalized(candidate_raw);
        if (norm(candidate) < 0.5) continue;
        bool too_close = false;
        double score = 1.0;
        for (const Vec3& p : vertices) {
            const double d = distance(candidate, p);
            score = std::min(score, d);
            if (d < 1.0e-7) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;
        for (const Arc& arc : arcs) {
            const double plane = std::abs(dot(arc.normal, candidate));
            score = std::min(score, 10.0 * plane);
            if (plane < 1.0e-8 && onArc(arc, candidate, 1.0e-7)) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;
        if (score > 1.0e-6) return candidate;
        if (score > best_score) {
            best_score = score;
            best = candidate;
        }
    }
    if (best_score > -0.5) return best;

    // This is only reachable for numerically pathological rings. A perturbed
    // mean still gives a well-defined chart for the point-location fallback.
    Vec3 fallback = norm(mean) > 1.0e-12
                        ? normalized(mean)
                        : Vec3(0.0, 0.0, 1.0);
    return normalized(fallback + Vec3(3.1e-7, 5.3e-7, 7.1e-7));
}

struct StereoEdge {
    Vec3 a;
    Vec3 b;
    Arc arc;
    double pa_x = 0.0;
    double pa_y = 0.0;
    double pb_x = 0.0;
    double pb_y = 0.0;
    bool line = false;
    double cx = 0.0;
    double cy = 0.0;
    double radius = 0.0;
    int direction = 1;
};

struct StereoView {
    Vec3 pole;
    Vec3 e1;
    Vec3 e2;
    std::vector<StereoEdge> edges;

    bool project(const Vec3& p, double* x, double* y) const {
        const double denominator = 1.0 - dot(pole, p);
        if (std::abs(denominator) < 1.0e-12) return false;
        *x = dot(p, e1) / denominator;
        *y = dot(p, e2) / denominator;
        return std::isfinite(*x) && std::isfinite(*y);
    }

    Vec3 unproject(double x, double y) const {
        const double r2 = x * x + y * y;
        if (!std::isfinite(r2)) return Vec3(0.0, 0.0, 1.0);
        return normalized(e1 * (2.0 * x) + e2 * (2.0 * y) +
                          pole * (r2 - 1.0));
    }
};

StereoView buildStereoView(const std::vector<Vec3>& vertices,
                           const std::vector<Arc>& arcs,
                           const Vec3* preferred = nullptr) {
    StereoView view;
    view.pole = chooseStereographicPole(vertices, arcs, preferred);
    view.e1 = anyPerpendicular(view.pole);
    view.e2 = normalized(cross(view.pole, view.e1));
    view.edges.reserve(arcs.size());

    for (const Arc& arc : arcs) {
        StereoEdge edge;
        edge.a = arc.a;
        edge.b = arc.b;
        edge.arc = arc;
        if (!view.project(arc.a, &edge.pa_x, &edge.pa_y) ||
            !view.project(arc.b, &edge.pb_x, &edge.pb_y)) {
            continue;
        }
        const double n1 = dot(arc.normal, view.e1);
        const double n2 = dot(arc.normal, view.e2);
        const double n3 = dot(arc.normal, view.pole);
        if (std::abs(n3) < 2.0e-10) {
            edge.line = true;
        } else {
            edge.cx = -n1 / n3;
            edge.cy = -n2 / n3;
            edge.radius = std::sqrt(1.0 + edge.cx * edge.cx +
                                    edge.cy * edge.cy);
            if (!std::isfinite(edge.radius) || edge.radius > 1.0e12) {
                edge.line = true;
            }
        }
        if (!edge.line) {
            const Vec3 midpoint =
                normalized(arc.a + arc.b);
            double mx = 0.0;
            double my = 0.0;
            if (view.project(midpoint, &mx, &my)) {
                const double ap =
                    std::atan2(edge.pa_y - edge.cy,
                               edge.pa_x - edge.cx);
                const double bp =
                    std::atan2(edge.pb_y - edge.cy,
                               edge.pb_x - edge.cx);
                const double mp =
                    std::atan2(my - edge.cy, mx - edge.cx);
                double sweep_ccw = bp - ap;
                while (sweep_ccw < 0.0) sweep_ccw += kTwoPi;
                while (sweep_ccw >= kTwoPi) sweep_ccw -= kTwoPi;
                double mid_ccw = mp - ap;
                while (mid_ccw < 0.0) mid_ccw += kTwoPi;
                while (mid_ccw >= kTwoPi) mid_ccw -= kTwoPi;
                edge.direction = mid_ccw <= sweep_ccw + 1.0e-12 ? 1 : -1;
            }
        }
        view.edges.push_back(edge);
    }
    return view;
}

double rayDirectionSeed(double x, double y) {
    const double value = (x * 12.9898 + y * 78.233) * 43758.5453123;
    double fraction = value - std::floor(value);
    if (!std::isfinite(fraction)) fraction = 0.0;
    return 0.6180339887498949 + fraction * 2.399963229728653;
}

int windingAroundPoint(const StereoView& view, const Vec3& query,
                       bool* ambiguous = nullptr,
                       double angle_offset = 0.0) {
    double qx = 0.0;
    double qy = 0.0;
    if (!view.project(query, &qx, &qy)) return 0;

    const double angle = rayDirectionSeed(qx, qy) + angle_offset;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    int winding = 0;
    bool risky = false;

    for (const StereoEdge& edge : view.edges) {
        if (edge.line) {
            const double n1 = dot(edge.arc.normal, view.e1);
            const double n2 = dot(edge.arc.normal, view.e2);
            const double denominator = n1 * dx + n2 * dy;
            if (std::abs(denominator) < 1.0e-15) continue;
            const double t = -(n1 * qx + n2 * qy) / denominator;
            if (t <= 1.0e-13) continue;
            const double ix = qx + t * dx;
            const double iy = qy + t * dy;
            const Vec3 point = view.unproject(ix, iy);
            double arc_t = 0.0;
            if (!arcParameter(edge.arc, point, &arc_t, 1.0e-10)) continue;
            if (arc_t <= 2.0e-9 || arc_t >= edge.arc.angle - 2.0e-9) {
                risky = true;
            }
            const double tx = edge.pb_x - edge.pa_x;
            const double ty = edge.pb_y - edge.pa_y;
            const double tl = std::hypot(tx, ty);
            if (tl < 1.0e-15) continue;
            const double sign = dx * (ty / tl) - dy * (tx / tl);
            if (sign > 0.0) winding += 1;
            else if (sign < 0.0) winding -= 1;
            continue;
        }

        const double wx = qx - edge.cx;
        const double wy = qy - edge.cy;
        const double b = wx * dx + wy * dy;
        const double c = wx * wx + wy * wy -
                         edge.radius * edge.radius;
        const double discriminant = b * b - c;
        if (discriminant < -1.0e-12 * std::max(1.0, std::abs(c))) continue;
        const double root = std::sqrt(std::max(0.0, discriminant));
        for (int side = -1; side <= 1; side += 2) {
            const double t = -b + static_cast<double>(side) * root;
            if (t <= 1.0e-13) continue;
            const double ix = qx + t * dx;
            const double iy = qy + t * dy;
            const Vec3 point = view.unproject(ix, iy);
            double arc_t = 0.0;
            if (!arcParameter(edge.arc, point, &arc_t, 1.0e-10)) continue;
            if (arc_t <= 2.0e-9 || arc_t >= edge.arc.angle - 2.0e-9) {
                risky = true;
            }
            const double phi = std::atan2(iy - edge.cy, ix - edge.cx);
            const double tx = -std::sin(phi) * edge.direction;
            const double ty = std::cos(phi) * edge.direction;
            const double sign = dx * ty - dy * tx;
            if (sign > 0.0) winding += 1;
            else if (sign < 0.0) winding -= 1;
            if (root <= 1.0e-12) break;
        }
    }
    if (ambiguous) *ambiguous = risky;
    return winding;
}

int windingAroundPointRetry(const StereoView& view, const Vec3& query) {
    bool ambiguous = false;
    int value = windingAroundPoint(view, query, &ambiguous);
    if (!ambiguous) return value;
    bool second_ambiguous = false;
    const int second =
        windingAroundPoint(view, query, &second_ambiguous, 0.137);
    if (value == second) return value;
    const int third = windingAroundPoint(view, query, nullptr, 0.271);
    if (value == third || second == third) {
        return (value == third) ? value : second;
    }
    return value;
}

}  // namespace

struct PreparedPolygon::Impl {
    Polygon polygon;
    Options options;
    std::vector<Vec3> vertices;
    std::vector<Arc> arcs;
    mutable std::vector<Box> boxes;
    mutable bool boxes_ready = false;
    std::vector<std::pair<std::size_t, std::size_t>> ringRanges;
    std::vector<bool> ringIsHole;
    mutable StereoView stereo;
    mutable bool stereo_ready = false;
    mutable Vec3 preferred_pole{0.0, 0.0, 1.0};
    Vec3 capCenter{0.0, 0.0, 1.0};
    double capRadius = 0.0;
    double capCosine = 1.0;
    bool convex_small = false;
    bool fan_ready = false;
    Vec3 fan_center{0.0, 0.0, 1.0};
    Vec3 fan_e1{1.0, 0.0, 0.0};
    Vec3 fan_e2{0.0, 1.0, 0.0};
    std::vector<double> fan_angles;
    std::vector<std::pair<double, double>> fan_points;
    double area = 0.0;
    Status status = Status::invalid_input;
    std::string message;

    bool contains(const Vec3& query) const {
        if (convex_small) {
            if (fan_ready && fan_points.size() > 32) {
                const double denominator = dot(fan_center, query);
                if (denominator <= 1.0e-12) return false;
                const double qx = dot(query, fan_e1) / denominator;
                const double qy = dot(query, fan_e2) / denominator;
                double angle = std::atan2(qy, qx);
                const double base = fan_angles.front();
                while (angle < base) angle += kTwoPi;
                while (angle >= base + kTwoPi) angle -= kTwoPi;
                auto it = std::upper_bound(fan_angles.begin(),
                                           fan_angles.end(), angle);
                int index = it == fan_angles.begin()
                                ? 0
                                : static_cast<int>(it - fan_angles.begin()) -
                                      1;
                const std::size_t i = static_cast<std::size_t>(index);
                const std::size_t j = (i + 1) % fan_points.size();
                const double px = fan_points[i].first;
                const double py = fan_points[i].second;
                const double rx = fan_points[j].first;
                const double ry = fan_points[j].second;
                const double scale = 1.0 + std::abs(qx) + std::abs(qy);
                const double tolerance = 2.0e-12 * scale;
                const double determinant = px * ry - py * rx;
                if (determinant < -tolerance) return false;
                const double beta = px * qy - py * qx;
                const double alpha = qx * ry - qy * rx;
                return alpha >= -tolerance && beta >= -tolerance &&
                       alpha + beta <= determinant + tolerance;
            }
            for (const Arc& arc : arcs) {
                if (dot(arc.normal, query) < -2.0e-12) return false;
            }
            return true;
        }
        ensureStereo();
        if (area <= kTwoPi + 1.0e-14 && capRadius < 1.5) {
            if (dot(capCenter, query) < capCosine - 1.0e-10) return false;
        }
        const int w = windingAroundPointRetry(stereo, query);
        return w != 0;
    }

    void ensureBoxes() const {
        if (boxes_ready) return;
        boxes.clear();
        boxes.reserve(arcs.size());
        for (const Arc& arc : arcs) boxes.push_back(arcBox(arc));
        boxes_ready = true;
    }

    void ensureStereo() const {
        if (stereo_ready) return;
        stereo = buildStereoView(vertices, arcs, &preferred_pole);
        stereo_ready = true;
    }
};

namespace {

bool preparePolygon(const Polygon& input, const Options& options,
                    PreparedPolygon::Impl* impl) {
    impl->options = options;
    impl->status = Status::ok;
    impl->message.clear();
    impl->polygon = Polygon{};

    std::vector<Vec3> exterior;
    if (!cleanRing(input.exterior, &exterior, &impl->status, &impl->message,
                   options.validate_input)) {
        return false;
    }

    impl->polygon.exterior.vertices = exterior;
    impl->ringRanges.clear();
    impl->ringIsHole.clear();
    impl->vertices.clear();
    impl->arcs.clear();
    impl->boxes.clear();
    impl->boxes_ready = false;
    impl->stereo_ready = false;
    impl->convex_small = false;
    impl->fan_ready = false;
    impl->fan_angles.clear();
    impl->fan_points.clear();
    impl->area = 0.0;

    std::vector<std::vector<Vec3>> rings;
    rings.push_back(std::move(exterior));
    for (const Ring& hole : input.holes) {
        std::vector<Vec3> cleaned;
        if (!cleanRing(hole, &cleaned, &impl->status, &impl->message,
                       options.validate_input)) {
            return false;
        }
        if (cleaned.empty()) continue;
        rings.push_back(std::move(cleaned));
    }
    if (rings[0].empty()) {
        impl->status = Status::empty;
        impl->message = "polygon has no exterior ring";
        impl->polygon = Polygon{};
        return true;
    }

    impl->polygon.holes.resize(rings.size() - 1);
    for (std::size_t r = 0; r < rings.size(); ++r) {
        std::vector<Vec3>& ring = rings[r];
        const bool is_hole = r != 0;
        double signed_area = signedRingArea(ring);
        if (options.normalize_orientation) {
            // Exterior orientation is authoritative: a CCW exterior can
            // enclose more than a hemisphere. Holes are normalized to CW so
            // that the polygon interior is always on the left side.
            if (is_hole && signed_area > 0.0) {
                reverseRing(&ring);
                signed_area = -signed_area;
            }
        }
        if (!is_hole) {
            impl->area += signed_area > 0.0
                              ? signed_area
                              : signed_area + kFourPi;
        } else {
            impl->area += (signed_area > 0.0
                               ? signed_area
                               : signed_area + kFourPi) -
                          kFourPi;
        }
        impl->ringIsHole.push_back(is_hole);
        const std::size_t begin = impl->arcs.size();
        for (std::size_t i = 0; i < ring.size(); ++i) {
            Arc arc;
            if (!makeArc(ring[i], ring[(i + 1) % ring.size()], &arc)) {
                impl->status = Status::degenerate_arc;
                impl->message =
                    "ring contains a zero-length or degenerate arc";
                return false;
            }
            impl->arcs.push_back(arc);
            impl->vertices.push_back(ring[i]);
        }
        impl->ringRanges.emplace_back(begin, impl->arcs.size());
        if (is_hole) {
            impl->polygon.holes[r - 1].vertices = ring;
        } else {
            impl->polygon.exterior.vertices = ring;
        }
    }

    if (impl->area < 0.0 && impl->area > -1.0e-14) impl->area = 0.0;
    if (impl->ringRanges.size() == 1 && impl->area <= kTwoPi + 1.0e-14) {
        impl->convex_small = true;
        const std::size_t n = impl->vertices.size();
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3& at = impl->vertices[i];
            const Arc& previous = impl->arcs[(i + n - 1) % n];
            const Arc& current = impl->arcs[i];
            const Vec3 incoming =
                normalized(cross(previous.normal, at));
            const Vec3 outgoing =
                normalized(cross(current.normal, at));
            if (dot(at, cross(incoming, outgoing)) < -1.0e-10) {
                impl->convex_small = false;
                break;
            }
        }
        if (impl->convex_small) {
            Vec3 center_sum(0.0, 0.0, 0.0);
            for (const Vec3& p : impl->vertices) center_sum = center_sum + p;
            if (norm(center_sum) > 1.0e-12) {
                impl->fan_center = normalized(center_sum);
                impl->fan_e1 = anyPerpendicular(impl->fan_center);
                impl->fan_e2 =
                    normalized(cross(impl->fan_center, impl->fan_e1));
                impl->fan_points.reserve(impl->vertices.size());
                impl->fan_angles.reserve(impl->vertices.size());
                bool good = true;
                for (const Vec3& p : impl->vertices) {
                    const double denominator =
                        dot(impl->fan_center, p);
                    if (denominator <= 1.0e-12) {
                        good = false;
                        break;
                    }
                    const double x = dot(p, impl->fan_e1) / denominator;
                    const double y = dot(p, impl->fan_e2) / denominator;
                    double angle = std::atan2(y, x);
                    if (!impl->fan_angles.empty()) {
                        while (angle <= impl->fan_angles.back()) {
                            angle += kTwoPi;
                        }
                    }
                    impl->fan_points.emplace_back(x, y);
                    impl->fan_angles.push_back(angle);
                }
                if (good && impl->fan_angles.size() >= 3 &&
                    impl->fan_angles.back() - impl->fan_angles.front() <
                        kTwoPi + 1.0e-6) {
                    impl->fan_ready = true;
                }
            }
        }
    }

    if (!impl->arcs.empty()) {
        const Arc& first = impl->arcs.front();
        const Vec3 midpoint = arcPoint(first, 0.5 * first.angle);
        const Vec3 left = arcLeftDirection(first, midpoint);
        const double offset = sideOffsetForArea(impl->area);
        impl->preferred_pole =
            normalized(midpoint - left * offset);
    }

    Vec3 sum(0.0, 0.0, 0.0);
    for (const Vec3& p : impl->vertices) sum = sum + p;
    if (norm(sum) > 1.0e-12) {
        impl->capCenter = normalized(sum);
    } else if (norm(impl->stereo.pole) > 0.5) {
        impl->ensureStereo();
        impl->capCenter = impl->stereo.pole;
    }
    for (const Vec3& p : impl->vertices) {
        const double cosine = clampUnit(dot(impl->capCenter, p));
        impl->capRadius =
            std::max(impl->capRadius, std::acos(cosine));
    }
    impl->capCosine = std::cos(impl->capRadius);
    return true;
}

bool ringContains(const StereoView& view, const Vec3& point) {
    return windingAroundPointRetry(view, point) != 0;
}

struct SplitPoint {
    double t = 0.0;
    Vec3 point;
};

void addSplit(std::vector<SplitPoint>* splits, const Arc& arc,
              const Vec3& point, double tolerance = 2.0e-10) {
    double t = 0.0;
    if (!arcParameter(arc, point, &t, tolerance)) return;
    if (t <= tolerance) {
        t = 0.0;
    } else if (t >= arc.angle - tolerance) {
        t = arc.angle;
    }
    const Vec3 p = t == 0.0 ? arc.a : (t == arc.angle ? arc.b : point);
    for (const SplitPoint& existing : *splits) {
        if (std::abs(existing.t - t) <= tolerance &&
            distance(existing.point, p) <= 5.0e-10) {
            return;
        }
    }
    splits->push_back(SplitPoint{t, p});
}

void collectEdgeIntersections(const Arc& a, const Arc& b,
                              std::vector<SplitPoint>* splits_a,
                              std::vector<SplitPoint>* splits_b) {
    const double plane_cross = norm(cross(a.normal, b.normal));
    if (plane_cross > 1.0e-13) {
        const Vec3 line = normalized(cross(a.normal, b.normal));
        for (const Vec3& candidate : {line, -1.0 * line}) {
            double ta = 0.0;
            double tb = 0.0;
            if (arcParameter(a, candidate, &ta, 2.0e-10) &&
                arcParameter(b, candidate, &tb, 2.0e-10)) {
                addSplit(splits_a, a, candidate);
                addSplit(splits_b, b, candidate);
            }
        }
        return;
    }

    if (std::abs(dot(a.normal, b.a)) > kPlaneTolerance) return;
    if (onArc(a, b.a)) addSplit(splits_a, a, b.a);
    if (onArc(a, b.b)) addSplit(splits_a, a, b.b);
    if (onArc(b, a.a)) addSplit(splits_b, b, a.a);
    if (onArc(b, a.b)) addSplit(splits_b, b, a.b);
}

struct VertexKey {
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;

    bool operator==(const VertexKey& other) const {
        return x == other.x && y == other.y && z == other.z;
    }
};

struct VertexKeyHash {
    std::size_t operator()(const VertexKey& key) const {
        std::uint64_t h = static_cast<std::uint64_t>(key.x) *
                          UINT64_C(0x9e3779b97f4a7c15);
        h ^= static_cast<std::uint64_t>(key.y) +
             UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
        h ^= static_cast<std::uint64_t>(key.z) +
             UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
        return static_cast<std::size_t>(h);
    }
};

class VertexTable {
public:
    int add(const Vec3& p) {
        const Vec3 direction = normalized(p);
        const double scale = 1.0 / kPointTolerance;
        const std::int64_t bx = static_cast<std::int64_t>(
            std::llround(direction.x * scale));
        const std::int64_t by = static_cast<std::int64_t>(
            std::llround(direction.y * scale));
        const std::int64_t bz = static_cast<std::int64_t>(
            std::llround(direction.z * scale));
        VertexKey base{bx, by, bz};
        auto exact = indices_.find(base);
        if (exact != indices_.end() &&
            distance(points_[exact->second], direction) <= 2.0e-11) {
            return exact->second;
        }
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    if (dx == 0 && dy == 0 && dz == 0) continue;
                    VertexKey key{bx + dx, by + dy, bz + dz};
                    auto found = indices_.find(key);
                    if (found == indices_.end()) continue;
                    if (distance(points_[found->second], direction) <=
                        2.0e-11) {
                        return found->second;
                    }
                }
            }
        }
        const int index = static_cast<int>(points_.size());
        points_.push_back(direction);
        indices_.emplace(base, index);
        return index;
    }

    const std::vector<Vec3>& points() const { return points_; }

    void reserve(std::size_t count) {
        points_.reserve(count);
        indices_.reserve(count * 2);
    }

private:
    std::vector<Vec3> points_;
    std::unordered_map<VertexKey, int, VertexKeyHash> indices_;
};

struct Fragment {
    int from = -1;
    int to = -1;
    Vec3 start_tangent;
    Vec3 end_tangent;
};

Vec3 leftSample(const Arc& arc, const Vec3& midpoint) {
    const Vec3 left = arcLeftDirection(arc, midpoint);
    return normalized(midpoint + left * kSampleOffset);
}

bool appendEdgeFragments(const Arc& arc, const std::vector<SplitPoint>& splits,
                         bool owner_is_a, const PreparedPolygon::Impl& other,
                         VertexTable* vertices,
                         std::vector<Fragment>* fragments,
                         std::unordered_map<std::uint64_t, int>* dedupe) {
    auto emit_piece = [&](double first_t, const Vec3& first_point,
                          double second_t, const Vec3& second_point) {
        if (second_t - first_t <= 1.0e-12) return;
        const double middle_t = 0.5 * (first_t + second_t);
        const Vec3 middle = arcPoint(arc, middle_t);
        const Vec3 sample = leftSample(arc, middle);
        if (!other.contains(sample)) return;

        const int from = vertices->add(first_point);
        const int to = vertices->add(second_point);
        if (from == to) return;

        const Vec3 normal = normalized(cross(first_point, second_point));
        const Vec3 start_tangent =
            normalized(cross(normal, first_point));
        const Vec3 end_tangent =
            normalized(cross(normal, second_point));

        const std::uint64_t key =
            (static_cast<std::uint64_t>(std::min(from, to)) << 32) |
            static_cast<std::uint64_t>(std::max(from, to));
        auto existing = dedupe->find(key);
        if (existing != dedupe->end()) {
            const Fragment& prior = fragments->at(existing->second);
            if (prior.from == to && prior.to == from) {
                // Opposite copies describe a zero-area touching boundary.
                fragments->at(existing->second).from = -1;
                fragments->at(existing->second).to = -1;
            }
            return;
        }
        const int index = static_cast<int>(fragments->size());
        dedupe->emplace(key, index);
        fragments->push_back(
            Fragment{from, to, start_tangent, end_tangent});
    };

    if (splits.empty()) {
        emit_piece(0.0, arc.a, arc.angle, arc.b);
        (void)owner_is_a;
        return true;
    }

    std::vector<SplitPoint> ordered;
    ordered.reserve(splits.size() + 2);
    ordered.push_back(SplitPoint{0.0, arc.a});
    for (const SplitPoint& split : splits) {
        if (split.t > 5.0e-11 && split.t < arc.angle - 5.0e-11) {
            ordered.push_back(split);
        }
    }
    ordered.push_back(SplitPoint{arc.angle, arc.b});
    std::sort(ordered.begin(), ordered.end(),
              [](const SplitPoint& lhs, const SplitPoint& rhs) {
                  return lhs.t < rhs.t;
              });

    std::vector<SplitPoint> unique;
    unique.reserve(ordered.size());
    for (const SplitPoint& split : ordered) {
        if (!unique.empty() &&
            split.t - unique.back().t <= 5.0e-11) {
            continue;
        }
        unique.push_back(split);
    }

    for (std::size_t i = 0; i + 1 < unique.size(); ++i) {
        const SplitPoint& first = unique[i];
        const SplitPoint& second = unique[i + 1];
        emit_piece(first.t, first.point, second.t, second.point);
    }
    (void)owner_is_a;
    return true;
}

double tangentTurn(const Vec3& vertex, const Vec3& incoming,
                   const Vec3& outgoing) {
    const double sine = dot(vertex, cross(incoming, outgoing));
    double cosine = dot(incoming, outgoing);
    cosine = std::max(-1.0, std::min(1.0, cosine));
    double angle = std::atan2(sine, cosine);
    while (angle <= 0.0) angle += kTwoPi;
    while (angle > kTwoPi) angle -= kTwoPi;
    return angle;
}

bool buildCycles(std::vector<Fragment>* fragments, const VertexTable& table,
                 std::vector<std::vector<Vec3>>* cycles) {
    const std::size_t vertex_count = table.points().size();
    std::vector<std::vector<int>> outgoing(vertex_count);
    for (std::size_t i = 0; i < fragments->size(); ++i) {
        if ((*fragments)[i].from >= 0) {
            outgoing[(*fragments)[i].from].push_back(
                static_cast<int>(i));
        }
    }
    std::vector<bool> used(fragments->size(), false);

    for (std::size_t seed = 0; seed < fragments->size(); ++seed) {
        if (used[seed]) {
            const Fragment& f = (*fragments)[seed];
            if (f.from < 0) used[seed] = true;
            continue;
        }
        const Fragment& first = (*fragments)[seed];
        if (first.from < 0) {
            used[seed] = true;
            continue;
        }
        const int start_vertex = first.from;
        int current = static_cast<int>(seed);
        std::vector<Vec3> ring;
        bool closed = false;

        for (std::size_t guard = 0; guard <= fragments->size(); ++guard) {
            Fragment& fragment = (*fragments)[current];
            if (fragment.from < 0 || used[current]) break;
            used[current] = true;
            if (ring.empty()) {
                ring.push_back(table.points()[fragment.from]);
            }
            if (fragment.to == start_vertex) {
                closed = true;
                break;
            }
            ring.push_back(table.points()[fragment.to]);
            const Vec3& at = table.points()[fragment.to];
            int next = -1;
            double best_turn = std::numeric_limits<double>::infinity();
            for (int candidate_index : outgoing[fragment.to]) {
                if (used[candidate_index]) continue;
                const Fragment& candidate = (*fragments)[candidate_index];
                if (candidate.from < 0) continue;
                const double turn = tangentTurn(
                    at, fragment.end_tangent, candidate.start_tangent);
                if (turn < best_turn) {
                    best_turn = turn;
                    next = candidate_index;
                }
            }
            if (next < 0) {
                ring.clear();
                break;
            }
            current = next;
        }
        if (!closed || ring.size() < 3) continue;
        std::vector<Vec3> cleaned;
        cleaned.reserve(ring.size());
        for (const Vec3& p : ring) {
            if (!cleaned.empty() &&
                distance(cleaned.back(), p) <= kPointTolerance) {
                continue;
            }
            cleaned.push_back(p);
        }
        if (cleaned.size() < 3) continue;
        cleaned.push_back(cleaned.front());
        cycles->push_back(std::move(cleaned));
    }
    return true;
}

struct RingEnvelope {
    std::vector<Vec3> open_vertices;
    std::vector<Arc> arcs;
    StereoView small_view;
    StereoView large_view;
    Vec3 inside_small;
    bool large_view_ready = false;
    bool reference_in_small = false;
    double signed_area = 0.0;
};

void buildRingEnvelope(const std::vector<Vec3>& closed_vertices,
                       RingEnvelope* envelope) {
    envelope->open_vertices = closed_vertices;
    if (!envelope->open_vertices.empty() &&
        distance(envelope->open_vertices.front(),
                 envelope->open_vertices.back()) <= 1.0e-13) {
        envelope->open_vertices.pop_back();
    }
    envelope->signed_area = signedRingArea(envelope->open_vertices);
    envelope->arcs.clear();
    envelope->arcs.reserve(envelope->open_vertices.size());
    for (std::size_t i = 0; i < envelope->open_vertices.size(); ++i) {
        Arc arc;
        if (makeArc(envelope->open_vertices[i],
                    envelope->open_vertices[(i + 1) %
                                            envelope->open_vertices.size()],
                    &arc)) {
            envelope->arcs.push_back(arc);
        }
    }
    Vec3 outside_small;
    if (!envelope->arcs.empty()) {
        const Arc& first = envelope->arcs.front();
        const Vec3 midpoint = arcPoint(first, 0.5 * first.angle);
        const Vec3 left = arcLeftDirection(first, midpoint);
        const Vec3 right = -1.0 * left;
        const Vec3 small_side =
            envelope->signed_area > 0.0 ? left : right;
        const double offset =
            sideOffsetForArea(envelope->signed_area);
        outside_small = normalized(midpoint - small_side * offset);
        envelope->inside_small =
            normalized(midpoint + small_side * offset);
    }
    envelope->small_view =
        buildStereoView(envelope->open_vertices, envelope->arcs,
                        &outside_small);
}

void ensureLargeView(RingEnvelope* envelope) {
    if (envelope->large_view_ready) return;
    envelope->large_view = buildStereoView(
        envelope->open_vertices, envelope->arcs, &envelope->inside_small);
    envelope->large_view_ready = true;
}

Vec3 representativePoint(const std::vector<Vec3>& ring) {
    if (ring.size() < 4) return ring.empty() ? Vec3(1.0, 0.0, 0.0) : ring[0];
    const Vec3& a = ring[0];
    const Vec3& b = ring[1];
    if (!makeArc(a, b, nullptr)) {
        return normalized(a + b);
    }
    const double cosine = clampUnit(dot(a, b));
    const double sine = norm(cross(a, b));
    const Vec3 tangent = normalized((b - a * cosine) / sine);
    const double angle = std::atan2(sine, cosine);
    return normalized(a * std::cos(0.5 * angle) +
                      tangent * std::sin(0.5 * angle));
}

void assignTopology(std::vector<RingEnvelope>* envelopes,
                    const Vec3& reference,
                    std::vector<ResultRing>* output) {
    std::vector<int> parents(envelopes->size(), -1);
    std::vector<int> depths(envelopes->size(), 0);
    std::vector<int> order(envelopes->size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = static_cast<int>(i);
    }
    std::sort(order.begin(), order.end(), [&](int lhs, int rhs) {
        return std::abs((*envelopes)[lhs].signed_area) <
               std::abs((*envelopes)[rhs].signed_area);
    });

    for (std::size_t i = 0; i < envelopes->size(); ++i) {
        (*envelopes)[i].reference_in_small =
            ringContains((*envelopes)[i].small_view, reference);
        if ((*envelopes)[i].reference_in_small) {
            ensureLargeView(&(*envelopes)[i]);
        }
    }

    for (int index : order) {
        const Vec3 probe =
            representativePoint((*envelopes)[index].open_vertices);
        int parent = -1;
        double parent_area = std::numeric_limits<double>::infinity();
        for (int candidate : order) {
            if (candidate == index) continue;
            const double candidate_area =
                std::abs((*envelopes)[candidate].signed_area);
            const StereoView& candidate_view =
                (*envelopes)[candidate].reference_in_small
                    ? (*envelopes)[candidate].large_view
                    : (*envelopes)[candidate].small_view;
            if (ringContains(candidate_view, probe) &&
                candidate_area < parent_area) {
                parent = candidate;
                parent_area = candidate_area;
            }
        }
        parents[index] = parent;
    }

    for (std::size_t i = 0; i < envelopes->size(); ++i) {
        int depth = 0;
        int cursor = parents[i];
        while (cursor >= 0 && depth < 64) {
            ++depth;
            cursor = parents[cursor];
        }
        depths[i] = depth;
    }

    double total_area = 0.0;
    output->clear();
    output->reserve(envelopes->size());
    for (std::size_t i = 0; i < envelopes->size(); ++i) {
        ResultRing ring;
        ring.vertices = (*envelopes)[i].open_vertices;
        ring.vertices.push_back(ring.vertices.front());
        const double principal = (*envelopes)[i].signed_area;
        const double left_area =
            principal > 0.0 ? principal : principal + kFourPi;
        ring.is_hole = (depths[i] % 2) != 0;
        ring.signed_area =
            ring.is_hole ? left_area - kFourPi : left_area;
        ring.parent = parents[i];
        ring.depth = depths[i];
        total_area += ring.signed_area;
        output->push_back(std::move(ring));
    }
    (void)total_area;
}

IntersectionResult overlay(const PreparedPolygon::Impl& a,
                           const PreparedPolygon::Impl& b) {
    IntersectionResult result;
    if (!statusOk(a.status)) {
        result.status = a.status;
        result.message = a.message;
        return result;
    }
    if (!statusOk(b.status)) {
        result.status = b.status;
        result.message = b.message;
        return result;
    }
    if (a.status == Status::empty || b.status == Status::empty) {
        result.status = Status::empty;
        return result;
    }

    if (a.area <= kTwoPi + 1.0e-14 && b.area <= kTwoPi + 1.0e-14) {
        const double center_cosine = clampUnit(dot(a.capCenter, b.capCenter));
        const double center_angle = std::acos(center_cosine);
        if (center_angle > a.capRadius + b.capRadius + 2.0e-12) {
            result.status = Status::ok;
            result.area = 0.0;
            return result;
        }
    }

    a.ensureBoxes();
    b.ensureBoxes();
    std::vector<std::vector<SplitPoint>> splits_a(a.arcs.size());
    std::vector<std::vector<SplitPoint>> splits_b(b.arcs.size());

    ArcBvh bvh_b;
    bvh_b.build(b.arcs, b.boxes);
    for (std::size_t i = 0; i < a.arcs.size(); ++i) {
        bvh_b.query(a.boxes[i], [&](std::uint32_t j) {
            collectEdgeIntersections(a.arcs[i], b.arcs[j],
                                     &splits_a[i], &splits_b[j]);
        });
    }

    VertexTable vertices;
    vertices.reserve((a.arcs.size() + b.arcs.size()) * 2);
    std::vector<Fragment> fragments;
    std::unordered_map<std::uint64_t, int> dedupe;
    fragments.reserve((a.arcs.size() + b.arcs.size()) * 2);
    dedupe.reserve((a.arcs.size() + b.arcs.size()) * 2);

    for (std::size_t i = 0; i < a.arcs.size(); ++i) {
        appendEdgeFragments(a.arcs[i], splits_a[i], true, b, &vertices,
                            &fragments, &dedupe);
    }
    for (std::size_t i = 0; i < b.arcs.size(); ++i) {
        appendEdgeFragments(b.arcs[i], splits_b[i], false, a, &vertices,
                            &fragments, &dedupe);
    }
    std::vector<std::vector<Vec3>> cycles;
    buildCycles(&fragments, vertices, &cycles);

    if (cycles.size() == 1) {
        std::vector<Vec3> open = cycles.front();
        if (!open.empty() && distance(open.front(), open.back()) <= 1.0e-13) {
            open.pop_back();
        }
        const double principal = signedRingArea(open);
        if (std::abs(principal) <= 1.0e-16) {
            result.status = Status::ok;
            result.area = 0.0;
            return result;
        }
        ResultRing ring;
        ring.vertices = cycles.front();
        ring.is_hole = false;
        ring.parent = -1;
        ring.depth = 0;
        ring.signed_area =
            principal > 0.0 ? principal : principal + kFourPi;
        result.area = ring.signed_area;
        result.rings.push_back(std::move(ring));
        result.status = Status::ok;
        return result;
    }

    std::vector<RingEnvelope> envelopes;
    envelopes.reserve(cycles.size());
    for (const std::vector<Vec3>& cycle : cycles) {
        RingEnvelope envelope;
        buildRingEnvelope(cycle, &envelope);
        if (std::abs(envelope.signed_area) <= 1.0e-16) continue;
        envelopes.push_back(std::move(envelope));
    }
    if (envelopes.empty()) {
        result.status = Status::ok;
        result.area = 0.0;
        return result;
    }

    assignTopology(&envelopes, a.preferred_pole, &result.rings);
    result.area = 0.0;
    for (const ResultRing& ring : result.rings) {
        result.area += ring.signed_area;
    }
    if (result.area < 0.0 && result.area > -1.0e-14) result.area = 0.0;
    if (result.area < 0.0) {
        result.status = Status::numerically_unsupported;
        result.message =
            "intersection boundary did not produce a positive total area";
        result.rings.clear();
        result.area = 0.0;
        return result;
    }
    result.status = Status::ok;
    return result;
}

}  // namespace

PreparedPolygon::PreparedPolygon(const Polygon& polygon,
                                 const Options& options)
    : impl_(std::make_shared<Impl>()) {
    valid_ = preparePolygon(polygon, options, impl_.get());
    polygon_ = impl_->polygon;
    status_ = impl_->status;
    message_ = impl_->message;
    area_ = impl_->area;
}

AreaResult polygonArea(const Polygon& polygon, const Options& options) {
    PreparedPolygon prepared(polygon, options);
    AreaResult result;
    result.status = prepared.status();
    result.message = prepared.message();
    result.area = prepared.valid() ? prepared.area() : 0.0;
    if (result.status == Status::empty) result.area = 0.0;
    return result;
}

IntersectionResult intersect(const PreparedPolygon& a,
                             const PreparedPolygon& b,
                             const Options& options) {
    (void)options;
    if (!a.impl_ || !b.impl_) {
        IntersectionResult result;
        result.status = Status::invalid_input;
        result.message = "prepared polygon has no implementation";
        return result;
    }
    return overlay(*a.impl_, *b.impl_);
}

IntersectionResult intersect(const Polygon& a,
                             const Polygon& b,
                             const Options& options) {
    PreparedPolygon prepared_a(a, options);
    PreparedPolygon prepared_b(b, options);
    return intersect(prepared_a, prepared_b, options);
}

}  // namespace spherical
