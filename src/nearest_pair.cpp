#include "nearest_pair.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <queue>
#include <utility>
#include <vector>

namespace nearest_pair {

bool is_finite_point(const Point& point) noexcept {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

bool is_valid_rectangle(const Rectangle& rectangle) noexcept {
    return std::isfinite(rectangle.xmin) && std::isfinite(rectangle.ymin) &&
           std::isfinite(rectangle.xmax) && std::isfinite(rectangle.ymax) &&
           rectangle.xmin <= rectangle.xmax && rectangle.ymin <= rectangle.ymax;
}

void validate_points(std::span<const Point> points) {
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (!is_finite_point(points[i])) {
            throw InvalidInput("nearest_pair: point at index " + std::to_string(i) +
                               " contains a non-finite coordinate");
        }
    }
}

void validate_rectangle(const Rectangle& rectangle) {
    if (!is_valid_rectangle(rectangle)) {
        throw InvalidRectangle(
            "nearest_pair: rectangle bounds must all be finite and satisfy "
            "xmin <= xmax and ymin <= ymax");
    }
}

long double precise_squared_distance(const Point& lhs, const Point& rhs) noexcept {
    const long double dx = static_cast<long double>(lhs.x) - static_cast<long double>(rhs.x);
    const long double dy = static_cast<long double>(lhs.y) - static_cast<long double>(rhs.y);
    return dx * dx + dy * dy;
}

double safe_squared_distance(const Point& lhs, const Point& rhs) noexcept {
    const long double distance_sq = precise_squared_distance(lhs, rhs);
    if (std::isfinite(distance_sq) &&
        distance_sq <= static_cast<long double>(std::numeric_limits<double>::max())) {
        return static_cast<double>(distance_sq);
    }
    return std::numeric_limits<double>::infinity();
}

namespace {

PairResult make_pair_result(long double distance_sq, std::size_t first, std::size_t second) {
    if (first > second) {
        std::swap(first, second);
    }
    PairResult result;
    result.distance_sq_precise = distance_sq;
    if (std::isfinite(distance_sq) &&
        distance_sq <= static_cast<long double>(std::numeric_limits<double>::max())) {
        result.distance_sq = static_cast<double>(distance_sq);
    } else {
        result.distance_sq = std::numeric_limits<double>::infinity();
    }
    result.first = first;
    result.second = second;
    return result;
}

bool pair_result_less(const PairResult& lhs, const PairResult& rhs) {
    if (lhs.distance_sq_precise != rhs.distance_sq_precise) {
        return lhs.distance_sq_precise < rhs.distance_sq_precise;
    }
    if (lhs.first != rhs.first) {
        return lhs.first < rhs.first;
    }
    return lhs.second < rhs.second;
}

bool point_xy_less(const std::vector<Point>& points, std::uint32_t lhs_id,
                  std::uint32_t rhs_id) {
    const Point& lhs = points[lhs_id];
    const Point& rhs = points[rhs_id];
    if (lhs.x < rhs.x) return true;
    if (rhs.x < lhs.x) return false;
    if (lhs.y < rhs.y) return true;
    if (rhs.y < lhs.y) return false;
    return lhs_id < rhs_id;
}

bool same_coordinates(const Point& lhs, const Point& rhs) {
    return lhs.x == rhs.x && lhs.y == rhs.y;
}

bool point_in_rectangle(const Point& point, const Rectangle& rectangle) {
    return point.x >= rectangle.xmin && point.x <= rectangle.xmax &&
           point.y >= rectangle.ymin && point.y <= rectangle.ymax;
}

struct KdNode {
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
    std::uint32_t left = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t right = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t start = 0;
    std::uint32_t count = 0;
};

class PointKdTree {
public:
    PointKdTree(const std::vector<Point>& points, std::uint32_t leaf_size)
        : points_(points), order_(points.size()), leaf_size_(leaf_size) {
        std::iota(order_.begin(), order_.end(), std::uint32_t{0});
        if (!points_.empty()) {
            nodes_.reserve(4 * ((points_.size() + leaf_size_ - 1) / leaf_size_) + 16);
            root_ = build(0, static_cast<std::uint32_t>(points_.size()));
        }
    }

    std::uint32_t root() const noexcept { return root_; }
    std::size_t size() const noexcept { return points_.size(); }
    const std::vector<KdNode>& nodes() const noexcept { return nodes_; }
    const std::vector<std::uint32_t>& ids() const noexcept { return order_; }
    const Point& point_for_id(std::uint32_t point_id) const {
        return points_[point_id];
    }

    std::size_t memory_bytes() const noexcept {
        return order_.capacity() * sizeof(std::uint32_t) +
               nodes_.capacity() * sizeof(KdNode);
    }

    void collect(std::uint32_t node_id, const Rectangle& rectangle,
                 std::vector<std::uint32_t>& output) const {
        if (node_id == std::numeric_limits<std::uint32_t>::max()) {
            return;
        }
        const KdNode& node = nodes_[node_id];
        if (node.max_x < rectangle.xmin || node.min_x > rectangle.xmax ||
            node.max_y < rectangle.ymin || node.min_y > rectangle.ymax) {
            return;
        }

        if (node.left == std::numeric_limits<std::uint32_t>::max()) {
            const std::uint32_t end = node.start + node.count;
            for (std::uint32_t index = node.start; index < end; ++index) {
                const std::uint32_t point_id = order_[index];
                if (point_in_rectangle(points_[point_id], rectangle)) {
                    output.push_back(point_id);
                }
            }
            return;
        }

        collect(node.left, rectangle, output);
        collect(node.right, rectangle, output);
    }

private:
    std::uint32_t build(std::uint32_t left, std::uint32_t right) {
        const std::uint32_t node_id = static_cast<std::uint32_t>(nodes_.size());
        nodes_.push_back(KdNode{});

        KdNode& node = nodes_[node_id];
        node.start = left;
        node.count = right - left;

        node.min_x = node.max_x = points_[order_[left]].x;
        node.min_y = node.max_y = points_[order_[left]].y;
        for (std::uint32_t index = left + 1; index < right; ++index) {
            const Point& point = points_[order_[index]];
            node.min_x = std::min(node.min_x, point.x);
            node.max_x = std::max(node.max_x, point.x);
            node.min_y = std::min(node.min_y, point.y);
            node.max_y = std::max(node.max_y, point.y);
        }

        if (node.count <= leaf_size_) {
            return node_id;
        }

        const double x_span = node.max_x - node.min_x;
        const double y_span = node.max_y - node.min_y;
        const std::uint32_t middle = left + node.count / 2;

        if (x_span >= y_span) {
            std::nth_element(order_.begin() + left, order_.begin() + middle,
                             order_.begin() + right,
                             [&](std::uint32_t lhs, std::uint32_t rhs) {
                                 return point_xy_less(points_, lhs, rhs);
                             });
        } else {
            std::nth_element(order_.begin() + left, order_.begin() + middle,
                             order_.begin() + right,
                             [&](std::uint32_t lhs, std::uint32_t rhs) {
                                 const Point& lp = points_[lhs];
                                 const Point& rp = points_[rhs];
                                 if (lp.y < rp.y) return true;
                                 if (rp.y < lp.y) return false;
                                 if (lp.x < rp.x) return true;
                                 if (rp.x < lp.x) return false;
                                 return lhs < rhs;
                             });
        }

        const std::uint32_t left_child = build(left, middle);
        const std::uint32_t right_child = build(middle, right);
        nodes_[node_id].left = left_child;
        nodes_[node_id].right = right_child;
        return node_id;
    }

    const std::vector<Point>& points_;
    std::vector<std::uint32_t> order_;
    std::vector<KdNode> nodes_;
    std::uint32_t leaf_size_;
    std::uint32_t root_ = std::numeric_limits<std::uint32_t>::max();
};

long double box_lower_bound_sq(const KdNode& lhs, const KdNode& rhs) {
    long double dx = 0.0L;
    long double dy = 0.0L;

    if (lhs.max_x < rhs.min_x) {
        dx = static_cast<long double>(rhs.min_x) - static_cast<long double>(lhs.max_x);
    } else if (rhs.max_x < lhs.min_x) {
        dx = static_cast<long double>(lhs.min_x) - static_cast<long double>(rhs.max_x);
    }

    if (lhs.max_y < rhs.min_y) {
        dy = static_cast<long double>(rhs.min_y) - static_cast<long double>(lhs.max_y);
    } else if (rhs.max_y < lhs.min_y) {
        dy = static_cast<long double>(lhs.min_y) - static_cast<long double>(rhs.max_y);
    }

    const long double value = dx * dx + dy * dy;
    if (!std::isfinite(value)) {
        return std::numeric_limits<long double>::infinity();
    }

    // A conservative rounding margin. The value is only used as a pruning key.
    const long double epsilon = std::numeric_limits<long double>::epsilon();
    return value * (1.0L - 1024.0L * epsilon);
}

void set_active_bit(std::vector<std::uint64_t>& bits, std::uint32_t rank) {
    bits[rank >> 6] |= std::uint64_t{1} << (rank & 63U);
}

void clear_active_bit(std::vector<std::uint64_t>& bits, std::uint32_t rank) {
    bits[rank >> 6] &= ~(std::uint64_t{1} << (rank & 63U));
}

double query_candidate_squared(const QueryCandidate& lhs, const QueryCandidate& rhs) noexcept {
    const double delta_x = lhs.x - rhs.x;
    const double delta_y = lhs.y - rhs.y;
    return std::fma(delta_x, delta_x, delta_y * delta_y);
}

std::optional<PairResult> brute_query_candidates(
    const std::vector<QueryCandidate>& candidates) {
    if (candidates.size() < 2) return std::nullopt;

    double best_sq = std::numeric_limits<double>::infinity();
    std::size_t best_first = 0;
    std::size_t best_second = 1;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        for (std::size_t j = i + 1; j < candidates.size(); ++j) {
            const double distance_sq = query_candidate_squared(candidates[i], candidates[j]);
            if (distance_sq < best_sq) {
                best_sq = distance_sq;
                best_first = candidates[i].id;
                best_second = candidates[j].id;
            }
        }
    }
    return make_pair_result(static_cast<long double>(best_sq), best_first, best_second);
}

// Candidates must already be sorted by (x, y, id). The active y-order bits make
// insertion/removal O(1) and neighbor enumeration proportional to the constant
// packing neighborhood after a tight best distance is known.
std::optional<PairResult> sweep_candidates(const std::vector<QueryCandidate>& candidates,
                                         QueryContext& scratch) {
    const std::size_t count = candidates.size();
    if (count < 2) {
        return std::nullopt;
    }

    scratch.y_order.resize(count);
    std::iota(scratch.y_order.begin(), scratch.y_order.end(), std::uint32_t{0});
    std::sort(scratch.y_order.begin(), scratch.y_order.end(),
              [&](std::uint32_t position_a, std::uint32_t position_b) {
                  const QueryCandidate& point_a = candidates[position_a];
                  const QueryCandidate& point_b = candidates[position_b];
                  if (point_a.y < point_b.y) return true;
                  if (point_b.y < point_a.y) return false;
                  if (point_a.x < point_b.x) return true;
                  if (point_b.x < point_a.x) return false;
                  return position_a < position_b;
              });

    scratch.y_rank.resize(count);
    for (std::uint32_t rank = 0; rank < count; ++rank) {
        scratch.y_rank[scratch.y_order[rank]] = rank;
    }
    scratch.active_bits.assign((count + 63U) / 64U, 0);

    set_active_bit(scratch.active_bits, scratch.y_rank[0]);
    set_active_bit(scratch.active_bits, scratch.y_rank[1]);

    double best_sq = query_candidate_squared(candidates[0], candidates[1]);
    std::size_t best_first = candidates[0].id;
    std::size_t best_second = candidates[1].id;
    if (best_sq == 0.0) {
        return make_pair_result(static_cast<long double>(best_sq), best_first, best_second);
    }

    const double epsilon = std::numeric_limits<double>::epsilon();
    std::size_t removed_positions = 0;

    for (std::size_t position = 2; position < count; ++position) {
        const QueryCandidate& current = candidates[position];
        const std::uint32_t current_id = current.id;
        const double current_x = current.x;
        const double current_y = current.y;

        if (std::isfinite(best_sq)) {
            while (removed_positions < position) {
                const std::uint32_t removed_position =
                    static_cast<std::uint32_t>(removed_positions);
                const QueryCandidate& old = candidates[removed_position];
                const double delta_x = current_x - old.x;
                if (delta_x * delta_x >= best_sq) {
                    clear_active_bit(scratch.active_bits,
                                     scratch.y_rank[removed_position]);
                    ++removed_positions;
                } else {
                    break;
                }
            }

            const double radius = std::sqrt(best_sq);
            const double scale = std::max(std::fabs(current_y), radius);
            const double margin = 128.0 * epsilon * scale;
            const double y_low = current_y - radius - margin;
            const double y_high = current_y + radius + margin;

            const std::size_t low_rank = static_cast<std::size_t>(std::lower_bound(
                scratch.y_order.begin(), scratch.y_order.end(), y_low,
                [&](std::uint32_t position, double value) {
                    return candidates[position].y < value;
                }) - scratch.y_order.begin());

            const std::size_t high_rank = static_cast<std::size_t>(std::upper_bound(
                scratch.y_order.begin(), scratch.y_order.end(), y_high,
                [&](double value, std::uint32_t position) {
                    return value < candidates[position].y;
                }) - scratch.y_order.begin());

            if (low_rank < high_rank) {
                const std::size_t first_word = low_rank >> 6;
                const std::size_t last_word = (high_rank - 1) >> 6;
                for (std::size_t word = first_word; word <= last_word; ++word) {
                    std::uint64_t mask = ~std::uint64_t{0};
                    if (word == first_word && (low_rank & 63U) != 0) {
                        mask &= ~(std::uint64_t{0} << (low_rank & 63U));
                    }
                    if (word == last_word && (high_rank & 63U) != 0) {
                        mask &= (std::uint64_t{1} << (high_rank & 63U)) - 1;
                    }

                    std::uint64_t bits = scratch.active_bits[word] & mask;
                    while (bits != 0) {
                        const int bit = static_cast<int>(std::countr_zero(bits));
                        const std::size_t rank = (word << 6) + static_cast<unsigned>(bit);
                        const std::uint32_t candidate_position = scratch.y_order[rank];
                        const QueryCandidate& neighbor = candidates[candidate_position];
                        const std::uint32_t candidate_id = neighbor.id;
                        const double candidate_sq =
                            query_candidate_squared(current, neighbor);
                        if (candidate_sq < best_sq) {
                            best_sq = candidate_sq;
                            best_first = current_id;
                            best_second = candidate_id;
                            if (best_sq == 0.0) {
                                return make_pair_result(static_cast<long double>(best_sq),
                                                        best_first, best_second);
                            }
                        }
                        bits &= bits - 1;
                    }
                }
            }
        }

        set_active_bit(scratch.active_bits, scratch.y_rank[static_cast<std::uint32_t>(position)]);
    }

    return make_pair_result(static_cast<long double>(best_sq), best_first, best_second);
}

struct DuplicateSite {
    double x;
    double y;
    std::uint32_t first_id;
    std::uint32_t second_id;
};

struct TopCandidate {
    long double distance_sq;
    std::size_t first;
    std::size_t second;
};

struct TopCandidateWorse {
    static bool better(const TopCandidate& lhs, const TopCandidate& rhs) {
        if (lhs.distance_sq < rhs.distance_sq) return true;
        if (rhs.distance_sq < lhs.distance_sq) return false;
        if (lhs.first != rhs.first) return lhs.first < rhs.first;
        return lhs.second < rhs.second;
    }

    bool operator()(const TopCandidate& lhs, const TopCandidate& rhs) const {
        return better(lhs, rhs);
    }
};

struct NodePairTask {
    long double lower_bound_sq;
    std::uint32_t left_node;
    std::uint32_t right_node;
};

struct NodePairTaskMin {
    bool operator()(const NodePairTask& lhs, const NodePairTask& rhs) const {
        return lhs.lower_bound_sq > rhs.lower_bound_sq;
    }
};

std::vector<PairResult> compute_top_k(const PointKdTree& tree, std::size_t k) {
    std::vector<PairResult> results;
    if (k == 0 || tree.size() < 2) {
        return results;
    }

    std::priority_queue<TopCandidate, std::vector<TopCandidate>, TopCandidateWorse> best;
    std::priority_queue<NodePairTask, std::vector<NodePairTask>, NodePairTaskMin> tasks;

    const std::uint32_t root = tree.root();
    tasks.push({box_lower_bound_sq(tree.nodes()[root], tree.nodes()[root]), root, root});
    const long double epsilon = std::numeric_limits<long double>::epsilon();

    auto consider = [&](std::uint32_t first_id, std::uint32_t second_id) {
        if (first_id == second_id) return;
        if (first_id > second_id) std::swap(first_id, second_id);
        const Point& first_point = tree.point_for_id(first_id);
        const Point& second_point = tree.point_for_id(second_id);
        const long double distance_sq = precise_squared_distance(first_point, second_point);
        TopCandidate candidate{distance_sq, first_id, second_id};
        if (best.size() < k) {
            best.push(candidate);
        } else if (TopCandidateWorse::better(candidate, best.top())) {
            best.pop();
            best.push(candidate);
        }
    };

    auto push_task = [&](std::uint32_t left_node, std::uint32_t right_node) {
        tasks.push({box_lower_bound_sq(tree.nodes()[left_node], tree.nodes()[right_node]),
                    left_node, right_node});
    };

    const auto invalid = std::numeric_limits<std::uint32_t>::max();
    while (!tasks.empty()) {
        const NodePairTask task = tasks.top();
        tasks.pop();

        if (best.size() >= k) {
            const TopCandidate& worst = best.top();
            const long double relative_margin = 1024.0L * epsilon * worst.distance_sq;
            if (task.lower_bound_sq > worst.distance_sq + relative_margin) {
                continue;
            }
        }

        const KdNode& left = tree.nodes()[task.left_node];
        const KdNode& right = tree.nodes()[task.right_node];
        const bool left_leaf = left.left == invalid;
        const bool right_leaf = right.left == invalid;

        if (left_leaf && right_leaf) {
            if (task.left_node == task.right_node) {
                for (std::uint32_t i = left.start; i < left.start + left.count; ++i) {
                    for (std::uint32_t j = i + 1; j < left.start + left.count; ++j) {
                        consider(tree.ids()[i], tree.ids()[j]);
                    }
                }
            } else {
                for (std::uint32_t i = left.start; i < left.start + left.count; ++i) {
                    for (std::uint32_t j = right.start; j < right.start + right.count; ++j) {
                        consider(tree.ids()[i], tree.ids()[j]);
                    }
                }
            }
        } else if (left_leaf) {
            push_task(task.left_node, right.left);
            push_task(task.left_node, right.right);
        } else if (right_leaf) {
            push_task(left.left, task.right_node);
            push_task(left.right, task.right_node);
        } else if (task.left_node == task.right_node) {
            push_task(left.left, left.left);
            push_task(left.left, left.right);
            push_task(left.right, left.right);
        } else {
            push_task(left.left, right.left);
            push_task(left.left, right.right);
            push_task(left.right, right.left);
            push_task(left.right, right.right);
        }
    }

    results.reserve(best.size());
    while (!best.empty()) {
        const TopCandidate candidate = best.top();
        best.pop();
        results.push_back(make_pair_result(candidate.distance_sq, candidate.first,
                                           candidate.second));
    }
    std::sort(results.begin(), results.end(), pair_result_less);
    return results;
}

}  // namespace

struct Engine::Impl {
    std::vector<Point> points;
    std::vector<Point> duplicate_points;
    std::vector<DuplicateSite> duplicates;
    std::vector<std::uint32_t> xy_order;
    std::unique_ptr<PointKdTree> kd;
    std::unique_ptr<PointKdTree> duplicate_kd;
    QueryContext global_context;
    std::optional<PairResult> global_best;

    explicit Impl(std::span<const Point> input) : points(input.begin(), input.end()) {
        xy_order.resize(points.size());
        std::iota(xy_order.begin(), xy_order.end(), std::uint32_t{0});
        std::sort(xy_order.begin(), xy_order.end(), [&](std::uint32_t lhs,
                                                        std::uint32_t rhs) {
            return point_xy_less(points, lhs, rhs);
        });

        for (std::size_t begin = 0; begin < xy_order.size();) {
            std::size_t end = begin + 1;
            while (end < xy_order.size() &&
                   same_coordinates(points[xy_order[begin]], points[xy_order[end]])) {
                ++end;
            }
            if (end - begin >= 2) {
                const Point& coordinate = points[xy_order[begin]];
                DuplicateSite site{coordinate.x, coordinate.y,
                                    static_cast<std::uint32_t>(xy_order[begin]),
                                    static_cast<std::uint32_t>(xy_order[begin + 1])};
                duplicates.push_back(site);
                duplicate_points.push_back({coordinate.x, coordinate.y});
            }
            begin = end;
        }

        constexpr std::uint32_t leaf_size = 16;
        kd = std::make_unique<PointKdTree>(points, leaf_size);
        duplicate_kd = std::make_unique<PointKdTree>(duplicate_points, leaf_size);

        if (points.size() >= 2) {
            if (!duplicates.empty()) {
                global_best = make_pair_result(0.0L, duplicates.front().first_id,
                                               duplicates.front().second_id);
            } else {
                global_context.candidates.reserve(points.size());
                for (std::uint32_t point_id : xy_order) {
                    const Point& point = points[point_id];
                    global_context.candidates.push_back(
                        {point.x, point.y, point_id});
                }
                global_best = sweep_candidates(global_context.candidates, global_context);
            }
        }
    }

    std::size_t memory_bytes() const {
        std::size_t total = sizeof(*this);
        total += points.capacity() * sizeof(Point);
        total += duplicate_points.capacity() * sizeof(Point);
        total += duplicates.capacity() * sizeof(DuplicateSite);
        total += xy_order.capacity() * sizeof(std::uint32_t);
        if (kd) total += kd->memory_bytes();
        if (duplicate_kd) total += duplicate_kd->memory_bytes();
        total += global_context.candidate_ids.capacity() * sizeof(std::uint32_t);
        total += global_context.candidates.capacity() * sizeof(QueryCandidate);
        total += global_context.y_order.capacity() * sizeof(std::uint32_t);
        total += global_context.y_rank.capacity() * sizeof(std::uint32_t);
        total += global_context.active_bits.capacity() * sizeof(std::uint64_t);
        return total;
    }
};

Engine::Engine(std::span<const Point> points) {
    validate_points(points);
    impl_ = std::make_unique<Impl>(points);
}

Engine::~Engine() = default;

std::size_t Engine::size() const noexcept { return impl_->points.size(); }

std::size_t Engine::memory_bytes() const noexcept { return impl_->memory_bytes(); }

std::optional<PairResult> Engine::nearest() const { return impl_->global_best; }

std::optional<PairResult> Engine::nearest_in_rectangle(const Rectangle& rectangle) const {
    QueryContext context;
    return nearest_in_rectangle(rectangle, context);
}

std::optional<PairResult> Engine::nearest_in_rectangle(
    const Rectangle& rectangle, QueryContext& context) const {
    validate_rectangle(rectangle);
    if (impl_->points.size() < 2) {
        return std::nullopt;
    }

    context.candidate_ids.clear();
    impl_->duplicate_kd->collect(impl_->duplicate_kd->root(), rectangle,
                                 context.candidate_ids);
    if (!context.candidate_ids.empty()) {
        const DuplicateSite& site = impl_->duplicates[context.candidate_ids.front()];
        return make_pair_result(0.0L, site.first_id, site.second_id);
    }

    context.candidate_ids.clear();
    impl_->kd->collect(impl_->kd->root(), rectangle, context.candidate_ids);
    if (context.candidate_ids.size() < 2) {
        return std::nullopt;
    }

    context.candidates.resize(context.candidate_ids.size());
    for (std::size_t i = 0; i < context.candidate_ids.size(); ++i) {
        const std::uint32_t point_id = context.candidate_ids[i];
        const Point& point = impl_->points[point_id];
        context.candidates[i] = {point.x, point.y, point_id};
    }

    constexpr std::size_t brute_candidate_limit = 400;
    if (context.candidates.size() <= brute_candidate_limit) {
        return brute_query_candidates(context.candidates);
    }

    std::sort(context.candidates.begin(), context.candidates.end(),
              [](const QueryCandidate& lhs, const QueryCandidate& rhs) {
                  if (lhs.x < rhs.x) return true;
                  if (rhs.x < lhs.x) return false;
                  if (lhs.y < rhs.y) return true;
                  if (rhs.y < lhs.y) return false;
                  return lhs.id < rhs.id;
              });
    return sweep_candidates(context.candidates, context);
}

std::vector<PairResult> Engine::top_k(std::size_t k) const {
    if (k == 0 || impl_->points.size() < 2) {
        return {};
    }
    return compute_top_k(*impl_->kd, k);
}

std::optional<PairResult> find_nearest(std::span<const Point> points) {
    Engine engine(points);
    return engine.nearest();
}

std::optional<PairResult> find_nearest_in_rectangle(std::span<const Point> points,
                                                    const Rectangle& rectangle) {
    Engine engine(points);
    return engine.nearest_in_rectangle(rectangle);
}

std::vector<PairResult> find_top_k(std::span<const Point> points, std::size_t k) {
    Engine engine(points);
    return engine.top_k(k);
}

std::optional<PairResult> brute_nearest(std::span<const Point> points) {
    validate_points(points);
    if (points.size() < 2) return std::nullopt;

    long double best_sq = std::numeric_limits<long double>::infinity();
    std::size_t first = 0;
    std::size_t second = 1;
    for (std::size_t i = 0; i < points.size(); ++i) {
        for (std::size_t j = i + 1; j < points.size(); ++j) {
            const long double distance_sq = precise_squared_distance(points[i], points[j]);
            if (distance_sq < best_sq) {
                best_sq = distance_sq;
                first = i;
                second = j;
            }
        }
    }
    return make_pair_result(best_sq, first, second);
}

std::optional<PairResult> brute_nearest_in_rectangle(
    std::span<const Point> points, const Rectangle& rectangle) {
    validate_points(points);
    validate_rectangle(rectangle);
    if (points.size() < 2) return std::nullopt;

    std::vector<std::size_t> inside;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (!point_in_rectangle(points[i], rectangle)) continue;
        inside.push_back(i);
    }
    if (inside.size() < 2) return std::nullopt;

    long double best_sq = std::numeric_limits<long double>::infinity();
    std::size_t first = inside[0];
    std::size_t second = inside[1];
    for (std::size_t a = 0; a < inside.size(); ++a) {
        for (std::size_t b = a + 1; b < inside.size(); ++b) {
            const std::size_t i = inside[a];
            const std::size_t j = inside[b];
            const long double distance_sq = precise_squared_distance(points[i], points[j]);
            if (distance_sq < best_sq) {
                best_sq = distance_sq;
                first = i;
                second = j;
            }
        }
    }
    return make_pair_result(best_sq, first, second);
}

std::vector<PairResult> brute_top_k(std::span<const Point> points, std::size_t k) {
    validate_points(points);
    std::vector<PairResult> all;
    if (k == 0 || points.size() < 2) return all;

    all.reserve(std::min(k, points.size() * (points.size() - 1) / 2));
    for (std::size_t i = 0; i < points.size(); ++i) {
        for (std::size_t j = i + 1; j < points.size(); ++j) {
            all.push_back(make_pair_result(precise_squared_distance(points[i], points[j]),
                                           i, j));
        }
    }
    std::sort(all.begin(), all.end(), pair_result_less);
    if (all.size() > k) all.resize(k);
    return all;
}

}  // namespace nearest_pair
