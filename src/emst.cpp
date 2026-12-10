#include "emst/emst.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace emst {

namespace {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kInvalid = std::numeric_limits<u32>::max();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

class Dsu {
 public:
  explicit Dsu(u32 n) : parent_(n), size_(n, 1), components_(n) {
    std::iota(parent_.begin(), parent_.end(), u32{0});
  }

  u32 find(u32 x) {
    while (parent_[x] != x) {
      parent_[x] = parent_[parent_[x]];
      x = parent_[x];
    }
    return x;
  }

  bool unite(u32 a, u32 b) {
    a = find(a);
    b = find(b);
    if (a == b) {
      return false;
    }
    if (size_[a] < size_[b]) {
      std::swap(a, b);
    }
    parent_[b] = a;
    size_[a] += size_[b];
    --components_;
    return true;
  }

  u32 components() const noexcept { return components_; }

 private:
  std::vector<u32> parent_;
  std::vector<u32> size_;
  u32 components_;
};

struct Group {
  double x;
  double y;
  double z;
  u32 order_start;
};

struct KdNode {
  double lo[3] = {kInfinity, kInfinity, kInfinity};
  double hi[3] = {-kInfinity, -kInfinity, -kInfinity};
  u32 left = kInvalid;
  u32 right = kInvalid;
  u32 begin = 0;
  u32 count = 0;
  u32 uniform_label = kInvalid;

  bool is_leaf() const noexcept {
    return left == kInvalid && right == kInvalid;
  }
};

struct NearestResult {
  double scaled_distance_squared = kInfinity;
  u32 point = kInvalid;
};

struct ClosestPairResult {
  double scaled_distance_squared = kInfinity;
  u32 a = kInvalid;
  u32 b = kInvalid;
};

struct CompressedEdge {
  u32 a;
  u32 b;
};

double robust_distance(const Point3& a, const Point3& b) {
  double dx = a.x - b.x;
  double dy = a.y - b.y;
  double dz = a.z - b.z;

  if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) {
    return std::hypot(dx, dy, dz);
  }

  double scale = std::max(std::abs(dx), std::max(std::abs(dy), std::abs(dz)));
  if (scale == 0.0) {
    return 0.0;
  }

  double rx = dx / scale;
  double ry = dy / scale;
  double rz = dz / scale;
  return scale * std::sqrt(rx * rx + ry * ry + rz * rz);
}

double box_distance_squared(const KdNode& node, const Point3& query,
                           double scale_factor) {
  const double coordinates[3] = {query.x, query.y, query.z};
  double result = 0.0;

  for (int axis = 0; axis < 3; ++axis) {
    const double value = coordinates[axis];
    double gap = 0.0;
    if (value < node.lo[axis]) {
      gap = node.lo[axis] - value;
    } else if (value > node.hi[axis]) {
      gap = value - node.hi[axis];
    }
    const double scaled_gap = gap * scale_factor;
    result += scaled_gap * scaled_gap;
  }
  return result;
}

class KdTree {
 public:
  KdTree(const std::vector<Group>& groups, u32 leaf_size,
         double scale_factor, u64& distance_evaluations,
         u64& node_visits, u64& same_component_skips)
      : groups_(groups),
        order_(groups.size()),
        leaf_size_(std::max<u32>(leaf_size, 1)),
        scale_factor_(scale_factor),
        distance_evaluations_(distance_evaluations),
        node_visits_(node_visits),
        same_component_skips_(same_component_skips) {
    std::iota(order_.begin(), order_.end(), u32{0});
    const u32 leaf_count_bound =
        (static_cast<u32>(groups_.size()) + leaf_size_ - 1) / leaf_size_;
    nodes_.reserve(2 * leaf_count_bound + 1);
    root_ = build(0, static_cast<u32>(order_.size()));
  }

  NearestResult nearest_external(u32 query, u32 forbidden_label,
                                 const std::vector<u32>& labels) const {
    double best_d2 = kInfinity;
    u32 best_point = kInvalid;
    const Group& query_group = groups_[query];
    const Point3 query_point{query_group.x, query_group.y, query_group.z};
    search(root_, query_point, forbidden_label, labels, best_d2,
           best_point);
    return {best_d2, best_point};
  }

  void prepare_labels(const std::vector<u32>& labels) {
    for (u32 node_id = static_cast<u32>(nodes_.size()); node_id-- > 0;) {
      KdNode& node = nodes_[node_id];
      if (node.is_leaf()) {
        const u32 first_label = labels[order_[node.begin]];
        bool uniform = true;
        for (u32 offset = 1; offset < node.count; ++offset) {
          if (labels[order_[node.begin + offset]] != first_label) {
            uniform = false;
            break;
          }
        }
        node.uniform_label = uniform ? first_label : kInvalid;
      } else {
        const u32 left_label = nodes_[node.left].uniform_label;
        const u32 right_label = nodes_[node.right].uniform_label;
        node.uniform_label =
            (left_label != kInvalid && left_label == right_label)
                ? left_label
                : kInvalid;
      }
    }
  }

  std::vector<u64> build_color_masks(const std::vector<u32>& colors,
                                     u32 color_count) const {
    const u32 words = (color_count + 63) / 64;
    std::vector<u64> masks(static_cast<std::size_t>(nodes_.size()) * words, 0);
    for (u32 node_id = static_cast<u32>(nodes_.size()); node_id-- > 0;) {
      const KdNode& node = nodes_[node_id];
      if (node.is_leaf()) {
        for (u32 offset = 0; offset < node.count; ++offset) {
          const u32 point_id = order_[node.begin + offset];
          const u32 color = colors[point_id];
          masks[static_cast<std::size_t>(node_id) * words + (color >> 6)] |=
              u64{1} << (color & 63);
        }
      } else {
        for (u32 word = 0; word < words; ++word) {
          masks[static_cast<std::size_t>(node_id) * words + word] =
              masks[static_cast<std::size_t>(node.left) * words + word] |
              masks[static_cast<std::size_t>(node.right) * words + word];
        }
      }
    }
    return masks;
  }

  ClosestPairResult closest_color_pair(
      u32 node_a, u32 node_b, u32 color_a, u32 color_b,
      const std::vector<u64>& color_masks,
      const std::vector<u32>& colors, u32 mask_words) const {
    ClosestPairResult best;
    search_color_pair(node_a, node_b, color_a, color_b, color_masks, colors,
                      mask_words, best);
    return best;
  }

  ClosestPairResult closest_root_color_pair(
      u32 color_a, u32 color_b, const std::vector<u64>& color_masks,
      const std::vector<u32>& colors, u32 mask_words) const {
    return closest_color_pair(root_, root_, color_a, color_b, color_masks,
                             colors, mask_words);
  }

 private:
  u32 build(u32 begin, u32 end) {
    KdNode node;
    for (u32 index = begin; index < end; ++index) {
      const Group& group = groups_[order_[index]];
      const double values[3] = {group.x, group.y, group.z};
      for (int axis = 0; axis < 3; ++axis) {
        node.lo[axis] = std::min(node.lo[axis], values[axis]);
        node.hi[axis] = std::max(node.hi[axis], values[axis]);
      }
    }

    const u32 node_id = static_cast<u32>(nodes_.size());
    nodes_.push_back(node);

    const u32 count = end - begin;
    if (count <= leaf_size_) {
      nodes_[node_id].begin = begin;
      nodes_[node_id].count = count;
      return node_id;
    }

    int split_axis = 0;
    double largest_extent = -1.0;
    for (int axis = 0; axis < 3; ++axis) {
      const double extent = node.hi[axis] - node.lo[axis];
      if (extent > largest_extent) {
        largest_extent = extent;
        split_axis = axis;
      }
    }

    const u32 middle = begin + count / 2;
    std::nth_element(
        order_.begin() + begin, order_.begin() + middle,
        order_.begin() + end,
        [&](u32 lhs, u32 rhs) {
          const Group& left = groups_[lhs];
          const Group& right = groups_[rhs];
          double left_value = left.x;
          double right_value = right.x;
          if (split_axis == 1) {
            left_value = left.y;
            right_value = right.y;
          } else if (split_axis == 2) {
            left_value = left.z;
            right_value = right.z;
          }
          if (left_value != right_value) {
            return left_value < right_value;
          }
          return lhs < rhs;
        });

    const u32 left_child = build(begin, middle);
    const u32 right_child = build(middle, end);
    nodes_[node_id].left = left_child;
    nodes_[node_id].right = right_child;
    nodes_[node_id].begin = begin;
    nodes_[node_id].count = count;
    return node_id;
  }

  void search(u32 node_id, const Point3& query, u32 forbidden_label,
              const std::vector<u32>& labels, double& best_d2,
              u32& best_point) const {
    const KdNode& node = nodes_[node_id];
    ++node_visits_;

    // Every point in this subtree belongs to the query's current Boruvka
    // component, so it cannot contain a valid external neighbor.
    if (node.uniform_label == forbidden_label) {
      return;
    }

    if (node.is_leaf()) {
      for (u32 offset = 0; offset < node.count; ++offset) {
        const u32 point_id = order_[node.begin + offset];
        if (labels[point_id] == forbidden_label) {
          ++same_component_skips_;
          continue;
        }

        const Group& candidate = groups_[point_id];
        const double dx = (query.x - candidate.x) * scale_factor_;
        const double dy = (query.y - candidate.y) * scale_factor_;
        const double dz = (query.z - candidate.z) * scale_factor_;
        const double distance_squared = dx * dx + dy * dy + dz * dz;
        ++distance_evaluations_;

        if (distance_squared < best_d2) {
          best_d2 = distance_squared;
          best_point = point_id;
        }
      }
      return;
    }

    const KdNode& left_node = nodes_[node.left];
    const KdNode& right_node = nodes_[node.right];
    const double left_box_d2 = box_distance_squared(left_node, query, scale_factor_);
    const double right_box_d2 =
        box_distance_squared(right_node, query, scale_factor_);

    if (left_box_d2 < right_box_d2) {
      search(node.left, query, forbidden_label, labels, best_d2,
             best_point);
      if (right_box_d2 < best_d2) {
        search(node.right, query, forbidden_label, labels, best_d2,
               best_point);
      }
    } else {
      search(node.right, query, forbidden_label, labels, best_d2,
             best_point);
      if (left_box_d2 < best_d2) {
        search(node.left, query, forbidden_label, labels, best_d2,
               best_point);
      }
    }
  }

  double box_pair_distance_squared(const KdNode& first,
                                   const KdNode& second) const {
    double result = 0.0;
    for (int axis = 0; axis < 3; ++axis) {
      const double low = std::max(first.lo[axis], second.lo[axis]);
      const double high = std::min(first.hi[axis], second.hi[axis]);
      double gap = 0.0;
      if (low > high) {
        gap = low - high;
      }
      const double scaled_gap = gap * scale_factor_;
      result += scaled_gap * scaled_gap;
    }
    return result;
  }

  void search_color_pair(u32 node_a, u32 node_b, u32 color_a, u32 color_b,
                         const std::vector<u64>& color_masks,
                         const std::vector<u32>& colors, u32 mask_words,
                         ClosestPairResult& best) const {
    const KdNode& first = nodes_[node_a];
    const KdNode& second = nodes_[node_b];
    const u64 bit_a = u64{1} << (color_a & 63);
    const u64 bit_b = u64{1} << (color_b & 63);
    const std::size_t mask_a_offset =
        static_cast<std::size_t>(node_a) * mask_words + (color_a >> 6);
    const std::size_t mask_b_offset =
        static_cast<std::size_t>(node_b) * mask_words + (color_b >> 6);

    if ((color_masks[mask_a_offset] & bit_a) == 0 ||
        (color_masks[mask_b_offset] & bit_b) == 0) {
      return;
    }

    const double lower_bound = box_pair_distance_squared(first, second);
    if (lower_bound >= best.scaled_distance_squared) {
      return;
    }
    ++node_visits_;

    if (first.is_leaf() && second.is_leaf()) {
      for (u32 offset_a = 0; offset_a < first.count; ++offset_a) {
        const u32 point_a = order_[first.begin + offset_a];
        if (colors[point_a] != color_a) {
          continue;
        }
        const Group& group_a = groups_[point_a];
        for (u32 offset_b = 0; offset_b < second.count; ++offset_b) {
          const u32 point_b = order_[second.begin + offset_b];
          if (colors[point_b] != color_b) {
            continue;
          }
          const Group& group_b = groups_[point_b];
          const double dx = (group_a.x - group_b.x) * scale_factor_;
          const double dy = (group_a.y - group_b.y) * scale_factor_;
          const double dz = (group_a.z - group_b.z) * scale_factor_;
          const double distance_squared = dx * dx + dy * dy + dz * dz;
          ++distance_evaluations_;
          if (distance_squared < best.scaled_distance_squared) {
            best = {distance_squared, point_a, point_b};
          }
        }
      }
      return;
    }

    struct ChildPair {
      u32 first;
      u32 second;
      double lower_bound;
    };
    ChildPair children[4];
    int child_count = 0;
    auto add_child = [&](u32 child_a, u32 child_b) {
      const double lower =
          box_pair_distance_squared(nodes_[child_a], nodes_[child_b]);
      children[child_count++] = {child_a, child_b, lower};
    };

    if (first.is_leaf()) {
      add_child(node_a, second.left);
      add_child(node_a, second.right);
    } else if (second.is_leaf()) {
      add_child(first.left, node_b);
      add_child(first.right, node_b);
    } else {
      add_child(first.left, second.left);
      add_child(first.left, second.right);
      add_child(first.right, second.left);
      add_child(first.right, second.right);
    }

    std::sort(children, children + child_count,
              [](const ChildPair& lhs, const ChildPair& rhs) {
                return lhs.lower_bound < rhs.lower_bound;
              });
    for (int i = 0; i < child_count; ++i) {
      search_color_pair(children[i].first, children[i].second, color_a,
                        color_b, color_masks, colors, mask_words, best);
    }
  }

  const std::vector<Group>& groups_;
  std::vector<KdNode> nodes_;
  std::vector<u32> order_;
  u32 root_ = kInvalid;
  u32 leaf_size_;
  double scale_factor_;
  u64& distance_evaluations_;
  u64& node_visits_;
  u64& same_component_skips_;
};

void finalize_edges(std::vector<Edge>& edges, bool sort_edges,
                    double& total_weight) {
  for (Edge& edge : edges) {
    if (edge.u > edge.v) {
      std::swap(edge.u, edge.v);
    }
  }

  if (sort_edges) {
    std::sort(edges.begin(), edges.end(),
              [](const Edge& lhs, const Edge& rhs) {
                return std::tie(lhs.u, lhs.v) < std::tie(rhs.u, rhs.v);
              });
  }

  long double sum = 0.0L;
  long double compensation = 0.0L;
  for (const Edge& edge : edges) {
    const long double value = static_cast<long double>(edge.weight);
    const long double adjusted = value - compensation;
    const long double next = sum + adjusted;
    compensation = (next - sum) - adjusted;
    sum = next;
  }
  total_weight = static_cast<double>(sum);
}

Result compute_impl(const Point3* points, std::size_t count,
                    const Options& options) {
  Result result;
  result.stats.input_points = static_cast<u64>(count);

  if (count == 0) {
    return result;
  }
  if (points == nullptr) {
    throw std::invalid_argument("emst::compute_emst: points must not be null");
  }
  if (count > static_cast<std::size_t>(kInvalid)) {
    throw std::invalid_argument("emst::compute_emst: too many points");
  }

  for (std::size_t i = 0; i < count; ++i) {
    if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y) ||
        !std::isfinite(points[i].z)) {
      throw std::invalid_argument(
          "emst::compute_emst: coordinates must be finite");
    }
  }

  std::vector<u32> order(count);
  std::iota(order.begin(), order.end(), u32{0});
  std::sort(order.begin(), order.end(), [&](u32 lhs, u32 rhs) {
    const Point3& left = points[lhs];
    const Point3& right = points[rhs];
    if (left.x != right.x) {
      return left.x < right.x;
    }
    if (left.y != right.y) {
      return left.y < right.y;
    }
    if (left.z != right.z) {
      return left.z < right.z;
    }
    return lhs < rhs;
  });

  std::vector<Group> groups;
  groups.reserve(count);
  for (std::size_t begin = 0; begin < count;) {
    std::size_t end = begin + 1;
    const Point3& first = points[order[begin]];
    while (end < count) {
      const Point3& current = points[order[end]];
      if (current.x != first.x || current.y != first.y ||
          current.z != first.z) {
        break;
      }
      ++end;
    }
    groups.push_back({first.x, first.y, first.z,
                      static_cast<u32>(begin)});
    begin = end;
  }

  const u32 unique_count = static_cast<u32>(groups.size());
  result.stats.unique_points = unique_count;
  result.stats.duplicate_edges = static_cast<u64>(count - unique_count);
  result.edges.reserve(count - 1);

  // Coincident points form zero-cost edges. Connect every duplicate to the
  // first member of its exact-coordinate group.
  for (u32 group_index = 0; group_index < unique_count; ++group_index) {
    const u32 start = groups[group_index].order_start;
    const u32 end = group_index + 1 < unique_count
                        ? groups[group_index + 1].order_start
                        : static_cast<u32>(count);
    const u32 representative = order[start];
    for (u32 position = start + 1; position < end; ++position) {
      result.edges.push_back({order[position], representative, 0.0});
    }
  }

  if (unique_count == 1) {
    finalize_edges(result.edges, options.sort_edges, result.total_weight);
    return result;
  }

  double minimum[3] = {groups[0].x, groups[0].y, groups[0].z};
  double maximum[3] = {groups[0].x, groups[0].y, groups[0].z};
  for (const Group& group : groups) {
    const double values[3] = {group.x, group.y, group.z};
    for (int axis = 0; axis < 3; ++axis) {
      minimum[axis] = std::min(minimum[axis], values[axis]);
      maximum[axis] = std::max(maximum[axis], values[axis]);
    }
  }

  double range_max = 0.0;
  for (int axis = 0; axis < 3; ++axis) {
    const double range = maximum[axis] - minimum[axis];
    if (std::isfinite(range)) {
      range_max = std::max(range_max, range);
    }
  }
  result.stats.normalization_scale = range_max;

  int scale_exponent = 0;
  if (range_max > 0.0) {
    std::frexp(range_max, &scale_exponent);
  }

  // The kd-tree metric is multiplied by one common positive scale. Clamp the
  // exponent used by multiplication so both extremely tiny and huge finite
  // coordinate ranges remain in the representable scaled range.
  int factor_exponent = -scale_exponent;
  factor_exponent = std::clamp(factor_exponent, -1022, 1022);
  const double scale_factor = std::ldexp(1.0, factor_exponent);

  KdTree tree(groups, options.leaf_size, scale_factor,
              result.stats.leaf_distance_evaluations,
              result.stats.kd_node_visits,
              result.stats.same_component_skips);

  Dsu dsu(unique_count);
  std::vector<u32> labels(unique_count);
  std::vector<u32> best_i(unique_count, kInvalid);
  std::vector<u32> best_j(unique_count, kInvalid);
  std::vector<double> best_d2(unique_count, kInfinity);
  std::vector<CompressedEdge> tree_edges;
  tree_edges.reserve(unique_count - 1);

  while (dsu.components() > 1) {
    ++result.stats.boruvka_rounds;
    const u32 component_count = dsu.components();

    for (u32 i = 0; i < unique_count; ++i) {
      labels[i] = dsu.find(i);
    }
    tree.prepare_labels(labels);
    std::fill(best_i.begin(), best_i.end(), kInvalid);
    std::fill(best_j.begin(), best_j.end(), kInvalid);
    std::fill(best_d2.begin(), best_d2.end(), kInfinity);

    if (component_count <= 128) {
      std::vector<u32> root_to_color(unique_count, kInvalid);
      std::vector<u32> color_root;
      color_root.reserve(component_count);
      for (u32 i = 0; i < unique_count; ++i) {
        if (labels[i] == i) {
          root_to_color[i] = static_cast<u32>(color_root.size());
          color_root.push_back(i);
        }
      }

      std::vector<u32> colors(unique_count);
      for (u32 i = 0; i < unique_count; ++i) {
        colors[i] = root_to_color[labels[i]];
      }

      const u32 mask_words = (component_count + 63) / 64;
      const std::vector<u64> color_masks =
          tree.build_color_masks(colors, component_count);
      result.stats.nearest_external_queries +=
          static_cast<u64>(component_count) * (component_count - 1) / 2;

      for (u32 color_a = 0; color_a < component_count; ++color_a) {
        for (u32 color_b = color_a + 1; color_b < component_count;
             ++color_b) {
          const ClosestPairResult closest = tree.closest_root_color_pair(
              color_a, color_b, color_masks, colors, mask_words);
          const u32 root_a = color_root[color_a];
          const u32 root_b = color_root[color_b];
          if (closest.a == kInvalid || closest.b == kInvalid) {
            throw std::runtime_error(
                "emst::compute_emst: internal closest-pair search failed");
          }
          if (closest.scaled_distance_squared < best_d2[root_a]) {
            best_d2[root_a] = closest.scaled_distance_squared;
            best_i[root_a] = closest.a;
            best_j[root_a] = closest.b;
          }
          if (closest.scaled_distance_squared < best_d2[root_b]) {
            best_d2[root_b] = closest.scaled_distance_squared;
            best_i[root_b] = closest.b;
            best_j[root_b] = closest.a;
          }
        }
      }
    } else {
      for (u32 i = 0; i < unique_count; ++i) {
        ++result.stats.nearest_external_queries;
        const NearestResult nearest =
            tree.nearest_external(i, labels[i], labels);
        const u32 root = labels[i];
        if (nearest.point != kInvalid &&
            nearest.scaled_distance_squared < best_d2[root]) {
          best_d2[root] = nearest.scaled_distance_squared;
          best_i[root] = i;
          best_j[root] = nearest.point;
        }
      }
    }

    for (u32 root = 0; root < unique_count; ++root) {
      if (labels[root] != root || best_j[root] == kInvalid) {
        continue;
      }
      const u32 a = best_i[root];
      const u32 b = best_j[root];
      if (dsu.unite(a, b)) {
        tree_edges.push_back({a, b});
      }
    }
  }

  for (const CompressedEdge& edge : tree_edges) {
    const u32 representative_a = order[groups[edge.a].order_start];
    const u32 representative_b = order[groups[edge.b].order_start];
    const double weight =
        robust_distance(points[representative_a], points[representative_b]);
    result.edges.push_back({representative_a, representative_b, weight});
  }

  finalize_edges(result.edges, options.sort_edges, result.total_weight);
  return result;
}

}  // namespace

Result compute_emst(const Point3* points, std::size_t count,
                    const Options& options) {
  return compute_impl(points, count, options);
}

Result compute_emst(std::span<const Point3> points, const Options& options) {
  return compute_emst(points.data(), points.size(), options);
}

Result compute_emst(const double* xyz, std::size_t count,
                    const Options& options) {
  if (count == 0) {
    return {};
  }
  if (xyz == nullptr) {
    throw std::invalid_argument("emst::compute_emst: xyz must not be null");
  }
  std::vector<Point3> points(count);
  for (std::size_t i = 0; i < count; ++i) {
    points[i] = {xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]};
  }
  return compute_emst(points.data(), count, options);
}

Result compute_emst(const std::vector<Point3>& points,
                    const Options& options) {
  return compute_emst(points.data(), points.size(), options);
}

Result compute_emst(const std::vector<double>& xyz,
                    const Options& options) {
  if (xyz.size() % 3 != 0) {
    throw std::invalid_argument(
        "emst::compute_emst: xyz size must be a multiple of three");
  }
  return compute_emst(xyz.data(), xyz.size() / 3, options);
}

}  // namespace emst
