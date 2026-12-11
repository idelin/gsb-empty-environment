#include "voxel_topology/voxel_topology.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <queue>
#include <vector>

namespace voxel_topology {

namespace {

constexpr std::uint8_t kDone = 1U << 0;
constexpr std::uint8_t kCurrent = 1U << 1;
constexpr std::uint8_t kBackgroundVisited = 1U << 3;

bool multiply_overflow(std::size_t a, std::size_t b, std::size_t& result) {
    return __builtin_mul_overflow(a, b, &result);
}

std::array<int, 256> corner_euler_weights() {
    std::array<int, 256> weights{};
    for (unsigned pattern = 0; pattern < 256; ++pattern) {
        auto bit = [&](int i, int j, int k) -> int {
            return static_cast<int>(
                (pattern >> ((i << 2) | (j << 1) | k)) & 1U);
        };

        int weight = pattern == 0 ? 0 : 1;
        const bool edge_x = bit(1, 0, 0) || bit(1, 0, 1) ||
                            bit(1, 1, 0) || bit(1, 1, 1);
        const bool edge_y = bit(0, 1, 0) || bit(0, 1, 1) ||
                            bit(1, 1, 0) || bit(1, 1, 1);
        const bool edge_z = bit(0, 0, 1) || bit(0, 1, 1) ||
                            bit(1, 0, 1) || bit(1, 1, 1);
        weight -= static_cast<int>(edge_x) + static_cast<int>(edge_y) +
                  static_cast<int>(edge_z);

        const bool face_x = bit(0, 1, 1) || bit(1, 1, 1);
        const bool face_y = bit(1, 0, 1) || bit(1, 1, 1);
        const bool face_z = bit(1, 1, 0) || bit(1, 1, 1);
        weight += static_cast<int>(face_x) + static_cast<int>(face_y) +
                  static_cast<int>(face_z);
        weight -= bit(1, 1, 1);
        weights[pattern] = weight;
    }
    return weights;
}

std::int64_t compute_euler_corner_patterns(
    const std::vector<std::uint8_t>& flags, const BoundingBox& box,
    std::size_t padded_x, std::size_t padded_y) {
    static const std::array<int, 256> weights = corner_euler_weights();
    std::int64_t euler = 0;

    for (std::size_t gz = box.min_z; gz <= box.max_z + 1; ++gz) {
        for (std::size_t gy = box.min_y; gy <= box.max_y + 1; ++gy) {
            std::size_t base =
                (gz * padded_y + gy) * padded_x + box.min_x;
            for (std::size_t gx = box.min_x; gx <= box.max_x + 1; ++gx, ++base) {
                unsigned pattern = 0;
                for (int k = 0; k < 2; ++k) {
                    for (int j = 0; j < 2; ++j) {
                        for (int i = 0; i < 2; ++i) {
                            const std::size_t p =
                                base + static_cast<std::size_t>(i) +
                                static_cast<std::size_t>(j) * padded_x +
                                static_cast<std::size_t>(k) * padded_y *
                                    padded_x;
                            if ((flags[p] & kCurrent) != 0) {
                                pattern |= 1U << ((i << 2) | (j << 1) | k);
                            }
                        }
                    }
                }
                euler += weights[pattern];
            }
        }
    }
    return euler;
}

struct XRun {
    std::uint32_t x0;
    std::uint32_t x1;
    std::uint32_t y;
    std::uint32_t z;
};

bool flood_run_component(
    std::vector<std::uint8_t>& flags, std::size_t padded_x,
    std::size_t padded_y, std::size_t bx0, std::size_t bx1,
    std::size_t by0, std::size_t by1, std::size_t bz0, std::size_t bz1,
    std::size_t seed_x, std::size_t seed_y, std::size_t seed_z) {
    std::queue<XRun> runs;
    bool touches_boundary =
        seed_x == bx0 || seed_x == bx1 || seed_y == by0 ||
        seed_y == by1 || seed_z == bz0 || seed_z == bz1;

    auto index_at = [&](std::size_t x, std::size_t y, std::size_t z) {
        return (z * padded_y + y) * padded_x + x;
    };
    auto is_free_unvisited = [&](std::size_t p) {
        return (flags[p] &
                static_cast<std::uint8_t>(kCurrent | kBackgroundVisited)) == 0;
    };
    auto expand_run = [&](std::size_t x, std::size_t y,
                          std::size_t z) -> XRun {
        std::size_t x0 = x;
        std::size_t x1 = x;
        flags[index_at(x, y, z)] |= kBackgroundVisited;

        while (x0 > bx0) {
            const std::size_t q = index_at(x0 - 1, y, z);
            if (!is_free_unvisited(q)) break;
            flags[q] |= kBackgroundVisited;
            --x0;
        }
        while (x1 < bx1) {
            const std::size_t q = index_at(x1 + 1, y, z);
            if (!is_free_unvisited(q)) break;
            flags[q] |= kBackgroundVisited;
            ++x1;
        }
        return XRun{static_cast<std::uint32_t>(x0),
                    static_cast<std::uint32_t>(x1),
                    static_cast<std::uint32_t>(y),
                    static_cast<std::uint32_t>(z)};
    };
    auto run_touches_boundary = [&](const XRun& run) {
        return run.x0 == bx0 || run.x1 == bx1 || run.y == by0 ||
               run.y == by1 || run.z == bz0 || run.z == bz1;
    };

    XRun first = expand_run(seed_x, seed_y, seed_z);
    runs.push(first);
    touches_boundary = touches_boundary || run_touches_boundary(first);

    while (!runs.empty()) {
        const XRun run = runs.front();
        runs.pop();
        const std::size_t y = run.y;
        const std::size_t z = run.z;

        for (int side = -1; side <= 1; side += 2) {
            const std::ptrdiff_t signed_y =
                static_cast<std::ptrdiff_t>(y) + side;
            if (signed_y < static_cast<std::ptrdiff_t>(by0) ||
                signed_y > static_cast<std::ptrdiff_t>(by1)) {
                continue;
            }
            const std::size_t ny = static_cast<std::size_t>(signed_y);

            for (std::size_t x = run.x0; x <= run.x1;) {
                const std::size_t q = index_at(x, ny, z);
                if (!is_free_unvisited(q)) {
                    ++x;
                    continue;
                }
                const XRun next = expand_run(x, ny, z);
                runs.push(next);
                if (run_touches_boundary(next)) touches_boundary = true;
                x = static_cast<std::size_t>(next.x1) + 1;
            }
        }

        for (int side = -1; side <= 1; side += 2) {
            const std::ptrdiff_t signed_z =
                static_cast<std::ptrdiff_t>(z) + side;
            if (signed_z < static_cast<std::ptrdiff_t>(bz0) ||
                signed_z > static_cast<std::ptrdiff_t>(bz1)) {
                continue;
            }
            const std::size_t nz = static_cast<std::size_t>(signed_z);

            for (std::size_t x = run.x0; x <= run.x1;) {
                const std::size_t q = index_at(x, y, nz);
                if (!is_free_unvisited(q)) {
                    ++x;
                    continue;
                }
                const XRun next = expand_run(x, y, nz);
                runs.push(next);
                if (run_touches_boundary(next)) touches_boundary = true;
                x = static_cast<std::size_t>(next.x1) + 1;
            }
        }
    }

    return touches_boundary;
}

std::uint64_t count_cavities(std::vector<std::uint8_t>& flags,
                             const BoundingBox& box,
                             std::size_t padded_x, std::size_t padded_y) {
    const std::size_t bx0 = box.min_x;
    const std::size_t by0 = box.min_y;
    const std::size_t bz0 = box.min_z;
    const std::size_t bx1 = box.max_x + 2;
    const std::size_t by1 = box.max_y + 2;
    const std::size_t bz1 = box.max_z + 2;

    std::uint64_t cavities = 0;

    for (std::size_t bz = bz0; bz <= bz1; ++bz) {
        for (std::size_t by = by0; by <= by1; ++by) {
            std::size_t p = (bz * padded_y + by) * padded_x + bx0;
            for (std::size_t bx = bx0; bx <= bx1; ++bx, ++p) {
                if ((flags[p] & kCurrent) != 0 ||
                    (flags[p] & kBackgroundVisited) != 0) {
                    continue;
                }
                const bool touches_boundary = flood_run_component(
                    flags, padded_x, padded_y, bx0, bx1, by0, by1, bz0, bz1,
                    bx, by, bz);
                if (!touches_boundary) {
                    ++cavities;
                }
            }
        }
    }

    for (std::size_t bz = bz0; bz <= bz1; ++bz) {
        for (std::size_t by = by0; by <= by1; ++by) {
            std::size_t p = (bz * padded_y + by) * padded_x + bx0;
            for (std::size_t bx = bx0; bx <= bx1; ++bx, ++p) {
                flags[p] &= static_cast<std::uint8_t>(
                    ~(kCurrent | kBackgroundVisited));
            }
        }
    }

    return cavities;
}

AnalysisResult analyze_impl(
    const std::uint8_t* voxels, Dimensions dimensions, Adjacency adjacency,
    bool collect_components,
    const std::function<void(const ComponentInfo&)>* emit_component) {
    if (adjacency != Adjacency::Face6 && adjacency != Adjacency::Corner26) {
        throw InvalidArgument("adjacency must be 6 or 26");
    }

    AnalysisResult result;
    result.dimensions = dimensions;
    result.adjacency = adjacency;

    if (dimensions.x == 0 || dimensions.y == 0 || dimensions.z == 0) {
        return result;
    }
    if (voxels == nullptr) {
        throw InvalidArgument("voxel data pointer is null");
    }
    if (dimensions.x > std::numeric_limits<std::size_t>::max() - 2 ||
        dimensions.y > std::numeric_limits<std::size_t>::max() - 2 ||
        dimensions.z > std::numeric_limits<std::size_t>::max() - 2) {
        throw InvalidArgument("dimensions are too large for padded indexing");
    }

    std::size_t total = 0;
    if (multiply_overflow(dimensions.x, dimensions.y, total) ||
        multiply_overflow(total, dimensions.z, total)) {
        throw InvalidArgument("voxel count overflows size_t");
    }

    const std::size_t zero_count =
        static_cast<std::size_t>(std::count(voxels, voxels + total, 0));
    if (zero_count == total) {
        return result;
    }
    if (zero_count == 0) {
        ComponentInfo solid;
        solid.id = 0;
        solid.voxel_count = static_cast<std::uint64_t>(total);
        solid.bounding_box = {0, 0, 0, dimensions.x - 1, dimensions.y - 1,
                              dimensions.z - 1};
        solid.beta0_connected_components = 1;
        solid.euler_characteristic = 1;
        result.foreground_voxels = static_cast<std::uint64_t>(total);
        result.component_count = 1;
        if (emit_component != nullptr) {
            (*emit_component)(solid);
        }
        if (collect_components) {
            result.components.push_back(std::move(solid));
        }
        return result;
    }

    const std::size_t px = dimensions.x + 2;
    const std::size_t py = dimensions.y + 2;
    std::size_t padded_plane = 0;
    std::size_t padded_total = 0;
    if (multiply_overflow(px, py, padded_plane) ||
        multiply_overflow(padded_plane, dimensions.z + 2, padded_total)) {
        throw InvalidArgument("padded grid size overflows size_t");
    }
    if (padded_total > std::numeric_limits<std::uint32_t>::max()) {
        throw InvalidArgument("grid is too large for 32-bit traversal");
    }

    std::vector<std::uint8_t> flags(padded_total, 0);
    std::queue<std::uint32_t> pending;
    const bool use_26 = adjacency == Adjacency::Corner26;

    for (std::size_t z = 0; z < dimensions.z; ++z) {
        for (std::size_t y = 0; y < dimensions.y; ++y) {
            const std::size_t input_row =
                (z * dimensions.y + y) * dimensions.x;
            const std::size_t padded_row =
                ((z + 1) * py + (y + 1)) * px + 1;

            for (std::size_t x = 0; x < dimensions.x; ++x) {
                const std::size_t input_index = input_row + x;
                const std::size_t seed = padded_row + x;

                if (voxels[input_index] == 0 ||
                    (flags[seed] & kDone) != 0) {
                    continue;
                }

                ComponentInfo component;
                component.id = result.component_count;
                component.bounding_box = {x, y, z, x, y, z};

                std::uint64_t voxel_count = 0;
                while (!pending.empty()) {
                    pending.pop();
                }
                flags[seed] = static_cast<std::uint8_t>(kDone | kCurrent);
                pending.push(static_cast<std::uint32_t>(seed));

                while (!pending.empty()) {
                    const std::size_t f = pending.front();
                    pending.pop();

                    const std::size_t mx = f % px;
                    const std::size_t middle = f / px;
                    const std::size_t my = middle % py;
                    const std::size_t mz = middle / py;
                    const std::size_t xc = mx - 1;
                    const std::size_t yc = my - 1;
                    const std::size_t zc = mz - 1;

                    ++voxel_count;
                    component.bounding_box.min_x =
                        std::min(component.bounding_box.min_x, xc);
                    component.bounding_box.min_y =
                        std::min(component.bounding_box.min_y, yc);
                    component.bounding_box.min_z =
                        std::min(component.bounding_box.min_z, zc);
                    component.bounding_box.max_x =
                        std::max(component.bounding_box.max_x, xc);
                    component.bounding_box.max_y =
                        std::max(component.bounding_box.max_y, yc);
                    component.bounding_box.max_z =
                        std::max(component.bounding_box.max_z, zc);

                    auto discover_neighbor = [&](int dx, int dy, int dz) {
                        const std::ptrdiff_t qx =
                            static_cast<std::ptrdiff_t>(xc) + dx;
                        const std::ptrdiff_t qy =
                            static_cast<std::ptrdiff_t>(yc) + dy;
                        const std::ptrdiff_t qz =
                            static_cast<std::ptrdiff_t>(zc) + dz;
                        if (qx < 0 ||
                            qx >= static_cast<std::ptrdiff_t>(dimensions.x) ||
                            qy < 0 ||
                            qy >= static_cast<std::ptrdiff_t>(dimensions.y) ||
                            qz < 0 ||
                            qz >= static_cast<std::ptrdiff_t>(dimensions.z)) {
                            return;
                        }

                        const std::ptrdiff_t delta =
                            dx + dy * static_cast<std::ptrdiff_t>(px) +
                            dz * static_cast<std::ptrdiff_t>(padded_plane);
                        const std::size_t neighbor = static_cast<std::size_t>(
                            static_cast<std::ptrdiff_t>(f) + delta);
                        const std::size_t input_neighbor =
                            (static_cast<std::size_t>(qz) * dimensions.y +
                             static_cast<std::size_t>(qy)) *
                                dimensions.x +
                            static_cast<std::size_t>(qx);

                        if (voxels[input_neighbor] != 0 &&
                            (flags[neighbor] & kDone) == 0) {
                            flags[neighbor] =
                                static_cast<std::uint8_t>(kDone | kCurrent);
                            pending.push(
                                static_cast<std::uint32_t>(neighbor));
                        }
                    };

                    if (use_26) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            for (int dy = -1; dy <= 1; ++dy) {
                                for (int dz = -1; dz <= 1; ++dz) {
                                    if (dx != 0 || dy != 0 || dz != 0) {
                                        discover_neighbor(dx, dy, dz);
                                    }
                                }
                            }
                        }
                    } else {
                        constexpr int directions_6[6][3] = {
                            {1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                            {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
                        for (const auto& direction : directions_6) {
                            discover_neighbor(direction[0], direction[1],
                                              direction[2]);
                        }
                    }
                }

                const std::int64_t euler = compute_euler_corner_patterns(
                    flags, component.bounding_box, px, py);
                const std::uint64_t cavities =
                    count_cavities(flags, component.bounding_box, px, py);
                const std::int64_t tunnels_signed =
                    1 + static_cast<std::int64_t>(cavities) - euler;

                component.voxel_count = voxel_count;
                component.euler_characteristic = euler;
                component.beta0_connected_components = 1;
                component.beta2_cavities = cavities;
                component.beta1_tunnels =
                    static_cast<std::uint64_t>(tunnels_signed);

                result.foreground_voxels += voxel_count;
                if (emit_component != nullptr) {
                    (*emit_component)(component);
                }
                if (collect_components) {
                    result.components.push_back(std::move(component));
                }
                ++result.component_count;
            }
        }
    }

    return result;
}

}  // namespace

AnalysisResult analyze(const std::uint8_t* voxels, Dimensions dimensions,
                       Adjacency adjacency) {
    return analyze_impl(voxels, dimensions, adjacency, true, nullptr);
}

AnalysisResult analyze(std::span<const std::uint8_t> voxels,
                       Dimensions dimensions, Adjacency adjacency) {
    if (dimensions.x == 0 || dimensions.y == 0 || dimensions.z == 0) {
        return analyze_impl(voxels.data(), dimensions, adjacency, true, nullptr);
    }

    std::size_t total = 0;
    if (multiply_overflow(dimensions.x, dimensions.y, total) ||
        multiply_overflow(total, dimensions.z, total)) {
        throw InvalidArgument("voxel count overflows size_t");
    }
    if (voxels.size() < total) {
        throw InvalidArgument("span is shorter than dimensions.x*y*z");
    }
    return analyze_impl(voxels.data(), dimensions, adjacency, true, nullptr);
}

AnalysisResult analyze(const std::uint8_t* voxels, std::size_t nx,
                       std::size_t ny, std::size_t nz, Adjacency adjacency) {
    return analyze_impl(voxels, Dimensions{nx, ny, nz}, adjacency, true, nullptr);
}

AnalysisResult analyze(
    const std::uint8_t* voxels, Dimensions dimensions, Adjacency adjacency,
    const std::function<void(const ComponentInfo&)>& emit_component) {
    return analyze_impl(voxels, dimensions, adjacency, false, &emit_component);
}

const char* adjacency_name(Adjacency adjacency) {
    return adjacency == Adjacency::Corner26 ? "26" : "6";
}

}  // namespace voxel_topology
