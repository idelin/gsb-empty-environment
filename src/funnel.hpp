#pragma once

#include "geometry_core.hpp"

#include <vector>

namespace gsb::funnel {

struct Portal {
    geo::Point left;
    geo::Point right;
};

inline void append_unique(std::vector<geo::Point>& path, const geo::Point& p) {
    if (path.empty() || !geo::same_point(path.back(), p)) path.push_back(p);
}

// Shortest polyline through a ordered triangle corridor.  Portals are the
// shared edges between consecutive triangles, already oriented so that
// `left` is on the left side of the corridor traversal direction.
//
// The implementation follows the Simple Stupid Funnel restart formulation.
// Restarts make the worst case quadratic for an extremely jagged corridor,
// but each restart advances the fixed apex to a real corridor corner and the
// total number of corners is linear in the portal count.  The production
// query also uses direct visibility and a compact triangle A* route.
inline std::vector<geo::Point> funnel_path(const geo::Point& start,
                                           const geo::Point& goal,
                                           const std::vector<Portal>& portals) {
    const int n_layers = static_cast<int>(portals.size()) + 2;
    std::vector<geo::Point> left(static_cast<std::size_t>(n_layers));
    std::vector<geo::Point> right(static_cast<std::size_t>(n_layers));
    left[0] = right[0] = start;
    for (int i = 0; i < static_cast<int>(portals.size()); ++i) {
        left[static_cast<std::size_t>(i + 1)] = portals[static_cast<std::size_t>(i)].left;
        right[static_cast<std::size_t>(i + 1)] = portals[static_cast<std::size_t>(i)].right;
    }
    left[static_cast<std::size_t>(n_layers - 1)] = goal;
    right[static_cast<std::size_t>(n_layers - 1)] = goal;

    std::vector<geo::Point> path;
    path.reserve(static_cast<std::size_t>(n_layers + 2));
    append_unique(path, start);

    geo::Point apex = start;
    geo::Point current_left = start;
    geo::Point current_right = start;
    int left_layer = 0;
    int right_layer = 0;
    int i = 1;

    while (i < n_layers) {
        const geo::Point next_left = left[static_cast<std::size_t>(i)];
        const geo::Point next_right = right[static_cast<std::size_t>(i)];
        bool restart = false;

        if (geo::same_point(apex, current_left)) {
            current_left = next_left;
            left_layer = i;
        } else {
            const int left_turn =
                geo::orientation_sign(apex, current_left, next_left);
            if (left_turn < 0) {
                const bool crosses_right =
                    !geo::same_point(apex, current_right) &&
                    geo::orientation_sign(apex, current_right, next_left) <= 0;
                if (crosses_right) {
                    append_unique(path, current_right);
                    apex = current_right;
                    current_left = apex;
                    current_right = apex;
                    left_layer = right_layer;
                    i = right_layer + 1;
                    restart = true;
                } else {
                    current_left = next_left;
                    left_layer = i;
                }
            } else if (left_turn == 0) {
                current_left = next_left;
                left_layer = i;
            }
        }

        if (!restart) {
            if (geo::same_point(apex, current_right)) {
                current_right = next_right;
                right_layer = i;
            } else {
                const int right_turn =
                    geo::orientation_sign(apex, current_right, next_right);
                if (right_turn > 0) {
                    const bool crosses_left =
                        !geo::same_point(apex, current_left) &&
                        geo::orientation_sign(apex, current_left, next_right) >= 0;
                    if (crosses_left) {
                        append_unique(path, current_left);
                        apex = current_left;
                        current_right = apex;
                        current_left = apex;
                        right_layer = left_layer;
                        i = left_layer + 1;
                        restart = true;
                    } else {
                        current_right = next_right;
                        right_layer = i;
                    }
                } else if (right_turn == 0) {
                    current_right = next_right;
                    right_layer = i;
                }
            }
        }

        if (!restart) ++i;
    }

    append_unique(path, goal);
    return path;
}

}  // namespace gsb::funnel
