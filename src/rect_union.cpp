#include "gsb/rect_union.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

namespace gsb {
namespace {

constexpr std::int64_t kNoKey = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kCoordinateLimit = 1'000'000'000LL;

GeometryError make_error(ErrorCode code, std::size_t index, std::string message) {
    return GeometryError{code, index, std::move(message)};
}

class CompactCoverageTree {
public:
    explicit CompactCoverageTree(const std::vector<Coord>& coordinates)
        : coordinates_(coordinates),
          leaf_count_(coordinates.size() >= 2U
                           ? static_cast<std::uint32_t>(coordinates.size() - 1U)
                           : 0U) {
        leaf_cover_.assign(leaf_count_, 0);
        if (leaf_count_ >= 2U) {
            internal_cover_.assign(leaf_count_ - 1U, 0);
            internal_length_.assign(leaf_count_ - 1U, 0);
        }
    }

    void update(std::uint32_t left_rank, std::uint32_t right_rank, int delta) {
        if (leaf_count_ == 0U) {
            return;
        }
        if (leaf_count_ == 1U) {
            leaf_cover_[0] += delta;
            return;
        }
        update_internal(0, 0, leaf_count_, left_rank, right_rank, delta);
    }

    std::int64_t root_covered_length() const noexcept {
        if (leaf_count_ == 0U) {
            return 0;
        }
        if (leaf_count_ == 1U) {
            return leaf_cover_[0] > 0
                       ? static_cast<std::int64_t>(coordinates_[1]) - coordinates_[0]
                       : 0;
        }
        return internal_length_[0];
    }

private:
    std::int64_t leaf_length(std::uint32_t leaf) const noexcept {
        if (leaf_cover_[leaf] <= 0) {
            return 0;
        }
        return static_cast<std::int64_t>(coordinates_[leaf + 1U]) -
               static_cast<std::int64_t>(coordinates_[leaf]);
    }

    std::uint32_t right_internal_id(std::uint32_t internal_id,
                                   std::uint32_t left,
                                   std::uint32_t middle) const noexcept {
        const std::uint32_t left_leaves = middle - left;
        return internal_id + 1U + (left_leaves > 1U ? left_leaves - 1U : 0U);
    }

    void recompute_internal(std::uint32_t internal_id,
                           std::uint32_t left,
                           std::uint32_t right) {
        if (internal_cover_[internal_id] > 0) {
            const std::int64_t span =
                static_cast<std::int64_t>(coordinates_[right]) -
                static_cast<std::int64_t>(coordinates_[left]);
            internal_length_[internal_id] = static_cast<std::int32_t>(span);
            return;
        }

        const std::uint32_t middle = left + (right - left) / 2U;
        const std::int64_t left_length =
            (middle - left == 1U) ? leaf_length(left)
                                   : internal_length_[internal_id + 1U];
        const std::uint32_t right_id =
            right_internal_id(internal_id, left, middle);
        const std::int64_t right_length =
            (right - middle == 1U) ? leaf_length(middle)
                                    : internal_length_[right_id];
        internal_length_[internal_id] =
            static_cast<std::int32_t>(left_length + right_length);
    }

    void update_internal(std::uint32_t internal_id,
                         std::uint32_t left,
                         std::uint32_t right,
                         std::uint32_t query_left,
                         std::uint32_t query_right,
                         int delta) {
        if (query_left <= left && right <= query_right) {
            internal_cover_[internal_id] += delta;
            recompute_internal(internal_id, left, right);
            return;
        }

        const std::uint32_t middle = left + (right - left) / 2U;
        if (query_left < middle) {
            if (middle - left == 1U) {
                leaf_cover_[left] += delta;
            } else {
                update_internal(internal_id + 1U, left, middle,
                                query_left, query_right, delta);
            }
        }
        if (query_right > middle) {
            if (right - middle == 1U) {
                leaf_cover_[middle] += delta;
            } else {
                const std::uint32_t right_id =
                    right_internal_id(internal_id, left, middle);
                update_internal(right_id, middle, right,
                                query_left, query_right, delta);
            }
        }
        recompute_internal(internal_id, left, right);
    }

    const std::vector<Coord>& coordinates_;
    std::uint32_t leaf_count_;
    std::vector<std::int32_t> leaf_cover_;
    std::vector<std::int32_t> internal_cover_;
    std::vector<std::int32_t> internal_length_;
};

std::vector<Coord> collect_transverse_coordinates(const std::vector<Rect>& rects,
                                                 bool use_y) {
    std::vector<Coord> coordinates;
    coordinates.reserve(rects.size() * 2U);

    for (const Rect& rect : rects) {
        if (use_y) {
            coordinates.push_back(rect.y0);
            coordinates.push_back(rect.y1);
        } else {
            coordinates.push_back(rect.x0);
            coordinates.push_back(rect.x1);
        }
    }

    std::sort(coordinates.begin(), coordinates.end());
    coordinates.erase(std::unique(coordinates.begin(), coordinates.end()),
                      coordinates.end());
    return coordinates;
}

void map_transverse_ranks(std::vector<Rect>& rects,
                         const std::vector<Coord>& coordinates,
                         bool use_y) {
    for (Rect& rect : rects) {
        if (use_y) {
            rect.y0 = static_cast<Coord>(
                std::lower_bound(coordinates.begin(), coordinates.end(), rect.y0) -
                coordinates.begin());
            rect.y1 = static_cast<Coord>(
                std::lower_bound(coordinates.begin(), coordinates.end(), rect.y1) -
                coordinates.begin());
        } else {
            rect.x0 = static_cast<Coord>(
                std::lower_bound(coordinates.begin(), coordinates.end(), rect.x0) -
                coordinates.begin());
            rect.x1 = static_cast<Coord>(
                std::lower_bound(coordinates.begin(), coordinates.end(), rect.x1) -
                coordinates.begin());
        }
    }
}

void add_perimeter_change(Exact128& perimeter,
                         std::int64_t before,
                         std::int64_t after) {
    const std::int64_t change = after >= before ? after - before : before - after;
    perimeter += Exact128(static_cast<std::uint64_t>(change));
}

void run_x_sweep(std::vector<Rect>& rects,
                 Exact128& area,
                 Exact128& vertical_perimeter,
                 std::uint64_t& group_count) {
    std::vector<Coord> y_coordinates = collect_transverse_coordinates(rects, true);
    map_transverse_ranks(rects, y_coordinates, true);

    std::sort(rects.begin(), rects.end(), [](const Rect& lhs, const Rect& rhs) {
        return lhs.x0 < rhs.x0;
    });

    std::vector<std::uint32_t> end_order(rects.size());
    std::iota(end_order.begin(), end_order.end(), 0U);
    std::sort(end_order.begin(), end_order.end(),
              [&rects](std::uint32_t lhs, std::uint32_t rhs) {
                  if (rects[lhs].x1 != rects[rhs].x1) {
                      return rects[lhs].x1 < rects[rhs].x1;
                  }
                  return lhs < rhs;
              });

    CompactCoverageTree tree(y_coordinates);
    std::size_t start_position = 0;
    std::size_t end_position = 0;
    const std::size_t count = rects.size();

    while (start_position < count || end_position < count) {
        const std::int64_t next_start =
            start_position < count ? static_cast<std::int64_t>(rects[start_position].x0)
                                   : kNoKey;
        const std::int64_t next_end =
            end_position < count
                ? static_cast<std::int64_t>(rects[end_order[end_position]].x1)
                : kNoKey;
        const std::int64_t x = std::min(next_start, next_end);
        ++group_count;

        while (start_position < count &&
               static_cast<std::int64_t>(rects[start_position].x0) == x) {
            Rect& rect = rects[start_position++];
            if (rect.y0 < rect.y1) {
                const std::int64_t before = tree.root_covered_length();
                tree.update(static_cast<std::uint32_t>(rect.y0),
                            static_cast<std::uint32_t>(rect.y1), +1);
                add_perimeter_change(vertical_perimeter, before,
                                     tree.root_covered_length());
            }
        }

        while (end_position < count &&
               static_cast<std::int64_t>(rects[end_order[end_position]].x1) == x) {
            const std::uint32_t index = end_order[end_position++];
            Rect& rect = rects[index];
            if (rect.y0 < rect.y1) {
                const std::int64_t before = tree.root_covered_length();
                tree.update(static_cast<std::uint32_t>(rect.y0),
                            static_cast<std::uint32_t>(rect.y1), -1);
                add_perimeter_change(vertical_perimeter, before,
                                     tree.root_covered_length());
            }
        }

        const std::int64_t following_start =
            start_position < count ? static_cast<std::int64_t>(rects[start_position].x0)
                                   : kNoKey;
        const std::int64_t following_end =
            end_position < count
                ? static_cast<std::int64_t>(rects[end_order[end_position]].x1)
                : kNoKey;
        const std::int64_t next_x = std::min(following_start, following_end);

        if (next_x != kNoKey && next_x > x) {
            const std::uint64_t width = static_cast<std::uint64_t>(next_x - x);
            const std::uint64_t y_length =
                static_cast<std::uint64_t>(tree.root_covered_length());
            area += Exact128::product(width, y_length);
        }
    }
}

void run_y_sweep(std::vector<Rect>& rects,
                 Exact128& horizontal_perimeter,
                 std::uint64_t& group_count) {
    std::vector<Coord> x_coordinates = collect_transverse_coordinates(rects, false);
    map_transverse_ranks(rects, x_coordinates, false);

    std::sort(rects.begin(), rects.end(), [](const Rect& lhs, const Rect& rhs) {
        if (lhs.y0 != rhs.y0) {
            return lhs.y0 < rhs.y0;
        }
        if (lhs.x0 != rhs.x0) {
            return lhs.x0 < rhs.x0;
        }
        return lhs.y1 < rhs.y1;
    });

    std::vector<std::uint32_t> end_order(rects.size());
    std::iota(end_order.begin(), end_order.end(), 0U);
    std::sort(end_order.begin(), end_order.end(),
              [&rects](std::uint32_t lhs, std::uint32_t rhs) {
                  if (rects[lhs].y1 != rects[rhs].y1) {
                      return rects[lhs].y1 < rects[rhs].y1;
                  }
                  return lhs < rhs;
              });

    CompactCoverageTree tree(x_coordinates);
    std::size_t start_position = 0;
    std::size_t end_position = 0;
    const std::size_t count = rects.size();

    while (start_position < count || end_position < count) {
        const std::int64_t next_start =
            start_position < count ? static_cast<std::int64_t>(rects[start_position].y0)
                                   : kNoKey;
        const std::int64_t next_end =
            end_position < count
                ? static_cast<std::int64_t>(rects[end_order[end_position]].y1)
                : kNoKey;
        const std::int64_t y = std::min(next_start, next_end);
        ++group_count;

        while (start_position < count &&
               static_cast<std::int64_t>(rects[start_position].y0) == y) {
            Rect& rect = rects[start_position++];
            if (rect.x0 < rect.x1) {
                const std::int64_t before = tree.root_covered_length();
                tree.update(static_cast<std::uint32_t>(rect.x0),
                            static_cast<std::uint32_t>(rect.x1), +1);
                add_perimeter_change(horizontal_perimeter, before,
                                     tree.root_covered_length());
            }
        }

        while (end_position < count &&
               static_cast<std::int64_t>(rects[end_order[end_position]].y1) == y) {
            const std::uint32_t index = end_order[end_position++];
            Rect& rect = rects[index];
            if (rect.x0 < rect.x1) {
                const std::int64_t before = tree.root_covered_length();
                tree.update(static_cast<std::uint32_t>(rect.x0),
                            static_cast<std::uint32_t>(rect.x1), -1);
                add_perimeter_change(horizontal_perimeter, before,
                                     tree.root_covered_length());
            }
        }
    }
}

UnionResult calculate_owned(std::vector<Rect> rects) {
    for (std::size_t index = 0; index < rects.size(); ++index) {
        const Rect& rect = rects[index];
        if (static_cast<std::int64_t>(rect.x0) < -kCoordinateLimit ||
            static_cast<std::int64_t>(rect.x0) > kCoordinateLimit ||
            static_cast<std::int64_t>(rect.y0) < -kCoordinateLimit ||
            static_cast<std::int64_t>(rect.y0) > kCoordinateLimit ||
            static_cast<std::int64_t>(rect.x1) < -kCoordinateLimit ||
            static_cast<std::int64_t>(rect.x1) > kCoordinateLimit ||
            static_cast<std::int64_t>(rect.y1) < -kCoordinateLimit ||
            static_cast<std::int64_t>(rect.y1) > kCoordinateLimit) {
            return UnionResult{
                false,
                make_error(ErrorCode::CoordinateOutOfRange, index,
                           "coordinate is outside [-1000000000, 1000000000]"),
                UnionMetrics{}};
        }
        if (rect.x0 > rect.x1 || rect.y0 > rect.y1) {
            return UnionResult{
                false,
                make_error(ErrorCode::InvalidRectangle, index,
                           "rectangle has reversed coordinates"),
                UnionMetrics{}};
        }
    }

    UnionResult result;
    result.ok = true;
    result.metrics.rectangle_count = static_cast<std::uint64_t>(rects.size());

    if (rects.empty()) {
        return result;
    }

    run_x_sweep(rects, result.metrics.area,
                result.metrics.vertical_perimeter,
                result.metrics.x_event_groups);
    run_y_sweep(rects, result.metrics.horizontal_perimeter,
                result.metrics.y_event_groups);
    return result;
}

}  // namespace

bool is_valid_rectangle(const Rect& rect) noexcept {
    return rect.x0 <= rect.x1 && rect.y0 <= rect.y1;
}

UnionResult calculate_union(std::vector<Rect> rects) {
    return calculate_owned(std::move(rects));
}

UnionResult calculate_union(std::span<const Rect> rects) {
    return calculate_owned(std::vector<Rect>(rects.begin(), rects.end()));
}

std::vector<WindowMetrics> sliding_windows(std::span<const Rect> rects,
                                           std::size_t window_size,
                                           std::size_t step) {
    if (window_size == 0 || step == 0 || window_size > rects.size()) {
        throw std::invalid_argument("sliding window requires positive step and "
                                    "window size no larger than input");
    }

    std::vector<WindowMetrics> windows;
    const std::size_t window_count =
        (rects.size() - window_size) / step + 1U;
    windows.reserve(window_count);

    for (std::size_t start = 0; start + window_size <= rects.size(); start += step) {
        std::vector<Rect> window(rects.begin() + static_cast<std::ptrdiff_t>(start),
                                 rects.begin() +
                                     static_cast<std::ptrdiff_t>(start + window_size));
        UnionResult result = calculate_union(std::move(window));
        if (!result.ok) {
            throw std::runtime_error(result.error.message);
        }
        windows.push_back(WindowMetrics{start, start + window_size, result.metrics});
    }
    return windows;
}

}  // namespace gsb
