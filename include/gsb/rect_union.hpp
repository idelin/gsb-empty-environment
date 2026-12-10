#pragma once

#include "gsb/wide_int.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gsb {

using Coord = std::int32_t;

struct Rect {
    Coord x0 = 0;
    Coord y0 = 0;
    Coord x1 = 0;
    Coord y1 = 0;
};

enum class ErrorCode {
    InvalidRectangle,
    InvalidWindow,
    CoordinateOutOfRange,
};

struct GeometryError {
    ErrorCode code = ErrorCode::InvalidRectangle;
    std::size_t index = 0;
    std::string message;
};

struct UnionMetrics {
    Exact128 area;
    Exact128 vertical_perimeter;
    Exact128 horizontal_perimeter;

    Exact128 perimeter() const noexcept {
        return vertical_perimeter + horizontal_perimeter;
    }

    std::uint64_t rectangle_count = 0;
    std::uint64_t x_event_groups = 0;
    std::uint64_t y_event_groups = 0;
};

struct UnionResult {
    bool ok = false;
    GeometryError error;
    UnionMetrics metrics;
};

struct WindowMetrics {
    std::size_t start = 0;
    std::size_t finish = 0;
    UnionMetrics metrics;
};

bool is_valid_rectangle(const Rect& rect) noexcept;

UnionResult calculate_union(std::vector<Rect> rects);
UnionResult calculate_union(std::span<const Rect> rects);

std::vector<WindowMetrics> sliding_windows(
    std::span<const Rect> rects,
    std::size_t window_size,
    std::size_t step);

}  // namespace gsb
