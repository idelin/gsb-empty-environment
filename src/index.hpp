#pragma once

#include "geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace gsb::detail {

struct Edge {
  Point a;
  Point b;
  int id = -1;
  int ring = -1;
  int local_index = -1;
  int vertex_a = -1;
  int vertex_b = -1;
  double min_x = 0.0;
  double min_y = 0.0;
  double max_x = 0.0;
  double max_y = 0.0;
};

struct RayHit {
  bool found = false;
  double t = std::numeric_limits<double>::infinity();
  Point point{};
  int edge = -1;
  double u = 0.0;
};

class BvhIndex {
public:
  struct Node {
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
    int left = -1;
    int right = -1;
    int first = -1;
    int count = 0;
  };

  BvhIndex() = default;
  explicit BvhIndex(std::vector<Edge> edges, std::size_t leaf_size = 4)
      : edges_(std::move(edges)), leaf_size_(std::max<std::size_t>(1, leaf_size)) {
    order_.resize(edges_.size());
    for (std::size_t i = 0; i < edges_.size(); ++i) order_[i] = static_cast<int>(i);
    nodes_.reserve(2 * edges_.size() + 1);
    root_ = build(0, static_cast<int>(order_.size()));
  }

  const std::vector<Edge>& edges() const noexcept { return edges_; }
  std::size_t edge_count() const noexcept { return edges_.size(); }
  std::size_t memory_bytes() const noexcept {
    return edges_.size() * sizeof(Edge) + nodes_.size() * sizeof(Node) +
           order_.size() * sizeof(int);
  }

  RayHit nearest_ray(const Point& origin, const Point& direction,
                     double minimum_t = 0.0) const {
    RayHit best;
    if (!finite_point(origin) || !finite_point(direction)) return best;
    if (direction.x == 0.0 && direction.y == 0.0) return best;
    query_node(root_, origin, direction, best, minimum_t);
    return best;
  }

  RayHit intersect_edge(const Point& origin, const Point& direction,
                        const Edge& edge, double minimum_t = 0.0) const {
    RayHit hit;
    hit.t = std::numeric_limits<double>::infinity();
    intersect_ray_edge(origin, direction, edge, hit, minimum_t);
    return hit;
  }

  template <class Callback>
  void for_each_segment_candidate(const Point& a, const Point& b, Callback callback) const {
    any_segment_candidate(a, b, [&](const Edge& edge) {
      callback(edge);
      return false;
    });
  }

  // Callback returns true to stop traversal early.
  template <class Callback>
  bool any_segment_candidate(const Point& a, const Point& b, Callback callback) const {
    if (edges_.empty()) return false;

    std::array<int, 96> stack{};
    int stack_size = 0;
    stack[stack_size++] = root_;
    while (stack_size > 0) {
      const int node_id = stack[--stack_size];
      const Node& node = nodes_[node_id];
      if (!segment_box_intersects(node, a, b)) {
        continue;
      }
      if (node.count > 0) {
        for (int i = node.first; i < node.first + node.count; ++i) {
          if (callback(edges_[order_[i]])) return true;
        }
      } else {
        if (stack_size + 2 <= static_cast<int>(stack.size())) {
          stack[stack_size++] = node.left;
          stack[stack_size++] = node.right;
        } else {
          std::vector<int> overflow;
          // The tree depth is O(log E), so this path is only a safety fallback.
          overflow.push_back(node.left);
          overflow.push_back(node.right);
          while (!overflow.empty()) {
            const int id = overflow.back();
            overflow.pop_back();
            const Node& child = nodes_[id];
            if (!segment_box_intersects(child, a, b)) {
              continue;
            }
            if (child.count > 0) {
              for (int i = child.first; i < child.first + child.count; ++i)
                if (callback(edges_[order_[i]])) return true;
            } else {
              overflow.push_back(child.left);
              overflow.push_back(child.right);
            }
          }
        }
      }
    }
    return false;
  }

  static bool segment_box_intersects(const Node& node, const Point& a, const Point& b) {
    const Point direction = b - a;
    double t_min = 0.0;
    double t_max = 1.0;
    if (direction.x == 0.0) {
      if (a.x < node.min_x || a.x > node.max_x) return false;
    } else {
      double t1 = (node.min_x - a.x) / direction.x;
      double t2 = (node.max_x - a.x) / direction.x;
      if (t1 > t2) std::swap(t1, t2);
      t_min = std::max(t_min, t1);
      t_max = std::min(t_max, t2);
      if (t_min > t_max) return false;
    }
    if (direction.y == 0.0) {
      if (a.y < node.min_y || a.y > node.max_y) return false;
    } else {
      double t1 = (node.min_y - a.y) / direction.y;
      double t2 = (node.max_y - a.y) / direction.y;
      if (t1 > t2) std::swap(t1, t2);
      t_min = std::max(t_min, t1);
      t_max = std::min(t_max, t2);
      if (t_min > t_max) return false;
    }
    return t_max >= 0.0 && t_min <= 1.0;
  }

private:
  std::vector<Edge> edges_;
  std::vector<Node> nodes_;
  std::vector<int> order_;
  std::size_t leaf_size_ = 4;
  int root_ = -1;

  int build(int left, int right) {
    Node node;
    node.min_x = node.min_y = std::numeric_limits<double>::infinity();
    node.max_x = node.max_y = -std::numeric_limits<double>::infinity();
    double cx_min = std::numeric_limits<double>::infinity();
    double cx_max = -std::numeric_limits<double>::infinity();
    double cy_min = std::numeric_limits<double>::infinity();
    double cy_max = -std::numeric_limits<double>::infinity();

    for (int i = left; i < right; ++i) {
      const Edge& edge = edges_[order_[i]];
      node.min_x = std::min(node.min_x, std::min(edge.a.x, edge.b.x));
      node.min_y = std::min(node.min_y, std::min(edge.a.y, edge.b.y));
      node.max_x = std::max(node.max_x, std::max(edge.a.x, edge.b.x));
      node.max_y = std::max(node.max_y, std::max(edge.a.y, edge.b.y));
      const double cx = (edge.a.x + edge.b.x) * 0.5;
      const double cy = (edge.a.y + edge.b.y) * 0.5;
      cx_min = std::min(cx_min, cx);
      cx_max = std::max(cx_max, cx);
      cy_min = std::min(cy_min, cy);
      cy_max = std::max(cy_max, cy);
    }

    const int node_id = static_cast<int>(nodes_.size());
    nodes_.push_back(node);

    if (right - left <= static_cast<int>(leaf_size_)) {
      nodes_[node_id].first = left;
      nodes_[node_id].count = right - left;
      return node_id;
    }

    const bool split_x = (cx_max - cx_min) >= (cy_max - cy_min);
    std::sort(order_.begin() + left, order_.begin() + right,
              [&](int lhs, int rhs) {
                const Edge& el = edges_[lhs];
                const Edge& er = edges_[rhs];
                const double cl = split_x ? (el.a.x + el.b.x) * 0.5
                                          : (el.a.y + el.b.y) * 0.5;
                const double cr = split_x ? (er.a.x + er.b.x) * 0.5
                                          : (er.a.y + er.b.y) * 0.5;
                if (cl != cr) return cl < cr;
                return lhs < rhs;
              });

    const int middle = left + (right - left) / 2;
    const int left_child = build(left, middle);
    const int right_child = build(middle, right);
    nodes_[node_id].left = left_child;
    nodes_[node_id].right = right_child;
    return node_id;
  }

  bool ray_box(const Node& node, const Point& origin, const Point& direction,
               double best_t, double& enter) const {
    double t_min = 0.0;
    double t_max = best_t;
    if (t_max <= 0.0) return false;

    if (direction.x == 0.0) {
      if (origin.x < node.min_x || origin.x > node.max_x) return false;
    } else {
      double t1 = (node.min_x - origin.x) / direction.x;
      double t2 = (node.max_x - origin.x) / direction.x;
      if (t1 > t2) std::swap(t1, t2);
      t_min = std::max(t_min, t1);
      t_max = std::min(t_max, t2);
      if (t_min > t_max) return false;
    }
    if (direction.y == 0.0) {
      if (origin.y < node.min_y || origin.y > node.max_y) return false;
    } else {
      double t1 = (node.min_y - origin.y) / direction.y;
      double t2 = (node.max_y - origin.y) / direction.y;
      if (t1 > t2) std::swap(t1, t2);
      t_min = std::max(t_min, t1);
      t_max = std::min(t_max, t2);
      if (t_min > t_max) return false;
    }
    enter = t_min;
    return t_max >= 0.0;
  }

  bool intersect_ray_edge(const Point& origin, const Point& direction,
                           const Edge& edge, RayHit& best,
                           double minimum_t) const {
    const Point vector = edge.b - edge.a;
    const double denominator = cross(direction, vector);
    const Point offset = edge.a - origin;

    if (denominator != 0.0) {
      const double t_numerator = cross(offset, vector);
      const double u_numerator = cross(offset, direction);
      const double t = t_numerator / denominator;
      const double u = u_numerator / denominator;
      if (t <= minimum_t || t >= best.t) return false;
      const double u_product_scale =
          std::fabs(offset.x * direction.y) + std::fabs(offset.y * direction.x);
      const double u_tolerance =
          64.0 * std::numeric_limits<double>::epsilon() *
          std::max(1.0, u_product_scale) /
          std::max(1.0e-300, std::fabs(denominator));
      if (u < -u_tolerance || u > 1.0 + u_tolerance) return false;
      const double clamped_u = std::max(0.0, std::min(1.0, u));
      const Point point = origin + direction * t;
      best.found = true;
      best.t = t;
      best.point = point;
      best.edge = edge.id;
      best.u = clamped_u;
      return true;
    }

    if (exact_cross_sign(offset.x, offset.y, vector.x, vector.y) != 0) {
      return false;
    }
    const double direction_length_squared = dot(direction, direction);
    if (direction_length_squared == 0.0) return false;
    const double t_a = dot(edge.a - origin, direction) / direction_length_squared;
    const double t_b = dot(edge.b - origin, direction) / direction_length_squared;
    const double low = std::min(t_a, t_b);
    const double high = std::max(t_a, t_b);
    double t = std::max(minimum_t, low);
    const double collinear_tolerance = 1e-12 * std::max(1.0, std::fabs(high));
    if (t <= minimum_t || t > high + collinear_tolerance || t >= best.t) return false;
    const Point point = origin + direction * t;
    best.found = true;
    best.t = t;
    best.point = point;
    best.edge = edge.id;
    best.u = (t_b == t_a ? 0.0 : (t - t_a) / (t_b - t_a));
    return true;
  }

  void query_node(int node_id, const Point& origin, const Point& direction,
                  RayHit& best, double minimum_t) const {
    const Node& node = nodes_[node_id];
    double enter = 0.0;
    if (!ray_box(node, origin, direction, best.t, enter)) return;

    if (node.count > 0) {
      for (int i = node.first; i < node.first + node.count; ++i) {
        intersect_ray_edge(origin, direction, edges_[order_[i]], best, minimum_t);
      }
      return;
    }

    double left_enter = 0.0;
    double right_enter = 0.0;
    const bool has_left = ray_box(nodes_[node.left], origin, direction, best.t, left_enter);
    const bool has_right = ray_box(nodes_[node.right], origin, direction, best.t, right_enter);
    if (has_left && has_right) {
      if (left_enter <= right_enter) {
        query_node(node.left, origin, direction, best, minimum_t);
        query_node(node.right, origin, direction, best, minimum_t);
      } else {
        query_node(node.right, origin, direction, best, minimum_t);
        query_node(node.left, origin, direction, best, minimum_t);
      }
    } else if (has_left) {
      query_node(node.left, origin, direction, best, minimum_t);
    } else if (has_right) {
      query_node(node.right, origin, direction, best, minimum_t);
    }
  }
};

}  // namespace gsb::detail
