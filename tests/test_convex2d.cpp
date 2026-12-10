#include "gsb/convex2d.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace gsb::conv2d;
using Point = Vec2<double>;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED: " << expression << " at " << file << ':' << line << '\n';
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

bool nearlyEqual(Real lhs, Real rhs, Real tolerance = 1e-10L) {
    return std::fabs(lhs - rhs) <= tolerance;
}

struct SplitMix64 {
    std::uint64_t state;
    explicit SplitMix64(std::uint64_t seed = 0x123456789abcdef0ULL) : state(seed) {}

    std::uint64_t nextU64() {
        std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    double uniform(double low, double high) {
        double unit = static_cast<double>(nextU64() >> 11) * (1.0 / 9007199254740992.0);
        return low + (high - low) * unit;
    }

    int integer(int low, int high) {
        return low + static_cast<int>(nextU64() % static_cast<std::uint64_t>(high - low + 1));
    }
};

std::vector<Point> rectangle(double x0, double y0, double x1, double y1) {
    return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
}

std::vector<Point> randomEllipsePolygon(SplitMix64& rng, int count, double scale,
                                       double aspectX, double aspectY, double rotation,
                                       Point center) {
    std::vector<Point> points;
    points.reserve(static_cast<std::size_t>(count));
    double phase = rng.uniform(0.0, 2.0 * std::acos(-1.0));
    double cosRotation = std::cos(rotation);
    double sinRotation = std::sin(rotation);
    for (int i = 0; i < count; ++i) {
        double angle = phase + 2.0 * std::acos(-1.0) * i / count;
        double localX = std::cos(angle) * scale * aspectX;
        double localY = std::sin(angle) * scale * aspectY;
        double x = center.x + localX * cosRotation - localY * sinRotation;
        double y = center.y + localX * sinRotation + localY * cosRotation;
        points.push_back({x, y});
    }
    return points;
}

struct NaivePenetration {
    bool overlapping = true;
    Real depth = 0;
    Vec2<Real> translation{};
};

NaivePenetration naivePenetration(std::span<const Point> first,
                                  std::span<const Point> second) {
    NaivePenetration result;
    result.depth = std::numeric_limits<Real>::infinity();

    auto process = [&](std::span<const Point> polygon) {
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            Point a = polygon[i];
            Point b = polygon[(i + 1) % polygon.size()];
            Real ex = static_cast<Real>(b.x - a.x);
            Real ey = static_cast<Real>(b.y - a.y);
            Real length = std::hypot(ex, ey);
            Vec2<Real> axis{-ey / length, ex / length};

            Real amin = std::numeric_limits<Real>::infinity();
            Real amax = -std::numeric_limits<Real>::infinity();
            Real bmin = amin;
            Real bmax = amax;
            for (const Point& p : first) {
                Real value = axis.x * p.x + axis.y * p.y;
                amin = std::min(amin, value);
                amax = std::max(amax, value);
            }
            for (const Point& p : second) {
                Real value = axis.x * p.x + axis.y * p.y;
                bmin = std::min(bmin, value);
                bmax = std::max(bmax, value);
            }

            Real upper = amax - bmin;
            Real lower = bmax - amin;
            if (upper < 0 || lower < 0) {
                result.overlapping = false;
                return false;
            }
            Real upperDistance = std::max(upper, 0.0L);
            Real lowerDistance = std::max(lower, 0.0L);
            Real depth = std::min(upperDistance, lowerDistance);
            if (depth < result.depth) {
                result.depth = depth;
                if (upperDistance <= lowerDistance) {
                    result.translation = axis * (-depth);
                } else {
                    result.translation = axis * depth;
                }
            }
        }
        return true;
    };

    if (!process(first) || !process(second)) {
        return result;
    }
    if (!std::isfinite(result.depth)) {
        result.depth = 0;
    }
    return result;
}

void testKnownCases() {
    {
        auto a = rectangle(0, 0, 10, 10);
        auto b = rectangle(20, 0, 30, 10);
        PairSolution solution = solvePair(std::span<const Point>(a),
                                          std::span<const Point>(b));
        CHECK(solution.valid);
        CHECK(solution.status == PairStatus::Separated);
        CHECK(!solution.collision);
        CHECK(nearlyEqual(solution.distance, 10.0L, 1e-12L));
        CHECK(nearlyEqual(solution.separationVector.x, 10.0L, 1e-12L));
        CHECK(nearlyEqual(solution.separationVector.y, 0.0L, 1e-12L));
    }

    {
        auto a = rectangle(0, 0, 10, 10);
        auto b = rectangle(10, 0, 20, 10);
        PairSolution solution = solvePair(std::span<const Point>(a),
                                          std::span<const Point>(b));
        CHECK(solution.valid);
        CHECK(solution.collision);
        CHECK(solution.status == PairStatus::Touching);
        CHECK(nearlyEqual(solution.distance, 0.0L));
        CHECK(nearlyEqual(solution.penetrationDepth, 0.0L));
    }

    {
        auto a = rectangle(0, 0, 10, 10);
        auto b = rectangle(5, 5, 15, 15);
        PairSolution solution = solvePair(std::span<const Point>(a),
                                          std::span<const Point>(b));
        CHECK(solution.valid);
        CHECK(solution.collision);
        CHECK(solution.status == PairStatus::Overlapping);
        CHECK(nearlyEqual(solution.penetrationDepth, 5.0L, 1e-12L));
        CHECK(nearlyEqual(std::hypot(solution.translation.x, solution.translation.y),
                          solution.penetrationDepth, 1e-12L));
        std::vector<Point> shifted;
        for (const Point& p : a) {
            shifted.push_back({p.x + static_cast<double>(solution.translation.x),
                               p.y + static_cast<double>(solution.translation.y)});
        }
        Real after = bruteForceDistance(std::span<const Point>(shifted),
                                        std::span<const Point>(b));
        CHECK(after <= 1e-9L);
    }

    {
        auto a = rectangle(-50, -50, 50, 50);
        auto b = rectangle(-5, -5, 5, 5);
        PairSolution solution = solvePair(std::span<const Point>(a),
                                          std::span<const Point>(b));
        CHECK(solution.valid);
        CHECK(solution.collision);
        CHECK(nearlyEqual(solution.penetrationDepth, 55.0L, 1e-10L));
        std::vector<Point> shifted;
        for (const Point& p : a) {
            shifted.push_back({p.x + static_cast<double>(solution.translation.x),
                               p.y + static_cast<double>(solution.translation.y)});
        }
        Real after = bruteForceDistance(std::span<const Point>(shifted),
                                        std::span<const Point>(b));
        CHECK(after <= 1e-8L);
    }

    {
        std::vector<Point> collinear = {
            {0, 0}, {3, 0}, {7, 0}, {10, 0}, {10, 10}, {0, 10}};
        ValidationReport report = validateConvexPolygon(std::span<const Point>(collinear));
        CHECK(report.valid);
        auto polygon = ConvexPolygon<double>::create(collinear);
        CHECK(polygon.has_value());
        CHECK(polygon->size() == 4);

        auto other = rectangle(20, 0, 30, 10);
        PairSolution withCollinear = solvePair(*polygon,
            *ConvexPolygon<double>::create(other));
        PairSolution clean = solvePair(std::span<const Point>(rectangle(0, 0, 10, 10)),
                                       std::span<const Point>(other));
        CHECK(withCollinear.valid);
        CHECK(nearlyEqual(withCollinear.distance, clean.distance, 1e-12L));
    }

    {
        using IntegerPoint = Vec2<long long>;
        std::vector<IntegerPoint> a = {{0, 0}, {2, 0}, {2, 2}, {0, 2}};
        std::vector<IntegerPoint> touch = {{2, 0}, {5, 0}, {5, 2}, {2, 2}};
        std::vector<IntegerPoint> separated = {{5, 0}, {7, 0}, {7, 2}, {5, 2}};
        PairSolution touchSolution = solvePair(std::span<const IntegerPoint>(a),
                                                std::span<const IntegerPoint>(touch));
        CHECK(touchSolution.valid);
        CHECK(touchSolution.collision);
        CHECK(nearlyEqual(touchSolution.distance, 0.0L));

        PairSolution distanceSolution = solvePair(std::span<const IntegerPoint>(a),
                                                   std::span<const IntegerPoint>(separated));
        CHECK(distanceSolution.valid);
        CHECK(!distanceSolution.collision);
        CHECK(nearlyEqual(distanceSolution.distance, 3.0L, 1e-12L));
    }
}

void testInvalidInputs() {
    {
        std::vector<Point> tooFew = {{0, 0}, {1, 0}};
        CHECK(!validateConvexPolygon(std::span<const Point>(tooFew)).valid);
    }
    {
        std::vector<Point> duplicate = {{0, 0}, {0, 0}, {1, 0}, {1, 1}};
        ValidationReport report = validateConvexPolygon(std::span<const Point>(duplicate));
        CHECK(!report.valid);
        CHECK(report.code == ValidationCode::DuplicateVertex);
    }
    {
        std::vector<Point> zeroArea = {{0, 0}, {1, 1}, {2, 2}};
        ValidationReport report = validateConvexPolygon(std::span<const Point>(zeroArea));
        CHECK(!report.valid);
        CHECK(report.code == ValidationCode::ZeroArea);
    }
    {
        std::vector<Point> concave = {{0, 0}, {10, 0}, {10, 10}, {5, 5}, {0, 10}};
        ValidationReport report = validateConvexPolygon(std::span<const Point>(concave));
        CHECK(!report.valid);
        CHECK(report.code == ValidationCode::NonConvexOrder);
    }
    {
        std::vector<Point> pentagram = {
            {0.0, 1.0}, {-0.5877852523, -0.8090169944}, {0.9510565163, 0.3090169944},
            {-0.9510565163, 0.3090169944}, {0.5877852523, -0.8090169944}};
        CHECK(!validateConvexPolygon(std::span<const Point>(pentagram)).valid);
    }
    {
        std::vector<Point> nonFinite = {{0, 0}, {1, 0}, {1, std::numeric_limits<double>::infinity()}};
        CHECK(!validateConvexPolygon(std::span<const Point>(nonFinite)).valid);
    }
    {
        std::vector<Point> good = rectangle(0, 0, 1, 1);
        std::vector<Point> bad = {{0, 0}, {1, 0}};
        PairSolution solution = solvePair(std::span<const Point>(good),
                                           std::span<const Point>(bad));
        CHECK(!solution.valid);
        CHECK(solution.status == PairStatus::Invalid);
    }
}

void testRandomPairs() {
    SplitMix64 rng(987654321ULL);
    for (int trial = 0; trial < 3000; ++trial) {
        int countA = rng.integer(3, trial % 20 == 0 ? 260 : 48);
        int countB = rng.integer(3, trial % 20 == 1 ? 220 : 48);
        double scaleA = rng.uniform(0.5, 8.0);
        double scaleB = rng.uniform(0.5, 10.0);
        Point centerA = {rng.uniform(-3, 3), rng.uniform(-3, 3)};
        double centerDistance = rng.uniform(0.0, (scaleA + scaleB) * 1.7 + 6.0);
        double direction = rng.uniform(0.0, 2.0 * std::acos(-1.0));
        Point centerB = {centerA.x + std::cos(direction) * centerDistance,
                         centerA.y + std::sin(direction) * centerDistance};

        std::vector<Point> a = randomEllipsePolygon(
            rng, countA, scaleA, rng.uniform(0.45, 1.8), rng.uniform(0.45, 1.8),
            rng.uniform(0, 2 * std::acos(-1.0)), centerA);
        std::vector<Point> b = randomEllipsePolygon(
            rng, countB, scaleB, rng.uniform(0.45, 1.8), rng.uniform(0.45, 1.8),
            rng.uniform(0, 2 * std::acos(-1.0)), centerB);

        PairSolution solution = solvePair(std::span<const Point>(a),
                                           std::span<const Point>(b));
        if (!solution.valid) {
            std::cerr << "Random valid polygon rejected trial=" << trial
                      << " code=" << static_cast<int>(solution.error)
                      << " message=" << solution.message << '\n';
            CHECK(false);
            continue;
        }

        if (solution.status == PairStatus::Separated) {
            Real reference = bruteForceDistance(std::span<const Point>(a),
                                                std::span<const Point>(b));
            CHECK(nearlyEqual(solution.distance, reference, 1e-10L));
            Real reconstructed = std::hypot(
                solution.closestOnSecond.x - solution.closestOnFirst.x,
                solution.closestOnSecond.y - solution.closestOnFirst.y);
            CHECK(nearlyEqual(reconstructed, solution.distance, 1e-9L));
        } else {
            NaivePenetration reference = naivePenetration(a, b);
            CHECK(reference.overlapping);
            CHECK(nearlyEqual(solution.penetrationDepth, reference.depth, 1e-9L));
            CHECK(nearlyEqual(std::hypot(solution.translation.x, solution.translation.y),
                              solution.penetrationDepth, 1e-12L));

            std::vector<Point> shifted;
            shifted.reserve(a.size());
            for (const Point& p : a) {
                shifted.push_back({p.x + static_cast<double>(solution.translation.x),
                                   p.y + static_cast<double>(solution.translation.y)});
            }
            Real contactDistance = bruteForceDistance(std::span<const Point>(shifted),
                                                      std::span<const Point>(b));
            CHECK(contactDistance <= 1e-8L);
        }

        PairSolution repeat = solvePair(std::span<const Point>(a),
                                        std::span<const Point>(b));
        CHECK(repeat.status == solution.status);
        CHECK(nearlyEqual(repeat.distance, solution.distance, 0.0L));
        CHECK(nearlyEqual(repeat.penetrationDepth, solution.penetrationDepth, 0.0L));
    }
}

void testManyCollinearEdges() {
    std::vector<Point> base = rectangle(0, 0, 100, 100);
    std::vector<Point> dense;
    dense.push_back(base[0]);
    for (int i = 1; i < 200; ++i) {
        dense.push_back({100.0 * i / 200.0, 0.0});
    }
    dense.push_back(base[1]);
    for (int i = 1; i < 200; ++i) {
        dense.push_back({100.0, 100.0 * i / 200.0});
    }
    dense.push_back(base[2]);
    for (int i = 1; i < 200; ++i) {
        dense.push_back({100.0 - 100.0 * i / 200.0, 100.0});
    }
    dense.push_back(base[3]);
    for (int i = 1; i < 200; ++i) {
        dense.push_back({0.0, 100.0 - 100.0 * i / 200.0});
    }

    ValidationReport report = validateConvexPolygon(std::span<const Point>(dense));
    CHECK(report.valid);
    auto densePolygon = ConvexPolygon<double>::create(dense);
    CHECK(densePolygon.has_value());
    CHECK(densePolygon->size() == 4);

    std::vector<Point> other = rectangle(150, 20, 260, 140);
    PairSolution denseSolution = solvePair(*densePolygon,
                                           *ConvexPolygon<double>::create(other));
    PairSolution baseSolution = solvePair(std::span<const Point>(base),
                                          std::span<const Point>(other));
    CHECK(denseSolution.valid);
    CHECK(nearlyEqual(denseSolution.distance, baseSolution.distance, 1e-10L));
}

}  // namespace

int main() {
    testKnownCases();
    testInvalidInputs();
    testRandomPairs();
    testManyCollinearEdges();

    std::cout << "gsb convex2d tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
