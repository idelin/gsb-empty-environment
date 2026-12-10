#include "min_enclosing_sphere.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

using geom::Point3;
using geom::Sphere3;

namespace {

using Clock = std::chrono::steady_clock;

struct CandidateSphere {
    Point3 center;
    double radius;
    bool valid;
};

double distanceTo(const Point3& a, const Point3& b) {
    const double dx = a.x - b.x;
    const double dy = a.y - b.y;
    const double dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

double radiusFromCenter(const Point3& center,
                        const std::vector<Point3>& points) {
    double largest_squared = 0.0;
    for (const Point3& point : points) {
        const double dx = point.x - center.x;
        const double dy = point.y - center.y;
        const double dz = point.z - center.z;
        largest_squared =
            std::max(largest_squared, dx * dx + dy * dy + dz * dz);
    }
    return std::sqrt(largest_squared);
}

bool covers(const CandidateSphere& candidate,
            const std::vector<Point3>& points) {
    if (!candidate.valid) {
        return false;
    }
    const double tolerance =
        4.0 * std::numeric_limits<double>::epsilon() *
        std::max(1.0, candidate.radius);
    for (const Point3& point : points) {
        if (distanceTo(candidate.center, point) >
            candidate.radius + tolerance) {
            return false;
        }
    }
    return true;
}

CandidateSphere pairCandidate(const Point3& a, const Point3& b) {
    return {{(a.x + b.x) / 2.0, (a.y + b.y) / 2.0,
             (a.z + b.z) / 2.0},
            distanceTo(a, b) / 2.0, true};
}

CandidateSphere solveLinear2(const Point3& a, const Point3& b,
                             const Point3& c) {
    const double ab_x = b.x - a.x;
    const double ab_y = b.y - a.y;
    const double ab_z = b.z - a.z;
    const double ac_x = c.x - a.x;
    const double ac_y = c.y - a.y;
    const double ac_z = c.z - a.z;

    std::array<std::array<double, 3>, 2> matrix{{
        {ab_x, ab_y, (ab_x * ab_x + ab_y * ab_y + ab_z * ab_z) / 2.0},
        {ac_x, ac_y, (ac_x * ac_x + ac_y * ac_y + ac_z * ac_z) / 2.0}
    }};

    const double determinant =
        matrix[0][0] * matrix[1][1] - matrix[1][0] * matrix[0][1];
    if (std::fabs(determinant) < 1.0e-15) {
        return {{0.0, 0.0, 0.0}, 0.0, false};
    }

    const double u =
        (matrix[0][2] * matrix[1][1] -
         matrix[1][2] * matrix[0][1]) /
        determinant;
    const double v =
        (matrix[0][0] * matrix[1][2] -
         matrix[1][0] * matrix[0][2]) /
        determinant;
    return {{a.x + u * ab_x + v * ac_x,
             a.y + u * ab_y + v * ac_y,
             a.z + u * ab_z + v * ac_z},
            0.0, true};
}

CandidateSphere tripleCandidate(const Point3& a, const Point3& b,
                                const Point3& c) {
    CandidateSphere best{{0.0, 0.0, 0.0},
                         std::numeric_limits<double>::infinity(), false};

    for (int axes = 0; axes < 3; ++axes) {
        CandidateSphere candidate;
        if (axes == 0) {
            candidate = solveLinear2(a, b, c);
        } else if (axes == 1) {
            Point3 ra = {a.x, a.z, a.y};
            Point3 rb = {b.x, b.z, b.y};
            Point3 rc = {c.x, c.z, c.y};
            candidate = solveLinear2(ra, rb, rc);
            if (candidate.valid) {
                std::swap(candidate.center.y, candidate.center.z);
            }
        } else {
            Point3 ra = {a.y, a.z, a.x};
            Point3 rb = {b.y, b.z, b.x};
            Point3 rc = {c.y, c.z, c.x};
            candidate = solveLinear2(ra, rb, rc);
            if (candidate.valid) {
                const double x = candidate.center.z;
                candidate.center.z = candidate.center.y;
                candidate.center.y = candidate.center.x;
                candidate.center.x = x;
            }
        }

        if (candidate.valid) {
            candidate.radius = distanceTo(candidate.center, a);
            if (candidate.radius < best.radius) {
                best = candidate;
            }
        }
    }

    return best;
}

CandidateSphere quadrupleCandidate(const Point3& a, const Point3& b,
                                   const Point3& c, const Point3& d) {
    std::array<std::array<double, 4>, 3> matrix{};
    const Point3 source[3] = {b, c, d};
    for (std::size_t row = 0; row < 3; ++row) {
        const double qx = source[row].x - a.x;
        const double qy = source[row].y - a.y;
        const double qz = source[row].z - a.z;
        matrix[row] = {qx, qy, qz,
                       (qx * qx + qy * qy + qz * qz) / 2.0};
    }

    for (std::size_t pivot = 0; pivot < 3; ++pivot) {
        std::size_t pivot_row = pivot;
        for (std::size_t row = pivot + 1; row < 3; ++row) {
            if (std::fabs(matrix[row][pivot]) >
                std::fabs(matrix[pivot_row][pivot])) {
                pivot_row = row;
            }
        }
        if (std::fabs(matrix[pivot_row][pivot]) < 1.0e-14) {
            return {{0.0, 0.0, 0.0}, 0.0, false};
        }
        std::swap(matrix[pivot], matrix[pivot_row]);

        const double pivot_value = matrix[pivot][pivot];
        for (double& value : matrix[pivot]) {
            value /= pivot_value;
        }
        for (std::size_t row = 0; row < 3; ++row) {
            if (row == pivot) {
                continue;
            }
            const double factor = matrix[row][pivot];
            for (std::size_t column = 0; column < 4; ++column) {
                matrix[row][column] -= factor * matrix[pivot][column];
            }
        }
    }

    CandidateSphere candidate{
        {a.x + matrix[0][3], a.y + matrix[1][3], a.z + matrix[2][3]},
        0.0, true};
    candidate.radius = distanceTo(candidate.center, a);
    return candidate;
}

Sphere3 bruteForceMinimumSphere(const std::vector<Point3>& points) {
    CandidateSphere best{{0.0, 0.0, 0.0},
                         std::numeric_limits<double>::infinity(), false};
    const auto consider = [&](const CandidateSphere& candidate) {
        if (candidate.valid && covers(candidate, points) &&
            candidate.radius < best.radius) {
            best = candidate;
        }
    };

    for (std::size_t i = 0; i < points.size(); ++i) {
        consider({points[i], 0.0, true});
        for (std::size_t j = i + 1; j < points.size(); ++j) {
            consider(pairCandidate(points[i], points[j]));
            for (std::size_t k = j + 1; k < points.size(); ++k) {
                consider(tripleCandidate(points[i], points[j],
                                         points[k]));
                for (std::size_t l = k + 1; l < points.size(); ++l) {
                    consider(quadrupleCandidate(
                        points[i], points[j], points[k], points[l]));
                }
            }
        }
    }

    if (!best.valid) {
        throw std::runtime_error("brute-force baseline failed");
    }
    best.radius = radiusFromCenter(best.center, points);
    return {best.center, best.radius};
}

std::vector<Point3> generatePoints(std::size_t count, int mode) {
    std::mt19937_64 generator(0x8b1f2a4d7c90e315ULL);
    std::uniform_real_distribution<double> uniform(-1.0, 1.0);
    std::vector<Point3> points;
    points.reserve(count);

    if (mode == 1) {
        const Point3 a{-1.0, 0.25, -0.5};
        const Point3 b{1.0, -0.75, 0.5};
        for (std::size_t i = 0; i < count; ++i) {
            const double t = static_cast<double>(i) /
                             static_cast<double>(count - 1);
            points.push_back(
                {a.x + t * (b.x - a.x), a.y + t * (b.y - a.y),
                 a.z + t * (b.z - a.z)});
        }
        for (std::size_t i = 0; i + 3 < points.size(); i += 11) {
            points[i + 1] = points[i];
        }
        return points;
    }

    if (mode == 2) {
        const Point3 a{-1.0, -1.0, 0.0};
        const Point3 b{1.0, -1.0, 0.0};
        const Point3 c{-1.0, 1.0, 0.0};
        for (std::size_t i = 0; i < count; ++i) {
            const double u = uniform(generator);
            const double v = uniform(generator);
            points.push_back(
                {a.x + u * (b.x - a.x) + v * (c.x - a.x),
                 a.y + u * (b.y - a.y) + v * (c.y - a.y), 0.0});
        }
        for (std::size_t i = 0; i + 3 < points.size(); i += 13) {
            points[i + 1] = points[i];
        }
        return points;
    }

    while (points.size() < count) {
        const double x = uniform(generator);
        const double y = uniform(generator);
        const double z = uniform(generator);
        const double norm_squared = x * x + y * y + z * z;
        if (norm_squared > 1.0 || norm_squared == 0.0) {
            continue;
        }

        const double scale = (points.size() % 5 == 0)
                                 ? 1.0
                                 : std::cbrt(uniform(generator) + 1.0) /
                                       std::cbrt(2.0);
        const double norm = std::sqrt(norm_squared);
        points.push_back({x / norm * scale, y / norm * scale,
                          z / norm * scale});
    }

    for (std::size_t i = 0; i + 10 < points.size(); i += 7) {
        points[i + 1] = points[i];
    }
    return points;
}

template <typename Function>
double elapsedSeconds(Function&& function) {
    const auto start = Clock::now();
    function();
    const auto end = Clock::now();
    return std::chrono::duration<double>(end - start).count();
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t large_count =
        argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 10'000'000;
    const int mode = argc > 2 ? std::atoi(argv[2]) : 0;
    const std::size_t baseline_count = 40;

    const std::vector<Point3> baseline_points =
        generatePoints(baseline_count, mode);
    Sphere3 baseline;
    const double brute_seconds =
        elapsedSeconds([&] {
            baseline = bruteForceMinimumSphere(baseline_points);
        });
    Sphere3 fast_baseline;
    const double fast_baseline_seconds = elapsedSeconds([&] {
        fast_baseline = geom::minimumEnclosingSphere(baseline_points);
    });

    const double baseline_radius_error =
        std::fabs(fast_baseline.radius - baseline.radius) /
        std::max(1.0e-30, baseline.radius);
    std::cout << std::setprecision(15)
              << "exact baseline n=" << baseline_count
              << " radius=" << baseline.radius
              << " fast radius=" << fast_baseline.radius
              << " relative error=" << baseline_radius_error
              << " brute seconds=" << brute_seconds
              << " fast seconds=" << fast_baseline_seconds
              << " baseline speedup="
              << brute_seconds / fast_baseline_seconds << '\n';

    const std::vector<Point3> points = generatePoints(large_count, mode);
    Sphere3 sphere;
    const double fast_seconds =
        elapsedSeconds([&] { sphere = geom::minimumEnclosingSphere(points); });

    double largest_relative_gap = 0.0;
    for (const Point3& point : points) {
        const double distance = distanceTo(sphere.center, point);
        largest_relative_gap =
            std::max(largest_relative_gap,
                     (distance - sphere.radius) /
                         std::max(1.0, sphere.radius));
    }

    const std::size_t input_bytes =
        points.size() * sizeof(Point3);
    const std::size_t working_bytes =
        input_bytes + points.size() * sizeof(std::uint32_t);
    std::cout << "large n=" << points.size()
              << " mode=" << mode
              << " seconds=" << fast_seconds
              << " radius=" << sphere.radius
              << " center=(" << sphere.center.x << ", "
              << sphere.center.y << ", " << sphere.center.z << ")\n"
              << "largest negative coverage margin="
              << largest_relative_gap << '\n'
              << "input=" << input_bytes / (1024.0 * 1024.0)
              << " MiB; input+order="
              << working_bytes / (1024.0 * 1024.0) << " MiB\n";

    return EXIT_SUCCESS;
}
