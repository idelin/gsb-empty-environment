#include "gsb/obb/min_volume_obb.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gsb::obb {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kEps = std::numeric_limits<double>::epsilon();

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

struct Frame {
    std::array<Vec3, 3> a{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
};

struct Extents {
    std::array<double, 3> lo{0.0, 0.0, 0.0};
    std::array<double, 3> hi{0.0, 0.0, 0.0};
    double volume = 0.0;
};

inline double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

// Compensation for the three-product dot used by the validator. This avoids
// false containment violations when a thin OBB axis is recovered by
// cancelling large global-coordinate projections.
inline double compensated_dot(const Vec3& a, const Vec3& b) {
    const double p0 = a.x * b.x;
    const double p1 = a.y * b.y;
    const double p2 = a.z * b.z;
    const double e0 = std::fma(a.x, b.x, -p0);
    const double e1 = std::fma(a.y, b.y, -p1);
    const double e2 = std::fma(a.z, b.z, -p2);
    double sum = p0;
    double compensation = 0.0;
    auto add_term = [&](double value) {
        const double adjusted = value - compensation;
        const double next = sum + adjusted;
        compensation = (next - sum) - adjusted;
        sum = next;
    };
    add_term(p1);
    add_term(p2);
    return sum + (e0 + e1 + e2);
}

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x};
}

// Cross products of a very long edge and a very thin edge can cancel
// products near 1e12 down to a result near 1e6. Compensate the rounding
// errors of the two products and of their subtraction. This keeps face
// normals stable for aspect ratios up to 1e6 and translated coordinates.
inline double compensated_cross_component(double first_a, double first_b,
                                         double second_a, double second_b) {
    const double first_product = first_a * first_b;
    const double second_product = second_a * second_b;
    const double difference = first_product - second_product;
    const double first_error = std::fma(first_a, first_b, -first_product);
    const double second_error = std::fma(second_a, second_b, -second_product);
    const double sum = first_product + (-second_product);
    const double subtract_error = (-second_product) - (sum - first_product);
    return difference + subtract_error + first_error - second_error;
}

inline Vec3 robust_cross(const Vec3& a, const Vec3& b) {
    return Vec3{
        compensated_cross_component(a.y, b.z, a.z, b.y),
        compensated_cross_component(a.z, b.x, a.x, b.z),
        compensated_cross_component(a.x, b.y, a.y, b.x)};
}

inline double length_squared(const Vec3& a) {
    return dot(a, a);
}

inline double length(const Vec3& a) {
    return std::sqrt(length_squared(a));
}

inline Vec3 normalized(const Vec3& a) {
    const double len = length(a);
    if (!(len > 0.0) || !std::isfinite(len)) {
        return Vec3{1.0, 0.0, 0.0};
    }
    return a * (1.0 / len);
}

inline double clamp_double(double x, double lo, double hi) {
    return std::max(lo, std::min(hi, x));
}

inline bool finite_point(const Vec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

Frame orthonormalize(const Frame& input) {
    Frame result = input;
    result.a[0] = normalized(result.a[0]);
    Vec3 second = result.a[1] - result.a[0] * dot(result.a[1], result.a[0]);
    if (length_squared(second) < 1.0e-28) {
        const Vec3 reference = std::abs(result.a[0].z) < 0.9 ? Vec3{0, 0, 1}
                                                              : Vec3{1, 0, 0};
        second = cross(reference, result.a[0]);
    }
    result.a[1] = normalized(second);
    result.a[2] = normalized(cross(result.a[0], result.a[1]));
    return result;
}

Extents measure_extents(const std::vector<Vec3>& points, const Frame& frame) {
    Extents result;
    result.lo.fill(kInf);
    result.hi.fill(-kInf);
    for (const Vec3& p : points) {
        for (int k = 0; k < 3; ++k) {
            const double projection = dot(p, frame.a[k]);
            result.lo[k] = std::min(result.lo[k], projection);
            result.hi[k] = std::max(result.hi[k], projection);
        }
    }
    result.volume = (result.hi[0] - result.lo[0]) *
                    (result.hi[1] - result.lo[1]) *
                    (result.hi[2] - result.lo[2]);
    return result;
}

double cross2(const Vec2& a, const Vec2& b, const Vec2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

std::vector<Vec2> convex_hull_2d(std::vector<Vec2> points) {
    std::sort(points.begin(), points.end(), [](const Vec2& a, const Vec2& b) {
        if (a.x != b.x) return a.x < b.x;
        return a.y < b.y;
    });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Vec2& a, const Vec2& b) {
                                 return a.x == b.x && a.y == b.y;
                             }),
                 points.end());
    if (points.size() <= 2) return points;

    std::vector<Vec2> lower, upper;
    lower.reserve(points.size());
    upper.reserve(points.size());
    for (const Vec2& p : points) {
        while (lower.size() >= 2 &&
               cross2(lower[lower.size() - 2], lower.back(), p) <= 0.0) {
            lower.pop_back();
        }
        lower.push_back(p);
    }
    for (auto it = points.rbegin(); it != points.rend(); ++it) {
        const Vec2& p = *it;
        while (upper.size() >= 2 &&
               cross2(upper[upper.size() - 2], upper.back(), p) <= 0.0) {
            upper.pop_back();
        }
        upper.push_back(p);
    }
    lower.pop_back();
    upper.pop_back();
    lower.insert(lower.end(), upper.begin(), upper.end());
    return lower;
}

struct Rectangle2 {
    double area = kInf;
    Vec2 direction{1.0, 0.0};
    double width_u = 0.0;
    double width_v = 0.0;
};

Rectangle2 minimum_area_rectangle_2d(const std::vector<Vec2>& projected) {
    Rectangle2 best;
    std::vector<Vec2> hull = convex_hull_2d(projected);
    if (hull.size() < 3) {
        if (!hull.empty()) best.direction = hull.front();
        best.area = 0.0;
        return best;
    }

    const int count = static_cast<int>(hull.size());
    for (int i = 0; i < count; ++i) {
        const Vec2& start = hull[i];
        const Vec2& finish = hull[(i + 1) % count];
        const double dx = finish.x - start.x;
        const double dy = finish.y - start.y;
        const double length = std::hypot(dx, dy);
        if (!(length > 0.0)) continue;
        const double ux = dx / length;
        const double uy = dy / length;
        const double vx = -uy;
        const double vy = ux;

        double min_u = kInf, max_u = -kInf;
        double min_v = kInf, max_v = -kInf;
        for (const Vec2& p : hull) {
            const double u = p.x * ux + p.y * uy;
            const double v = p.x * vx + p.y * vy;
            min_u = std::min(min_u, u);
            max_u = std::max(max_u, u);
            min_v = std::min(min_v, v);
            max_v = std::max(max_v, v);
        }
        const double width_u = max_u - min_u;
        const double width_v = max_v - min_v;
        const double area = width_u * width_v;
        if (area < best.area) {
            best.area = area;
            best.direction = Vec2{ux, uy};
            best.width_u = width_u;
            best.width_v = width_v;
        }
    }
    return best;
}

struct Triangle {
    int a = 0;
    int b = 0;
    int c = 0;
    Vec3 normal{0, 0, 1};
    int cluster = -1;
    bool alive = true;
};

struct NormalCluster {
    Vec3 normal{0, 0, 1};
};

struct ArcEdge {
    int a = 0;
    int b = 0;
    Vec3 direction{1, 0, 0};
    Vec3 normal_0{1, 0, 0};
    Vec3 normal_1{0, 1, 0};
    Vec3 arc_perpendicular{0, 1, 0};
    double angle = 0.0;
};

struct HullModel {
    std::vector<Vec3> hull_vertices;
    std::vector<Triangle> triangles;
    std::vector<NormalCluster> clusters;
    std::vector<ArcEdge> edges;
    Vec3 interior{0, 0, 0};
    double coordinate_scale = 1.0;
};

uint64_t edge_key(int a, int b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(static_cast<uint32_t>(a)) << 32) |
           static_cast<uint32_t>(b);
}

HullModel build_convex_hull(const std::vector<Vec3>& points,
                           double global_coordinate_scale = 1.0) {
    HullModel hull;
    const int n = static_cast<int>(points.size());

    Vec3 mean{0, 0, 0};
    double coordinate_scale = 1.0;
    for (const Vec3& p : points) {
        mean = mean + p;
        coordinate_scale = std::max(coordinate_scale,
                                   std::max(std::abs(p.x),
                                            std::max(std::abs(p.y), std::abs(p.z))));
    }
    hull.interior = mean * (1.0 / static_cast<double>(n));
    hull.coordinate_scale = coordinate_scale;

    int i0 = 0;
    for (int i = 1; i < n; ++i) {
        if (points[i].x < points[i0].x) i0 = i;
    }
    int i1 = i0;
    double best_distance_squared = -1.0;
    for (int i = 0; i < n; ++i) {
        const double d2 = length_squared(points[i] - points[i0]);
        if (d2 > best_distance_squared) {
            best_distance_squared = d2;
            i1 = i;
        }
    }
    const Vec3 first_direction = points[i1] - points[i0];
    int i2 = i0;
    double best_line_cross_squared = -1.0;
    for (int i = 0; i < n; ++i) {
        const Vec3 perpendicular = cross(first_direction, points[i] - points[i0]);
        const double value = length_squared(perpendicular);
        if (value > best_line_cross_squared) {
            best_line_cross_squared = value;
            i2 = i;
        }
    }
    const Vec3 plane_normal_vector = cross(first_direction,
                                           points[i2] - points[i0]);
    int i3 = i0;
    double best_plane_volume = -1.0;
    for (int i = 0; i < n; ++i) {
        const double value = std::abs(dot(plane_normal_vector,
                                          points[i] - points[i0]));
        if (value > best_plane_volume) {
            best_plane_volume = value;
            i3 = i;
        }
    }
    const std::array<int, 4> tetra_indices{i0, i1, i2, i3};

    const Vec3 tetra_center =
        (points[tetra_indices[0]] + points[tetra_indices[1]] +
         points[tetra_indices[2]] + points[tetra_indices[3]]) * 0.25;

    auto add_oriented_triangle = [&](int a, int b, int c,
                                     const Vec3* orientation_hint) {
        const Vec3 edge_ab = points[b] - points[a];
        const Vec3 edge_ac = points[c] - points[a];
        Vec3 normal = robust_cross(edge_ab, edge_ac);
        const double normal_length = length(normal);
        if (!(normal_length > 0.0) || !std::isfinite(normal_length)) return;
        normal = normal * (1.0 / normal_length);
        if (orientation_hint != nullptr &&
            dot(normal, *orientation_hint - points[a]) > 0.0) {
            std::swap(b, c);
            normal = normal * -1.0;
        }
        hull.triangles.push_back(Triangle{a, b, c, normal, -1, true});
    };

    add_oriented_triangle(tetra_indices[0], tetra_indices[1], tetra_indices[2],
                          &tetra_center);
    add_oriented_triangle(tetra_indices[0], tetra_indices[3], tetra_indices[1],
                          &tetra_center);
    add_oriented_triangle(tetra_indices[0], tetra_indices[2], tetra_indices[3],
                          &tetra_center);
    add_oriented_triangle(tetra_indices[1], tetra_indices[3], tetra_indices[2],
                          &tetra_center);

    const double visibility_epsilon =
        1.0e-10 * std::max(1.0, coordinate_scale) +
        64.0 * kEps * std::max(1.0, global_coordinate_scale) +
        128.0 * kEps * std::max(1.0, coordinate_scale);

    struct HorizonEdge {
        int directed_a = 0;
        int directed_b = 0;
        int count = 0;
    };
    std::vector<int> visible;
    visible.reserve(64);

    for (int point_index = 0; point_index < n; ++point_index) {
        const Vec3& p = points[point_index];
        visible.clear();
        if (visible.capacity() < hull.triangles.size()) {
            visible.reserve(hull.triangles.size());
        }
        for (int ti = 0; ti < static_cast<int>(hull.triangles.size()); ++ti) {
            const Triangle& tri = hull.triangles[ti];
            if (!tri.alive) continue;
            const double side = dot(tri.normal, p - points[tri.a]);
            if (side > visibility_epsilon) visible.push_back(ti);
        }
        if (visible.empty()) continue;

        std::unordered_map<uint64_t, HorizonEdge> horizon;
        horizon.reserve(visible.size() * 6 + 1);
        for (int ti : visible) {
            Triangle& tri = hull.triangles[ti];
            tri.alive = false;
            const int vertices[3][2] = {
                {tri.a, tri.b}, {tri.b, tri.c}, {tri.c, tri.a}
            };
            for (const auto& edge_vertices : vertices) {
                const int ua = edge_vertices[0];
                const int ub = edge_vertices[1];
                const uint64_t key = edge_key(ua, ub);
                auto [it, inserted] = horizon.try_emplace(
                    key, HorizonEdge{ua, ub, 1});
                if (!inserted) {
                    ++it->second.count;
                }
            }
        }

        for (const auto& [key, edge] : horizon) {
            (void)key;
            if (edge.count == 1) {
                // tetra_center remains inside every later hull because the
                // incremental hull only expands. Use it to enforce orientation
                // even for coplanar/near-degenerate cone triangles.
                add_oriented_triangle(edge.directed_a, edge.directed_b,
                                      point_index, &tetra_center);
            }
        }
    }

    std::map<std::array<long long, 3>, int> cluster_by_key;
    for (Triangle& tri : hull.triangles) {
        if (!tri.alive) continue;
        const std::array<long long, 3> key{
            std::llround(tri.normal.x * 1.0e11),
            std::llround(tri.normal.y * 1.0e11),
            std::llround(tri.normal.z * 1.0e11)};
        auto it = cluster_by_key.find(key);
        if (it == cluster_by_key.end()) {
            tri.cluster = static_cast<int>(hull.clusters.size());
            cluster_by_key.emplace(key, tri.cluster);
            hull.clusters.push_back(NormalCluster{tri.normal});
        } else {
            tri.cluster = it->second;
        }
    }

    std::vector<char> is_hull_vertex(n, false);
    for (const Triangle& tri : hull.triangles) {
        if (!tri.alive) continue;
        is_hull_vertex[tri.a] = true;
        is_hull_vertex[tri.b] = true;
        is_hull_vertex[tri.c] = true;
    }
    hull.hull_vertices.reserve(n);
    for (int i = 0; i < n; ++i) {
        if (is_hull_vertex[i]) hull.hull_vertices.push_back(points[i]);
    }

    struct EdgeBuild {
        int a = 0;
        int b = 0;
        std::vector<int> cluster_ids;
        std::vector<Vec3> normals;
    };
    std::unordered_map<uint64_t, int> edge_index;
    edge_index.reserve(hull.triangles.size() * 3 + 1);
    std::vector<EdgeBuild> built_edges;

    for (const Triangle& tri : hull.triangles) {
        if (!tri.alive) continue;
        const int vertices[3][2] = {
            {tri.a, tri.b}, {tri.b, tri.c}, {tri.c, tri.a}
        };
        for (const auto& edge_vertices : vertices) {
            const int ua = edge_vertices[0];
            const int ub = edge_vertices[1];
            const uint64_t key = edge_key(ua, ub);
            auto it = edge_index.find(key);
            int edge_id;
            if (it == edge_index.end()) {
                edge_id = static_cast<int>(built_edges.size());
                edge_index.emplace(key, edge_id);
                EdgeBuild edge;
                edge.a = std::min(ua, ub);
                edge.b = std::max(ua, ub);
                built_edges.push_back(std::move(edge));
            } else {
                edge_id = it->second;
            }
            EdgeBuild& edge = built_edges[edge_id];
            bool known_cluster = false;
            for (int cluster_id : edge.cluster_ids) {
                if (cluster_id == tri.cluster) {
                    known_cluster = true;
                    break;
                }
            }
            if (!known_cluster) {
                edge.cluster_ids.push_back(tri.cluster);
                edge.normals.push_back(tri.normal);
            }
        }
    }

    for (const EdgeBuild& edge : built_edges) {
        if (edge.normals.size() < 2) continue;
        int first = 0;
        int second = 1;
        double best_angle = -1.0;
        for (int i = 0; i < static_cast<int>(edge.normals.size()); ++i) {
            for (int j = i + 1; j < static_cast<int>(edge.normals.size()); ++j) {
                const double cosine = clamp_double(dot(edge.normals[i],
                                                        edge.normals[j]),
                                                    -1.0, 1.0);
                const double angle = std::acos(cosine);
                if (angle > best_angle) {
                    best_angle = angle;
                    first = i;
                    second = j;
                }
            }
        }
        if (best_angle < 1.0e-11) continue;

        const Vec3 direction = normalized(points[edge.b] - points[edge.a]);
        if (length_squared(direction) < 0.5) continue;
        Vec3 perpendicular = cross(direction, edge.normals[first]);
        if (length(perpendicular) < 1.0e-14) continue;
        perpendicular = normalized(perpendicular);
        if (dot(edge.normals[second], perpendicular) < 0.0) {
            perpendicular = perpendicular * -1.0;
        }
        double angle = std::atan2(dot(edge.normals[second], perpendicular),
                                  dot(edge.normals[first], edge.normals[second]));
        angle = clamp_double(angle, 0.0, kPi);
        if (angle < 1.0e-11) continue;

        hull.edges.push_back(ArcEdge{
            edge.a, edge.b, direction,
            edge.normals[first], edge.normals[second],
            perpendicular, angle});
    }

    return hull;
}

bool inside_normal_arc(const ArcEdge& edge, const Vec3& normal) {
    const double sine = dot(normal, edge.arc_perpendicular);
    const double cosine = dot(normal, edge.normal_0);
    double angle = std::atan2(sine, cosine);
    if (angle < 0.0) angle += 2.0 * kPi;
    const double tolerance = 1.0e-12;
    return angle >= -tolerance && angle <= edge.angle + tolerance;
}

std::optional<Frame> edge_curve_frame(const ArcEdge& first_edge,
                       const ArcEdge& second_edge,
                       double theta) {
    const double cosine = std::cos(theta);
    const double sine = std::sin(theta);
    Vec3 first_normal = first_edge.normal_0 * cosine +
                        first_edge.arc_perpendicular * sine;
    first_normal = normalized(first_normal);

    Vec3 second_axis = cross(second_edge.direction, first_normal);
    const double second_length = length(second_axis);
    if (!(second_length > 1.0e-12) || !std::isfinite(second_length)) {
        return std::nullopt;
    }
    second_axis = second_axis * (1.0 / second_length);
    Vec3 third_axis = cross(first_normal, second_axis);
    const double third_length = length(third_axis);
    if (!(third_length > 1.0e-12)) return std::nullopt;
    third_axis = third_axis * (1.0 / third_length);
    return Frame{{first_normal, second_axis, third_axis}};
}

struct Candidate {
    Frame frame;
    double volume = kInf;
};

struct PairBest {
    int first = -1;
    int second = -1;
    double theta = 0.0;
    double volume = kInf;
};

void consider_candidate(const std::vector<Vec3>& vertices,
                       const Frame& raw_frame,
                       Candidate& best) {
    const Frame frame = orthonormalize(raw_frame);
    const Extents extents = measure_extents(vertices, frame);
    if (std::isfinite(extents.volume) && extents.volume < best.volume) {
        best.volume = extents.volume;
        best.frame = frame;
    }
}

double curve_volume(const HullModel& hull, int first, int second, double theta) {
    const std::optional<Frame> frame = edge_curve_frame(hull.edges[first],
                                                       hull.edges[second], theta);
    if (!frame) return kInf;
    const Extents extents = measure_extents(hull.hull_vertices, *frame);
    return extents.volume;
}

void polish_pair_curve(const HullModel& hull,
                      const PairBest& pair,
                      int samples,
                      int iterations,
                      Candidate& best) {
    if (pair.first < 0 || pair.second < 0) return;
    const ArcEdge& first_edge = hull.edges[pair.first];
    const double step = first_edge.angle / std::max(2, samples - 1);
    double low = std::max(0.0, pair.theta - step);
    double high = std::min(first_edge.angle, pair.theta + step);
    if (high <= low) {
        if (auto frame = edge_curve_frame(first_edge, hull.edges[pair.second],
                                         pair.theta)) {
            consider_candidate(hull.hull_vertices, *frame, best);
        }
        return;
    }

    const double golden = (std::sqrt(5.0) - 1.0) * 0.5;
    double x1 = high - golden * (high - low);
    double x2 = low + golden * (high - low);
    double value1 = curve_volume(hull, pair.first, pair.second, x1);
    double value2 = curve_volume(hull, pair.first, pair.second, x2);

    for (int iteration = 0; iteration < iterations; ++iteration) {
        if (value1 < value2) {
            high = x2;
            x2 = x1;
            value2 = value1;
            x1 = high - golden * (high - low);
            value1 = curve_volume(hull, pair.first, pair.second, x1);
        } else {
            low = x1;
            x1 = x2;
            value1 = value2;
            x2 = low + golden * (high - low);
            value2 = curve_volume(hull, pair.first, pair.second, x2);
        }
        if (high - low <= 1.0e-15 * std::max(1.0, first_edge.angle)) break;
    }

    const double theta = (low + high) * 0.5;
    if (auto frame = edge_curve_frame(first_edge, hull.edges[pair.second], theta)) {
        consider_candidate(hull.hull_vertices, *frame, best);
    }
    if (auto frame = edge_curve_frame(first_edge, hull.edges[pair.second], low)) {
        consider_candidate(hull.hull_vertices, *frame, best);
    }
    if (auto frame = edge_curve_frame(first_edge, hull.edges[pair.second], high)) {
        consider_candidate(hull.hull_vertices, *frame, best);
    }
}

void rotate_frame_around_axis(Frame& frame, int axis, double angle) {
    const Vec3 pivot = frame.a[axis];
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    for (int k = 0; k < 3; ++k) {
        const Vec3 v = frame.a[k];
        const Vec3 rotated = v * cosine + cross(pivot, v) * sine +
                              pivot * (dot(pivot, v) * (1.0 - cosine));
        frame.a[k] = normalized(rotated);
    }
    frame.a[2] = normalized(cross(frame.a[0], frame.a[1]));
}

void refine_orientation_locally(const std::vector<Vec3>& vertices,
                                Candidate& best,
                                const Options& options) {
    if (!options.enable_local_refinement || options.orientation_refinement_rounds <= 0) {
        return;
    }
    Frame current = best.frame;
    double current_volume = best.volume;
    const double radii[3] = {0.08, 0.012, 1.0e-4};

    for (int round = 0; round < options.orientation_refinement_rounds; ++round) {
        const double radius = radii[std::min(round, 2)];
        for (int axis = 0; axis < 3; ++axis) {
            double best_delta = 0.0;
            double best_delta_volume = current_volume;
            double low = -radius;
            double high = radius;
            const double golden = (std::sqrt(5.0) - 1.0) * 0.5;
            double x1 = high - golden * (high - low);
            double x2 = low + golden * (high - low);

            auto volume_at = [&](double delta) {
                Frame trial = current;
                rotate_frame_around_axis(trial, axis, delta);
                const Extents extents = measure_extents(vertices, trial);
                return extents.volume;
            };
            double v1 = volume_at(x1);
            double v2 = volume_at(x2);
            for (int iteration = 0; iteration < 48; ++iteration) {
                if (v1 < v2) {
                    high = x2;
                    x2 = x1;
                    v2 = v1;
                    x1 = high - golden * (high - low);
                    v1 = volume_at(x1);
                } else {
                    low = x1;
                    x1 = x2;
                    v1 = v2;
                    x2 = low + golden * (high - low);
                    v2 = volume_at(x2);
                }
            }
            for (double delta : {low, high, (low + high) * 0.5, x1, x2, 0.0}) {
                const double value = volume_at(delta);
                if (value < best_delta_volume) {
                    best_delta_volume = value;
                    best_delta = delta;
                }
            }
            if (best_delta_volume < current_volume) {
                rotate_frame_around_axis(current, axis, best_delta);
                current = orthonormalize(current);
                current_volume = best_delta_volume;
            }
        }
    }
    if (current_volume < best.volume) {
        best.frame = current;
        best.volume = current_volume;
    }
}

Candidate search_minimum_box(const HullModel& hull, const Options& options) {
    Candidate best;
    consider_candidate(hull.hull_vertices, Frame{}, best);

    // Candidate family 1: one OBB axis is a merged convex-hull face normal;
    // the other two axes are the minimum-area rectangle direction in projection.
    for (const NormalCluster& cluster : hull.clusters) {
        const Vec3 normal = normalized(cluster.normal);
        const Vec3 reference = std::abs(normal.z) < 0.9 ? Vec3{0, 0, 1}
                                                       : Vec3{1, 0, 0};
        const Vec3 tangent_x = normalized(cross(reference, normal));
        const Vec3 tangent_y = cross(normal, tangent_x);

        std::vector<Vec2> projected;
        projected.reserve(hull.hull_vertices.size());
        for (const Vec3& p : hull.hull_vertices) {
            projected.push_back(Vec2{dot(p, tangent_x), dot(p, tangent_y)});
        }
        const Rectangle2 rectangle = minimum_area_rectangle_2d(projected);
        if (std::isfinite(rectangle.area)) {
            const Vec3 rectangle_axis = normalized(
                tangent_x * rectangle.direction.x +
                tangent_y * rectangle.direction.y);
            const Vec3 perpendicular_axis = normalized(cross(normal, rectangle_axis));
            Frame candidate{{rectangle_axis, perpendicular_axis, normal}};
            consider_candidate(hull.hull_vertices, candidate, best);
        }
        Frame basis_candidate{{tangent_x, tangent_y, normal}};
        consider_candidate(hull.hull_vertices, basis_candidate, best);
    }

    // Candidate family 2: O'Rourke's two-adjacent-edge flush rotation curves.
    std::vector<PairBest> pair_bests;
    if (options.enable_edge_pair_sweep && !hull.edges.empty()) {
        const int edge_count = static_cast<int>(hull.edges.size());
        int samples = std::max(8, options.edge_grid_samples);
        if (edge_count > 96) samples = std::max(12, samples / 2);
        if (edge_count > 240) samples = std::max(8, samples / 3);
        (void)samples;

        pair_bests.reserve(static_cast<std::size_t>(edge_count) * edge_count);
        for (int first = 0; first < edge_count; ++first) {
            for (int second = 0; second < edge_count; ++second) {
                if (first == second) continue;
                PairBest current_pair;
                current_pair.first = first;
                current_pair.second = second;
                for (int sample = 0; sample < samples; ++sample) {
                    const double theta =
                        hull.edges[first].angle * sample / (samples - 1);
                    const std::optional<Frame> frame_option =
                        edge_curve_frame(hull.edges[first],
                                         hull.edges[second], theta);
                    if (!frame_option) continue;
                    const Frame& frame = *frame_option;
                    const Vec3& second_normal = frame.a[1];
                    if (!inside_normal_arc(hull.edges[second], second_normal) &&
                        !inside_normal_arc(hull.edges[second], second_normal * -1.0)) {
                        continue;
                    }
                    const Extents extents = measure_extents(hull.hull_vertices, frame);
                    if (!std::isfinite(extents.volume)) continue;
                    if (extents.volume < best.volume) {
                        best.volume = extents.volume;
                        best.frame = orthonormalize(frame);
                    }
                    if (extents.volume < current_pair.volume) {
                        current_pair.volume = extents.volume;
                        current_pair.theta = theta;
                    }
                }
                if (std::isfinite(current_pair.volume)) {
                    pair_bests.push_back(current_pair);
                }
            }
        }

        std::sort(pair_bests.begin(), pair_bests.end(),
                  [](const PairBest& a, const PairBest& b) {
                      return a.volume < b.volume;
                  });
        const int polish_count = std::min<int>(12, pair_bests.size());
        for (int i = 0; i < polish_count; ++i) {
            polish_pair_curve(hull, pair_bests[static_cast<std::size_t>(i)],
                              samples, options.curve_refinement_iterations, best);
        }
    }

    refine_orientation_locally(hull.hull_vertices, best, options);
    return best;
}

bool solve_degenerate(const std::vector<Vec3>& global_points,
                     const std::vector<Vec3>& local_points,
                     const Vec3& anchor,
                     const Options& options,
                     OBB* result) {
    const double tolerance = options.degeneracy_relative_tolerance;
    int i0 = 0;
    for (int i = 1; i < static_cast<int>(local_points.size()); ++i) {
        if (local_points[i].x < local_points[i0].x) i0 = i;
    }

    int i1 = i0;
    double farthest = -1.0;
    for (int i = 0; i < static_cast<int>(local_points.size()); ++i) {
        const double distance_squared =
            length_squared(local_points[i] - local_points[i0]);
        if (distance_squared > farthest) {
            farthest = distance_squared;
            i1 = i;
        }
    }
    const Vec3 line_direction_vector = local_points[i1] - local_points[i0];
    const double line_length = length(line_direction_vector);
    if (!(line_length > 0.0)) {
        result->axis[0] = Vec3{1.0, 0.0, 0.0};
        result->axis[1] = Vec3{0.0, 1.0, 0.0};
        result->axis[2] = Vec3{0.0, 0.0, 1.0};
        result->center = global_points[0];
        result->half_extent[0] = 0.0;
        result->half_extent[1] = 0.0;
        result->half_extent[2] = 0.0;
        result->volume = 0.0;
        return true;
    }
    const Vec3 line_direction = line_direction_vector * (1.0 / line_length);

    int i2 = i0;
    double max_line_cross = -1.0;
    for (int i = 0; i < static_cast<int>(local_points.size()); ++i) {
        const double value = length_squared(
            cross(line_direction_vector, local_points[i] - local_points[i0]));
        if (value > max_line_cross) {
            max_line_cross = value;
            i2 = i;
        }
    }
    const double line_deviation = std::sqrt(max_line_cross) / line_length;
    if (line_deviation <= tolerance * line_length) {
        const Vec3 reference = std::abs(line_direction.z) < 0.9 ? Vec3{0, 0, 1}
                                                                : Vec3{1, 0, 0};
        Vec3 perpendicular_x = normalized(cross(reference, line_direction));
        Vec3 perpendicular_y = cross(line_direction, perpendicular_x);
        Frame frame{{line_direction, perpendicular_x, perpendicular_y}};
        const Extents extents = measure_extents(local_points, frame);
        const double middle = 0.5 * (extents.lo[0] + extents.hi[0]);
        result->axis[0] = frame.a[0];
        result->axis[1] = frame.a[1];
        result->axis[2] = frame.a[2];
        result->half_extent[0] = 0.5 * (extents.hi[0] - extents.lo[0]);
        result->half_extent[1] = 0.0;
        result->half_extent[2] = 0.0;
        result->center = anchor + frame.a[0] * middle;
        result->volume = 0.0;
        return true;
    }

    const Vec3 plane_cross = cross(line_direction_vector,
                                   local_points[i2] - local_points[i0]);
    const Vec3 plane_normal = normalized(plane_cross);
    double plane_deviation = 0.0;
    for (const Vec3& p : local_points) {
        plane_deviation = std::max(plane_deviation,
                                   std::abs(dot(plane_normal, p - local_points[i0])));
    }
    if (plane_deviation <= tolerance * line_length) {
        // A planar cloud has zero volume for every in-plane rectangle once
        // the zero half-axis is the plane normal. Use the already discovered
        // long in-plane direction; this keeps degeneracy handling linear and
        // still produces a tight, orthogonal legal envelope.
        const Vec3 rectangle_axis = line_direction;
        Vec3 rectangle_perpendicular = cross(plane_normal, rectangle_axis);
        if (length_squared(rectangle_perpendicular) < 1.0e-28) {
            const Vec3 reference = std::abs(plane_normal.z) < 0.9 ? Vec3{0, 0, 1}
                                                                 : Vec3{1, 0, 0};
            rectangle_perpendicular = cross(reference, plane_normal);
        }
        rectangle_perpendicular = normalized(rectangle_perpendicular);
        Frame frame{{rectangle_axis, rectangle_perpendicular, plane_normal}};
        const Extents extents = measure_extents(local_points, frame);
        *result = OBB{};
        result->axis[0] = frame.a[0];
        result->axis[1] = frame.a[1];
        result->axis[2] = frame.a[2];
        result->half_extent[0] = 0.5 * (extents.hi[0] - extents.lo[0]);
        result->half_extent[1] = 0.5 * (extents.hi[1] - extents.lo[1]);
        result->half_extent[2] = 0.0;
        const Vec3 local_center =
            frame.a[0] * (0.5 * (extents.lo[0] + extents.hi[0])) +
            frame.a[1] * (0.5 * (extents.lo[1] + extents.hi[1])) +
            frame.a[2] * (0.5 * (extents.lo[2] + extents.hi[2]));
        result->center = anchor + local_center;
        result->volume = 0.0;
        return true;
    }

    return false;
}

bool likely_degenerate_geometry(const std::vector<Vec3>& points) {
    if (points.size() < 4) return true;
    double sum_x = 0.0, sum_y = 0.0, sum_z = 0.0;
    double sum_xx = 0.0, sum_yy = 0.0, sum_zz = 0.0;
    double sum_xy = 0.0, sum_xz = 0.0, sum_yz = 0.0;
    for (const Vec3& p : points) {
        sum_x += p.x;
        sum_y += p.y;
        sum_z += p.z;
        sum_xx += p.x * p.x;
        sum_yy += p.y * p.y;
        sum_zz += p.z * p.z;
        sum_xy += p.x * p.y;
        sum_xz += p.x * p.z;
        sum_yz += p.y * p.z;
    }
    const double count = static_cast<double>(points.size());
    const double mean_x = sum_x / count;
    const double mean_y = sum_y / count;
    const double mean_z = sum_z / count;
    double matrix[3][3] = {
        {std::max(0.0, sum_xx / count - mean_x * mean_x),
         sum_xy / count - mean_x * mean_y,
         sum_xz / count - mean_x * mean_z},
        {sum_xy / count - mean_x * mean_y,
         std::max(0.0, sum_yy / count - mean_y * mean_y),
         sum_yz / count - mean_y * mean_z},
        {sum_xz / count - mean_x * mean_z,
         sum_yz / count - mean_y * mean_z,
         std::max(0.0, sum_zz / count - mean_z * mean_z)}};

    for (int iteration = 0; iteration < 24; ++iteration) {
        int p = 0, q = 1;
        double largest_off = std::abs(matrix[0][1]);
        if (std::abs(matrix[0][2]) > largest_off) { p = 0; q = 2; largest_off = std::abs(matrix[0][2]); }
        if (std::abs(matrix[1][2]) > largest_off) { p = 1; q = 2; largest_off = std::abs(matrix[1][2]); }
        if (largest_off <= 1.0e-18 * std::max({1.0, std::abs(matrix[0][0]),
                                               std::abs(matrix[1][1]),
                                               std::abs(matrix[2][2])})) {
            break;
        }
        const double angle = 0.5 * std::atan2(2.0 * matrix[p][q],
                                               matrix[q][q] - matrix[p][p]);
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        for (int k = 0; k < 3; ++k) {
            const double mkp = matrix[k][p];
            const double mkq = matrix[k][q];
            matrix[k][p] = cosine * mkp - sine * mkq;
            matrix[k][q] = sine * mkp + cosine * mkq;
        }
        for (int k = 0; k < 3; ++k) {
            const double mpk = matrix[p][k];
            const double mqk = matrix[q][k];
            matrix[p][k] = cosine * mpk - sine * mqk;
            matrix[q][k] = sine * mpk + cosine * mqk;
        }
    }
    double eigenvalues[3] = {matrix[0][0], matrix[1][1], matrix[2][2]};
    std::sort(eigenvalues, eigenvalues + 3, std::greater<double>());
    const double largest = std::max(0.0, eigenvalues[0]);
    if (!(largest > 0.0)) return true;
    const double smallest_ratio = std::sqrt(std::max(0.0, eigenvalues[2]) / largest);
    return smallest_ratio <= 1.0e-8;
}

OBB solve_prepared(const std::vector<Vec3>& points, const Options& options) {
    if (points.empty()) throw OBBError("minimum_volume_obb: empty point set");
    for (const Vec3& p : points) {
        if (!finite_point(p)) {
            throw OBBError("minimum_volume_obb: non-finite coordinate encountered");
        }
    }

    Vec3 minimum = points[0];
    Vec3 maximum = points[0];
    double global_coordinate_scale = 1.0;
    for (const Vec3& p : points) {
        minimum.x = std::min(minimum.x, p.x);
        minimum.y = std::min(minimum.y, p.y);
        minimum.z = std::min(minimum.z, p.z);
        maximum.x = std::max(maximum.x, p.x);
        maximum.y = std::max(maximum.y, p.y);
        maximum.z = std::max(maximum.z, p.z);
        global_coordinate_scale = std::max(
            global_coordinate_scale,
            std::max(std::abs(p.x),
                     std::max(std::abs(p.y), std::abs(p.z))));
    }

    const Vec3 anchor{
        0.5 * minimum.x + 0.5 * maximum.x,
        0.5 * minimum.y + 0.5 * maximum.y,
        0.5 * minimum.z + 0.5 * maximum.z};
    std::vector<Vec3> local_points(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        local_points[i] = points[i] - anchor;
    }

    OBB degenerate_box;
    if (likely_degenerate_geometry(local_points) &&
        solve_degenerate(points, local_points, anchor, options, &degenerate_box)) {
        return degenerate_box;
    }

    HullModel hull = build_convex_hull(local_points, global_coordinate_scale);
    Candidate best = search_minimum_box(hull, options);
    best.frame = orthonormalize(best.frame);

    const Extents extents = measure_extents(local_points, best.frame);
    OBB box;
    Vec3 local_center{0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        const double span = extents.hi[k] - extents.lo[k];
        const double half = 0.5 * span;
        const double pad = options.containment_pad_fraction * span;
        box.axis[k] = best.frame.a[k];
        box.half_extent[k] = half + pad;
        const double middle = 0.5 * (extents.hi[k] + extents.lo[k]);
        local_center = local_center + best.frame.a[k] * middle;
    }
    box.center = anchor + local_center;
    box.volume = 8.0 * box.half_extent[0] * box.half_extent[1] *
                 box.half_extent[2];

    // Calibrate the reported center with the same component-subtraction and
    // dot product form used by downstream validators. This removes a few
    // ULPs of global-translation reconstruction error without changing the
    // fitted half-lengths or volume.
    for (int calibration_round = 0; calibration_round < 2;
         ++calibration_round) {
        std::array<double, 3> low{kInf, kInf, kInf};
        std::array<double, 3> high{-kInf, -kInf, -kInf};
        for (const Vec3& p : points) {
            const Vec3 relative = p - box.center;
            for (int k = 0; k < 3; ++k) {
                const double coordinate = dot(relative, box.axis[k]);
                low[k] = std::min(low[k], coordinate);
                high[k] = std::max(high[k], coordinate);
            }
        }
        Vec3 center_shift{0.0, 0.0, 0.0};
        for (int k = 0; k < 3; ++k) {
            const double middle = 0.5 * (low[k] + high[k]);
            center_shift = center_shift + box.axis[k] * middle;
        }
        box.center = box.center + center_shift;
    }
    return box;
}

}  // namespace

OBB solveMinimumVolumeOBB(const double* points,
                         std::size_t point_count,
                         std::size_t stride_doubles,
                         const Options& options) {
    if (points == nullptr) throw OBBError("minimum_volume_obb: null point pointer");
    if (point_count == 0) throw OBBError("minimum_volume_obb: empty point set");
    if (stride_doubles < 3) {
        throw OBBError("minimum_volume_obb: stride_doubles must be at least 3");
    }
    std::vector<Vec3> converted;
    converted.reserve(point_count);
    for (std::size_t i = 0; i < point_count; ++i) {
        const double* p = points + i * stride_doubles;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
            throw OBBError("minimum_volume_obb: non-finite coordinate encountered");
        }
        converted.emplace_back(p[0], p[1], p[2]);
    }
    return solve_prepared(converted, options);
}

OBB solveMinimumVolumeOBB(const Vec3* points,
                         std::size_t point_count,
                         const Options& options) {
    if (points == nullptr) throw OBBError("minimum_volume_obb: null point pointer");
    if (point_count == 0) throw OBBError("minimum_volume_obb: empty point set");
    for (std::size_t i = 0; i < point_count; ++i) {
        if (!finite_point(points[i])) {
            throw OBBError("minimum_volume_obb: non-finite coordinate encountered");
        }
    }
    return solve_prepared(std::vector<Vec3>(points, points + point_count), options);
}

OBB solveMinimumVolumeOBB(const std::vector<Vec3>& points,
                         const Options& options) {
    return solve_prepared(points, options);
}

ContainmentReport validateOBB(const OBB& box,
                              const Vec3* points,
                              std::size_t point_count,
                              double tolerance) {
    ContainmentReport report;
    if (points == nullptr) throw OBBError("validateOBB: null point pointer");
    for (int i = 0; i < 3; ++i) {
        report.maximum_norm_error = std::max(
            report.maximum_norm_error,
            std::abs(length(box.axis[i]) - 1.0));
        for (int j = i + 1; j < 3; ++j) {
            report.maximum_orthogonality_error = std::max(
                report.maximum_orthogonality_error,
                std::abs(dot(box.axis[i], box.axis[j])));
        }
    }
    const double half_vector_length =
        std::sqrt(box.half_extent[0] * box.half_extent[0] +
                  box.half_extent[1] * box.half_extent[1] +
                  box.half_extent[2] * box.half_extent[2]);
    const double envelope_scale = std::max(1.0, 2.0 * half_vector_length);
    for (std::size_t i = 0; i < point_count; ++i) {
        const Vec3 relative = points[i] - box.center;
        for (int k = 0; k < 3; ++k) {
            const double coordinate = compensated_dot(relative, box.axis[k]);
            const double excess = std::max(0.0,
                                           std::abs(coordinate) - box.half_extent[k]);
            double scale = std::max(1.0, std::abs(box.half_extent[k]));
            if (box.half_extent[k] == 0.0) {
                scale = std::max(scale, envelope_scale);
            }
            report.maximum_relative_violation = std::max(
                report.maximum_relative_violation, excess / scale);
            report.maximum_envelope_relative_violation = std::max(
                report.maximum_envelope_relative_violation,
                excess / envelope_scale);
        }
    }
    report.contained = report.maximum_relative_violation <= tolerance &&
                       report.maximum_orthogonality_error <= tolerance &&
                       report.maximum_norm_error <= tolerance;
    return report;
}

}  // namespace gsb::obb
