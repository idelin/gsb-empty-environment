#pragma once

#include "geometry_core.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace gsb::geo {

struct Box {
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;

    bool contains(const Point& p) const {
        return p.x >= min_x && p.x <= max_x && p.y >= min_y && p.y <= max_y;
    }
};

inline Box box_of_point(const Point& p) {
    return {p.x, p.y, p.x, p.y};
}

inline Box box_of_segment(const Point& a, const Point& b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y),
            std::max(a.x, b.x), std::max(a.y, b.y)};
}

inline bool boxes_intersect(const Box& a, const Box& b) {
    return a.min_x <= b.max_x && a.max_x >= b.min_x &&
           a.min_y <= b.max_y && a.max_y >= b.min_y;
}

inline bool triangle_intersects_box(const Point& a, const Point& b,
                                    const Point& c, const Box& box) {
    if (box.contains(a) || box.contains(b) || box.contains(c)) return true;
    const Point corners[4] = {
        {box.min_x, box.min_y}, {box.max_x, box.min_y},
        {box.max_x, box.max_y}, {box.min_x, box.max_y}};
    for (const Point& p : corners) {
        if (point_in_triangle_closed(p, a, b, c)) return true;
    }
    for (int i = 0; i < 4; ++i) {
        const Point& p = corners[i];
        const Point& q = corners[(i + 1) % 4];
        if (classify_segments(a, b, p, q) != SegmentRelation::kNone ||
            classify_segments(b, c, p, q) != SegmentRelation::kNone ||
            classify_segments(c, a, p, q) != SegmentRelation::kNone) {
            return true;
        }
    }
    return false;
}

template <typename Item>
class BoxBVH {
public:
    BoxBVH() = default;

    explicit BoxBVH(std::vector<Box> boxes) : boxes_(std::move(boxes)) {
        order_.resize(boxes_.size());
        for (std::size_t i = 0; i < order_.size(); ++i) order_[i] = static_cast<int>(i);
        if (!boxes_.empty()) {
            nodes_.reserve(2 * boxes_.size());
            (void)build(0, static_cast<int>(order_.size()));
        }
    }

    template <class F>
    void query_point(const Point& p, F&& visit) const {
        if (nodes_.empty()) return;
        query_point_node(0, p, std::forward<F>(visit));
    }

    template <class F>
    void query_box(const Box& query, F&& visit) const {
        if (nodes_.empty()) return;
        query_box_node(0, query, std::forward<F>(visit));
    }

    const Box& box(int id) const { return boxes_[static_cast<std::size_t>(id)]; }

private:
    struct Node {
        Box box;
        int left = -1;
        int right = -1;
        int item = -1;
    };

    std::vector<Box> boxes_;
    std::vector<int> order_;
    std::vector<Node> nodes_;

    int build(int left, int right) {
        const int node_id = static_cast<int>(nodes_.size());
        nodes_.push_back(Node{});

        Box bounds;
        bool first = true;
        double cx_sum = 0.0;
        for (int i = left; i < right; ++i) {
            const Box& box = boxes_[static_cast<std::size_t>(order_[i])];
            if (first) {
                bounds = box;
                first = false;
            } else {
                bounds.min_x = std::min(bounds.min_x, box.min_x);
                bounds.min_y = std::min(bounds.min_y, box.min_y);
                bounds.max_x = std::max(bounds.max_x, box.max_x);
                bounds.max_y = std::max(bounds.max_y, box.max_y);
            }
            cx_sum += 0.5 * (box.min_x + box.max_x);
        }
        nodes_[static_cast<std::size_t>(node_id)].box = bounds;

        if (right - left == 1) {
            nodes_[static_cast<std::size_t>(node_id)].item = order_[left];
            return node_id;
        }

        const double center_x = cx_sum / static_cast<double>(right - left);
        std::nth_element(order_.begin() + left,
                        order_.begin() + (left + right) / 2,
                        order_.begin() + right,
                        [&](int i, int j) {
                            const Box& bi = boxes_[static_cast<std::size_t>(i)];
                            const Box& bj = boxes_[static_cast<std::size_t>(j)];
                            const double ci = 0.5 * (bi.min_x + bi.max_x);
                            const double cj = 0.5 * (bj.min_x + bj.max_x);
                            if (ci != cj) return ci < cj;
                            return i < j;
                        });
        const int mid = (left + right) / 2;
        const int left_child = build(left, mid);
        const int right_child = build(mid, right);
        nodes_[static_cast<std::size_t>(node_id)].left = left_child;
        nodes_[static_cast<std::size_t>(node_id)].right = right_child;
        (void)center_x;
        return node_id;
    }

    template <class F>
    void query_point_node(int node_id, const Point& p, F&& visit) const {
        const Node& node = nodes_[static_cast<std::size_t>(node_id)];
        if (!node.box.contains(p)) return;
        if (node.item >= 0) {
            visit(node.item);
            return;
        }
        query_point_node(node.left, p, std::forward<F>(visit));
        query_point_node(node.right, p, std::forward<F>(visit));
    }

    template <class F>
    void query_box_node(int node_id, const Box& query, F&& visit) const {
        const Node& node = nodes_[static_cast<std::size_t>(node_id)];
        if (!boxes_intersect(node.box, query)) return;
        if (node.item >= 0) {
            visit(node.item);
            return;
        }
        query_box_node(node.left, query, std::forward<F>(visit));
        query_box_node(node.right, query, std::forward<F>(visit));
    }
};

struct SegmentRecord {
    int id = -1;
    Point a;
    Point b;
    int ring_id = -1;
    int edge_index = -1;
};

class SegmentBVH {
public:
    explicit SegmentBVH(std::vector<SegmentRecord> segments)
        : segments_(std::move(segments)), bvh_(make_boxes(segments_)) {}

    template <class F>
    void query_box(const Box& query, F&& visit) const {
        bvh_.query_box(query, [&](int item) {
            visit(segments_[static_cast<std::size_t>(item)]);
        });
    }

    struct VerticalHit {
        bool found = false;
        double y = std::numeric_limits<double>::infinity();
        Point point{};
        int segment_id = -1;
    };

    VerticalHit nearest_vertical(double x, double y_min, int exclude_ring = -1) const {
        VerticalHit best;
        bvh_.query_box(
            Box{x, y_min, x, std::numeric_limits<double>::infinity()},
            [&](int item) {
                const SegmentRecord& s = segments_[static_cast<std::size_t>(item)];
                if (s.ring_id == exclude_ring) return;
                double hit_y = 0.0;
                Point hit_point{};
                if (!vertical_ray_segment(x, y_min, s.a, s.b, hit_y, hit_point)) {
                    return;
                }
                const double scale = std::max({1.0, std::abs(s.a.x), std::abs(s.a.y),
                                               std::abs(s.b.x), std::abs(s.b.y)});
                if (hit_y < y_min - 1e-12 * scale) return;
                if (!best.found || hit_y < best.y) {
                    best.found = true;
                    best.y = hit_y;
                    best.point = hit_point;
                    best.segment_id = s.id;
                }
            });
        return best;
    }

    const std::vector<SegmentRecord>& segments() const { return segments_; }

private:
    static std::vector<Box> make_boxes(const std::vector<SegmentRecord>& segments) {
        std::vector<Box> boxes;
        boxes.reserve(segments.size());
        for (const SegmentRecord& s : segments) boxes.push_back(box_of_segment(s.a, s.b));
        return boxes;
    }

    static bool vertical_ray_segment(double x, double y_min, const Point& a,
                                     const Point& b, double& hit_y,
                                     Point& hit_point) {
        const double dx = b.x - a.x;
        if (std::abs(dx) <= 1e-18 * std::max(1.0, std::max(std::abs(a.x), std::abs(b.x)))) {
            const double low = std::min(a.y, b.y);
            const double high = std::max(a.y, b.y);
            const double y = std::max(y_min, low);
            if (y > high + 1e-12 * std::max(1.0, std::abs(high))) return false;
            hit_y = y;
            hit_point = {x, y};
            return true;
        }
        if (x < std::min(a.x, b.x) || x > std::max(a.x, b.x)) return false;
        const double t = (x - a.x) / dx;
        if (t < 0.0 || t > 1.0) return false;
        const double y = a.y + t * (b.y - a.y);
        if (y < std::min(a.y, b.y) - 1e-12 || y > std::max(a.y, b.y) + 1e-12) {
            return false;
        }
        hit_y = y;
        hit_point = {x, y};
        (void)y_min;
        return true;
    }

    std::vector<SegmentRecord> segments_;
    BoxBVH<Box> bvh_;
};

}  // namespace gsb::geo
