#include "gsb/obb/min_volume_obb.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

using gsb::obb::OBB;
using gsb::obb::OBBError;
using gsb::obb::Options;
using gsb::obb::Vec3;
using gsb::obb::validateOBB;
using gsb::obb::solveMinimumVolumeOBB;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

double dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross3(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3 normalize3(const Vec3& a) {
    const double length = std::sqrt(dot3(a, a));
    return {a.x / length, a.y / length, a.z / length};
}

struct Rotation {
    Vec3 x{1, 0, 0};
    Vec3 y{0, 1, 0};
    Vec3 z{0, 0, 1};
};

Rotation random_rotation(std::mt19937_64& rng) {
    std::normal_distribution<double> normal(0.0, 1.0);
    Vec3 a{normal(rng), normal(rng), normal(rng)};
    Vec3 b{normal(rng), normal(rng), normal(rng)};
    Rotation rotation;
    rotation.x = normalize3(a);
    rotation.y = normalize3(b - rotation.x * dot3(b, rotation.x));
    rotation.z = normalize3(cross3(rotation.x, rotation.y));
    return rotation;
}

std::vector<Vec3> make_rotated_box(double dx, double dy, double dz,
                                  const Rotation& rotation,
                                  const Vec3& translation,
                                  std::mt19937_64& rng,
                                  int interior_samples) {
    std::vector<Vec3> points;
    points.reserve(8 + interior_samples);
    for (int sx : {-1, 1}) {
        for (int sy : {-1, 1}) {
            for (int sz : {-1, 1}) {
                const Vec3 local{0.5 * sx * dx, 0.5 * sy * dy, 0.5 * sz * dz};
                points.push_back(translation + rotation.x * local.x +
                                 rotation.y * local.y + rotation.z * local.z);
            }
        }
    }
    std::uniform_real_distribution<double> unit(-0.5, 0.5);
    for (int i = 0; i < interior_samples; ++i) {
        const Vec3 local{unit(rng) * dx, unit(rng) * dy, unit(rng) * dz};
        points.push_back(translation + rotation.x * local.x +
                         rotation.y * local.y + rotation.z * local.z);
    }
    return points;
}

void test_errors() {
    bool threw_empty = false;
    try {
        solveMinimumVolumeOBB(static_cast<const Vec3*>(nullptr), 0);
    } catch (const OBBError&) {
        threw_empty = true;
    }
    check(threw_empty, "null/zero count must throw OBBError");

    bool threw_empty_points = false;
    try {
        std::vector<Vec3> empty;
        solveMinimumVolumeOBB(empty);
    } catch (const OBBError&) {
        threw_empty_points = true;
    }
    check(threw_empty_points, "empty vector must throw");

    bool threw_nan = false;
    try {
        std::vector<Vec3> bad{{0, 1, 2}, {std::numeric_limits<double>::quiet_NaN(), 1, 2}};
        solveMinimumVolumeOBB(bad);
    } catch (const OBBError&) {
        threw_nan = true;
    }
    check(threw_nan, "NaN coordinates must throw");

    bool threw_inf = false;
    try {
        const double data[] = {0, 0, 0, 1, std::numeric_limits<double>::infinity(), 0};
        solveMinimumVolumeOBB(data, 2, 3);
    } catch (const OBBError&) {
        threw_inf = true;
    }
    check(threw_inf, "infinite coordinates must throw");

    bool threw_stride = false;
    try {
        const double data[] = {0, 0, 0};
        solveMinimumVolumeOBB(data, 1, 2);
    } catch (const OBBError&) {
        threw_stride = true;
    }
    check(threw_stride, "stride below three must throw");
}

void test_degenerate() {
    const Vec3 single{12345.0, -6789.0, 42.0};
    OBB point_box = solveMinimumVolumeOBB(&single, 1);
    check(point_box.volume == 0.0, "single point volume is exactly zero");
    check(point_box.half_extent[0] == 0.0 && point_box.half_extent[1] == 0.0 &&
              point_box.half_extent[2] == 0.0,
          "single point half extents are zero");
    check(dot3(point_box.center, single) == dot3(single, single) &&
              point_box.center.x == single.x && point_box.center.y == single.y &&
              point_box.center.z == single.z,
          "single point center equals input");
    auto point_report = validateOBB(point_box, &single, 1, 1.0e-11);
    check(point_report.contained, "single point validates");

    std::vector<Vec3> line;
    std::mt19937_64 line_rng(7);
    const Rotation line_rotation = random_rotation(line_rng);
    const Vec3 line_translation{1.0e7, -2.0e7, 3.0e7};
    for (int i = 0; i < 500; ++i) {
        const double t = -1.0e6 + 2.0e6 * i / 499.0;
        line.push_back(line_translation + line_rotation.x * t);
    }
    OBB line_box = solveMinimumVolumeOBB(line);
    check(line_box.volume == 0.0, "collinear cloud volume is zero");
    check((line_box.half_extent[1] == 0.0 && line_box.half_extent[2] == 0.0) ||
              (line_box.half_extent[0] == 0.0 && line_box.half_extent[2] == 0.0) ||
              (line_box.half_extent[0] == 0.0 && line_box.half_extent[1] == 0.0),
          "collinear box has two zero half extents");
    auto line_report = validateOBB(line_box, line.data(), line.size(), 1.0e-10);
    check(line_report.maximum_orthogonality_error <= 1.0e-11,
          "line basis orthogonal");
    check(line_report.maximum_norm_error <= 1.0e-11, "line basis unit");
    check(line_report.maximum_relative_violation <= 1.0e-10,
          "line contains all points within rounding");
    if (line_report.maximum_relative_violation > 1.0e-10) {
        std::cerr << "  line violation=" << line_report.maximum_relative_violation
                  << " orth=" << line_report.maximum_orthogonality_error
                  << " norm=" << line_report.maximum_norm_error
                  << " center=" << line_box.center.x << ',' << line_box.center.y
                  << ',' << line_box.center.z
                  << " half=" << line_box.half_extent[0] << ','
                  << line_box.half_extent[1] << ',' << line_box.half_extent[2]
                  << '\n';
    }

    std::vector<Vec3> plane;
    std::mt19937_64 rng(11);
    const Rotation plane_rotation = random_rotation(rng);
    const Vec3 plane_translation{100.0, -200.0, 300.0};
    std::uniform_real_distribution<double> grid(-1.0e6, 1.0e6);
    for (int ix = 0; ix < 80; ++ix) {
        for (int iy = 0; iy < 20; ++iy) {
            const double x = -1.0e6 + 2.0e6 * ix / 79.0;
            const double y = -1.0e4 + 2.0e4 * iy / 19.0;
            plane.push_back(plane_translation + plane_rotation.x * x +
                            plane_rotation.y * y);
        }
    }
    OBB plane_box = solveMinimumVolumeOBB(plane);
    check(plane_box.volume == 0.0, "coplanar cloud volume is exactly zero");
    int zero_halves = (plane_box.half_extent[0] == 0.0) +
                      (plane_box.half_extent[1] == 0.0) +
                      (plane_box.half_extent[2] == 0.0);
    check(zero_halves == 1, "planar box has exactly one zero half extent");
    auto plane_report = validateOBB(plane_box, plane.data(), plane.size(), 1.0e-9);
    check(plane_report.maximum_orthogonality_error <= 1.0e-11,
          "plane basis orthogonal");
    check(plane_report.maximum_norm_error <= 1.0e-11, "plane basis unit");
    check(plane_report.maximum_relative_violation <= 1.0e-9,
          "plane envelope contains grid points");
}

void test_known_boxes() {
    struct Case {
        double dx, dy, dz;
        uint64_t seed;
        Vec3 translation;
    };
    const Case cases[] = {
        {10.0, 20.0, 30.0, 101, {0, 0, 0}},
        {1.0e6, 1.0, 1.0, 102, {1.0e6, -1.0e6, 1.0e6}},
        {1.0e6, 1.0e6, 1.0, 103, {0.0, 0.0, 0.0}},
        {0.001, 0.01, 1.0, 104, {10.0, -20.0, 30.0}},
        {12345.678, 987.654, 0.123456, 105, {-1.0e5, 2.0e5, 3.0e5}},
    };
    for (const Case& test_case : cases) {
        std::mt19937_64 rng(test_case.seed);
        const Rotation rotation = random_rotation(rng);
        std::vector<Vec3> points = make_rotated_box(
            test_case.dx, test_case.dy, test_case.dz, rotation,
            test_case.translation, rng, 1200);
        Options options;
        options.edge_grid_samples = 49;
        OBB box = solveMinimumVolumeOBB(points, options);
        const double expected_volume =
            test_case.dx * test_case.dy * test_case.dz;
        double known_frame_volume = 1.0;
        for (int k = 0; k < 3; ++k) {
            const Vec3& axis = (k == 0 ? rotation.x : k == 1 ? rotation.y
                                                               : rotation.z);
            double low = std::numeric_limits<double>::infinity();
            double high = -std::numeric_limits<double>::infinity();
            for (const Vec3& p : points) {
                const double projection = dot3(p, axis);
                low = std::min(low, projection);
                high = std::max(high, projection);
            }
            known_frame_volume *= high - low;
        }
        check(box.volume <= known_frame_volume * (1.0 + 2.0e-11),
              "solver is no worse than the known generating frame");
        check(box.volume > 0.0 && std::isfinite(box.volume),
              "known box has finite positive volume");
        // Large translated thin boxes can expose a few ULPs when a float64
        // validator subtracts global coordinates; orthogonality remains at
        // the required 1e-11 level and real omissions are far larger.
        auto report = validateOBB(box, points.data(), points.size(), 1.0e-9);
        check(report.contained, "known box all points contained");
        check(report.maximum_orthogonality_error <= 1.0e-11,
              "known box orthogonality");
        check(report.maximum_norm_error <= 1.0e-11, "known box unit axes");
        const double nominal_relative =
            std::abs(box.volume - expected_volume) /
            std::max(1.0, std::abs(expected_volume));
        if (nominal_relative > 1.0e-8) {
            std::cerr << "  expected=" << expected_volume << " actual=" << box.volume
                      << " nominal_rel=" << nominal_relative
                      << " known_rel=" << std::abs(box.volume - known_frame_volume) /
                                             std::max(1.0, known_frame_volume)
                      << " violation=" << report.maximum_relative_violation << '\n';
        }
        check(nominal_relative <= 1.0e-8,
              "known box agrees with nominal dimensions to rounding scale");
    }
}

void test_random_clouds() {
    std::mt19937_64 rng(20261210);
    std::uniform_real_distribution<double> scale(0.2, 5.0);
    std::uniform_real_distribution<double> offset(-100.0, 100.0);
    for (int trial = 0; trial < 80; ++trial) {
        const Rotation rotation = random_rotation(rng);
        const Vec3 translation{offset(rng), offset(rng), offset(rng)};
        const double dimensions[3] = {
            std::pow(10.0, scale(rng) - 2.5),
            std::pow(10.0, scale(rng) - 2.5),
            std::pow(10.0, scale(rng) - 2.5)};
        std::vector<Vec3> points;
        points.reserve(350);
        std::uniform_real_distribution<double> unit(-1.0, 1.0);
        for (int i = 0; i < 350; ++i) {
            Vec3 local{unit(rng) * dimensions[0], unit(rng) * dimensions[1],
                       unit(rng) * dimensions[2]};
            if (trial % 3 == 0) {
                local.z = 0.0;
            }
            points.push_back(translation + rotation.x * local.x +
                             rotation.y * local.y + rotation.z * local.z);
        }
        OBB box = solveMinimumVolumeOBB(points);
        auto report = validateOBB(box, points.data(), points.size(), 1.0e-10);
        check(report.maximum_orthogonality_error <= 1.0e-11,
              "random cloud orthogonality");
        check(report.maximum_norm_error <= 1.0e-11, "random cloud unit axes");
        check(report.maximum_relative_violation <= 1.0e-10,
              "random cloud containment");
        check(std::isfinite(box.volume) && box.volume >= 0.0,
              "random cloud finite nonnegative volume");
    }
}

}  // namespace

int main() {
    test_errors();
    test_degenerate();
    test_known_boxes();
    test_random_clouds();
    std::cout << "OBB tests: " << checks << " checks, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
