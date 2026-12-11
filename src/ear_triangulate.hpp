#pragma once

#include "geometry_core.hpp"
#include "spatial.hpp"

#include <deque>
#include <string>
#include <vector>

namespace gsb::tri {

struct Triangle {
    int a = -1;
    int b = -1;
    int c = -1;
};

struct TriangulationResult {
    std::vector<Triangle> triangles;
    std::string error;
    bool ok() const { return error.empty(); }
};

class PointBlockerBVH {
public:
    explicit PointBlockerBVH(const std::vector<geo::Point>& points)
        : points_(points) {
        order_.resize(points_.size());
        for (std::size_t i = 0; i < order_.size(); ++i) {
            order_[i] = static_cast<int>(i);
        }
        if (!points_.empty()) {
            nodes_.reserve(2 * points_.size());
            (void)build(0, static_cast<int>(order_.size()));
        }
    }

    int find_blocker(const geo::Point& a, const geo::Point& b,
                     const geo::Point& c, int exclude_a, int exclude_b,
                     int exclude_c,
                     const std::vector<unsigned char>& active) const {
        if (nodes_.empty()) return -1;
        return find_node(0, a, b, c, exclude_a, exclude_b, exclude_c, active);
    }

private:
    struct Node {
        geo::Box box;
        int left = -1;
        int right = -1;
        int point = -1;
    };

    const std::vector<geo::Point>& points_;
    std::vector<int> order_;
    std::vector<Node> nodes_;

    int build(int left, int right) {
        const int node_id = static_cast<int>(nodes_.size());
        nodes_.push_back(Node{});

        geo::Box bounds = geo::box_of_point(points_[static_cast<std::size_t>(order_[left])]);
        for (int i = left + 1; i < right; ++i) {
            const geo::Point& p = points_[static_cast<std::size_t>(order_[i])];
            bounds.min_x = std::min(bounds.min_x, p.x);
            bounds.min_y = std::min(bounds.min_y, p.y);
            bounds.max_x = std::max(bounds.max_x, p.x);
            bounds.max_y = std::max(bounds.max_y, p.y);
        }
        nodes_[static_cast<std::size_t>(node_id)].box = bounds;

        if (right - left == 1) {
            nodes_[static_cast<std::size_t>(node_id)].point = order_[left];
            return node_id;
        }

        const int mid = (left + right) / 2;
        std::nth_element(order_.begin() + left, order_.begin() + mid,
                         order_.begin() + right,
                         [&](int i, int j) {
                             const geo::Point& pi = points_[static_cast<std::size_t>(i)];
                             const geo::Point& pj = points_[static_cast<std::size_t>(j)];
                             if (pi.x != pj.x) return pi.x < pj.x;
                             return i < j;
                         });
        const int left_child = build(left, mid);
        const int right_child = build(mid, right);
        nodes_[static_cast<std::size_t>(node_id)].left = left_child;
        nodes_[static_cast<std::size_t>(node_id)].right = right_child;
        return node_id;
    }

    int find_node(int node_id, const geo::Point& a, const geo::Point& b,
                  const geo::Point& c, int ex0, int ex1, int ex2,
                  const std::vector<unsigned char>& active) const {
        const Node& node = nodes_[static_cast<std::size_t>(node_id)];
        if (!geo::triangle_intersects_box(a, b, c, node.box)) return -1;

        if (node.point >= 0) {
            const int id = node.point;
            if (!active[static_cast<std::size_t>(id)]) return -1;
            if (id == ex0 || id == ex1 || id == ex2) return -1;
            const geo::Point& candidate = points_[static_cast<std::size_t>(id)];
            if (geo::same_point(candidate, a) || geo::same_point(candidate, b) ||
                geo::same_point(candidate, c)) {
                return -1;
            }
            if (geo::point_in_triangle_closed(candidate, a, b, c)) {
                return id;
            }
            return -1;
        }

        int found = find_node(node.left, a, b, c, ex0, ex1, ex2, active);
        if (found >= 0) return found;
        return find_node(node.right, a, b, c, ex0, ex1, ex2, active);
    }
};

inline TriangulationResult ear_triangulate(const std::vector<geo::Point>& points) {
    TriangulationResult result;
    const int n = static_cast<int>(points.size());
    if (n < 3) {
        result.error = "triangulation requires at least three vertices";
        return result;
    }
    for (const geo::Point& p : points) {
        if (!geo::finite_point(p)) {
            result.error = "non-finite triangulation coordinate";
            return result;
        }
    }

    const double area2 = geo::polygon_signed_area2(points);
    if (area2 == 0.0) {
        result.error = "degenerate zero-area merged polygon";
        return result;
    }
    const int polygon_side = area2 > 0.0 ? 1 : -1;

    std::vector<int> previous(static_cast<std::size_t>(n));
    std::vector<int> next(static_cast<std::size_t>(n));
    std::vector<unsigned char> active(static_cast<std::size_t>(n), 1);
    std::vector<unsigned char> in_queue(static_cast<std::size_t>(n), 0);
    std::vector<std::vector<int>> waiters(static_cast<std::size_t>(n));
    std::deque<int> queue;

    for (int i = 0; i < n; ++i) {
        previous[static_cast<std::size_t>(i)] = (i - 1 + n) % n;
        next[static_cast<std::size_t>(i)] = (i + 1) % n;
        queue.push_back(i);
        in_queue[static_cast<std::size_t>(i)] = 1;
    }

    PointBlockerBVH blocker_bvh(points);
    int remaining = n;

    auto enqueue = [&](int id) {
        if (id < 0 || id >= n || !active[static_cast<std::size_t>(id)]) return;
        if (!in_queue[static_cast<std::size_t>(id)]) {
            in_queue[static_cast<std::size_t>(id)] = 1;
            queue.push_back(id);
        }
    };

    auto wake_waiters = [&](int removed_id) {
        auto& list = waiters[static_cast<std::size_t>(removed_id)];
        for (int candidate : list) enqueue(candidate);
        list.clear();
    };

    auto validate_ear = [&](int i, int& blocker) -> bool {
        blocker = -1;
        const int p = previous[static_cast<std::size_t>(i)];
        const int c = next[static_cast<std::size_t>(i)];
        const int orientation =
            geo::orientation_sign(points[static_cast<std::size_t>(p)],
                                  points[static_cast<std::size_t>(i)],
                                  points[static_cast<std::size_t>(c)]);
        if (polygon_side * orientation <= 0) {
            if (orientation == 0 &&
                geo::on_segment(points[static_cast<std::size_t>(i)],
                                points[static_cast<std::size_t>(p)],
                                points[static_cast<std::size_t>(c)])) {
                return true;  // Collinear middle vertex: removal is safe.
            }
            return false;
        }
        blocker = blocker_bvh.find_blocker(
            points[static_cast<std::size_t>(p)], points[static_cast<std::size_t>(i)],
            points[static_cast<std::size_t>(c)], p, i, c, active);
        return blocker < 0;
    };

    while (remaining > 3) {
        if (queue.empty()) {
            int candidate = -1;
            int blocker = -1;
            for (int i = 0; i < n; ++i) {
                if (!active[static_cast<std::size_t>(i)]) continue;
                if (validate_ear(i, blocker)) {
                    candidate = i;
                    break;
                }
                if (blocker >= 0) {
                    waiters[static_cast<std::size_t>(blocker)].push_back(i);
                }
            }
            if (candidate < 0) {
                result.error = "ear clipping stalled; polygon is not weakly simple";
                return result;
            }
            enqueue(candidate);
        }

        const int i = queue.front();
        queue.pop_front();
        in_queue[static_cast<std::size_t>(i)] = 0;
        if (!active[static_cast<std::size_t>(i)]) continue;

        const int p = previous[static_cast<std::size_t>(i)];
        const int c = next[static_cast<std::size_t>(i)];
        const int orientation =
            geo::orientation_sign(points[static_cast<std::size_t>(p)],
                                  points[static_cast<std::size_t>(i)],
                                  points[static_cast<std::size_t>(c)]);

        if (orientation == 0 &&
            geo::on_segment(points[static_cast<std::size_t>(i)],
                            points[static_cast<std::size_t>(p)],
                            points[static_cast<std::size_t>(c)])) {
            active[static_cast<std::size_t>(i)] = 0;
            --remaining;
            next[static_cast<std::size_t>(p)] = c;
            previous[static_cast<std::size_t>(c)] = p;
            enqueue(p);
            enqueue(c);
            wake_waiters(i);
            continue;
        }

        if (polygon_side * orientation <= 0) continue;

        const int blocker = blocker_bvh.find_blocker(
            points[static_cast<std::size_t>(p)], points[static_cast<std::size_t>(i)],
            points[static_cast<std::size_t>(c)], p, i, c, active);
        if (blocker >= 0) {
            waiters[static_cast<std::size_t>(blocker)].push_back(i);
            continue;
        }

        Triangle triangle;
        if (orientation > 0) {
            triangle = {p, i, c};
        } else {
            triangle = {p, c, i};
        }
        result.triangles.push_back(triangle);

        active[static_cast<std::size_t>(i)] = 0;
        --remaining;
        next[static_cast<std::size_t>(p)] = c;
        previous[static_cast<std::size_t>(c)] = p;

        enqueue(p);
        enqueue(c);
        wake_waiters(i);
    }

    std::vector<int> last;
    for (int i = 0; i < n; ++i) {
        if (active[static_cast<std::size_t>(i)]) last.push_back(i);
    }
    if (last.size() != 3) {
        result.error = "ear clipping ended with unexpected active vertex count";
        return result;
    }

    Triangle final_triangle{last[0], last[1], last[2]};
    const int final_orientation = geo::orientation_sign(
        points[static_cast<std::size_t>(last[0])],
        points[static_cast<std::size_t>(last[1])],
        points[static_cast<std::size_t>(last[2])]);
    if (final_orientation < 0) {
        std::swap(final_triangle.b, final_triangle.c);
    }
    result.triangles.push_back(final_triangle);
    return result;
}

}  // namespace gsb::tri
