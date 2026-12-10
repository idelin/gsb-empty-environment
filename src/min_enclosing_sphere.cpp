#include "min_enclosing_sphere.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace geom {
namespace {

struct LongPoint3 {
    long double x;
    long double y;
    long double z;
};

struct LongSphere3 {
    LongPoint3 center;
    long double radius;
};

constexpr long double kCoverageTolerance =
    4.0L * std::numeric_limits<long double>::epsilon();
constexpr long double kRankTolerance =
    (std::numeric_limits<long double>::epsilon() > 2.0e-16L)
        ? 64.0L * std::numeric_limits<long double>::epsilon()
        : 32.0L * std::numeric_limits<long double>::epsilon();

LongPoint3 toLongPoint(const Point3& point) {
    return {static_cast<long double>(point.x),
            static_cast<long double>(point.y),
            static_cast<long double>(point.z)};
}

long double squaredDistance(const LongPoint3& a, const LongPoint3& b) {
    const long double dx = a.x - b.x;
    const long double dy = a.y - b.y;
    const long double dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

bool contains(const LongSphere3& sphere, const LongPoint3& point) {
    const long double distance_squared = squaredDistance(sphere.center, point);
    const long double radius_squared = sphere.radius * sphere.radius;
    const long double tolerance =
        kCoverageTolerance * std::max(1.0L, radius_squared);
    return distance_squared <= radius_squared + tolerance;
}

LongSphere3 pointSphere(const LongPoint3& point) {
    return {point, 0.0L};
}

LongSphere3 pairSphere(const LongPoint3& a, const LongPoint3& b) {
    LongSphere3 sphere;
    sphere.center = {(a.x + b.x) / 2.0L, (a.y + b.y) / 2.0L,
                     (a.z + b.z) / 2.0L};
    sphere.radius = std::sqrt(squaredDistance(a, b)) / 2.0L;
    return sphere;
}

std::array<long double, 3> solveFullRankThree(
    const std::array<std::array<long double, 4>, 3>& input_equations) {
    auto equations = input_equations;
    std::array<int, 3> pivot_columns{-1, -1, -1};

    for (std::size_t row = 0; row < 3; ++row) {
        std::size_t pivot_row = row;
        int pivot_column = -1;
        long double pivot_value = 0.0L;

        for (std::size_t candidate_row = row; candidate_row < 3;
             ++candidate_row) {
            for (int column = 0; column < 3; ++column) {
                const long double candidate_value =
                    std::fabs(equations[candidate_row][column]);
                if (candidate_value > pivot_value) {
                    pivot_value = candidate_value;
                    pivot_row = candidate_row;
                    pivot_column = column;
                }
            }
        }

        if (pivot_column < 0 || pivot_value < kRankTolerance) {
            throw InvalidPointSetError(
                "boundary points do not form an affinely independent set");
        }

        if (pivot_row != row) {
            std::swap(equations[row], equations[pivot_row]);
        }

        const long double pivot = equations[row][pivot_column];
        for (long double& value : equations[row]) {
            value /= pivot;
        }

        for (std::size_t other_row = 0; other_row < 3; ++other_row) {
            if (other_row == row) {
                continue;
            }
            const long double factor = equations[other_row][pivot_column];
            for (int column = 0; column < 4; ++column) {
                equations[other_row][column] -=
                    factor * equations[row][column];
            }
        }
        pivot_columns[row] = pivot_column;
    }

    std::array<long double, 3> result{};
    for (std::size_t row = 0; row < 3; ++row) {
        result[static_cast<std::size_t>(pivot_columns[row])] =
            equations[row][3];
    }
    return result;
}

LongSphere3 independentBoundarySphere(const std::array<Point3, 4>& boundary,
                                      std::size_t count) {
    const LongPoint3 anchor = toLongPoint(boundary[0]);
    long double scale = 0.0L;
    for (std::size_t i = 1; i < count; ++i) {
        const LongPoint3 point = toLongPoint(boundary[i]);
        scale = std::max(scale, std::fabs(point.x - anchor.x));
        scale = std::max(scale, std::fabs(point.y - anchor.y));
        scale = std::max(scale, std::fabs(point.z - anchor.z));
    }

    if (scale == 0.0L) {
        return pointSphere(anchor);
    }

    std::array<std::array<long double, 4>, 3> equations{};
    for (std::size_t row = 0; row + 1 < count; ++row) {
        const LongPoint3 point = toLongPoint(boundary[row + 1]);
        const long double qx = (point.x - anchor.x) / scale;
        const long double qy = (point.y - anchor.y) / scale;
        const long double qz = (point.z - anchor.z) / scale;
        equations[row][0] = qx;
        equations[row][1] = qy;
        equations[row][2] = qz;
        equations[row][3] = (qx * qx + qy * qy + qz * qz) / 2.0L;
    }

    std::array<long double, 3> local_center{};
    if (count == 3) {
        const std::array<long double, 3> first = {
            equations[0][0], equations[0][1], equations[0][2]};
        const std::array<long double, 3> second = {
            equations[1][0], equations[1][1], equations[1][2]};
        const long double aa =
            first[0] * first[0] + first[1] * first[1] +
            first[2] * first[2];
        const long double bb =
            second[0] * second[0] + second[1] * second[1] +
            second[2] * second[2];
        const long double ab =
            first[0] * second[0] + first[1] * second[1] +
            first[2] * second[2];
        const long double determinant = aa * bb - ab * ab;
        if (std::fabs(determinant) < kRankTolerance) {
            throw InvalidPointSetError(
                "boundary points do not form an affinely independent set");
        }
        const long double first_coefficient =
            (equations[0][3] * bb - equations[1][3] * ab) /
            determinant;
        const long double second_coefficient =
            (aa * equations[1][3] - ab * equations[0][3]) /
            determinant;
        for (int axis = 0; axis < 3; ++axis) {
            local_center[axis] = first_coefficient * first[axis] +
                                 second_coefficient * second[axis];
        }
    } else {
        local_center = solveFullRankThree(equations);
    }

    LongSphere3 sphere;
    sphere.center = {
        anchor.x + scale * local_center[0],
        anchor.y + scale * local_center[1],
        anchor.z + scale * local_center[2]};

    long double largest_local_distance = 0.0L;
    for (std::size_t i = 0; i < count; ++i) {
        const LongPoint3 point = toLongPoint(boundary[i]);
        largest_local_distance = std::max(
            largest_local_distance,
            std::sqrt(squaredDistance(sphere.center, point)));
    }
    sphere.radius = largest_local_distance;
    return sphere;
}

LongSphere3 boundarySphere(const std::array<Point3, 4>& boundary,
                           std::size_t count) {
    std::array<Point3, 4> unique{};
    std::size_t unique_count = 0;
    for (std::size_t i = 0; i < count; ++i) {
        bool duplicate = false;
        for (std::size_t j = 0; j < unique_count; ++j) {
            if (boundary[i].x == unique[j].x &&
                boundary[i].y == unique[j].y &&
                boundary[i].z == unique[j].z) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            unique[unique_count++] = boundary[i];
        }
    }

    if (unique_count == 1) {
        return pointSphere(toLongPoint(unique[0]));
    }
    if (unique_count == 2) {
        return pairSphere(toLongPoint(unique[0]), toLongPoint(unique[1]));
    }
    return independentBoundarySphere(unique, unique_count);
}

template <typename Index>
LongSphere3 solveSphere(std::span<const Point3> points,
                        std::vector<Index>& order) {
    std::mt19937_64 generator(0x4f7a2d31c6b98e25ULL);
    std::shuffle(order.begin(), order.end(), generator);

    LongSphere3 sphere = pointSphere(toLongPoint(points[order[0]]));

    for (std::size_t i = 1; i < order.size(); ++i) {
        const LongPoint3 outer = toLongPoint(points[order[i]]);
        if (contains(sphere, outer)) {
            continue;
        }

        LongSphere3 zero_ball = pointSphere(outer);
        for (std::size_t j = 0; j < i; ++j) {
            const LongPoint3 second = toLongPoint(points[order[j]]);
            if (contains(zero_ball, second)) {
                continue;
            }

            LongSphere3 one_ball = pairSphere(outer, second);
            for (std::size_t k = 0; k < j; ++k) {
                const LongPoint3 third = toLongPoint(points[order[k]]);
                if (contains(one_ball, third)) {
                    continue;
                }

                std::array<Point3, 4> boundary{
                    points[order[i]], points[order[j]], points[order[k]], {}};
                LongSphere3 two_ball;
                try {
                    two_ball = boundarySphere(boundary, 3);
                } catch (const InvalidPointSetError&) {
                    continue;
                }

                for (std::size_t l = 0; l < k; ++l) {
                    const LongPoint3 fourth =
                        toLongPoint(points[order[l]]);
                    if (contains(two_ball, fourth)) {
                        continue;
                    }

                    boundary[3] = points[order[l]];
                    try {
                        two_ball = boundarySphere(boundary, 4);
                    } catch (const InvalidPointSetError&) {
                        continue;
                    }
                }
                one_ball = two_ball;
            }
            zero_ball = one_ball;
        }
        sphere = zero_ball;
        continue;
    }

    return sphere;
}

double checkedCastRadius(long double radius) {
    if (!std::isfinite(radius) ||
        radius > static_cast<long double>(
                     std::numeric_limits<double>::max())) {
        throw std::range_error("minimum enclosing sphere radius is not "
                               "representable as double");
    }
    return static_cast<double>(radius);
}

double checkedCastCenter(long double coordinate) {
    if (!std::isfinite(coordinate) ||
        std::fabs(coordinate) >
            static_cast<long double>(
                std::numeric_limits<double>::max())) {
        throw std::range_error("minimum enclosing sphere center is not "
                               "representable as double");
    }
    return static_cast<double>(coordinate);
}

}  // namespace

Sphere3 minimumEnclosingSphere(std::span<const Point3> points) {
    if (points.empty()) {
        throw InvalidPointSetError("point set must not be empty");
    }

    for (std::size_t i = 0; i < points.size(); ++i) {
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y) ||
            !std::isfinite(points[i].z)) {
            throw NonFiniteCoordinateError(
                "all point coordinates must be finite");
        }
    }

    LongSphere3 sphere;
    if (points.size() <=
        static_cast<std::size_t>(std::numeric_limits<uint32_t>::max())) {
        std::vector<uint32_t> order(points.size());
        std::iota(order.begin(), order.end(), uint32_t{0});
        sphere = solveSphere(points, order);
    } else {
        std::vector<std::size_t> order(points.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        sphere = solveSphere(points, order);
    }

    Sphere3 result;
    result.center.x = checkedCastCenter(sphere.center.x);
    result.center.y = checkedCastCenter(sphere.center.y);
    result.center.z = checkedCastCenter(sphere.center.z);

    const LongPoint3 output_center = toLongPoint(result.center);
    long double largest_squared_distance = 0.0L;
    for (const Point3& point : points) {
        largest_squared_distance = std::max(
            largest_squared_distance,
            squaredDistance(output_center, toLongPoint(point)));
    }

    if (largest_squared_distance == 0.0L) {
        result.radius = 0.0;
    } else {
        long double radius = std::sqrt(largest_squared_distance);
        radius = std::nextafter(radius,
                                std::numeric_limits<long double>::infinity());
        result.radius = checkedCastRadius(radius);
    }

    return result;
}

}  // namespace geom
