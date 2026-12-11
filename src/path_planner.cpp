#include "gsb/path_planner.hpp"

#include "ear_triangulate.hpp"
#include "funnel.hpp"
#include "geometry_core.hpp"
#include "spatial.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gsb {

const char* status_name(PathStatus status) noexcept {
    switch (status) {
        case PathStatus::kOk: return "OK";
        case PathStatus::kInvalidInput: return "INVALID_INPUT";
        case PathStatus::kOutsideDomain: return "OUTSIDE_DOMAIN";
        case PathStatus::kDisconnected: return "DISCONNECTED";
        case PathStatus::kInternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

bool point_in_closed_domain(const Domain& domain, const Point& p) {
    return geo::point_in_closed_domain(domain, p);
}

double polyline_length(const std::vector<Point>& path) {
    long double total = 0.0L;
    for (std::size_t i = 1; i < path.size(); ++i) {
        total += std::hypot(static_cast<long double>(path[i].x - path[i - 1].x),
                            static_cast<long double>(path[i].y - path[i - 1].y));
    }
    return static_cast<double>(total);
}

namespace {

using geo::Point;

struct PointRegistry {
    std::map<std::pair<double, double>, int> by_key;
    std::vector<Point> points;

    int intern(const Point& p) {
        const std::pair<double, double> key{p.x, p.y};
        auto it = by_key.find(key);
        if (it != by_key.end()) return it->second;
        const int id = static_cast<int>(points.size());
        by_key.emplace(key, id);
        points.push_back(p);
        return id;
    }
};

struct RingBuild {
    std::vector<Point> raw;
    std::vector<int> nodes;
    std::vector<int> original_position;
    bool is_outer = false;
};

struct BridgeBuild {
    int id = -1;
    int child_ring = -1;
    int child_entry_pos = -1;
    int parent_ring = -1;
    int parent_edge = -1;
    int parent_attach_pos = -1;
    int child_pid = -1;
    int parent_pid = -1;
};

struct WalkTag {
    int kind = 0;  // 0 ring edge, 1 bridge out, 2 bridge in
    int bridge = -1;
    int ring = -1;
};

struct MeshTriangle {
    std::array<int, 3> vertices{};
    Point centroid{};
    geo::Box box{};
};

struct MeshNeighbor {
    int triangle = -1;
    int node_a = -1;
    int node_b = -1;
};

struct Mesh {
    std::vector<Point> nodes;
    std::vector<MeshTriangle> triangles;
    std::vector<std::vector<MeshNeighbor>> adjacency;
    std::unique_ptr<geo::BoxBVH<geo::Box>> locator;
};

struct AStarScratch {
    std::vector<double> distance;
    std::vector<int> stamp;
    std::vector<int> parent;
    int generation = 0;
    std::size_t last_expanded = 0;
};

struct SearchNode {
    double f = 0.0;
    double g = 0.0;
    int triangle = -1;
};

struct SearchNodeCompare {
    bool operator()(const SearchNode& a, const SearchNode& b) const {
        if (a.f != b.f) return a.f > b.f;
        return a.triangle > b.triangle;
    }
};

uint64_t edge_key(int a, int b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(static_cast<uint32_t>(a)) << 32) |
           static_cast<uint32_t>(b);
}

std::vector<Point> remove_collinear(const std::vector<Point>& path) {
    std::vector<Point> result;
    result.reserve(path.size());
    for (const Point& p : path) {
        if (!result.empty() && geo::same_point(result.back(), p)) continue;
        while (result.size() >= 2) {
            const Point& a = result[result.size() - 2];
            const Point& b = result.back();
            if (geo::orientation_sign(a, b, p) == 0 &&
                geo::on_segment(b, a, p)) {
                result.pop_back();
            } else {
                break;
            }
        }
        result.push_back(p);
    }
    return result;
}

}  // namespace detail helpers

class PathPlannerImpl {
public:
    PathPlannerImpl(Domain domain, PlannerOptions options)
        : domain_(std::move(domain)), options_(options) {
        build();
    }

    bool ready() const noexcept { return ready_; }
    const std::string& error() const noexcept { return error_; }
    const Domain& domain() const noexcept { return domain_; }
    const PlannerOptions& options() const noexcept { return options_; }

    PathResult solve(const Point& start, const Point& goal) const {
        if (!ready_) {
            return make_error(PathStatus::kInternalError, error_);
        }
        if (!geo::finite_point(start) || !geo::finite_point(goal)) {
            return make_error(PathStatus::kInvalidInput, "query contains non-finite coordinates");
        }
        if (geo::same_point(start, goal)) {
            PathResult result;
            result.status = PathStatus::kOk;
            result.length = 0.0;
            result.points = {start};
            return result;
        }
        if (!point_in_domain_fast(start)) {
            return make_error(PathStatus::kOutsideDomain, "start is outside the closed legal domain");
        }
        if (!point_in_domain_fast(goal)) {
            return make_error(PathStatus::kOutsideDomain, "goal is outside the closed legal domain");
        }

        if (exact_enabled_) {
            return solve_exact_visibility(start, goal);
        }

        if (segment_is_legal(start, goal)) {
            PathResult result;
            result.status = PathStatus::kOk;
            result.points = {start, goal};
            result.length = geo::distance(start, goal);
            return result;
        }

        std::vector<int> start_triangles = locate_triangles(start);
        std::vector<int> goal_triangles = locate_triangles(goal);
        if (start_triangles.empty() || goal_triangles.empty()) {
            return make_error(PathStatus::kInternalError, "triangle locator failed for a legal query point");
        }

        std::vector<int> chain = find_triangle_chain(start_triangles, goal_triangles);
        if (chain.empty()) {
            return make_error(PathStatus::kDisconnected,
                              "start and goal belong to disconnected free-space components");
        }

        std::vector<funnel::Portal> portals = build_portals(chain);
        std::vector<Point> path = funnel::funnel_path(start, goal, portals);
        path = remove_collinear(path);
        if (path.size() < 2 || !geo::same_point(path.front(), start) ||
            !geo::same_point(path.back(), goal)) {
            return make_error(PathStatus::kInternalError, "funnel returned an invalid endpoint sequence");
        }

        if (options_.verify_path && !path_is_legal(path)) {
            return make_error(PathStatus::kInternalError,
                              "constructed path fails boundary validation");
        }

        PathResult result;
        result.status = PathStatus::kOk;
        result.points = std::move(path);
        result.length = polyline_length(result.points);
        return result;
    }

    std::vector<PathResult> solve_batch(const std::vector<Query>& queries) const {
        std::vector<PathResult> results;
        results.reserve(queries.size());
        for (const Query& query : queries) results.push_back(solve(query.start, query.goal));
        return results;
    }

private:
    Domain domain_;
    PlannerOptions options_;
    std::string error_;
    bool ready_ = false;

    PointRegistry registry_;
    std::vector<RingBuild> rings_;
    std::vector<BridgeBuild> bridges_;
    std::unique_ptr<geo::SegmentBVH> boundary_index_;
    Mesh mesh_;
    mutable AStarScratch astar_;

    bool exact_enabled_ = false;
    std::vector<Point> exact_nodes_;
    std::vector<std::vector<std::pair<int, double>>> exact_adjacency_;

    void build_exact_graph() {
        int total_vertices = 0;
        for (const RingBuild& ring : rings_) total_vertices += static_cast<int>(ring.raw.size());
        if (total_vertices > options_.exact_vertex_limit) return;

        exact_nodes_.reserve(static_cast<std::size_t>(total_vertices));
        for (const RingBuild& ring : rings_) {
            for (const Point& vertex : ring.raw) exact_nodes_.push_back(vertex);
        }
        const int node_count = static_cast<int>(exact_nodes_.size());
        exact_adjacency_.assign(static_cast<std::size_t>(node_count), {});
        for (int i = 0; i < node_count; ++i) {
            for (int j = i + 1; j < node_count; ++j) {
                if (!segment_is_legal(exact_nodes_[static_cast<std::size_t>(i)],
                                      exact_nodes_[static_cast<std::size_t>(j)])) {
                    continue;
                }
                const double weight = geo::distance(
                    exact_nodes_[static_cast<std::size_t>(i)],
                    exact_nodes_[static_cast<std::size_t>(j)]);
                exact_adjacency_[static_cast<std::size_t>(i)].push_back({j, weight});
                exact_adjacency_[static_cast<std::size_t>(j)].push_back({i, weight});
            }
        }
        exact_enabled_ = true;
    }

    PathResult solve_exact_visibility(const Point& start, const Point& goal) const {
        const int boundary_count = static_cast<int>(exact_nodes_.size());
        const int start_node = boundary_count;
        const int goal_node = boundary_count + 1;
        const int node_count = boundary_count + 2;
        const double infinity = std::numeric_limits<double>::infinity();
        std::vector<double> distance(static_cast<std::size_t>(node_count), infinity);
        std::vector<int> parent(static_cast<std::size_t>(node_count), -2);
        using QueueEntry = std::pair<double, int>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> queue;

        distance[static_cast<std::size_t>(start_node)] = 0.0;
        parent[static_cast<std::size_t>(start_node)] = -1;
        queue.push({0.0, start_node});

        auto relax = [&](int from, int to, double new_distance) {
            if (new_distance + 1e-15 < distance[static_cast<std::size_t>(to)]) {
                distance[static_cast<std::size_t>(to)] = new_distance;
                parent[static_cast<std::size_t>(to)] = from;
                queue.push({new_distance, to});
            }
        };

        while (!queue.empty()) {
            const auto [current_distance, current] = queue.top();
            queue.pop();
            if (current_distance > distance[static_cast<std::size_t>(current)] + 1e-12) continue;
            if (current == goal_node) break;
            if (current == start_node) {
                if (segment_is_legal(start, goal)) {
                    relax(start_node, goal_node, geo::distance(start, goal));
                }
                for (int boundary = 0; boundary < boundary_count; ++boundary) {
                    const Point& vertex = exact_nodes_[static_cast<std::size_t>(boundary)];
                    if (segment_is_legal(start, vertex)) {
                        relax(start_node, boundary, geo::distance(start, vertex));
                    }
                }
                continue;
            }

            const Point& current_point = exact_nodes_[static_cast<std::size_t>(current)];
            if (segment_is_legal(current_point, goal)) {
                relax(current, goal_node, current_distance + geo::distance(current_point, goal));
            }
            for (const auto& [neighbor, weight] :
                 exact_adjacency_[static_cast<std::size_t>(current)]) {
                relax(current, neighbor, current_distance + weight);
            }
        }

        if (!std::isfinite(distance[static_cast<std::size_t>(goal_node)])) {
            return make_error(PathStatus::kDisconnected,
                              "exact visibility graph found no connected route");
        }

        std::vector<Point> path;
        for (int current = goal_node; current != -1;
             current = parent[static_cast<std::size_t>(current)]) {
            if (current == goal_node) path.push_back(goal);
            else if (current == start_node) path.push_back(start);
            else path.push_back(exact_nodes_[static_cast<std::size_t>(current)]);
        }
        std::reverse(path.begin(), path.end());
        path = remove_collinear(path);

        PathResult result;
        result.status = PathStatus::kOk;
        result.points = std::move(path);
        result.length = polyline_length(result.points);
        return result;
    }

    static PathResult make_error(PathStatus status, const std::string& message) {
        PathResult result;
        result.status = status;
        result.length = 0.0;
        result.message = message;
        if (status == PathStatus::kInvalidInput ||
            status == PathStatus::kInternalError) {
            result.points.clear();
        }
        return result;
    }

    void fail(const std::string& message) {
        error_ = message;
        ready_ = false;
    }

    bool validate_domain() {
        if (domain_.outer.vertices.size() < 3) {
            fail("outer contour must contain at least three vertices");
            return false;
        }
        if (!geo::ring_is_simple_enough(domain_.outer.vertices)) {
            fail("outer contour is empty, degenerate, or non-finite");
            return false;
        }
        for (std::size_t i = 0; i < domain_.holes.size(); ++i) {
            const auto& ring = domain_.holes[i].vertices;
            if (ring.size() < 3) {
                fail("hole " + std::to_string(i) + " must contain at least three vertices");
                return false;
            }
            if (!geo::ring_is_simple_enough(ring)) {
                fail("hole " + std::to_string(i) + " is empty, degenerate, or non-finite");
                return false;
            }
        }
        return true;
    }

    void normalize_rings() {
        rings_.reserve(1 + domain_.holes.size());

        RingBuild outer;
        outer.raw = domain_.outer.vertices;
        if (geo::polygon_signed_area2(outer.raw) < 0.0) {
            std::reverse(outer.raw.begin(), outer.raw.end());
        }
        outer.is_outer = true;
        rings_.push_back(std::move(outer));

        for (const Polygon& hole : domain_.holes) {
            RingBuild ring;
            ring.raw = hole.vertices;
            if (geo::polygon_signed_area2(ring.raw) > 0.0) {
                std::reverse(ring.raw.begin(), ring.raw.end());
            }
            ring.is_outer = false;
            rings_.push_back(std::move(ring));
        }
    }

    void build_boundary_index() {
        std::vector<geo::SegmentRecord> records;
        std::size_t total_edges = 0;
        for (const RingBuild& ring : rings_) total_edges += ring.raw.size();
        records.reserve(total_edges);

        int segment_id = 0;
        for (int ring_id = 0; ring_id < static_cast<int>(rings_.size()); ++ring_id) {
            const std::vector<Point>& raw = rings_[static_cast<std::size_t>(ring_id)].raw;
            for (int edge = 0; edge < static_cast<int>(raw.size()); ++edge) {
                const Point& a = raw[static_cast<std::size_t>(edge)];
                const Point& b = raw[static_cast<std::size_t>((edge + 1) % raw.size())];
                records.push_back({segment_id++, a, b, ring_id, edge});
            }
        }
        boundary_index_ = std::make_unique<geo::SegmentBVH>(std::move(records));
    }

    void build_bridges() {
        for (int ring_id = 1; ring_id < static_cast<int>(rings_.size()); ++ring_id) {
            const std::vector<Point>& raw = rings_[static_cast<std::size_t>(ring_id)].raw;
            int entry = 0;
            for (int i = 1; i < static_cast<int>(raw.size()); ++i) {
                if (raw[static_cast<std::size_t>(i)].y > raw[static_cast<std::size_t>(entry)].y ||
                    (raw[static_cast<std::size_t>(i)].y == raw[static_cast<std::size_t>(entry)].y &&
                     raw[static_cast<std::size_t>(i)].x > raw[static_cast<std::size_t>(entry)].x)) {
                    entry = i;
                }
            }

            const Point entry_point = raw[static_cast<std::size_t>(entry)];
            const auto hit = boundary_index_->nearest_vertical(
                entry_point.x, entry_point.y, ring_id);
            if (!hit.found) {
                fail("could not construct a bridge for hole " + std::to_string(ring_id - 1));
                return;
            }
            const geo::SegmentRecord& target =
                boundary_index_->segments()[static_cast<std::size_t>(hit.segment_id)];

            BridgeBuild bridge;
            bridge.id = static_cast<int>(bridges_.size());
            bridge.child_ring = ring_id;
            bridge.child_entry_pos = entry;
            bridge.parent_ring = target.ring_id;
            bridge.parent_edge = target.edge_index;
            bridge.child_pid = registry_.intern(entry_point);
            bridge.parent_pid = registry_.intern(hit.point);
            bridges_.push_back(bridge);
        }
    }

    void expand_rings_with_splits() {
        for (int ring_id = 0; ring_id < static_cast<int>(rings_.size()); ++ring_id) {
            RingBuild& ring = rings_[static_cast<std::size_t>(ring_id)];
            const int vertex_count = static_cast<int>(ring.raw.size());
            ring.nodes.clear();
            ring.original_position.assign(static_cast<std::size_t>(vertex_count), -1);

            ring.original_position[0] = 0;
            ring.nodes.push_back(registry_.intern(ring.raw[0]));

            struct SplitEvent {
                int bridge_id;
                int pid;
                double parameter;
            };

            for (int edge = 0; edge < vertex_count; ++edge) {
                const Point& a = ring.raw[static_cast<std::size_t>(edge)];
                const Point& b = ring.raw[static_cast<std::size_t>((edge + 1) % vertex_count)];
                std::vector<SplitEvent> events;

                for (const BridgeBuild& bridge : bridges_) {
                    if (bridge.parent_ring != ring_id || bridge.parent_edge != edge) continue;
                    const Point p = registry_.points[static_cast<std::size_t>(bridge.parent_pid)];
                    if (geo::same_point(p, a) || geo::same_point(p, b)) continue;
                    const double dx = b.x - a.x;
                    const double dy = b.y - a.y;
                    const double length_sq = dx * dx + dy * dy;
                    double parameter = 0.0;
                    if (length_sq > 0.0) {
                        parameter = ((p.x - a.x) * dx + (p.y - a.y) * dy) / length_sq;
                    }
                    parameter = std::clamp(parameter, 0.0, 1.0);
                    events.push_back({bridge.id, bridge.parent_pid, parameter});
                }

                std::sort(events.begin(), events.end(),
                          [](const SplitEvent& x, const SplitEvent& y) {
                              if (x.parameter != y.parameter) return x.parameter < y.parameter;
                              return x.pid < y.pid;
                          });

                int last_pid = -1;
                for (const SplitEvent& event : events) {
                    if (event.pid == last_pid) continue;
                    ring.nodes.push_back(event.pid);
                    last_pid = event.pid;
                }

                if (edge + 1 < vertex_count) {
                    const int next_vertex = edge + 1;
                    ring.original_position[static_cast<std::size_t>(next_vertex)] =
                        static_cast<int>(ring.nodes.size());
                    ring.nodes.push_back(registry_.intern(ring.raw[static_cast<std::size_t>(next_vertex)]));
                }
            }

            std::unordered_map<int, int> position_of_pid;
            position_of_pid.reserve(ring.nodes.size() * 2);
            for (int pos = 0; pos < static_cast<int>(ring.nodes.size()); ++pos) {
                position_of_pid.emplace(ring.nodes[static_cast<std::size_t>(pos)], pos);
            }

            for (BridgeBuild& bridge : bridges_) {
                if (bridge.parent_ring == ring_id) {
                    const Point& a = ring.raw[static_cast<std::size_t>(bridge.parent_edge)];
                    const Point& b = ring.raw[static_cast<std::size_t>(
                        (bridge.parent_edge + 1) % vertex_count)];
                    const Point p = registry_.points[static_cast<std::size_t>(bridge.parent_pid)];
                    if (geo::same_point(p, a)) {
                        bridge.parent_attach_pos =
                            ring.original_position[static_cast<std::size_t>(bridge.parent_edge)];
                    } else if (geo::same_point(p, b)) {
                        bridge.parent_attach_pos =
                            ring.original_position[static_cast<std::size_t>(
                                (bridge.parent_edge + 1) % vertex_count)];
                    } else {
                        auto it = position_of_pid.find(bridge.parent_pid);
                        if (it == position_of_pid.end()) {
                            fail("internal bridge attachment was not inserted");
                            return;
                        }
                        bridge.parent_attach_pos = it->second;
                    }
                }
                if (bridge.child_ring == ring_id) {
                    bridge.child_entry_pos =
                        ring.original_position[static_cast<std::size_t>(bridge.child_entry_pos)];
                    if (bridge.child_entry_pos < 0) {
                        fail("bridge child entry mapping failed");
                        return;
                    }
                }
            }
        }
    }

    void build_walk_and_mesh() {
        const int ring_count = static_cast<int>(rings_.size());
        std::vector<std::vector<std::vector<int>>> attachments(
            static_cast<std::size_t>(ring_count));
        for (int r = 0; r < ring_count; ++r) {
            attachments[static_cast<std::size_t>(r)]
                .resize(rings_[static_cast<std::size_t>(r)].nodes.size());
        }
        for (const BridgeBuild& bridge : bridges_) {
            attachments[static_cast<std::size_t>(bridge.parent_ring)]
                [static_cast<std::size_t>(bridge.parent_attach_pos)]
                .push_back(bridge.id);
        }

        std::vector<int> walk;
        std::vector<WalkTag> tags;
        walk.reserve(registry_.points.size() + 4 * bridges_.size() + 16);
        tags.reserve(walk.capacity());

        auto emit = [&](int pid, WalkTag tag) {
            if (!walk.empty()) tags.push_back(tag);
            walk.push_back(pid);
        };

        std::function<void(int, int)> emit_ring_after_entry;
        std::function<void(int, int)> emit_attachments;

        emit_attachments = [&](int ring_id, int position) {
            for (int bridge_id : attachments[static_cast<std::size_t>(ring_id)]
                                              [static_cast<std::size_t>(position)]) {
                const BridgeBuild& bridge = bridges_[static_cast<std::size_t>(bridge_id)];
                emit(bridge.child_pid, WalkTag{1, bridge.id, -1});
                emit_ring_after_entry(bridge.child_ring, bridge.child_entry_pos);
                emit(bridge.parent_pid, WalkTag{2, bridge.id, -1});
            }
        };

        emit_ring_after_entry = [&](int ring_id, int entry_position) {
            const RingBuild& ring = rings_[static_cast<std::size_t>(ring_id)];
            const int count = static_cast<int>(ring.nodes.size());
            for (int offset = 1; offset <= count; ++offset) {
                const int position = (entry_position + offset) % count;
                emit(ring.nodes[static_cast<std::size_t>(position)],
                     WalkTag{0, -1, ring_id});
                emit_attachments(ring_id, position);
            }
        };

        emit(rings_[0].nodes[0], WalkTag{0, -1, 0});
        emit_attachments(0, 0);
        const int outer_count = static_cast<int>(rings_[0].nodes.size());
        for (int position = 1; position < outer_count; ++position) {
            emit(rings_[0].nodes[static_cast<std::size_t>(position)],
                 WalkTag{0, -1, 0});
            emit_attachments(0, position);
        }
        tags.push_back(WalkTag{0, -1, 0});

        if (tags.size() != walk.size()) {
            fail("internal walk edge/tag mismatch");
            return;
        }

        std::vector<Point> walk_points(walk.size());
        for (std::size_t i = 0; i < walk.size(); ++i) {
            walk_points[i] = registry_.points[static_cast<std::size_t>(walk[i])];
        }

        auto triangulation = tri::ear_triangulate(walk_points);
        if (!triangulation.ok()) {
            fail("constrained polygon triangulation failed: " + triangulation.error);
            return;
        }

        mesh_.nodes = registry_.points;
        mesh_.triangles.reserve(triangulation.triangles.size());
        mesh_.adjacency.assign(triangulation.triangles.size(), {});

        std::vector<geo::Box> triangle_boxes;
        triangle_boxes.reserve(triangulation.triangles.size());

        struct EdgeIncidence {
            int triangle;
            int position_a;
            int position_b;
        };
        struct GeoEdge {
            int node_a;
            int node_b;
            std::vector<int> triangles;
        };
        std::unordered_map<uint64_t, std::vector<EdgeIncidence>> edge_map;
        std::unordered_map<uint64_t, int> geo_edge_index;
        std::vector<GeoEdge> geo_edges;
        std::unordered_map<int, std::vector<int>> node_geo_edges;
        edge_map.reserve(triangulation.triangles.size() * 6 + 16);
        geo_edge_index.reserve(triangulation.triangles.size() * 6 + 16);
        node_geo_edges.reserve(mesh_.nodes.size() * 2 + 16);
        geo_edges.reserve(triangulation.triangles.size() * 3);
        edge_map.max_load_factor(0.7f);
        geo_edge_index.max_load_factor(0.7f);
        node_geo_edges.max_load_factor(0.7f);

        auto add_triangle_edge = [&](int triangle_id, int pa, int pb) {
            const int lo = std::min(pa, pb);
            const int hi = std::max(pa, pb);
            edge_map[edge_key(lo, hi)].push_back({triangle_id, lo, hi});
        };
        auto add_geo_edge = [&](int node_a, int node_b, int triangle_id) {
            const uint64_t key = edge_key(node_a, node_b);
            auto it = geo_edge_index.find(key);
            int edge_id;
            if (it == geo_edge_index.end()) {
                edge_id = static_cast<int>(geo_edges.size());
                geo_edge_index.emplace(key, edge_id);
                geo_edges.push_back({node_a, node_b, {}});
                node_geo_edges[node_a].push_back(edge_id);
                node_geo_edges[node_b].push_back(edge_id);
            } else {
                edge_id = it->second;
            }
            geo_edges[static_cast<std::size_t>(edge_id)].triangles.push_back(triangle_id);
        };

        for (int ti = 0; ti < static_cast<int>(triangulation.triangles.size()); ++ti) {
            const tri::Triangle& source = triangulation.triangles[static_cast<std::size_t>(ti)];
            MeshTriangle triangle;
            triangle.vertices = {
                walk[static_cast<std::size_t>(source.a)],
                walk[static_cast<std::size_t>(source.b)],
                walk[static_cast<std::size_t>(source.c)]};
            const Point& p0 = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[0])];
            const Point& p1 = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[1])];
            const Point& p2 = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[2])];
            triangle.centroid = {(p0.x + p1.x + p2.x) / 3.0,
                                 (p0.y + p1.y + p2.y) / 3.0};
            triangle.box = {std::min({p0.x, p1.x, p2.x}),
                            std::min({p0.y, p1.y, p2.y}),
                            std::max({p0.x, p1.x, p2.x}),
                            std::max({p0.y, p1.y, p2.y})};
            mesh_.triangles.push_back(triangle);
            triangle_boxes.push_back(triangle.box);

            add_triangle_edge(ti, source.a, source.b);
            add_triangle_edge(ti, source.b, source.c);
            add_triangle_edge(ti, source.c, source.a);
            add_geo_edge(triangle.vertices[0], triangle.vertices[1], ti);
            add_geo_edge(triangle.vertices[1], triangle.vertices[2], ti);
            add_geo_edge(triangle.vertices[2], triangle.vertices[0], ti);
        }

        for (auto& [key, incidences] : edge_map) {
            (void)key;
            if (incidences.size() != 2) continue;
            const EdgeIncidence& first = incidences[0];
            const EdgeIncidence& second = incidences[1];
            const int node_a = walk[static_cast<std::size_t>(first.position_a)];
            const int node_b = walk[static_cast<std::size_t>(first.position_b)];
            mesh_.adjacency[static_cast<std::size_t>(first.triangle)].push_back(
                {second.triangle, node_a, node_b});
            mesh_.adjacency[static_cast<std::size_t>(second.triangle)].push_back(
                {first.triangle, node_a, node_b});
        }

        for (const BridgeBuild& bridge : bridges_) {
            std::unordered_set<int> portal_triangles;
            portal_triangles.reserve(8);

            auto add_exact_geo_edge = [&](int node_a, int node_b) {
                auto it = geo_edge_index.find(edge_key(node_a, node_b));
                if (it == geo_edge_index.end()) return;
                for (int triangle_id :
                     geo_edges[static_cast<std::size_t>(it->second)].triangles) {
                    portal_triangles.insert(triangle_id);
                }
            };
            add_exact_geo_edge(bridge.parent_pid, bridge.child_pid);

            const Point bridge_parent =
                mesh_.nodes[static_cast<std::size_t>(bridge.parent_pid)];
            const Point bridge_child =
                mesh_.nodes[static_cast<std::size_t>(bridge.child_pid)];
            auto collect_covering_edges = [&](int pid, const Point& other_endpoint) {
                auto it = node_geo_edges.find(pid);
                if (it == node_geo_edges.end()) return;
                for (int edge_id : it->second) {
                    const GeoEdge& edge = geo_edges[static_cast<std::size_t>(edge_id)];
                    const Point& u = mesh_.nodes[static_cast<std::size_t>(edge.node_a)];
                    const Point& v = mesh_.nodes[static_cast<std::size_t>(edge.node_b)];
                    if (geo::on_segment(other_endpoint, u, v)) {
                        for (int triangle_id : edge.triangles) {
                            portal_triangles.insert(triangle_id);
                        }
                    }
                }
            };
            collect_covering_edges(bridge.parent_pid, bridge_child);
            collect_covering_edges(bridge.child_pid, bridge_parent);

            if (portal_triangles.size() < 2) {
                fail("could not pair artificial bridge portals");
                return;
            }
            std::vector<int> portal_sides(portal_triangles.begin(), portal_triangles.end());
            for (std::size_t i = 0; i < portal_sides.size(); ++i) {
                for (std::size_t j = i + 1; j < portal_sides.size(); ++j) {
                    const int left_triangle = portal_sides[i];
                    const int right_triangle = portal_sides[j];
                    mesh_.adjacency[static_cast<std::size_t>(left_triangle)].push_back(
                        {right_triangle, bridge.parent_pid, bridge.child_pid});
                    mesh_.adjacency[static_cast<std::size_t>(right_triangle)].push_back(
                        {left_triangle, bridge.parent_pid, bridge.child_pid});
                }
            }
        }

        mesh_.locator = std::make_unique<geo::BoxBVH<geo::Box>>(std::move(triangle_boxes));
        ready_ = true;
    }

    void build() {
        if (!validate_domain()) return;
        normalize_rings();
        build_boundary_index();
        build_exact_graph();
        build_bridges();
        if (!error_.empty()) return;
        expand_rings_with_splits();
        if (!error_.empty()) return;
        build_walk_and_mesh();
    }

    std::vector<int> locate_triangles(const Point& p) const {
        std::vector<int> result;
        mesh_.locator->query_point(p, [&](int triangle_id) {
            const MeshTriangle& triangle = mesh_.triangles[static_cast<std::size_t>(triangle_id)];
            const Point& a = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[0])];
            const Point& b = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[1])];
            const Point& c = mesh_.nodes[static_cast<std::size_t>(triangle.vertices[2])];
            if (geo::point_in_triangle_closed(p, a, b, c)) result.push_back(triangle_id);
        });
        return result;
    }

    double triangle_heuristic(int triangle, const std::vector<int>& goals) const {
        double best = std::numeric_limits<double>::infinity();
        const Point& centroid = mesh_.triangles[static_cast<std::size_t>(triangle)].centroid;
        for (int goal : goals) {
            best = std::min(best, geo::distance(
                centroid, mesh_.triangles[static_cast<std::size_t>(goal)].centroid));
        }
        return best;
    }

    std::vector<int> find_triangle_chain(const std::vector<int>& starts,
                                         const std::vector<int>& goals) const {
        const int triangle_count = static_cast<int>(mesh_.triangles.size());
        AStarScratch& scratch = astar_;
        if (++scratch.generation <= 0) {
            scratch.generation = 1;
            std::fill(scratch.stamp.begin(), scratch.stamp.end(), 0);
        }
        const int generation = scratch.generation;
        scratch.distance.resize(static_cast<std::size_t>(triangle_count));
        scratch.stamp.resize(static_cast<std::size_t>(triangle_count), 0);
        scratch.parent.resize(static_cast<std::size_t>(triangle_count), -2);
        scratch.last_expanded = 0;

        auto known = [&](int id) {
            return scratch.stamp[static_cast<std::size_t>(id)] == generation;
        };

        std::priority_queue<SearchNode, std::vector<SearchNode>, SearchNodeCompare> queue;
        for (int start : starts) {
            scratch.stamp[static_cast<std::size_t>(start)] = generation;
            scratch.distance[static_cast<std::size_t>(start)] = 0.0;
            scratch.parent[static_cast<std::size_t>(start)] = -1;
            queue.push({triangle_heuristic(start, goals), 0.0, start});
        }

        int expanded = 0;
        int reached_goal = -1;
        while (!queue.empty()) {
            const SearchNode current = queue.top();
            queue.pop();
            const int current_id = current.triangle;
            if (!known(current_id) ||
                current.g > scratch.distance[static_cast<std::size_t>(current_id)] + 1e-12) {
                continue;
            }
            if (std::find(goals.begin(), goals.end(), current_id) != goals.end()) {
                reached_goal = current_id;
                break;
            }
            if (++expanded > options_.max_triangle_search_nodes) break;

            for (const MeshNeighbor& neighbor :
                 mesh_.adjacency[static_cast<std::size_t>(current_id)]) {
                const int neighbor_id = neighbor.triangle;
                const double edge_cost = geo::distance(
                    mesh_.triangles[static_cast<std::size_t>(current_id)].centroid,
                    mesh_.triangles[static_cast<std::size_t>(neighbor_id)].centroid);
                const double new_distance = current.g + edge_cost;
                if (known(neighbor_id) &&
                    new_distance >= scratch.distance[static_cast<std::size_t>(neighbor_id)]) {
                    continue;
                }
                scratch.stamp[static_cast<std::size_t>(neighbor_id)] = generation;
                scratch.distance[static_cast<std::size_t>(neighbor_id)] = new_distance;
                scratch.parent[static_cast<std::size_t>(neighbor_id)] = current_id;
                queue.push({new_distance + triangle_heuristic(neighbor_id, goals),
                            new_distance, neighbor_id});
            }
        }
        scratch.last_expanded = static_cast<std::size_t>(expanded);

        if (reached_goal < 0) return {};
        std::vector<int> chain;
        for (int current = reached_goal; current != -1;
             current = scratch.parent[static_cast<std::size_t>(current)]) {
            chain.push_back(current);
            if (chain.size() > static_cast<std::size_t>(triangle_count + 1)) return {};
        }
        std::reverse(chain.begin(), chain.end());
        return chain;
    }

    std::vector<funnel::Portal> build_portals(const std::vector<int>& chain) const {
        std::vector<funnel::Portal> portals;
        portals.reserve(chain.size() - 1);
        for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
            const int from = chain[i];
            const int to = chain[i + 1];
            const MeshNeighbor* portal = nullptr;
            for (const MeshNeighbor& neighbor :
                 mesh_.adjacency[static_cast<std::size_t>(from)]) {
                if (neighbor.triangle == to) {
                    portal = &neighbor;
                    break;
                }
            }
            if (portal == nullptr) continue;

            const Point& a = mesh_.nodes[static_cast<std::size_t>(portal->node_a)];
            const Point& b = mesh_.nodes[static_cast<std::size_t>(portal->node_b)];
            const Point& ca = mesh_.triangles[static_cast<std::size_t>(from)].centroid;
            const Point& cb = mesh_.triangles[static_cast<std::size_t>(to)].centroid;
            const Point direction{cb.x - ca.x, cb.y - ca.y};
            const Point midpoint{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
            const double left_side =
                direction.x * (a.y - midpoint.y) - direction.y * (a.x - midpoint.x);
            if (left_side >= 0.0) {
                portals.push_back({a, b});
            } else {
                portals.push_back({b, a});
            }
        }
        return portals;
    }

    bool point_in_domain_fast(const Point& p) const {
        if (!geo::finite_point(p)) return false;

        bool on_boundary = false;
        boundary_index_->query_box(geo::box_of_point(p), [&](const geo::SegmentRecord& edge) {
            if (!on_boundary && geo::on_segment(p, edge.a, edge.b)) on_boundary = true;
        });
        if (on_boundary) return true;

        const int ring_count = static_cast<int>(rings_.size());
        std::vector<int> ray_crossings(static_cast<std::size_t>(ring_count), 0);
        const geo::Box ray_box{p.x, p.y, std::numeric_limits<double>::infinity(), p.y};
        boundary_index_->query_box(ray_box, [&](const geo::SegmentRecord& edge) {
            const Point& a = edge.a;
            const Point& b = edge.b;
            if ((a.y > p.y) == (b.y > p.y)) return;
            const double x_intersection =
                a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (x_intersection > p.x) {
                if (edge.ring_id == 0) {
                    ray_crossings[0]++;
                } else if (edge.ring_id < ring_count) {
                    ray_crossings[static_cast<std::size_t>(edge.ring_id)]++;
                }
            }
        });

        if ((ray_crossings[0] & 1) == 0) return false;
        for (int ring = 1; ring < ring_count; ++ring) {
            if ((ray_crossings[static_cast<std::size_t>(ring)] & 1) != 0) return false;
        }
        return true;
    }

    bool segment_is_legal(const Point& a, const Point& b) const {
        if (geo::same_point(a, b)) return true;
        std::vector<double> parameters{0.0, 1.0};
        const geo::Box query_box = geo::box_of_segment(a, b);
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double segment_length_sq = dx * dx + dy * dy;

        boundary_index_->query_box(query_box, [&](const geo::SegmentRecord& edge) {
            const auto relation = geo::classify_segments(a, b, edge.a, edge.b);
            if (relation == geo::SegmentRelation::kNone) return;

            auto add_projection = [&](const Point& p) {
                if (segment_length_sq <= 0.0) return;
                const double t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / segment_length_sq;
                parameters.push_back(std::clamp(t, 0.0, 1.0));
            };

            if (relation == geo::SegmentRelation::kCollinearOverlap) {
                add_projection(edge.a);
                add_projection(edge.b);
                return;
            }

            const Point r{edge.b.x - edge.a.x, edge.b.y - edge.a.y};
            const double denominator = dx * r.y - dy * r.x;
            if (std::abs(denominator) > 1e-18 * std::max(1.0, segment_length_sq)) {
                const Point delta{edge.a.x - a.x, edge.a.y - a.y};
                const double t = (delta.x * r.y - delta.y * r.x) / denominator;
                parameters.push_back(std::clamp(t, 0.0, 1.0));
            } else {
                add_projection(edge.a);
                add_projection(edge.b);
            }
        });

        std::sort(parameters.begin(), parameters.end());
        std::vector<double> unique_parameters;
        unique_parameters.reserve(parameters.size());
        for (double t : parameters) {
            if (!unique_parameters.empty() &&
                std::abs(t - unique_parameters.back()) <= 1e-14) {
                continue;
            }
            unique_parameters.push_back(t);
        }

        for (std::size_t i = 1; i < unique_parameters.size(); ++i) {
            const double t0 = unique_parameters[i - 1];
            const double t1 = unique_parameters[i];
            if (t1 - t0 < 1e-18) continue;
            const double middle = (t0 + t1) * 0.5;
            const Point sample{a.x + middle * dx, a.y + middle * dy};
            if (!point_in_domain_fast(sample)) return false;
        }
        const Point middle{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
        return point_in_domain_fast(middle);
    }

    bool path_is_legal(const std::vector<Point>& path) const {
        for (std::size_t i = 1; i < path.size(); ++i) {
            if (!segment_is_legal(path[i - 1], path[i])) return false;
        }
        return true;
    }
};


PathPlanner::PathPlanner(Domain domain, PlannerOptions options)
    : impl_(std::make_shared<PathPlannerImpl>(std::move(domain), options)) {}

PathPlanner::~PathPlanner() = default;

bool PathPlanner::ready() const noexcept { return impl_ && impl_->ready(); }
const std::string& PathPlanner::error() const noexcept {
    static const std::string empty;
    return impl_ ? impl_->error() : empty;
}
PathResult PathPlanner::solve(const Point& start, const Point& goal) const {
    if (!impl_) return PathResult{PathStatus::kInternalError, 0.0, {}, "planner implementation is null"};
    return impl_->solve(start, goal);
}
PathResult PathPlanner::solve(const Query& query) const {
    return solve(query.start, query.goal);
}
std::vector<PathResult> PathPlanner::solve_batch(const std::vector<Query>& queries) const {
    if (!impl_) return {};
    return impl_->solve_batch(queries);
}
const Domain& PathPlanner::domain() const noexcept {
    static const Domain empty_domain;
    return impl_ ? impl_->domain() : empty_domain;
}
const PlannerOptions& PathPlanner::options() const noexcept {
    static const PlannerOptions empty_options;
    return impl_ ? impl_->options() : empty_options;
}

}  // namespace gsb
