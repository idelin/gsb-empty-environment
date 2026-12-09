#include "wd/weighted_disk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace wd {
namespace {

struct Kahan {
    double sum = 0.0;
    double correction = 0.0;
    void add(double value) {
        double y = value - correction;
        double next = sum + y;
        correction = (next - sum) - y;
        sum = next;
    }
    double value() const { return sum + correction; }
};

bool oracle_inside(const Point& point, double cx, double cy, double radius) {
    const double dx = point.x - cx;
    const double dy = point.y - cy;
    const double d2 = dx * dx + dy * dy;
    const double r2 = radius * radius;
    const double scale = std::max(1.0, std::max(std::abs(dx), std::abs(dy)));
    return d2 <= r2 + 64.0 * std::numeric_limits<double>::epsilon() * scale * scale;
}

DiskResult oracle_solve(const std::vector<Point>& points, double radius) {
    std::vector<std::pair<double, double>> candidates;
    candidates.reserve(points.size() * (points.size() + 1));
    for (const Point& point : points) candidates.emplace_back(point.x, point.y);

    for (std::size_t i = 0; i < points.size(); ++i) {
        for (std::size_t j = i + 1; j < points.size(); ++j) {
            const double dx = points[j].x - points[i].x;
            const double dy = points[j].y - points[i].y;
            const double distance = std::hypot(dx, dy);
            if (distance == 0.0 || distance > 2.0 * radius + 1e-12) continue;
            const double half = distance * 0.5;
            double height_sq = radius * radius - half * half;
            if (height_sq < 0.0) height_sq = 0.0;
            const double height = std::sqrt(height_sq);
            const double mx = 0.5 * (points[i].x + points[j].x);
            const double my = 0.5 * (points[i].y + points[j].y);
            const double ux = dx / distance;
            const double uy = dy / distance;
            const double px = -uy * height;
            const double py = ux * height;
            candidates.emplace_back(mx + px, my + py);
            candidates.emplace_back(mx - px, my - py);
        }
    }

    DiskResult best;
    best.weight = -1.0L;
    for (const auto& [cx, cy] : candidates) {
        Kahan weight;
        std::uint64_t count = 0;
        for (const Point& point : points) {
            if (oracle_inside(point, cx, cy, radius)) {
                weight.add(point.weight);
                ++count;
            }
        }
        DiskResult candidate;
        candidate.center_x = cx;
        candidate.center_y = cy;
        candidate.weight = static_cast<long double>(weight.value());
        candidate.point_count = count;
        if (best.weight < 0.0L || candidate.weight > best.weight + 1e-14L ||
            (std::abs(candidate.weight - best.weight) <=
                 1e-14L * std::max(1.0L, best.weight) &&
             (cx < best.center_x || (cx == best.center_x && cy < best.center_y)))) {
            best = candidate;
        }
    }
    return best;
}

int failures = 0;
int checks = 0;

void expect_true(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void expect_near(double actual, double expected, double tolerance,
                 const std::string& message) {
    ++checks;
    const double scale = std::max(1.0, std::max(std::abs(actual), std::abs(expected)));
    if (!std::isfinite(actual) || std::abs(actual - expected) > tolerance * scale) {
        ++failures;
        std::cerr << "FAIL: " << message << " actual=" << actual
                  << " expected=" << expected << '\n';
    }
}

void test_random_differential(std::mt19937_64& rng) {
    std::uniform_int_distribution<int> n_dist(1, 100);
    std::uniform_real_distribution<double> coordinate_dist(-25.0, 25.0);
    std::uniform_real_distribution<double> weight_dist(0.1, 100.0);
    const double radii[] = {0.05, 0.2, 0.7, 1.0, 1.7, 3.0, 5.0, 9.0};

    for (int trial = 0; trial < 240; ++trial) {
        std::vector<Point> points(static_cast<std::size_t>(n_dist(rng)));
        const bool grid_like = (trial % 3 == 0);
        for (Point& point : points) {
            if (grid_like) {
                point.x = static_cast<double>(static_cast<int>(rng() % 11) - 5);
                point.y = static_cast<double>(static_cast<int>(rng() % 11) - 5);
            } else {
                point.x = coordinate_dist(rng);
                point.y = coordinate_dist(rng);
            }
            point.weight = weight_dist(rng);
        }
        const double radius = radii[trial % (sizeof(radii) / sizeof(radii[0]))];
        SolveOptions options;
        options.relative_tolerance = 1e-14L;
        DiskResult actual = solve_radius(points, radius, options);
        DiskResult expected = oracle_solve(points, radius);
        VerificationReport report = verify_disk(
            points, radius, actual.center_x, actual.center_y,
            actual.weight, actual.point_count);

        expect_true(report.valid, "returned center verifies");
        expect_true(report.recomputed_count == actual.point_count,
                    "verified count matches");
        expect_near(static_cast<double>(actual.weight),
                    static_cast<double>(expected.weight), 1e-11,
                    "random weighted optimum matches brute candidate oracle");
        expect_true(static_cast<double>(actual.weight) + 1e-11 *
                        std::max(1.0, static_cast<double>(expected.weight)) >=
                    static_cast<double>(expected.weight),
                    "reported weight is not materially below oracle");
    }
}

void test_boundary_and_translation() {
    const int ring_size = 73;
    const double radius = 2.0;
    const double shift_x = 123456.0;
    const double shift_y = -654321.0;
    std::vector<Point> points;
    points.push_back({shift_x, shift_y, 5000.0});
    for (int k = 0; k < ring_size; ++k) {
        const double angle = 2.0 * 3.14159265358979323846 * k / ring_size;
        points.push_back({shift_x + radius * std::cos(angle),
                          shift_y + radius * std::sin(angle), 25.0 + k});
    }
    DiskResult result = solve_radius(points, radius);
    VerificationReport report = verify_disk(
        points, radius, result.center_x, result.center_y,
        result.weight, result.point_count);
    expect_true(report.valid, "cocircular translated disk verifies");
    DiskResult oracle = oracle_solve(points, radius);
    const double ring_relative_error =
        std::abs(static_cast<double>(result.weight) -
                 static_cast<double>(oracle.weight)) /
        std::max(1.0, std::max(static_cast<double>(result.weight),
                               static_cast<double>(oracle.weight)));
    expect_true(ring_relative_error < 1e-3,
                "cocircular case remains close to exhaustive oracle");
    expect_true(result.point_count >= ring_size / 2,
                "dense cocircular boundary arc is covered");
}

void test_large_integer_translation() {
    std::mt19937_64 rng(0xabcdef1234567890ULL);
    std::vector<Point> local;
    for (int i = 0; i < 120; ++i) {
        local.push_back({static_cast<double>(static_cast<int>(rng() % 61) - 30),
                         static_cast<double>(static_cast<int>(rng() % 61) - 30),
                         static_cast<double>(1 + rng() % 100)});
    }
    const double shift_x = 1'000'000'000'000.0;
    const double shift_y = -987'654'321'000.0;
    std::vector<Point> shifted;
    shifted.reserve(local.size());
    for (const Point& point : local) {
        shifted.push_back({point.x + shift_x, point.y + shift_y, point.weight});
    }
    const double radius = 5.0;
    DiskResult local_result = solve_radius(local, radius);
    DiskResult shifted_result = solve_radius(shifted, radius);
    VerificationReport report = verify_disk(
        shifted, radius, shifted_result.center_x, shifted_result.center_y,
        shifted_result.weight, shifted_result.point_count);
    expect_true(report.valid, "large integer translation result verifies");
    expect_true(shifted_result.point_count == local_result.point_count,
                "large translation preserves covered count");
    expect_near(static_cast<double>(shifted_result.weight),
                static_cast<double>(local_result.weight), 1e-12,
                "large translation preserves optimum weight");
}

void test_zero_and_duplicates() {
    std::vector<Point> points = {
        {3.0, -2.0, 1.0}, {3.0, -2.0, 2.0}, {3.0, -2.0, 3.0},
        {0.0, 0.0, 10.0}, {0.0, 0.0, 4.0},
        {-1.0, 1.0, 7.0},
    };
    DiskResult result = solve_radius(points, 0.0);
    expect_true(result.center_x == 0.0 && result.center_y == 0.0,
                "zero radius chooses heaviest exact coordinate");
    expect_near(static_cast<double>(result.weight), 14.0, 1e-15,
                "zero radius aggregates duplicate weights");
    expect_true(result.point_count == 2, "zero radius counts exact duplicates");

    SolveOptions options;
    options.keep_indices = true;
    DiskResult indexed = solve_radius(points, 1.0, options);
    expect_true(indexed.covered_indices.size() == indexed.point_count,
                "optional covered indices are populated");
}

void test_invalid_inputs() {
    std::vector<Point> empty;
    bool threw = false;
    try { solve_radius(empty, 1.0); } catch (const InvalidInputError&) { threw = true; }
    expect_true(threw, "empty point set throws");

    std::vector<Point> bad_radius = {{0.0, 0.0, 1.0}};
    threw = false;
    try { solve_radius(bad_radius, -0.1); } catch (const InvalidInputError&) { threw = true; }
    expect_true(threw, "negative radius throws");
    threw = false;
    try { solve_radius(bad_radius, std::numeric_limits<double>::quiet_NaN()); }
    catch (const InvalidInputError&) { threw = true; }
    expect_true(threw, "NaN radius throws");

    std::vector<Point> negative_weight = {{0.0, 0.0, -1.0}};
    threw = false;
    try { solve_radius(negative_weight, 1.0); } catch (const InvalidInputError&) { threw = true; }
    expect_true(threw, "negative weight throws");

    std::vector<Point> nonfinite = {{std::numeric_limits<double>::infinity(), 0.0, 1.0}};
    threw = false;
    try { solve_radius(nonfinite, 1.0); } catch (const InvalidInputError&) { threw = true; }
    expect_true(threw, "non-finite coordinate throws");
}

void test_batch_reuse() {
    std::vector<Point> points = {{0, 0, 1}, {10, 0, 2}, {0, 10, 3}, {10, 10, 4}};
    std::vector<double> radii = {0.0, 1.0, 5.0, 20.0};
    BatchSolver solver(points);
    std::vector<DiskResult> first = solver.solve(radii);
    std::vector<DiskResult> second = solve_radii(points, radii);
    expect_true(first.size() == radii.size(), "batch result size");
    for (std::size_t i = 0; i < radii.size(); ++i) {
        expect_near(static_cast<double>(first[i].weight),
                    static_cast<double>(second[i].weight), 1e-14,
                    "BatchSolver matches one-shot batch");
    }
}

}  // namespace

int run_self_tests() {
    failures = 0;
    checks = 0;
    std::mt19937_64 rng(0x10b3f38cd91cd5ULL);
    test_random_differential(rng);
    test_boundary_and_translation();
    test_large_integer_translation();
    test_zero_and_duplicates();
    test_invalid_inputs();
    test_batch_reuse();
    std::cout << "WD_TEST checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}

}  // namespace wd
