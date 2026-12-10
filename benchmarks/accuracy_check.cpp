#include "gsb/convex2d.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace gsb::conv2d;
using Point = Vec2<double>;

namespace {

struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed) {}

    std::uint64_t next() {
        std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    double uniform(double low, double high) {
        return low + static_cast<double>(next() >> 11) *
                     (1.0 / 9007199254740992.0) * (high - low);
    }

    int integer(int low, int high) {
        return low + static_cast<int>(next() % static_cast<std::uint64_t>(high - low + 1));
    }
};

std::vector<Point> ellipse(Rng& rng, int count) {
    double scale = rng.uniform(1.0, 20.0);
    double ax = rng.uniform(0.5, 1.8);
    double ay = rng.uniform(0.5, 1.8);
    double rotation = rng.uniform(0, 2 * std::acos(-1.0));
    double phase = rng.uniform(0, 2 * std::acos(-1.0));
    Point center{rng.uniform(-5, 5), rng.uniform(-5, 5)};
    double c = std::cos(rotation);
    double s = std::sin(rotation);
    std::vector<Point> points;
    for (int i = 0; i < count; ++i) {
        double angle = phase + 2 * std::acos(-1.0) * i / count;
        double x = std::cos(angle) * scale * ax;
        double y = std::sin(angle) * scale * ay;
        points.push_back({center.x + x * c - y * s,
                          center.y + x * s + y * c});
    }
    return points;
}

Real naiveDepth(const std::vector<Point>& a, const std::vector<Point>& b) {
    Real best = std::numeric_limits<Real>::infinity();
    auto axes = [&](const std::vector<Point>& polygon, auto&& process) {
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            Point p = polygon[i];
            Point q = polygon[(i + 1) % polygon.size()];
            Real ex = q.x - p.x;
            Real ey = q.y - p.y;
            Real length = std::hypot(ex, ey);
            Vec2<Real> axis{-ey / length, ex / length};
            process(axis, a, b);
        }
    };
    auto evaluate = [&](Vec2<Real> axis, const std::vector<Point>& first,
                        const std::vector<Point>& second) {
        Real amin = std::numeric_limits<Real>::infinity();
        Real amax = -amin;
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
            best = -1;
            return;
        }
        best = std::min(best, std::max(Real(0), std::min(upper, lower)));
    };
    axes(a, evaluate);
    if (best < 0) {
        return -1;
    }
    axes(b, evaluate);
    return best;
}

}  // namespace

int main() {
    Rng rng(20261211ULL);
    Real maximumDistanceError = 0;
    Real maximumDepthError = 0;
    int separated = 0;
    int overlapping = 0;

    for (int trial = 0; trial < 20000; ++trial) {
        std::vector<Point> a = ellipse(rng, rng.integer(3, 180));
        std::vector<Point> b = ellipse(rng, rng.integer(3, 180));

        double radiusA = 0;
        double radiusB = 0;
        for (const Point& p : a) radiusA = std::max(radiusA, std::hypot(p.x, p.y));
        for (const Point& p : b) radiusB = std::max(radiusB, std::hypot(p.x, p.y));

        double distance = rng.uniform(0.0, radiusA + radiusB + 12.0);
        double angle = rng.uniform(0.0, 2 * std::acos(-1.0));
        Point shift{std::cos(angle) * distance, std::sin(angle) * distance};
        for (Point& p : b) {
            p.x += shift.x;
            p.y += shift.y;
        }

        PairSolution solution = solvePair(std::span<const Point>(a),
                                          std::span<const Point>(b));
        if (!solution.valid) {
            std::cerr << "invalid random polygon at trial " << trial << '\n';
            return 1;
        }

        if (solution.status == PairStatus::Separated) {
            ++separated;
            Real reference = bruteForceDistance(std::span<const Point>(a),
                                                std::span<const Point>(b));
            maximumDistanceError = std::max(
                maximumDistanceError, std::fabs(solution.distance - reference));
        } else {
            ++overlapping;
            Real referenceDepth = naiveDepth(a, b);
            if (referenceDepth < 0) {
                std::cerr << "reference says separated but solver overlaps trial "
                          << trial << '\n';
                return 1;
            }
            maximumDepthError = std::max(
                maximumDepthError,
                std::fabs(solution.penetrationDepth - referenceDepth));

            std::vector<Point> shifted;
            shifted.reserve(a.size());
            for (const Point& p : a) {
                shifted.push_back({p.x + static_cast<double>(solution.translation.x),
                                   p.y + static_cast<double>(solution.translation.y)});
            }
            Real contact = bruteForceDistance(std::span<const Point>(shifted),
                                              std::span<const Point>(b));
            if (contact > 1e-8L) {
                std::cerr << "MTV does not reach contact trial " << trial
                          << " contact=" << contact << '\n';
                return 1;
            }
        }
    }

    std::cout << "accuracy trials=20000 separated=" << separated
              << " overlapping=" << overlapping << '\n';
    std::cout << "max_distance_error=" << std::scientific << maximumDistanceError << '\n';
    std::cout << "max_penetration_error=" << maximumDepthError << '\n';
    if (maximumDistanceError > 1e-10L || maximumDepthError > 1e-9L) {
        std::cerr << "Accuracy threshold failed\n";
        return 1;
    }
    std::cout << "ACCURACY PASS\n";
    return 0;
}
