#include "planar/planar.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace planar {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr std::size_t kNoIndex = std::numeric_limits<std::size_t>::max();

struct DD {
    double hi = 0.0;
    double lo = 0.0;
};

inline DD dd(double value) noexcept {
    return {value, 0.0};
}

inline std::pair<double, double> two_sum(double a, double b) noexcept {
    const double sum = a + b;
    const double b_virtual = sum - a;
    const double error = (a - (sum - b_virtual)) + (b - b_virtual);
    return {sum, error};
}

inline std::pair<double, double> quick_two_sum(double a, double b) noexcept {
    const double sum = a + b;
    const double error = b - (sum - a);
    return {sum, error};
}

inline std::pair<double, double> two_diff(double a, double b) noexcept {
    const double difference = a - b;
    const double b_virtual = difference - a;
    const double error = (a - (difference - b_virtual)) - (b + b_virtual);
    return {difference, error};
}

inline std::pair<double, double> two_prod(double a, double b) noexcept {
    const double product = a * b;
    const double error = std::fma(a, b, -product);
    return {product, error};
}

inline DD normalize(DD value) noexcept {
    if (value.hi == 0.0) {
        return value;
    }
    const auto [hi, lo] = quick_two_sum(value.hi, value.lo);
    return {hi, lo};
}

inline DD add(DD a, DD b) noexcept {
    if (b.hi == 0.0 && b.lo == 0.0) {
        return a;
    }
    if (a.hi == 0.0 && a.lo == 0.0) {
        return b;
    }
    const auto [sum, error] = two_sum(a.hi, b.hi);
    const double rest = error + a.lo + b.lo;
    return normalize({sum, rest});
}

inline DD sub(DD a, DD b) noexcept {
    return add(a, {-b.hi, -b.lo});
}

inline DD mul(DD a, DD b) noexcept {
    if ((a.hi == 0.0 && a.lo == 0.0) || (b.hi == 0.0 && b.lo == 0.0)) {
        return {};
    }
    const auto [product, error] = two_prod(a.hi, b.hi);
    const double rest = error + a.hi * b.lo + a.lo * b.hi;
    return normalize({product, rest});
}

inline DD mul(DD a, double b) noexcept {
    const auto [product, error] = two_prod(a.hi, b);
    return normalize({product, error + a.lo * b});
}

inline DD div(DD a, DD b) noexcept {
    if (b.hi == 0.0) {
        if (b.lo == 0.0) {
            return {kNaN, 0.0};
        }
    }
    const double q1 = a.hi / b.hi;
    const DD r = sub(a, mul(b, q1));
    const double q2 = r.hi / b.hi;
    const auto [sum, error] = quick_two_sum(q1, q2);
    return normalize({sum, error});
}

inline int sign(DD value) noexcept {
    if (value.hi > 0.0 || (value.hi == 0.0 && value.lo > 0.0)) {
        return 1;
    }
    if (value.hi < 0.0 || (value.hi == 0.0 && value.lo < 0.0)) {
        return -1;
    }
    return 0;
}

inline bool less(DD a, DD b) noexcept {
    if (a.hi != b.hi) {
        return a.hi < b.hi;
    }
    return a.lo < b.lo;
}

inline bool less_equal(DD a, DD b) noexcept {
    return !less(b, a);
}

inline bool abs_less_equal(DD value, double bound) noexcept {
    return std::fabs(value.hi) <= bound;
}

inline double approximate(DD value) noexcept {
    return value.hi + value.lo;
}

struct Vec2 {
    DD x{};
    DD y{};
};

inline Vec2 vec(DD x, DD y) noexcept {
    return {x, y};
}

inline Vec2 add(Vec2 a, Vec2 b) noexcept {
    return {add(a.x, b.x), add(a.y, b.y)};
}

inline Vec2 sub(Vec2 a, Vec2 b) noexcept {
    return {sub(a.x, b.x), sub(a.y, b.y)};
}

inline Vec2 mul(Vec2 a, DD scalar) noexcept {
    return {mul(a.x, scalar), mul(a.y, scalar)};
}

inline Vec2 midpoint(Vec2 a, Vec2 b) noexcept {
    return {mul(add(a.x, b.x), 0.5), mul(add(a.y, b.y), 0.5)};
}

inline DD cross(Vec2 a, Vec2 b) noexcept {
    return sub(mul(a.x, b.y), mul(a.y, b.x));
}

inline DD orient(Vec2 a, Vec2 b, Vec2 c) noexcept {
    return cross(sub(b, a), sub(c, a));
}

inline Vec2 point_dd(const Point2& point, double origin_x, double origin_y) noexcept {
    const auto [x, xlo] = two_diff(point.x, origin_x);
    const auto [y, ylo] = two_diff(point.y, origin_y);
    return {{x, xlo}, {y, ylo}};
}

inline Point2 point_public(Vec2 local, double origin_x, double origin_y) noexcept {
    const DD x = add(local.x, dd(origin_x));
    const DD y = add(local.y, dd(origin_y));
    return {approximate(x), approximate(y)};
}

inline bool finite_point(const Point2& point) noexcept {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

struct BBox {
    double min_x = kInf;
    double min_y = kInf;
    double max_x = -kInf;
    double max_y = -kInf;

    void include(double x, double y) noexcept {
        min_x = std::min(min_x, x);
        min_y = std::min(min_y, y);
        max_x = std::max(max_x, x);
        max_y = std::max(max_y, y);
    }

    void include(const BBox& other) noexcept {
        min_x = std::min(min_x, other.min_x);
        min_y = std::min(min_y, other.min_y);
        max_x = std::max(max_x, other.max_x);
        max_y = std::max(max_y, other.max_y);
    }

    [[nodiscard]] bool valid() const noexcept {
        return min_x <= max_x && min_y <= max_y;
    }

    [[nodiscard]] bool overlaps(const BBox& other, double slack = 0.0) const noexcept {
        return max_x + slack >= other.min_x && other.max_x + slack >= min_x
            && max_y + slack >= other.min_y && other.max_y + slack >= min_y;
    }
};

inline BBox bbox_of(Vec2 a, Vec2 b, double slack) noexcept {
    BBox box;
    box.include(approximate(a.x), approximate(a.y));
    box.include(approximate(b.x), approximate(b.y));
    box.min_x -= slack;
    box.min_y -= slack;
    box.max_x += slack;
    box.max_y += slack;
    return box;
}

struct Breakpoint {
    DD parameter{};
    std::size_t vertex = kNoIndex;
};

struct RawPrimitive {
    PrimitiveKind kind = PrimitiveKind::segment;
    Vec2 a{};
    Vec2 b{};
    BBox box;
    std::size_t endpoint_a = kNoIndex;
    std::size_t endpoint_b = kNoIndex;
    bool boundary = false;
    std::vector<Breakpoint> breakpoints;
};

struct EdgeRecord {
    std::size_t a = kNoIndex;
    std::size_t b = kNoIndex;
    bool boundary = false;
};

struct Cycle {
    std::vector<std::size_t> half_edges;
    DD area2{};
    bool boundary = false;
};

struct UnionFind {
    std::vector<std::size_t> parent;
    std::vector<std::uint8_t> rank;

    explicit UnionFind(std::size_t count) : parent(count), rank(count, 0U) {
        std::iota(parent.begin(), parent.end(), std::size_t{0});
    }

    std::size_t find(std::size_t value) noexcept {
        std::size_t root = value;
        while (parent[root] != root) {
            root = parent[root];
        }
        while (parent[value] != value) {
            const std::size_t next = parent[value];
            parent[value] = root;
            value = next;
        }
        return root;
    }

    void unite(std::size_t a, std::size_t b) noexcept {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (rank[a] < rank[b]) {
            std::swap(a, b);
        }
        parent[b] = a;
        if (rank[a] == rank[b]) {
            ++rank[a];
        }
    }
};

struct VertexDatabase {
    explicit VertexDatabase(double epsilon)
        : epsilon_(epsilon), cell_(std::max(epsilon * 2.0, 1e-300)) {}

    std::size_t insert(Vec2 point) {
        const auto [bucket_x, bucket_y] = bucket(point.x.hi, point.y.hi);
        for (std::int64_t dx = -2; dx <= 2; ++dx) {
            for (std::int64_t dy = -2; dy <= 2; ++dy) {
                const std::int64_t bx = bucket_x + dx;
                const std::int64_t by = bucket_y + dy;
                const auto key = key_of(bx, by);
                const auto found = buckets_.find(key);
                if (found == buckets_.end()) {
                    continue;
                }
                for (const std::size_t candidate : found->second) {
                    const DD difference_x = sub(points_[candidate].x, point.x);
                    const DD difference_y = sub(points_[candidate].y, point.y);
                    if (abs_less_equal(difference_x, epsilon_)
                        && abs_less_equal(difference_y, epsilon_)) {
                        return candidate;
                    }
                }
            }
        }
        const std::size_t id = points_.size();
        points_.push_back(point);
        buckets_[key_of(bucket_x, bucket_y)].push_back(id);
        return id;
    }

    [[nodiscard]] std::size_t size() const noexcept { return points_.size(); }
    [[nodiscard]] const std::vector<Vec2>& points() const noexcept { return points_; }
    [[nodiscard]] double epsilon() const noexcept { return epsilon_; }

private:
    static std::uint64_t hash64(std::uint64_t value) noexcept {
        value += 0x9e3779b97f4a7c15ULL;
        value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31U);
    }

    static std::uint64_t key_of(std::int64_t x, std::int64_t y) noexcept {
        return hash64(static_cast<std::uint64_t>(x))
             ^ hash64(static_cast<std::uint64_t>(y) + 0x517cc1b727220a95ULL);
    }

    std::pair<std::int64_t, std::int64_t> bucket(double x, double y) const noexcept {
        const double bx = std::floor(x / cell_);
        const double by = std::floor(y / cell_);
        constexpr double bound = 9.0e18;
        const std::int64_t ix = static_cast<std::int64_t>(
            std::clamp(bx, -bound, bound));
        const std::int64_t iy = static_cast<std::int64_t>(
            std::clamp(by, -bound, bound));
        return {ix, iy};
    }

    double epsilon_;
    double cell_;
    std::vector<Vec2> points_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> buckets_;
};

inline DD clamp01(DD value) noexcept {
    if (less(value, dd(0.0))) {
        return dd(0.0);
    }
    if (less(dd(1.0), value)) {
        return dd(1.0);
    }
    return value;
}

inline DD project_parameter(const RawPrimitive& primitive, Vec2 point) noexcept {
    const Vec2 direction = sub(primitive.b, primitive.a);
    if (std::fabs(direction.x.hi) >= std::fabs(direction.y.hi)) {
        return div(sub(point.x, primitive.a.x), direction.x);
    }
    return div(sub(point.y, primitive.a.y), direction.y);
}

inline bool inside_unit_interval(DD value, double tolerance) noexcept {
    return value.hi >= -tolerance && value.hi <= 1.0 + tolerance;
}

struct ClipResult {
    bool valid = false;
    Vec2 a{};
    Vec2 b{};
};

ClipResult clip_line_to_box(
    Vec2 a,
    Vec2 b,
    double min_x,
    double min_y,
    double max_x,
    double max_y,
    double tolerance) {
    const Vec2 direction = sub(b, a);
    std::vector<DD> parameters;
    parameters.reserve(3);

    const auto account_vertical = [&](double boundary_x) {
        if (direction.x.hi == 0.0 && direction.x.lo == 0.0) {
            return;
        }
        const DD parameter = div(sub(dd(boundary_x), a.x), direction.x);
        const DD y = add(a.y, mul(direction.y, parameter));
        if (y.hi >= min_y - tolerance && y.hi <= max_y + tolerance) {
            parameters.push_back(parameter);
        }
    };
    const auto account_horizontal = [&](double boundary_y) {
        if (direction.y.hi == 0.0 && direction.y.lo == 0.0) {
            return;
        }
        const DD parameter = div(sub(dd(boundary_y), a.y), direction.y);
        const DD x = add(a.x, mul(direction.x, parameter));
        if (x.hi >= min_x - tolerance && x.hi <= max_x + tolerance) {
            parameters.push_back(parameter);
        }
    };

    account_vertical(min_x);
    account_vertical(max_x);
    account_horizontal(min_y);
    account_horizontal(max_y);
    if (parameters.size() < 2U) {
        return {};
    }
    std::sort(parameters.begin(), parameters.end(), less);
    const DD first = parameters.front();
    const DD last = parameters.back();
    if (less_equal(first, last)) {
        const Vec2 clipped_a = add(a, mul(direction, first));
        const Vec2 clipped_b = add(a, mul(direction, last));
        const DD length_x = sub(clipped_b.x, clipped_a.x);
        const DD length_y = sub(clipped_b.y, clipped_a.y);
        if (sign(length_x) == 0 && sign(length_y) == 0) {
            return {};
        }
        return {true, clipped_a, clipped_b};
    }
    return {};
}

} // namespace

namespace {

struct PreparedArrangement {
    std::vector<Vertex> vertices;
    std::vector<HalfEdge> half_edges;
    std::vector<Face> faces;
    std::vector<Vec2> local_vertices;
    std::size_t unbounded_face = 0;
    std::size_t components = 0;
    bool uses_clip_box = false;
};

PreparedArrangement prepare_arrangement(
    const std::vector<Primitive>& primitives,
    const BBox& query_box,
    const BuildOptions& options,
    double origin_x,
    double origin_y,
    double span);

} // namespace

namespace {

struct LocalEdgeIndex {
    std::size_t half_edge = kNoIndex;
    std::size_t a = kNoIndex;
    std::size_t b = kNoIndex;
    double ax = 0.0;
    double ay = 0.0;
    double bx = 0.0;
    double by = 0.0;
    double min_y = 0.0;
    double max_y = 0.0;
};

struct EdgeDistance {
    double distance_squared = kInf;
    double parameter = 0.0;
};

EdgeDistance distance_to_edge(
    const LocalEdgeIndex& edge,
    double x,
    double y) noexcept {
    const double vx = edge.bx - edge.ax;
    const double vy = edge.by - edge.ay;
    const double length_squared = vx * vx + vy * vy;
    if (!(length_squared > 0.0)) {
        const double dx = x - edge.ax;
        const double dy = y - edge.ay;
        return {dx * dx + dy * dy, 0.0};
    }
    const double wx = x - edge.ax;
    const double wy = y - edge.ay;
    double parameter = (wx * vx + wy * vy) / length_squared;
    parameter = std::clamp(parameter, 0.0, 1.0);
    const double px = edge.ax + parameter * vx;
    const double py = edge.ay + parameter * vy;
    const double dx = x - px;
    const double dy = y - py;
    return {dx * dx + dy * dy, parameter};
}

} // namespace

struct Arrangement::Locator {
    double origin_x = 0.0;
    double origin_y = 0.0;
    double tolerance = 1e-14;
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
    double span = 1.0;

    std::vector<double> vertex_x;
    std::vector<double> vertex_y;
    std::vector<LocalEdgeIndex> edges;
    std::vector<std::size_t> half_target;
    std::vector<std::size_t> half_face;
    std::vector<std::vector<std::size_t>> outgoing;

    struct SlabNode {
        std::size_t left = kNoIndex;
        std::size_t right = kNoIndex;
        std::size_t begin_slab = 0;
        std::size_t end_slab = 0;
        std::vector<std::uint32_t> edges;
    };

    std::vector<double> slab_x;
    std::vector<SlabNode> slab_nodes;
    std::size_t slab_root = kNoIndex;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> vertical_edges;
    double vertical_cell = 1.0;

    double vertex_cell = 1.0;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> vertex_bins;

    [[nodiscard]] std::size_t west_face(std::size_t vertex) const noexcept {
        if (vertex >= outgoing.size() || outgoing[vertex].empty()) {
            return 0U;
        }
        constexpr double pi = 3.141592653589793238462643383279502884;
        double best_below = -1.0;
        std::size_t best_below_edge = kNoIndex;
        double best_above = -1.0;
        std::size_t best_above_edge = kNoIndex;
        for (const std::size_t h : outgoing[vertex]) {
            const std::size_t target = half_target[h];
            const double dx = vertex_x[target] - vertex_x[vertex];
            const double dy = vertex_y[target] - vertex_y[vertex];
            double angle = std::atan2(dy, dx);
            if (angle < 0.0) {
                angle += 2.0 * pi;
            }
            if (angle < pi) {
                if (angle > best_below) {
                    best_below = angle;
                    best_below_edge = h;
                }
            } else if (angle > best_above) {
                best_above = angle;
                best_above_edge = h;
            }
        }
        const std::size_t chosen = best_below_edge != kNoIndex
            ? best_below_edge
            : best_above_edge;
        return chosen == kNoIndex ? 0U : half_face[chosen];
    }
};

namespace {

std::uint64_t locator_hash64(std::uint64_t value) noexcept {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

std::uint64_t locator_key(std::int64_t x, std::int64_t y) noexcept {
    return locator_hash64(static_cast<std::uint64_t>(x))
         ^ locator_hash64(static_cast<std::uint64_t>(y) + 0x517cc1b727220a95ULL);
}

std::int64_t locator_bin(double value, double cell) noexcept {
    const double raw = std::floor(value / cell);
    constexpr double bound = 9.0e18;
    return static_cast<std::int64_t>(std::clamp(raw, -bound, bound));
}

} // namespace

void Arrangement::build_locator() const {
    auto locator = std::make_shared<Locator>();
    locator->origin_x = origin_.x;
    locator->origin_y = origin_.y;

    const std::size_t vertex_count = vertices_.size();
    locator->vertex_x.resize(vertex_count);
    locator->vertex_y.resize(vertex_count);
    BBox local_box;
    for (std::size_t i = 0; i < vertex_count; ++i) {
        locator->vertex_x[i] = vertices_[i].x - origin_.x;
        locator->vertex_y[i] = vertices_[i].y - origin_.y;
        local_box.include(locator->vertex_x[i], locator->vertex_y[i]);
    }
    if (!local_box.valid()) {
        local_box = {0.0, 0.0, 0.0, 0.0};
    }
    locator->min_x = local_box.min_x;
    locator->min_y = local_box.min_y;
    locator->max_x = local_box.max_x;
    locator->max_y = local_box.max_y;
    locator->span = std::max(
        local_box.max_x - local_box.min_x,
        local_box.max_y - local_box.min_y);
    if (!(locator->span > 0.0)) {
        locator->span = 1.0;
    }
    const double magnitude = std::max({
        1.0,
        std::fabs(origin_.x),
        std::fabs(origin_.y),
        std::fabs(local_box.min_x),
        std::fabs(local_box.max_x),
        std::fabs(local_box.min_y),
        std::fabs(local_box.max_y),
        locator->span
    });
    locator->tolerance =
        8.0 * std::numeric_limits<double>::epsilon() * magnitude;

    locator->half_target.resize(half_edges_.size(), kNoIndex);
    locator->half_face.resize(half_edges_.size(), 0U);
    locator->outgoing.resize(vertex_count);
    for (std::size_t h = 0; h < half_edges_.size(); ++h) {
        const HalfEdge& edge = half_edges_[h];
        locator->half_target[h] = edge.target;
        locator->half_face[h] = edge.face;
        locator->outgoing[edge.origin].push_back(h);
    }

    locator->edges.reserve(half_edges_.size() / 2U);
    for (std::size_t h = 0; h < half_edges_.size(); h += 2U) {
        const HalfEdge& edge = half_edges_[h];
        LocalEdgeIndex indexed;
        indexed.half_edge = h;
        indexed.a = edge.origin;
        indexed.b = edge.target;
        indexed.ax = locator->vertex_x[edge.origin];
        indexed.ay = locator->vertex_y[edge.origin];
        indexed.bx = locator->vertex_x[edge.target];
        indexed.by = locator->vertex_y[edge.target];
        indexed.min_y = std::min(indexed.ay, indexed.by);
        indexed.max_y = std::max(indexed.ay, indexed.by);
        if (indexed.ax != indexed.bx || indexed.ay != indexed.by) {
            locator->edges.push_back(indexed);
        }
    }

    locator->slab_x = locator->vertex_x;
    std::sort(locator->slab_x.begin(), locator->slab_x.end());
    locator->slab_x.erase(
        std::unique(locator->slab_x.begin(), locator->slab_x.end()),
        locator->slab_x.end());
    const std::size_t slab_count =
        locator->slab_x.size() > 1U ? locator->slab_x.size() - 1U : 0U;
    locator->vertical_cell = std::max(
        locator->tolerance * 4.0,
        locator->span / std::sqrt(static_cast<double>(locator->edges.size() + 1U)));
    if (slab_count > 0U) {
        std::function<std::size_t(std::size_t, std::size_t)> make_node =
            [&](std::size_t begin, std::size_t end) {
                const std::size_t node_index = locator->slab_nodes.size();
                locator->slab_nodes.push_back({});
                locator->slab_nodes[node_index].begin_slab = begin;
                locator->slab_nodes[node_index].end_slab = end;
                if (end - begin > 1U) {
                    const std::size_t middle = begin + (end - begin) / 2U;
                    const std::size_t left = make_node(begin, middle);
                    const std::size_t right = make_node(middle, end);
                    locator->slab_nodes[node_index].left = left;
                    locator->slab_nodes[node_index].right = right;
                }
                return node_index;
            };
        locator->slab_root = make_node(0U, slab_count);
        std::function<void(std::size_t, std::size_t, std::size_t, std::size_t,
                           std::size_t, std::uint32_t)>
            insert_edge = [&](std::size_t node_index, std::size_t begin,
                              std::size_t end, std::size_t query_begin,
                              std::size_t query_end, std::uint32_t edge) {
                if (query_begin <= begin && end <= query_end) {
                    locator->slab_nodes[node_index].edges.push_back(edge);
                    return;
                }
                const std::size_t middle = begin + (end - begin) / 2U;
                if (query_begin < middle) {
                    insert_edge(
                        locator->slab_nodes[node_index].left,
                        begin, middle, query_begin, query_end, edge);
                }
                if (query_end > middle) {
                    insert_edge(
                        locator->slab_nodes[node_index].right,
                        middle, end, query_begin, query_end, edge);
                }
            };
        const auto edge_y_at = [&](std::uint32_t edge_index, double x) {
            const LocalEdgeIndex& edge = locator->edges[edge_index];
            const double dx = edge.bx - edge.ax;
            if (dx == 0.0) {
                return edge.ay;
            }
            return edge.ay + (x - edge.ax) * (edge.by - edge.ay) / dx;
        };
        for (std::size_t i = 0; i < locator->edges.size(); ++i) {
            LocalEdgeIndex& edge = locator->edges[i];
            if (edge.ax == edge.bx) {
                const std::int64_t bx = locator_bin(
                    edge.ax - locator->min_x, locator->vertical_cell);
                locator->vertical_edges[locator_key(bx, 0U)].push_back(
                    static_cast<std::uint32_t>(i));
                continue;
            }
            const auto first = std::lower_bound(
                locator->slab_x.begin(), locator->slab_x.end(),
                std::min(edge.ax, edge.bx));
            const auto last = std::lower_bound(
                locator->slab_x.begin(), locator->slab_x.end(),
                std::max(edge.ax, edge.bx));
            const std::size_t begin = static_cast<std::size_t>(
                first - locator->slab_x.begin());
            const std::size_t end = static_cast<std::size_t>(
                last - locator->slab_x.begin());
            if (begin < end) {
                insert_edge(
                    locator->slab_root, 0U, slab_count, begin, end,
                    static_cast<std::uint32_t>(i));
            }
        }
        for (std::size_t node_index = 0;
             node_index < locator->slab_nodes.size();
             ++node_index) {
            auto& node = locator->slab_nodes[node_index];
            if (node.edges.empty()) {
                continue;
            }
            const double middle_x =
                (locator->slab_x[node.begin_slab]
                 + locator->slab_x[node.end_slab]) * 0.5;
            std::sort(
                node.edges.begin(), node.edges.end(),
                [&](std::uint32_t lhs, std::uint32_t rhs) {
                    const double left_y = edge_y_at(lhs, middle_x);
                    const double right_y = edge_y_at(rhs, middle_x);
                    if (left_y != right_y) {
                        return left_y < right_y;
                    }
                    return lhs < rhs;
                });
        }
    }

    locator->vertex_cell = std::max(
        locator->tolerance * 4.0,
        locator->span / std::sqrt(static_cast<double>(vertex_count + 1U)));
    if (!(locator->vertex_cell > 0.0)) {
        locator->vertex_cell = 1.0;
    }
    for (std::size_t i = 0; i < vertex_count; ++i) {
        const std::int64_t bx = locator_bin(
            locator->vertex_x[i] - locator->min_x, locator->vertex_cell);
        const std::int64_t by = locator_bin(
            locator->vertex_y[i] - locator->min_y, locator->vertex_cell);
        locator->vertex_bins[locator_key(bx, by)].push_back(i);
    }
    locator_ = std::move(locator);
}

void Arrangement::ensure_locator() const {
    if (!locator_) {
        build_locator();
    }
}

QueryResult Arrangement::locate(Point2 point) const {
    if (!finite_point(point)) {
        throw GeometryError(
            ErrorCode::non_finite_coordinate, 0, "non-finite query coordinate");
    }
    ensure_locator();
    const Locator& locator = *locator_;
    const double x = point.x - locator.origin_x;
    const double y = point.y - locator.origin_y;
    const double tolerance = locator.tolerance;

    QueryResult result;
    if (x < locator.min_x - tolerance || x > locator.max_x + tolerance
        || y < locator.min_y - tolerance || y > locator.max_y + tolerance) {
        result.location = Location::unbounded;
        result.face = unbounded_face_;
        return result;
    }

    std::size_t nearest_vertex = kNoIndex;
    double nearest_vertex_distance = kInf;
    if (!locator.vertex_bins.empty()) {
        const std::int64_t center_x = locator_bin(
            x - locator.min_x, locator.vertex_cell);
        const std::int64_t center_y = locator_bin(
            y - locator.min_y, locator.vertex_cell);
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                const auto found = locator.vertex_bins.find(
                    locator_key(center_x + dx, center_y + dy));
                if (found == locator.vertex_bins.end()) {
                    continue;
                }
                for (const std::size_t vertex : found->second) {
                    const double distance = std::hypot(
                        x - locator.vertex_x[vertex],
                        y - locator.vertex_y[vertex]);
                    if (distance <= tolerance && distance < nearest_vertex_distance) {
                        nearest_vertex = vertex;
                        nearest_vertex_distance = distance;
                    }
                }
            }
        }
    }
    std::size_t nearest_edge = kNoIndex;
    double nearest_edge_distance_squared = kInf;
    double nearest_edge_parameter = 0.0;
    const double tolerance_squared = tolerance * tolerance;
    const auto consider_edge = [&](std::uint32_t candidate) {
        const LocalEdgeIndex& edge = locator.edges[candidate];
        const EdgeDistance measured = distance_to_edge(edge, x, y);
        if (std::fabs(x - 1.0) < 1e-12 && std::fabs(y + 6.3) < 1e-12) {
            std::cerr << "  consider " << candidate << " d2="
                      << measured.distance_squared << " tol2="
                      << tolerance_squared << " (" << edge.ax << ","
                      << edge.ay << ")->(" << edge.bx << ","
                      << edge.by << ")\n";
        }
        if (measured.distance_squared <= tolerance_squared
            && measured.distance_squared < nearest_edge_distance_squared) {
            nearest_edge = candidate;
            nearest_edge_distance_squared = measured.distance_squared;
            nearest_edge_parameter = measured.parameter;
        }
    };

    const std::int64_t vertical_center = locator_bin(
        x - locator.min_x, locator.vertical_cell);
    if (std::fabs(x - 1.0) < 1e-12 && std::fabs(y + 6.3) < 1e-12) {
        std::cerr << "VDBG x=" << x << " cell=" << locator.vertical_cell
                  << " center=" << vertical_center
                  << " maps=" << locator.vertical_edges.size() << '\n';
    }
    for (std::int64_t offset = -1; offset <= 1; ++offset) {
        const auto found = locator.vertical_edges.find(
            locator_key(vertical_center + offset, 0U));
        if (found == locator.vertical_edges.end()) {
            continue;
        }
        for (const std::uint32_t candidate : found->second) {
            if (std::fabs(x - 1.0) < 1e-12 && std::fabs(y + 6.3) < 1e-12) {
                std::cerr << "  vcandidate=" << candidate << '\n';
            }
            consider_edge(candidate);
        }
    }

    std::size_t crossing_edge = kNoIndex;
    double crossing_y = kInf;
    if (locator.slab_root != kNoIndex && !locator.slab_x.empty()) {
        const double shifted = std::nextafter(
            x, std::numeric_limits<double>::infinity());
        const double ray_x = shifted <= locator.max_x + tolerance ? shifted : x;
        const auto upper = std::upper_bound(
            locator.slab_x.begin(), locator.slab_x.end(), ray_x);
        std::size_t slab = upper == locator.slab_x.begin()
            ? 0U
            : static_cast<std::size_t>(upper - locator.slab_x.begin() - 1);
        if (slab + 1U >= locator.slab_x.size()) {
            slab = locator.slab_x.size() - 2U;
        }
        const auto edge_y_at = [&](std::uint32_t edge_index, double at_x) {
            const LocalEdgeIndex& edge = locator.edges[edge_index];
            const double dx = edge.bx - edge.ax;
            if (dx == 0.0) {
                return edge.ay;
            }
            return edge.ay + (at_x - edge.ax) * (edge.by - edge.ay) / dx;
        };
        std::size_t node_index = locator.slab_root;
        while (true) {
            const Locator::SlabNode& node = locator.slab_nodes[node_index];
            const auto& list = node.edges;
            if (!list.empty()) {
                const auto lower = std::lower_bound(
                    list.begin(), list.end(), y - tolerance,
                    [&](std::uint32_t candidate, double value) {
                        return edge_y_at(candidate, x) < value;
                    });
                auto on_edge = lower;
                while (on_edge != list.end()
                       && edge_y_at(*on_edge, x) <= y + tolerance) {
                    consider_edge(*on_edge);
                    ++on_edge;
                }
                const auto above_start = std::upper_bound(
                    list.begin(), list.end(), y + tolerance,
                    [&](double value, std::uint32_t candidate) {
                        return value < edge_y_at(candidate, ray_x);
                    });
                if (above_start != list.end()) {
                    const double candidate_y =
                        edge_y_at(*above_start, ray_x);
                    if (candidate_y < crossing_y) {
                        crossing_y = candidate_y;
                        crossing_edge = *above_start;
                    }
                }
            }
            if (node.left == kNoIndex) {
                break;
            }
            const std::size_t middle =
                node.begin_slab + (node.end_slab - node.begin_slab) / 2U;
            node_index = slab < middle ? node.left : node.right;
        }
    }
    if (nearest_vertex != kNoIndex
        && (nearest_edge == kNoIndex
            || (nearest_edge_parameter <= 1e-6
                || nearest_edge_parameter >= 1.0 - 1e-6))) {
        result.location = Location::vertex;
        result.vertex = nearest_vertex;
        result.distance = nearest_vertex_distance;
        result.face = locator.outgoing[nearest_vertex].empty()
            ? unbounded_face_
            : locator.half_face[locator.outgoing[nearest_vertex].front()];
        result.left_face = result.face;
        result.right_face = result.face;
        return result;
    }
    if (nearest_edge != kNoIndex) {
        const LocalEdgeIndex& edge = locator.edges[nearest_edge];
        const std::size_t h = edge.half_edge;
        const std::size_t twin = h + 1U;
        result.location = Location::edge;
        result.edge = h / 2U;
        result.distance = std::sqrt(nearest_edge_distance_squared);
        result.left_face = locator.half_face[h];
        result.right_face = locator.half_face[twin];
        result.face = result.left_face;
        return result;
    }

    if (crossing_edge == kNoIndex) {
        result.location = Location::unbounded;
        result.face = unbounded_face_;
        return result;
    }
    const LocalEdgeIndex& edge = locator.edges[crossing_edge];
    const std::size_t h = edge.half_edge;
    const double edge_dx = edge.bx - edge.ax;
    result.face = edge_dx < 0.0
        ? locator.half_face[h]
        : locator.half_face[h + 1U];
    if (result.face >= faces_.size()) {
        result.face = unbounded_face_;
    }
    result.left_face = result.face;
    result.right_face = result.face;
    result.location = faces_[result.face].bounded
        ? Location::inside
        : Location::unbounded;
    return result;
}

namespace {

struct InputFrame {
    BBox box;
    double origin_x = 0.0;
    double origin_y = 0.0;
    double span = 1.0;
};

void validate_point(const Point2& point, std::size_t index, ErrorCode code) {
    if (!finite_point(point)) {
        throw GeometryError(
            code, index,
            "non-finite coordinate at index " + std::to_string(index));
    }
}

void validate_primitives(const std::vector<Primitive>& primitives) {
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        const Primitive& primitive = primitives[i];
        validate_point(primitive.a, i, ErrorCode::non_finite_coordinate);
        validate_point(primitive.b, i, ErrorCode::non_finite_coordinate);
        if (primitive.a == primitive.b) {
            const ErrorCode code = primitive.kind == PrimitiveKind::line
                ? ErrorCode::degenerate_line
                : ErrorCode::degenerate_segment;
            throw GeometryError(
                code, i,
                primitive.kind == PrimitiveKind::line
                    ? "degenerate line: defining points are identical"
                    : "degenerate zero-length segment");
        }
    }
}

InputFrame make_frame(
    const std::vector<Primitive>& primitives,
    const std::vector<Point2>& query_points,
    bool include_queries) {
    InputFrame frame;
    for (const Primitive& primitive : primitives) {
        frame.box.include(primitive.a.x, primitive.a.y);
        frame.box.include(primitive.b.x, primitive.b.y);
    }
    if (include_queries) {
        for (const Point2& point : query_points) {
            frame.box.include(point.x, point.y);
        }
    }
    if (!frame.box.valid()) {
        return frame;
    }
    frame.origin_x = frame.box.min_x + (frame.box.max_x - frame.box.min_x) * 0.5;
    frame.origin_y = frame.box.min_y + (frame.box.max_y - frame.box.min_y) * 0.5;
    frame.span = std::max(
        frame.box.max_x - frame.box.min_x,
        frame.box.max_y - frame.box.min_y);
    if (!(frame.span > 0.0) || !std::isfinite(frame.span)) {
        frame.span = 1.0;
    }
    return frame;
}

} // namespace

Arrangement build(
    const std::vector<Primitive>& primitives,
    const std::vector<Point2>& query_points,
    const BuildOptions& options) {
    validate_primitives(primitives);
    for (std::size_t i = 0; i < query_points.size(); ++i) {
        validate_point(
            query_points[i], i, ErrorCode::non_finite_coordinate);
    }

    bool has_line = false;
    for (const Primitive& primitive : primitives) {
        has_line = has_line || primitive.kind == PrimitiveKind::line;
    }
    const bool include_queries = has_line || options.keep_bounding_box;
    const InputFrame frame = make_frame(
        primitives, query_points, include_queries);
    BBox query_box;
    for (const Point2& point : query_points) {
        query_box.include(point.x, point.y);
    }
    PreparedArrangement prepared = prepare_arrangement(
        primitives, query_box, options,
        frame.origin_x, frame.origin_y, frame.span);

    Arrangement arrangement;
    arrangement.vertices_ = std::move(prepared.vertices);
    arrangement.half_edges_ = std::move(prepared.half_edges);
    arrangement.faces_ = std::move(prepared.faces);
    arrangement.unbounded_face_ = prepared.unbounded_face;
    arrangement.components_ = prepared.components;
    arrangement.uses_clip_box_ = prepared.uses_clip_box;
    arrangement.origin_ = {frame.origin_x, frame.origin_y};
    arrangement.build_locator();
    return arrangement;
}

Arrangement build(
    const std::vector<Primitive>& primitives,
    const BuildOptions& options) {
    static const std::vector<Point2> no_queries;
    return build(primitives, no_queries, options);
}

Arrangement build(
    const std::vector<Segment>& segments,
    const std::vector<Line>& lines,
    const BuildOptions& options) {
    std::vector<Primitive> primitives;
    primitives.reserve(segments.size() + lines.size());
    for (const Segment& segment : segments) {
        primitives.push_back(Primitive::segment(segment.a, segment.b));
    }
    for (const Line& line : lines) {
        primitives.push_back(Primitive::line(line.p, line.q));
    }
    return build(primitives, options);
}

Arrangement build(
    const std::vector<Segment>& segments,
    const BuildOptions& options) {
    static const std::vector<Line> no_lines;
    return build(segments, no_lines, options);
}

Solution solve(
    const std::vector<Primitive>& primitives,
    const std::vector<Point2>& query_points,
    const BuildOptions& options) {
    Solution solution;
    solution.arrangement = build(primitives, query_points, options);
    solution.queries.reserve(query_points.size());
    for (const Point2& point : query_points) {
        solution.queries.push_back(solution.arrangement.locate(point));
    }
    return solution;
}

Solution solve(
    const std::vector<Segment>& segments,
    const std::vector<Line>& lines,
    const std::vector<Point2>& query_points,
    const BuildOptions& options) {
    std::vector<Primitive> primitives;
    primitives.reserve(segments.size() + lines.size());
    for (const Segment& segment : segments) {
        primitives.push_back(Primitive::segment(segment.a, segment.b));
    }
    for (const Line& line : lines) {
        primitives.push_back(Primitive::line(line.p, line.q));
    }
    return solve(primitives, query_points, options);
}

GeometryError::GeometryError(
    ErrorCode code,
    std::size_t object_index,
    const std::string& message)
    : std::invalid_argument(message), code_(code), object_index_(object_index) {}

const char* to_string(Location location) noexcept {
    switch (location) {
    case Location::inside:
        return "inside";
    case Location::edge:
        return "edge";
    case Location::vertex:
        return "vertex";
    case Location::unbounded:
        return "unbounded";
    }
    return "unknown";
}

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::non_finite_coordinate:
        return "non_finite_coordinate";
    case ErrorCode::degenerate_segment:
        return "degenerate_segment";
    case ErrorCode::degenerate_line:
        return "degenerate_line";
    case ErrorCode::invalid_argument:
        return "invalid_argument";
    }
    return "unknown";
}

namespace {

struct BVHNode {
    BBox box;
    std::size_t left = kNoIndex;
    std::size_t right = kNoIndex;
    std::size_t begin = 0;
    std::size_t end = 0;

    [[nodiscard]] bool leaf() const noexcept {
        return left == kNoIndex;
    }
};

class BVH {
public:
    BVH(const std::vector<RawPrimitive>& primitives, double slack)
        : primitives_(primitives), slack_(slack) {
        order_.resize(primitives_.size());
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        if (!order_.empty()) {
            root_ = build(0U, order_.size());
        }
    }

    BVH(
        const std::vector<RawPrimitive>& primitives,
        const std::vector<std::size_t>& indices,
        double slack)
        : primitives_(primitives), slack_(slack), order_(indices) {
        if (!order_.empty()) {
            root_ = build(0U, order_.size());
        }
    }

    template <typename PairCallback>
    void for_each_candidate(PairCallback&& callback) const {
        if (root_ == kNoIndex) {
            return;
        }
        self_pairs(root_, callback);
    }

    template <typename PairCallback>
    void for_each_candidate_with(
        std::size_t primitive,
        PairCallback&& callback) const {
        if (root_ == kNoIndex) {
            return;
        }
        query_pairs(root_, primitive, callback);
    }

private:
    template <typename PairCallback>
    void query_pairs(
        std::size_t node_index,
        std::size_t primitive,
        PairCallback& callback) const {
        const BVHNode& node = nodes_[node_index];
        if (!node.box.overlaps(primitives_[primitive].box, slack_)) {
            return;
        }
        if (node.leaf()) {
            for (std::size_t i = node.begin; i < node.end; ++i) {
                const std::size_t other = order_[i];
                if (other != primitive
                    && primitives_[primitive].box.overlaps(
                        primitives_[other].box, slack_)) {
                    callback(primitive, other);
                }
            }
            return;
        }
        query_pairs(node.left, primitive, callback);
        query_pairs(node.right, primitive, callback);
    }

    std::size_t build(std::size_t begin, std::size_t end) {
        const std::size_t node_index = nodes_.size();
        nodes_.push_back({});
        BBox box;
        for (std::size_t i = begin; i < end; ++i) {
            box.include(primitives_[order_[i]].box);
        }
        nodes_[node_index].box = box;
        nodes_[node_index].begin = begin;
        nodes_[node_index].end = end;
        const std::size_t count = end - begin;
        if (count <= 4U) {
            return node_index;
        }
        const double width = box.max_x - box.min_x;
        const double height = box.max_y - box.min_y;
        const bool split_x = width >= height;
        std::sort(
            order_.begin() + static_cast<std::ptrdiff_t>(begin),
            order_.begin() + static_cast<std::ptrdiff_t>(end),
            [&](std::size_t lhs, std::size_t rhs) {
                const BBox& a = primitives_[lhs].box;
                const BBox& b = primitives_[rhs].box;
                const double ca = split_x ? a.min_x + a.max_x : a.min_y + a.max_y;
                const double cb = split_x ? b.min_x + b.max_x : b.min_y + b.max_y;
                return ca < cb;
            });
        const std::size_t middle = begin + count / 2U;
        const std::size_t left = build(begin, middle);
        const std::size_t right = build(middle, end);
        nodes_[node_index].left = left;
        nodes_[node_index].right = right;
        return node_index;
    }

    template <typename PairCallback>
    void self_pairs(std::size_t node_index, PairCallback& callback) const {
        const BVHNode& node = nodes_[node_index];
        if (node.leaf()) {
            for (std::size_t i = node.begin; i < node.end; ++i) {
                for (std::size_t j = i + 1U; j < node.end; ++j) {
                    const std::size_t a = order_[i];
                    const std::size_t b = order_[j];
                    if (primitives_[a].box.overlaps(primitives_[b].box, slack_)) {
                        callback(a, b);
                    }
                }
            }
            return;
        }
        self_pairs(node.left, callback);
        self_pairs(node.right, callback);
        cross_pairs(node.left, node.right, callback);
    }

    template <typename PairCallback>
    void cross_pairs(
        std::size_t first,
        std::size_t second,
        PairCallback& callback) const {
        const BVHNode& a = nodes_[first];
        const BVHNode& b = nodes_[second];
        if (!a.box.overlaps(b.box, slack_)) {
            return;
        }
        if (a.leaf() && b.leaf()) {
            for (std::size_t i = a.begin; i < a.end; ++i) {
                for (std::size_t j = b.begin; j < b.end; ++j) {
                    const std::size_t left = order_[i];
                    const std::size_t right = order_[j];
                    if (primitives_[left].box.overlaps(
                            primitives_[right].box, slack_)) {
                        callback(left, right);
                    }
                }
            }
            return;
        }
        const std::size_t a_count = a.end - a.begin;
        const std::size_t b_count = b.end - b.begin;
        if (!a.leaf() && (b.leaf() || a_count >= b_count)) {
            cross_pairs(a.left, second, callback);
            cross_pairs(a.right, second, callback);
        } else {
            cross_pairs(first, b.left, callback);
            cross_pairs(first, b.right, callback);
        }
    }

    const std::vector<RawPrimitive>& primitives_;
    double slack_;
    std::vector<std::size_t> order_;
    std::vector<BVHNode> nodes_;
    std::size_t root_ = kNoIndex;
};

inline void add_breakpoint_if_inside(
    RawPrimitive& primitive,
    Vec2 point,
    std::size_t vertex,
    double parameter_tolerance) {
    const DD parameter = project_parameter(primitive, point);
    if (inside_unit_interval(parameter, parameter_tolerance)) {
        primitive.breakpoints.push_back({clamp01(parameter), vertex});
    }
}

PreparedArrangement prepare_arrangement(
    const std::vector<Primitive>& primitives,
    const BBox& query_box,
    const BuildOptions& options,
    double origin_x,
    double origin_y,
    double span) {
    BBox extent;
    bool has_line = false;
    std::vector<Vec2> line_starts;
    std::vector<Vec2> line_ends;
    for (const Primitive& primitive : primitives) {
        const Vec2 a = point_dd(primitive.a, origin_x, origin_y);
        const Vec2 b = point_dd(primitive.b, origin_x, origin_y);
        extent.include(approximate(a.x), approximate(a.y));
        extent.include(approximate(b.x), approximate(b.y));
        if (primitive.kind == PrimitiveKind::line) {
            has_line = true;
            line_starts.push_back(a);
            line_ends.push_back(b);
        }
    }

    Vec2 common_line_point{};
    bool common_line_concurrency = false;
    if (line_starts.size() >= 2U) {
        Vec2 first_direction = sub(line_ends[0], line_starts[0]);
        std::size_t second = kNoIndex;
        for (std::size_t i = 1; i < line_starts.size(); ++i) {
            const Vec2 candidate_direction = sub(
                line_ends[i], line_starts[i]);
            if (sign(cross(first_direction, candidate_direction)) != 0) {
                second = i;
                break;
            }
        }
        if (second != kNoIndex) {
            const Vec2 second_direction = sub(
                line_ends[second], line_starts[second]);
            const Vec2 offset = sub(line_starts[second], line_starts[0]);
            const DD denominator = cross(first_direction, second_direction);
            const DD parameter = div(
                cross(offset, second_direction), denominator);
            const Vec2 candidate = add(
                line_starts[0], mul(first_direction, parameter));
            bool concurrent = true;
            for (std::size_t i = 0; i < line_starts.size(); ++i) {
                if (sign(orient(line_starts[i], line_ends[i], candidate)) != 0) {
                    concurrent = false;
                    break;
                }
            }
            if (concurrent) {
                common_line_point = candidate;
                common_line_concurrency = true;
                extent.include(
                    approximate(candidate.x), approximate(candidate.y));
            }
        }
    }

    const bool use_box = has_line || options.keep_bounding_box;
    if (use_box && query_box.valid()) {
        extent.include(query_box.min_x - origin_x, query_box.min_y - origin_y);
        extent.include(query_box.max_x - origin_x, query_box.max_y - origin_y);
    }

    (void)span;
    double scale = 1.0;
    if (extent.valid()) {
        scale = std::max(
            1.0,
            std::max(
                extent.max_x - extent.min_x,
                extent.max_y - extent.min_y));
    }
    if (line_starts.size() <= 4096U) {
        for (std::size_t i = 0; i < line_starts.size(); ++i) {
            const Vec2 first_direction = sub(
                line_ends[i], line_starts[i]);
            for (std::size_t j = i + 1U; j < line_starts.size(); ++j) {
                const Vec2 second_direction = sub(
                    line_ends[j], line_starts[j]);
                const DD denominator = cross(first_direction, second_direction);
                if (sign(denominator) == 0) {
                    continue;
                }
                const Vec2 offset = sub(line_starts[j], line_starts[i]);
                const DD parameter = div(
                    cross(offset, second_direction), denominator);
                const Vec2 intersection = add(
                    line_starts[i], mul(first_direction, parameter));
                const double x = approximate(intersection.x);
                const double y = approximate(intersection.y);
                if (std::isfinite(x) && std::isfinite(y)) {
                    extent.include(x, y);
                }
            }
        }
    }

    if (extent.valid()) {
        scale = std::max(
            scale,
            std::max(
                extent.max_x - extent.min_x,
                extent.max_y - extent.min_y));
    }
    const double slack = std::max(scale * 1e-18, 1e-15);

    double box_min_x = 0.0;
    double box_min_y = 0.0;
    double box_max_x = 0.0;
    double box_max_y = 0.0;
    if (extent.valid()) {
        const double width = extent.max_x - extent.min_x;
        const double height = extent.max_y - extent.min_y;
        const double padding_factor = options.box_padding > 0.0
            ? options.box_padding
            : 0.25;
        const double padding = std::max(
            std::max(width, height) * padding_factor,
            scale * 1e-6);
        box_min_x = extent.min_x - padding;
        box_min_y = extent.min_y - padding;
        box_max_x = extent.max_x + padding;
        box_max_y = extent.max_y + padding;
    }

    std::vector<RawPrimitive> raw;
    raw.reserve(primitives.size() + (use_box ? 4U : 0U));

    for (const Primitive& primitive : primitives) {
        Vec2 a = point_dd(primitive.a, origin_x, origin_y);
        Vec2 b = point_dd(primitive.b, origin_x, origin_y);
        if (primitive.kind == PrimitiveKind::line) {
            const ClipResult clipped = clip_line_to_box(
                a, b,
                box_min_x, box_min_y, box_max_x, box_max_y,
                slack * 4.0);
            if (!clipped.valid) {
                continue;
            }
            a = clipped.a;
            b = clipped.b;
        }
        RawPrimitive created;
        created.kind = primitive.kind;
        created.a = a;
        created.b = b;
        created.box = bbox_of(a, b, slack);
        raw.push_back(std::move(created));
    }

    if (use_box && extent.valid()) {
        const Vec2 corners[4] = {
            vec(dd(box_min_x), dd(box_min_y)),
            vec(dd(box_max_x), dd(box_min_y)),
            vec(dd(box_max_x), dd(box_max_y)),
            vec(dd(box_min_x), dd(box_max_y))
        };
        for (std::size_t i = 0; i < 4U; ++i) {
            RawPrimitive border;
            border.kind = PrimitiveKind::segment;
            border.a = corners[i];
            border.b = corners[(i + 1U) % 4U];
            border.box = bbox_of(border.a, border.b, slack);
            border.boundary = true;
            raw.push_back(std::move(border));
        }
    }

    if (raw.empty()) {
        PreparedArrangement empty;
        empty.unbounded_face = 0;
        empty.components = 0;
        empty.uses_clip_box = use_box;
        empty.faces.push_back(Face{});
        empty.faces[0].id = 0;
        empty.faces[0].bounded = false;
        empty.faces[0].outer = true;
        empty.faces[0].area = kInf;
        return empty;
    }

    const double epsilon = std::max(scale * 1e-16, 1e-24);
    VertexDatabase database(epsilon);
    const double pair_parameter_tolerance = 1e-13;
    for (RawPrimitive& primitive : raw) {
        primitive.endpoint_a = database.insert(primitive.a);
        primitive.endpoint_b = database.insert(primitive.b);
        primitive.breakpoints.push_back({dd(0.0), primitive.endpoint_a});
        primitive.breakpoints.push_back({dd(1.0), primitive.endpoint_b});
    }
    if (common_line_concurrency) {
        const std::size_t common_vertex = database.insert(common_line_point);
        for (RawPrimitive& primitive : raw) {
            if (primitive.kind == PrimitiveKind::line) {
                const DD parameter = project_parameter(
                    primitive, common_line_point);
                if (inside_unit_interval(parameter, pair_parameter_tolerance)) {
                    primitive.breakpoints.push_back(
                        {clamp01(parameter), common_vertex});
                }
            }
        }
    }

    const auto process_pair = [&](std::size_t first, std::size_t second) {
        RawPrimitive& a_primitive = raw[first];
        RawPrimitive& b_primitive = raw[second];
        const Vec2 a_direction = sub(a_primitive.b, a_primitive.a);
        const Vec2 b_direction = sub(b_primitive.b, b_primitive.a);
        const DD denominator = cross(a_direction, b_direction);

        if (sign(denominator) == 0) {
            if (sign(orient(a_primitive.a, a_primitive.b, b_primitive.a)) != 0
                || sign(orient(a_primitive.a, a_primitive.b, b_primitive.b)) != 0) {
                return;
            }
            add_breakpoint_if_inside(
                a_primitive, b_primitive.a, b_primitive.endpoint_a,
                pair_parameter_tolerance);
            add_breakpoint_if_inside(
                a_primitive, b_primitive.b, b_primitive.endpoint_b,
                pair_parameter_tolerance);
            add_breakpoint_if_inside(
                b_primitive, a_primitive.a, a_primitive.endpoint_a,
                pair_parameter_tolerance);
            add_breakpoint_if_inside(
                b_primitive, a_primitive.b, a_primitive.endpoint_b,
                pair_parameter_tolerance);
            return;
        }

        const auto endpoint_lies_on = [&](Vec2 point, std::size_t vertex,
                                          RawPrimitive& other) {
            if (sign(orient(other.a, other.b, point)) != 0) {
                return false;
            }
            const DD parameter = project_parameter(other, point);
            if (!inside_unit_interval(parameter, pair_parameter_tolerance)) {
                return false;
            }
            other.breakpoints.push_back({clamp01(parameter), vertex});
            return true;
        };
        if (endpoint_lies_on(a_primitive.a, a_primitive.endpoint_a, b_primitive)
            || endpoint_lies_on(a_primitive.b, a_primitive.endpoint_b, b_primitive)
            || endpoint_lies_on(b_primitive.a, b_primitive.endpoint_a, a_primitive)
            || endpoint_lies_on(b_primitive.b, b_primitive.endpoint_b, a_primitive)) {
            return;
        }

        const Vec2 offset = sub(b_primitive.a, a_primitive.a);
        DD parameter_a = div(cross(offset, b_direction), denominator);
        DD parameter_b = div(cross(offset, a_direction), denominator);
        if (!inside_unit_interval(parameter_a, pair_parameter_tolerance)
            || !inside_unit_interval(parameter_b, pair_parameter_tolerance)) {
            return;
        }
        parameter_a = clamp01(parameter_a);
        parameter_b = clamp01(parameter_b);
        const Vec2 intersection = add(a_primitive.a, mul(a_direction, parameter_a));
        const std::size_t vertex = database.insert(intersection);
        a_primitive.breakpoints.push_back({parameter_a, vertex});
        b_primitive.breakpoints.push_back({parameter_b, vertex});
    };

    if (common_line_concurrency) {
        std::vector<std::size_t> core_indices;
        core_indices.reserve(raw.size());
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i].kind != PrimitiveKind::line) {
                core_indices.push_back(i);
            }
        }
        if (!core_indices.empty()) {
            BVH core_bvh(raw, core_indices, slack);
            core_bvh.for_each_candidate(process_pair);
            for (std::size_t i = 0; i < raw.size(); ++i) {
                if (raw[i].kind == PrimitiveKind::line) {
                    core_bvh.for_each_candidate_with(i, process_pair);
                }
            }
        }
    } else {
        BVH bvh(raw, slack);
        bvh.for_each_candidate(process_pair);
    }

    const std::vector<Vec2>& points = database.points();
    std::vector<EdgeRecord> edges;
    std::unordered_map<std::uint64_t, std::size_t> edge_lookup;
    edge_lookup.reserve(points.size() * 2U + 1U);

    const auto edge_key = [](std::size_t a, std::size_t b) {
        if (a > b) {
            std::swap(a, b);
        }
        return (static_cast<std::uint64_t>(a) << 32U)
             | static_cast<std::uint64_t>(b & 0xffffffffULL);
    };

    for (RawPrimitive& primitive : raw) {
        auto& breakpoints = primitive.breakpoints;
        std::sort(
            breakpoints.begin(), breakpoints.end(),
            [](const Breakpoint& a, const Breakpoint& b) {
                return less(a.parameter, b.parameter);
            });
        breakpoints.erase(
            std::unique(
                breakpoints.begin(), breakpoints.end(),
                [](const Breakpoint& a, const Breakpoint& b) {
                    return a.vertex == b.vertex;
                }),
            breakpoints.end());

        for (std::size_t i = 1; i < breakpoints.size(); ++i) {
            const std::size_t a = breakpoints[i - 1U].vertex;
            const std::size_t b = breakpoints[i].vertex;
            if (a == b) {
                continue;
            }
            const std::uint64_t key = edge_key(a, b);
            const auto found = edge_lookup.find(key);
            if (found == edge_lookup.end()) {
                edge_lookup.emplace(key, edges.size());
                edges.push_back({a, b, primitive.boundary});
            } else if (primitive.boundary) {
                edges[found->second].boundary = true;
            }
        }
    }

    std::vector<std::uint8_t> used(points.size(), 0U);
    for (const EdgeRecord& edge : edges) {
        used[edge.a] = 1U;
        used[edge.b] = 1U;
    }
    std::vector<std::size_t> remap(points.size(), kNoIndex);
    PreparedArrangement result;
    result.local_vertices.reserve(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (!used[i]) {
            continue;
        }
        remap[i] = result.local_vertices.size();
        result.local_vertices.push_back(points[i]);
        const Point2 output = point_public(points[i], origin_x, origin_y);
        result.vertices.push_back({
            result.vertices.size(),
            output.x,
            output.y
        });
    }
    for (EdgeRecord& edge : edges) {
        edge.a = remap[edge.a];
        edge.b = remap[edge.b];
    }
    edges.erase(
        std::remove_if(
            edges.begin(), edges.end(),
            [](const EdgeRecord& edge) {
                return edge.a == kNoIndex || edge.b == kNoIndex || edge.a == edge.b;
            }),
        edges.end());

    const std::size_t vertex_count = result.local_vertices.size();
    const std::size_t edge_count = edges.size();
    result.half_edges.resize(edge_count * 2U);
    for (std::size_t edge_id = 0; edge_id < edge_count; ++edge_id) {
        const std::size_t h = edge_id * 2U;
        const std::size_t twin = h + 1U;
        result.half_edges[h] = {
            h, twin, kNoIndex, kNoIndex,
            edges[edge_id].a, edges[edge_id].b,
            edge_id, 0U, edges[edge_id].boundary
        };
        result.half_edges[twin] = {
            twin, h, kNoIndex, kNoIndex,
            edges[edge_id].b, edges[edge_id].a,
            edge_id, 0U, edges[edge_id].boundary
        };
    }

    std::vector<std::vector<std::size_t>> outgoing(vertex_count);
    for (std::size_t h = 0; h < result.half_edges.size(); ++h) {
        outgoing[result.half_edges[h].origin].push_back(h);
    }
    for (std::vector<std::size_t>& list : outgoing) {
        std::sort(
            list.begin(), list.end(),
            [&](std::size_t lhs, std::size_t rhs) {
                const HalfEdge& left = result.half_edges[lhs];
                const HalfEdge& right = result.half_edges[rhs];
                const Vec2 left_direction = sub(
                    result.local_vertices[left.target],
                    result.local_vertices[left.origin]);
                const Vec2 right_direction = sub(
                    result.local_vertices[right.target],
                    result.local_vertices[right.origin]);
                const int left_half = sign(left_direction.y) > 0
                    || (sign(left_direction.y) == 0 && sign(left_direction.x) >= 0)
                    ? 0 : 1;
                const int right_half = sign(right_direction.y) > 0
                    || (sign(right_direction.y) == 0 && sign(right_direction.x) >= 0)
                    ? 0 : 1;
                if (left_half != right_half) {
                    return left_half < right_half;
                }
                const int orientation = sign(cross(left_direction, right_direction));
                if (orientation != 0) {
                    return orientation > 0;
                }
                return left.target < right.target;
            });
    }

    std::vector<std::size_t> position(result.half_edges.size(), kNoIndex);
    for (const std::vector<std::size_t>& list : outgoing) {
        for (std::size_t i = 0; i < list.size(); ++i) {
            position[list[i]] = i;
        }
    }
    for (std::size_t h = 0; h < result.half_edges.size(); ++h) {
        HalfEdge& edge = result.half_edges[h];
        const std::size_t target = edge.target;
        const std::size_t twin = edge.twin;
        const std::vector<std::size_t>& target_outgoing = outgoing[target];
        const std::size_t index = position[twin];
        const std::size_t next_index =
            (index + target_outgoing.size() - 1U) % target_outgoing.size();
        const std::size_t next = target_outgoing[next_index];
        edge.next = next;
        if (result.half_edges[next].prev == kNoIndex) {
            result.half_edges[next].prev = h;
        } else {
            result.half_edges[h].next = kNoIndex;
        }
    }

    std::vector<std::uint8_t> visited(result.half_edges.size(), 0U);
    std::vector<Cycle> cycles;
    for (std::size_t start = 0; start < result.half_edges.size(); ++start) {
        if (visited[start] != 0U) {
            continue;
        }
        Cycle cycle;
        std::size_t current = start;
        std::size_t guard = 0;
        do {
            if (current == kNoIndex || visited[current] != 0U) {
                break;
            }
            visited[current] = 1U;
            cycle.half_edges.push_back(current);
            if (result.half_edges[current].boundary) {
                cycle.boundary = true;
            }
            current = result.half_edges[current].next;
            ++guard;
        } while (current != start && guard <= result.half_edges.size());
        if (cycle.half_edges.empty()) {
            continue;
        }
        const Vec2 anchor = result.local_vertices[
            result.half_edges[cycle.half_edges.front()].origin];
        DD area2{};
        for (const std::size_t h : cycle.half_edges) {
            const HalfEdge& edge = result.half_edges[h];
            const Vec2 p = sub(result.local_vertices[edge.origin], anchor);
            const Vec2 q = sub(result.local_vertices[edge.target], anchor);
            area2 = add(area2, cross(p, q));
        }
        cycle.area2 = area2;
        cycles.push_back(std::move(cycle));
    }

    const double area_tolerance = scale * scale * 1e-18;
    std::vector<std::size_t> positive_cycles;
    std::vector<std::size_t> negative_cycles;
    for (std::size_t i = 0; i < cycles.size(); ++i) {
        const DD area2 = cycles[i].area2;
        if (area2.hi > area_tolerance) {
            positive_cycles.push_back(i);
        } else if (area2.hi < -area_tolerance) {
            negative_cycles.push_back(i);
        } else {
            negative_cycles.push_back(i);
        }
    }

    UnionFind union_find(vertex_count);
    for (const EdgeRecord& edge : edges) {
        union_find.unite(edge.a, edge.b);
    }
    std::vector<std::uint8_t> root_seen(vertex_count, 0U);
    std::size_t components = 0;
    for (std::size_t i = 0; i < vertex_count; ++i) {
        const std::size_t root = union_find.find(i);
        if (root_seen[root] == 0U) {
            root_seen[root] = 1U;
            ++components;
        }
        (void)root;
    }
    result.components = components;
    result.uses_clip_box = use_box;

    result.faces.assign(1U + positive_cycles.size(), Face{});
    result.unbounded_face = 0;
    Face& unbounded = result.faces[0];
    unbounded.id = 0;
    unbounded.bounded = false;
    unbounded.outer = true;
    unbounded.area = kInf;

    std::vector<double> positive_area_measure(positive_cycles.size(), 0.0);
    std::vector<BBox> positive_boxes(positive_cycles.size());
    std::vector<DD> positive_total_area2(positive_cycles.size());
    std::vector<std::size_t> cycle_to_face(cycles.size(), kNoIndex);
    for (std::size_t i = 0; i < positive_cycles.size(); ++i) {
        const std::size_t cycle_index = positive_cycles[i];
        const std::size_t face_id = i + 1U;
        cycle_to_face[cycle_index] = face_id;
        positive_area_measure[i] = std::fabs(approximate(cycles[cycle_index].area2));
        positive_total_area2[i] = cycles[cycle_index].area2;
        Face& face = result.faces[face_id];
        face.id = face_id;
        face.bounded = true;
        face.outer = false;
        face.outer_ring = 0U;
        Ring ring;
        ring.half_edges = cycles[cycle_index].half_edges;
        ring.signed_area = approximate(cycles[cycle_index].area2) * 0.5;
        face.rings.push_back(std::move(ring));
        if (cycles[cycle_index].boundary) {
            face.bounded = false;
        }

        for (const std::size_t h : cycles[cycle_index].half_edges) {
            result.half_edges[h].face = face_id;
            const Vec2 point = result.local_vertices[
                result.half_edges[h].origin];
            positive_boxes[i].include(
                approximate(point.x), approximate(point.y));
        }
    }

    for (const std::size_t negative_index : negative_cycles) {
        const Cycle& negative = cycles[negative_index];
        if (negative.half_edges.empty()) {
            continue;
        }
        const HalfEdge& first_edge = result.half_edges[negative.half_edges.front()];
        const Vec2 first = result.local_vertices[first_edge.origin];
        const Vec2 second = result.local_vertices[first_edge.target];
        const Vec2 direction = sub(second, first);
        const double dx = approximate(direction.x);
        const double dy = approximate(direction.y);
        const double length = std::hypot(dx, dy);
        if (length == 0.0) {
            continue;
        }
        const double delta = std::max(scale * 1e-18, length * 1e-16);
        const Vec2 sample = add(
            midpoint(first, second),
            vec(dd(-dy / length * delta), dd(dx / length * delta)));
        const double sample_x = approximate(sample.x);
        const double sample_y = approximate(sample.y);

        std::size_t container = kNoIndex;
        double container_measure = kInf;
        for (std::size_t positive_index = 0;
             positive_index < positive_cycles.size();
             ++positive_index) {
            const BBox& container_box = positive_boxes[positive_index];
            if (sample_x < container_box.min_x - slack
                || sample_x > container_box.max_x + slack
                || sample_y < container_box.min_y - slack
                || sample_y > container_box.max_y + slack) {
                continue;
            }
            if (positive_area_measure[positive_index] >= container_measure) {
                continue;
            }
            const Cycle& cycle = cycles[positive_cycles[positive_index]];
            int winding = 0;
            for (const std::size_t h : cycle.half_edges) {
                const HalfEdge& edge = result.half_edges[h];
                const Vec2 a = result.local_vertices[edge.origin];
                const Vec2 b = result.local_vertices[edge.target];
                if (sign(sub(a.y, sample.y)) <= 0) {
                    if (sign(sub(b.y, sample.y)) > 0
                        && sign(orient(a, b, sample)) > 0) {
                        ++winding;
                    }
                } else if (sign(sub(b.y, sample.y)) <= 0
                           && sign(orient(a, b, sample)) < 0) {
                    --winding;
                }
            }
            if (winding != 0) {
                container = positive_index;
                container_measure = positive_area_measure[positive_index];
            }
        }

        Ring ring;
        ring.half_edges = negative.half_edges;
        ring.signed_area = approximate(negative.area2) * 0.5;

        if (container != kNoIndex) {
            const std::size_t face_id = container + 1U;
            Face& face = result.faces[face_id];
            face.inner_rings.push_back(face.rings.size());
            face.rings.push_back(std::move(ring));
            positive_total_area2[container] = add(
                positive_total_area2[container], negative.area2);
            for (const std::size_t h : negative.half_edges) {
                result.half_edges[h].face = face_id;
            }
        } else {
            unbounded.rings.push_back(std::move(ring));
            for (const std::size_t h : negative.half_edges) {
                result.half_edges[h].face = result.unbounded_face;
            }
        }
    }

    for (std::size_t i = 0; i < positive_cycles.size(); ++i) {
        Face& face = result.faces[i + 1U];
        face.area = face.bounded
            ? approximate(positive_total_area2[i]) * 0.5
            : kInf;
        face.outer_ring = 0U;
    }
    unbounded.outer_ring = unbounded.rings.size() == 1U ? 0U : kNoIndex;
    unbounded.area = kInf;
    return result;
}

} // namespace

} // namespace planar
