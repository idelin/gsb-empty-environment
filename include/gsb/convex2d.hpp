#ifndef GSB_CONVEX2D_HPP
#define GSB_CONVEX2D_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace gsb::conv2d {

using Real = long double;

template <class T>
struct Vec2 {
    T x{};
    T y{};

    constexpr Vec2() = default;
    constexpr Vec2(T x_value, T y_value) : x(x_value), y(y_value) {}
};

template <class T>
constexpr Vec2<T> operator+(const Vec2<T>& lhs, const Vec2<T>& rhs) {
    return {lhs.x + rhs.x, lhs.y + rhs.y};
}

template <class T>
constexpr Vec2<T> operator-(const Vec2<T>& lhs, const Vec2<T>& rhs) {
    return {lhs.x - rhs.x, lhs.y - rhs.y};
}

template <class T>
constexpr Vec2<T> operator*(const Vec2<T>& value, T scale) {
    return {value.x * scale, value.y * scale};
}

template <class T>
constexpr Vec2<T> operator*(T scale, const Vec2<T>& value) {
    return value * scale;
}

template <class T>
constexpr bool operator==(const Vec2<T>& lhs, const Vec2<T>& rhs) {
    return lhs.x == rhs.x && lhs.y == rhs.y;
}

template <class T>
constexpr T dot(const Vec2<T>& lhs, const Vec2<T>& rhs) {
    return lhs.x * rhs.x + lhs.y * rhs.y;
}

template <class T>
constexpr T cross(const Vec2<T>& lhs, const Vec2<T>& rhs) {
    return lhs.x * rhs.y - lhs.y * rhs.x;
}

template <class T>
constexpr T norm2(const Vec2<T>& value) {
    return dot(value, value);
}

template <class T>
Vec2<Real> asReal(const Vec2<T>& value) {
    return {static_cast<Real>(value.x), static_cast<Real>(value.y)};
}

inline Real realPi() {
    return std::acos(-static_cast<Real>(1));
}

inline Real realEpsilon() {
    return std::numeric_limits<Real>::epsilon();
}

// Angular slack used only for collinear degeneracy and validator predicates.
// At ordinary engine scales its geometric effect is below the 1e-10 target.
inline Real collinearAngleTolerance() {
    return static_cast<Real>(1e-12);
}

inline int signOf(Real value) {
    return (value > 0) - (value < 0);
}

enum class ValidationCode {
    Ok = 0,
    TooFewVertices,
    NonFiniteCoordinate,
    DuplicateVertex,
    ZeroArea,
    NonConvexOrder,
    InvalidInput
};

struct ValidationReport {
    bool valid = false;
    ValidationCode code = ValidationCode::Ok;
    std::size_t index = 0;
    std::string message;
};

inline ValidationReport makeReport(ValidationCode code, std::size_t index,
                                  std::string message) {
    return {false, code, index, std::move(message)};
}

#if defined(__SIZEOF_INT128__)
using gsb_i128 = __int128_t;
#endif

template <class T>
int orientationSign(const Vec2<T>& origin, const Vec2<T>& first,
                     const Vec2<T>& second) {
    if constexpr (std::is_integral_v<T>) {
#if defined(__SIZEOF_INT128__)
        gsb_i128 ax = static_cast<gsb_i128>(first.x) - origin.x;
        gsb_i128 ay = static_cast<gsb_i128>(first.y) - origin.y;
        gsb_i128 bx = static_cast<gsb_i128>(second.x) - origin.x;
        gsb_i128 by = static_cast<gsb_i128>(second.y) - origin.y;
        gsb_i128 value = ax * by - ay * bx;
        return (value > 0) - (value < 0);
#else
        Real ax = static_cast<Real>(first.x) - origin.x;
        Real ay = static_cast<Real>(first.y) - origin.y;
        Real bx = static_cast<Real>(second.x) - origin.x;
        Real by = static_cast<Real>(second.y) - origin.y;
        return signOf(ax * by - ay * bx);
#endif
    } else {
        Real ax = static_cast<Real>(first.x) - origin.x;
        Real ay = static_cast<Real>(first.y) - origin.y;
        Real bx = static_cast<Real>(second.x) - origin.x;
        Real by = static_cast<Real>(second.y) - origin.y;
        return signOf(ax * by - ay * bx);
    }
}

template <class T>
bool pointIsFinite(const Vec2<T>& point) {
    if constexpr (std::is_floating_point_v<T>) {
        return std::isfinite(point.x) && std::isfinite(point.y);
    } else {
        return true;
    }
}

// Orientation sign with a conservative floating-point rounding bound.
// Integral coordinates always use exact wide integers; only floating inputs
// treat a few rounding ULPs as collinear.
template <class T>
int robustOrientationSign(const Vec2<T>& origin, const Vec2<T>& first,
                          const Vec2<T>& second) {
    if constexpr (std::is_integral_v<T>) {
        return orientationSign(origin, first, second);
    } else {
        Real ax = static_cast<Real>(first.x) - origin.x;
        Real ay = static_cast<Real>(first.y) - origin.y;
        Real bx = static_cast<Real>(second.x) - origin.x;
        Real by = static_cast<Real>(second.y) - origin.y;
        Real value = ax * by - ay * bx;
        Real errorBound = 256 * realEpsilon() *
                          (std::fabs(ax * by) + std::fabs(ay * bx) +
                           std::numeric_limits<Real>::min());
        if (std::fabs(value) <= errorBound) {
            return 0;
        }
        return signOf(value);
    }
}

template <class T>
int consecutiveTurnSign(const Vec2<T>& previous, const Vec2<T>& current,
                        const Vec2<T>& next) {
    if constexpr (std::is_integral_v<T>) {
        return orientationSign(previous, current, next);
    } else {
        Vec2<Real> firstEdge = asReal(current) - asReal(previous);
        Vec2<Real> secondEdge = asReal(next) - asReal(current);
        Real turn = cross(firstEdge, secondEdge);
        Real lengthProduct = std::sqrt(norm2(firstEdge) * norm2(secondEdge));
        Real bound = (collinearAngleTolerance() + 1024 * realEpsilon()) *
                     lengthProduct;
        if (std::fabs(turn) <= bound) {
            return 0;
        }
        return signOf(turn);
    }
}

// Removes collinear interior points while preserving cyclic corner order.
// Opposite-direction backtracking is retained for the strict validator.
template <class T>
std::vector<Vec2<T>> simplifyCollinearOrder(std::span<const Vec2<T>> points) {
    std::vector<Vec2<T>> simplified;
    simplified.reserve(points.size());
    std::size_t count = points.size();

    for (std::size_t i = 0; i < count; ++i) {
        const Vec2<T>& previous = points[(i + count - 1) % count];
        const Vec2<T>& current = points[i];
        const Vec2<T>& next = points[(i + 1) % count];

        if (consecutiveTurnSign(previous, current, next) == 0) {
            Vec2<Real> firstEdge = asReal(current) - asReal(previous);
            Vec2<Real> secondEdge = asReal(next) - asReal(current);
            if (dot(firstEdge, secondEdge) >= 0) {
                continue;
            }
        }
        simplified.push_back(current);
    }
    return simplified;
}

namespace detail {

inline bool sameCoordinate(const Vec2<Real>& lhs, const Vec2<Real>& rhs) {
    return lhs.x == rhs.x && lhs.y == rhs.y;
}

}  // namespace detail

// Validates the cyclic order and returns the strict convex-hull corners in
// counter-clockwise order. Collinear boundary vertices are accepted and removed
// from the canonical representation because they do not change the solid.
template <class T>
bool canonicalizeConvex(std::span<const Vec2<T>> points,
                        std::vector<Vec2<T>>& canonical,
                        ValidationReport& report) {
    report = ValidationReport{};
    canonical.clear();

    std::size_t count = points.size();
    if (count < 3) {
        report = makeReport(ValidationCode::TooFewVertices, count,
                            "A convex polygon requires at least three vertices");
        return false;
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (!pointIsFinite(points[i])) {
            report = makeReport(ValidationCode::NonFiniteCoordinate, i,
                                "Polygon coordinates must be finite");
            return false;
        }
    }

    std::vector<Vec2<T>> sorted(points.begin(), points.end());
    std::sort(sorted.begin(), sorted.end(), [](const Vec2<T>& lhs,
                                               const Vec2<T>& rhs) {
        if (lhs.x != rhs.x) {
            return lhs.x < rhs.x;
        }
        return lhs.y < rhs.y;
    });

    for (std::size_t i = 1; i < sorted.size(); ++i) {
        if (sorted[i] == sorted[i - 1]) {
            report = makeReport(ValidationCode::DuplicateVertex, i,
                                "Polygon contains coincident vertices");
            return false;
        }
    }

    canonical = simplifyCollinearOrder(points);

    if (canonical.size() < 3) {
        report = makeReport(ValidationCode::ZeroArea, 0,
                            "Polygon is collinear or has zero area");
        return false;
    }
    points = std::span<const Vec2<T>>(canonical);
    count = canonical.size();

    std::vector<Vec2<T>> hull;
    hull.reserve(sorted.size() + 1);
    for (const Vec2<T>& point : sorted) {
        while (hull.size() >= 2 &&
               consecutiveTurnSign(hull[hull.size() - 2], hull.back(), point) <= 0) {
            hull.pop_back();
        }
        hull.push_back(point);
    }

    const std::size_t lowerHullSize = hull.size();
    for (std::size_t reverseIndex = sorted.size() - 1; reverseIndex > 0; --reverseIndex) {
        const Vec2<T>& point = sorted[reverseIndex - 1];
        while (hull.size() > lowerHullSize &&
               consecutiveTurnSign(hull[hull.size() - 2], hull.back(), point) <= 0) {
            hull.pop_back();
        }
        hull.push_back(point);
    }
    hull.pop_back();

    if (hull.size() < 3) {
        report = makeReport(ValidationCode::ZeroArea, 0,
                            "Polygon is collinear or has zero area");
        return false;
    }

    int areaStep = 0;
    if constexpr (std::is_integral_v<T>) {
#if defined(__SIZEOF_INT128__)
        gsb_i128 areaTwice = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const Vec2<T>& current = points[i];
            const Vec2<T>& next = points[(i + 1) % count];
            areaTwice += static_cast<gsb_i128>(current.x) * next.y -
                         static_cast<gsb_i128>(current.y) * next.x;
        }
        areaStep = signOf(static_cast<Real>(areaTwice));
#else
        Real areaTwice = 0;
        for (std::size_t i = 0; i < count; ++i) {
            Vec2<Real> current = asReal(points[i]);
            Vec2<Real> next = asReal(points[(i + 1) % count]);
            areaTwice += current.x * next.y - current.y * next.x;
        }
        areaStep = signOf(areaTwice);
#endif
    } else {
        Real areaTwice = 0;
        for (std::size_t i = 0; i < count; ++i) {
            Vec2<Real> current = asReal(points[i]);
            Vec2<Real> next = asReal(points[(i + 1) % count]);
            areaTwice += current.x * next.y - current.y * next.x;
        }
        areaStep = signOf(areaTwice);
    }

    if (areaStep == 0) {
        report = makeReport(ValidationCode::ZeroArea, 0,
                            "Signed polygon area is zero");
        return false;
    }

    const std::size_t hullCount = hull.size();
    bool directOrderMatches = (canonical.size() == hullCount);
    if (directOrderMatches) {
        long long hullStart = -1;
        for (std::size_t side = 0; side < hullCount; ++side) {
            if (hull[side] == canonical[0]) {
                hullStart = static_cast<long long>(side);
                break;
            }
        }
        if (hullStart < 0) {
            directOrderMatches = false;
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                long long expected = hullStart +
                                     static_cast<long long>(areaStep) *
                                         static_cast<long long>(i);
                expected %= static_cast<long long>(hullCount);
                if (expected < 0) {
                    expected += static_cast<long long>(hullCount);
                }
                if (!(canonical[i] == hull[static_cast<std::size_t>(expected)])) {
                    directOrderMatches = false;
                    break;
                }
            }
        }
    }

    auto sideMatches = [&](const Vec2<T>& start, const Vec2<T>& finish,
                            std::size_t sideIndex) -> bool {
        const Vec2<T>& hullStart = hull[sideIndex];
        const Vec2<T>& hullFinish = hull[(sideIndex + 1) % hullCount];

        if constexpr (std::is_integral_v<T>) {
#if defined(__SIZEOF_INT128__)
            gsb_i128 ex = static_cast<gsb_i128>(hullFinish.x) - hullStart.x;
            gsb_i128 ey = static_cast<gsb_i128>(hullFinish.y) - hullStart.y;
            gsb_i128 ax = static_cast<gsb_i128>(start.x) - hullStart.x;
            gsb_i128 ay = static_cast<gsb_i128>(start.y) - hullStart.y;
            gsb_i128 bx = static_cast<gsb_i128>(finish.x) - hullStart.x;
            gsb_i128 by = static_cast<gsb_i128>(finish.y) - hullStart.y;

            if (ex * ay - ey * ax != 0 || ex * by - ey * bx != 0) {
                return false;
            }
            gsb_i128 startParameter = ax * ex + ay * ey;
            gsb_i128 finishParameter = bx * ex + by * ey;
            gsb_i128 edgeLength2 = ex * ex + ey * ey;
            if (startParameter < 0 || startParameter > edgeLength2 ||
                finishParameter < 0 || finishParameter > edgeLength2) {
                return false;
            }

            gsb_i128 dx = static_cast<gsb_i128>(finish.x) - start.x;
            gsb_i128 dy = static_cast<gsb_i128>(finish.y) - start.y;
            gsb_i128 direction = dx * ex + dy * ey;
            return areaStep > 0 ? direction > 0 : direction < 0;
#else
            Vec2<Real> edge = asReal(hullFinish) - asReal(hullStart);
            Vec2<Real> startOffset = asReal(start) - asReal(hullStart);
            Vec2<Real> finishOffset = asReal(finish) - asReal(hullStart);
            Real startCross = cross(edge, startOffset);
            Real finishCross = cross(edge, finishOffset);
            if (startCross != 0 || finishCross != 0) {
                return false;
            }
            Real edgeLength2 = norm2(edge);
            Real startT = dot(startOffset, edge) / edgeLength2;
            Real finishT = dot(finishOffset, edge) / edgeLength2;
            if (startT < 0 || startT > 1 || finishT < 0 || finishT > 1) {
                return false;
            }
            Vec2<Real> travel = asReal(finish) - asReal(start);
            Real direction = dot(travel, edge);
            return areaStep > 0 ? direction > 0 : direction < 0;
#endif
        } else {
            Vec2<Real> edge = asReal(hullFinish) - asReal(hullStart);
            Vec2<Real> startOffset = asReal(start) - asReal(hullStart);
            Vec2<Real> finishOffset = asReal(finish) - asReal(hullStart);

            Real startCross = cross(edge, startOffset);
            Real finishCross = cross(edge, finishOffset);
            Real edgeLength = std::sqrt(norm2(edge));
            Real startOffsetLength = std::sqrt(norm2(startOffset));
            Real finishOffsetLength = std::sqrt(norm2(finishOffset));
            Real crossTolerance = collinearAngleTolerance() +
                                 1024 * realEpsilon();
            Real crossBound = crossTolerance * edgeLength *
                              (startOffsetLength + finishOffsetLength);
            if (std::fabs(startCross) > crossBound ||
                std::fabs(finishCross) > crossBound) {
                return false;
            }

            Real edgeLength2 = norm2(edge);
            Real startT = dot(startOffset, edge) / edgeLength2;
            Real finishT = dot(finishOffset, edge) / edgeLength2;
            Real parameterTolerance = collinearAngleTolerance() +
                                      4096 * realEpsilon();
            if (startT < -parameterTolerance || startT > 1 + parameterTolerance ||
                finishT < -parameterTolerance || finishT > 1 + parameterTolerance) {
                return false;
            }

            Vec2<Real> travel = asReal(finish) - asReal(start);
            Real direction = dot(travel, edge);
            return areaStep > 0 ? direction > 0 : direction < 0;
        }
    };

    if (!directOrderMatches) {
        int firstSide = -1;
        for (std::size_t side = 0; side < hullCount; ++side) {
            if (sideMatches(points[0], points[1], side)) {
                firstSide = static_cast<int>(side);
                break;
            }
        }

        if (firstSide < 0) {
            report = makeReport(ValidationCode::NonConvexOrder, 0,
                                "First edge is not a boundary edge of the convex hull");
            return false;
        }
        int previousSide = firstSide;
        int lastSide = firstSide;

        for (std::size_t i = 1; i < count; ++i) {
            std::size_t nextIndex = (i + 1) % count;
            int previous = previousSide;
            int sameSide = previous;
            int advancedSide = (previous + areaStep + static_cast<int>(hullCount)) %
                               static_cast<int>(hullCount);
            int currentSide = -1;

            if (sideMatches(points[i], points[nextIndex],
                            static_cast<std::size_t>(sameSide))) {
                currentSide = sameSide;
            } else if (sideMatches(points[i], points[nextIndex],
                                   static_cast<std::size_t>(advancedSide))) {
                currentSide = advancedSide;
            } else {
                report = makeReport(ValidationCode::NonConvexOrder, i,
                                    "Vertex order is not a convex boundary traversal");
                return false;
            }
            previousSide = currentSide;
            lastSide = currentSide;
        }

        int closureSide = (lastSide + areaStep + static_cast<int>(hullCount)) %
                          static_cast<int>(hullCount);
        if (firstSide != lastSide && firstSide != closureSide) {
            report = makeReport(ValidationCode::NonConvexOrder, count - 1,
                                "Polygon boundary does not close in convex order");
            return false;
        }
    }

    canonical = std::move(hull);
    report.valid = true;
    report.code = ValidationCode::Ok;
    report.message.clear();
    return true;
}

template <class T>
ValidationReport validateConvexPolygon(std::span<const Vec2<T>> points) {
    ValidationReport report;
    std::vector<Vec2<T>> canonical;
    canonicalizeConvex(points, canonical, report);
    return report;
}

// Immutable, validated convex polygon. Collinear boundary vertices are
// compressed to strict corners; edge angles support O(log n) support queries.
template <class T>
class ConvexPolygon {
public:
    using coordinate_type = T;

    ConvexPolygon() = default;

    static std::optional<ConvexPolygon> create(std::span<const Vec2<T>> points,
                                                ValidationReport* report = nullptr) {
        ConvexPolygon polygon;
        ValidationReport localReport;
        if (!canonicalizeConvex(points, polygon.vertices_, localReport)) {
            if (report != nullptr) {
                *report = std::move(localReport);
            }
            return std::nullopt;
        }
        polygon.buildAcceleration();
        if (report != nullptr) {
            *report = std::move(localReport);
        }
        return polygon;
    }

    const std::vector<Vec2<T>>& vertices() const noexcept {
        return vertices_;
    }

    std::size_t size() const noexcept {
        return vertices_.size();
    }

    const std::vector<Real>& edgeAngles() const noexcept {
        return edgeAngles_;
    }

    Real extent() const noexcept {
        return extent_;
    }

private:
    std::vector<Vec2<T>> vertices_;
    std::vector<Real> edgeAngles_;
    Real extent_ = 1;

    void buildAcceleration() {
        const std::size_t count = vertices_.size();
        std::size_t start = 0;
        for (std::size_t i = 1; i < count; ++i) {
            if (vertices_[i].y < vertices_[start].y ||
                (vertices_[i].y == vertices_[start].y &&
                 vertices_[i].x < vertices_[start].x)) {
                start = i;
            }
        }
        std::rotate(vertices_.begin(),
                    vertices_.begin() + static_cast<std::ptrdiff_t>(start),
                    vertices_.end());

        for (std::size_t i = 0; i < count; ++i) {
            Vec2<Real> edge = asReal(vertices_[(i + 1) % count]) -
                              asReal(vertices_[i]);
            extent_ = std::max(extent_, std::hypot(edge.x, edge.y));
            extent_ = std::max(extent_, std::hypot(asReal(vertices_[i]).x,
                                                   asReal(vertices_[i]).y));
        }
        if (count <= 128) {
            edgeAngles_.clear();
            return;
        }

        edgeAngles_.assign(count, 0);
        Real previousRawAngle = 0;
        Real accumulatedAngle = 0;
        for (std::size_t i = 0; i < count; ++i) {
            Vec2<Real> edge = asReal(vertices_[(i + 1) % count]) -
                              asReal(vertices_[i]);
            Real rawAngle = std::atan2(edge.y, edge.x);
            if (i == 0) {
                edgeAngles_[i] = rawAngle;
                accumulatedAngle = rawAngle;
            } else {
                Real delta = rawAngle - previousRawAngle;
                const Real twoPi = 2 * realPi();
                while (delta <= -realPi()) {
                    delta += twoPi;
                }
                while (delta > realPi()) {
                    delta -= twoPi;
                }
                accumulatedAngle += delta;
                edgeAngles_[i] = accumulatedAngle;
            }
            previousRawAngle = rawAngle;

            Real radius = std::hypot(edge.x, edge.y);
            extent_ = std::max(extent_, radius);
            extent_ = std::max(extent_, std::hypot(asReal(vertices_[i]).x,
                                                   asReal(vertices_[i]).y));
        }
    }
};

template <class T>
int supportMaxIndex(const ConvexPolygon<T>& polygon, Vec2<Real> direction) {
    const std::vector<Vec2<T>>& vertices = polygon.vertices();
    const std::size_t count = vertices.size();

    if (count <= 128 || polygon.edgeAngles().empty()) {
        int best = 0;
        Real bestValue = dot(asReal(vertices[0]), direction);
        for (std::size_t i = 1; i < count; ++i) {
            Real value = dot(asReal(vertices[i]), direction);
            if (value > bestValue) {
                bestValue = value;
                best = static_cast<int>(i);
            }
        }
        return best;
    }

    const Real pi = realPi();
    Real crossingAngle = std::atan2(direction.y, direction.x) + pi / 2;
    const Real firstAngle = polygon.edgeAngles().front();
    const Real fullTurn = 2 * pi;
    const Real intervalEnd = firstAngle + fullTurn;

    while (crossingAngle < firstAngle) {
        crossingAngle += fullTurn;
    }
    while (crossingAngle >= intervalEnd) {
        crossingAngle -= fullTurn;
    }

    const std::vector<Real>& angles = polygon.edgeAngles();
    auto it = std::lower_bound(angles.begin(), angles.end(), crossingAngle);
    std::size_t index = static_cast<std::size_t>(it - angles.begin());
    if (index == count) {
        return 0;
    }
    return static_cast<int>(index);
}

template <class T>
std::pair<Real, Real> projectRange(const ConvexPolygon<T>& polygon,
                                    Vec2<Real> axis) {
    int maxIndex = supportMaxIndex(polygon, axis);
    Real maximum = dot(asReal(polygon.vertices()[maxIndex]), axis);

    Vec2<Real> opposite{-axis.x, -axis.y};
    int minIndex = supportMaxIndex(polygon, opposite);
    Real maximumAlongOpposite = dot(asReal(polygon.vertices()[minIndex]), opposite);
    Real minimum = -maximumAlongOpposite;

    if (minimum > maximum) {
        std::swap(minimum, maximum);
    }
    return {minimum, maximum};
}

struct PointSegmentClosest {
    Real distance2;
    Vec2<Real> point;
    Real parameter;
};

inline PointSegmentClosest closestPointOnSegment(Vec2<Real> point,
                                                 Vec2<Real> start,
                                                 Vec2<Real> finish) {
    Vec2<Real> edge = finish - start;
    Real length2 = norm2(edge);
    if (length2 <= 0) {
        return {norm2(point - start), start, 0};
    }
    Real parameter = dot(point - start, edge) / length2;
    parameter = std::clamp(parameter, static_cast<Real>(0), static_cast<Real>(1));
    Vec2<Real> closest = start + edge * parameter;
    return {norm2(point - closest), closest, parameter};
}

struct SegmentClosest {
    Real distance2 = std::numeric_limits<Real>::infinity();
    Vec2<Real> first{};
    Vec2<Real> second{};
};

inline SegmentClosest segmentClosest(Vec2<Real> firstStart,
                                     Vec2<Real> firstFinish,
                                     Vec2<Real> secondStart,
                                     Vec2<Real> secondFinish) {
    SegmentClosest best;

    auto consider = [&](Vec2<Real> firstPoint, Vec2<Real> secondPoint) {
        Real distance2 = norm2(firstPoint - secondPoint);
        if (distance2 < best.distance2) {
            best.distance2 = distance2;
            best.first = firstPoint;
            best.second = secondPoint;
        }
    };

    PointSegmentClosest toFirst =
        closestPointOnSegment(secondStart, firstStart, firstFinish);
    consider(toFirst.point, secondStart);

    toFirst = closestPointOnSegment(secondFinish, firstStart, firstFinish);
    consider(toFirst.point, secondFinish);

    PointSegmentClosest toSecond =
        closestPointOnSegment(firstStart, secondStart, secondFinish);
    consider(firstStart, toSecond.point);

    toSecond = closestPointOnSegment(firstFinish, secondStart, secondFinish);
    consider(firstFinish, toSecond.point);

    Vec2<Real> firstEdge = firstFinish - firstStart;
    Vec2<Real> secondEdge = secondFinish - secondStart;
    Vec2<Real> offset = firstStart - secondStart;

    Real aa = norm2(firstEdge);
    Real bb = dot(firstEdge, secondEdge);
    Real cc = norm2(secondEdge);
    Real dd = dot(offset, firstEdge);
    Real ee = dot(offset, secondEdge);
    Real determinant = aa * cc - bb * bb;
    Real determinantScale = aa * cc;

    if (determinant > 256 * realEpsilon() * std::max<Real>(1, determinantScale)) {
        Real firstParameter = (bb * ee - cc * dd) / determinant;
        Real secondParameter = (aa * ee - bb * dd) / determinant;
        Real parameterTolerance = 256 * realEpsilon();
        if (firstParameter >= -parameterTolerance &&
            firstParameter <= 1 + parameterTolerance &&
            secondParameter >= -parameterTolerance &&
            secondParameter <= 1 + parameterTolerance) {
            firstParameter = std::clamp(firstParameter, static_cast<Real>(0),
                                        static_cast<Real>(1));
            secondParameter = std::clamp(secondParameter, static_cast<Real>(0),
                                         static_cast<Real>(1));
            Vec2<Real> firstPoint = firstStart + firstEdge * firstParameter;
            Vec2<Real> secondPoint = secondStart + secondEdge * secondParameter;
            consider(firstPoint, secondPoint);
        }
    }

    return best;
}

template <class T>
Real bruteForceDistance(std::span<const Vec2<T>> first,
                        std::span<const Vec2<T>> second,
                        Vec2<Real>* closestOnFirst = nullptr,
                        Vec2<Real>* closestOnSecond = nullptr) {
    Real bestDistance2 = std::numeric_limits<Real>::infinity();
    Vec2<Real> bestFirst{};
    Vec2<Real> bestSecond{};

    for (std::size_t i = 0; i < first.size(); ++i) {
        Vec2<Real> a0 = asReal(first[i]);
        Vec2<Real> a1 = asReal(first[(i + 1) % first.size()]);
        for (std::size_t j = 0; j < second.size(); ++j) {
            Vec2<Real> b0 = asReal(second[j]);
            Vec2<Real> b1 = asReal(second[(j + 1) % second.size()]);
            SegmentClosest candidate = segmentClosest(a0, a1, b0, b1);
            if (candidate.distance2 < bestDistance2) {
                bestDistance2 = candidate.distance2;
                bestFirst = candidate.first;
                bestSecond = candidate.second;
            }
        }
    }

    if (closestOnFirst != nullptr) {
        *closestOnFirst = bestFirst;
    }
    if (closestOnSecond != nullptr) {
        *closestOnSecond = bestSecond;
    }
    return std::sqrt(bestDistance2);
}

template <class T>
Real bruteForceDistance(const ConvexPolygon<T>& first,
                        const ConvexPolygon<T>& second,
                        Vec2<Real>* closestOnFirst = nullptr,
                        Vec2<Real>* closestOnSecond = nullptr) {
    return bruteForceDistance(std::span<const Vec2<T>>(first.vertices()),
                              std::span<const Vec2<T>>(second.vertices()),
                              closestOnFirst, closestOnSecond);
}

struct SatResult {
    bool separated = false;
    Real penetrationDepth = 0;
    Vec2<Real> translation{};
    Vec2<Real> normal{};
};

namespace detail {

struct AxisCandidate {
    bool separated = false;
    Real depth = 0;
    Vec2<Real> translation{};
    Vec2<Real> normal{};
};

template <class T>
AxisCandidate analyzeAxis(const ConvexPolygon<T>& first,
                          const ConvexPolygon<T>& second,
                          Vec2<Real> axis, Real tolerance) {
    auto [firstMin, firstMax] = projectRange(first, axis);
    auto [secondMin, secondMax] = projectRange(second, axis);

    Real upperMinkowski = firstMax - secondMin;
    Real lowerMinkowskiDistance = secondMax - firstMin;

    if (upperMinkowski < -tolerance || lowerMinkowskiDistance < -tolerance) {
        return {true, 0, {}, {}};
    }

    Real upperDistance = std::max(upperMinkowski, static_cast<Real>(0));
    Real lowerDistance = std::max(lowerMinkowskiDistance, static_cast<Real>(0));
    AxisCandidate candidate;
    candidate.separated = false;

    if (upperDistance <= lowerDistance) {
        candidate.depth = upperDistance;
        candidate.normal = axis * static_cast<Real>(-1);
        candidate.translation = candidate.normal * upperDistance;
    } else {
        candidate.depth = lowerDistance;
        candidate.normal = axis;
        candidate.translation = axis * lowerDistance;
    }
    return candidate;
}

template <class T>
SatResult analyzeSatAxes(const ConvexPolygon<T>& first,
                          const ConvexPolygon<T>& second) {
    SatResult result;
    result.penetrationDepth = std::numeric_limits<Real>::infinity();
    Real tolerance = 256 * realEpsilon() *
                     std::max<Real>(1, std::max(first.extent(), second.extent()));

    auto processPolygon = [&](const ConvexPolygon<T>& polygon) -> bool {
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            Vec2<Real> edge = asReal(polygon.vertices()[(i + 1) % polygon.size()]) -
                              asReal(polygon.vertices()[i]);
            Real length = std::hypot(edge.x, edge.y);
            Vec2<Real> axis{-edge.y / length, edge.x / length};
            AxisCandidate candidate = analyzeAxis(first, second, axis, tolerance);
            if (candidate.separated) {
                result.separated = true;
                return false;
            }
            if (candidate.depth < result.penetrationDepth) {
                result.penetrationDepth = candidate.depth;
                result.translation = candidate.translation;
                result.normal = candidate.normal;
            }
        }
        return true;
    };

    if (!processPolygon(first)) {
        return result;
    }
    if (!processPolygon(second)) {
        return result;
    }

    result.separated = false;
    if (!std::isfinite(result.penetrationDepth)) {
        result.penetrationDepth = 0;
        result.translation = {};
        result.normal = {};
    }
    return result;
}

struct MinkowskiPoint {
    Vec2<Real> difference;
    Vec2<Real> firstPoint;
    Vec2<Real> secondPoint;
};

struct SimplexClosest {
    Vec2<Real> point;
    Real distance2 = 0;
    std::array<Real, 3> weight{};
    int count = 0;
    bool inside = false;
};

inline SimplexClosest closestOnSimplex(std::array<MinkowskiPoint, 3>& simplex,
                                       int& count) {
    SimplexClosest result;
    result.count = count;

    if (count == 1) {
        result.point = simplex[0].difference;
        result.distance2 = norm2(result.point);
        result.weight[0] = 1;
        return result;
    }

    if (count == 2) {
        PointSegmentClosest closest = closestPointOnSegment(
            Vec2<Real>{0, 0}, simplex[0].difference, simplex[1].difference);
        result.point = closest.point;
        result.distance2 = closest.distance2;
        result.weight[0] = 1 - closest.parameter;
        result.weight[1] = closest.parameter;
        return result;
    }

    Real triangleOrientation = cross(simplex[1].difference - simplex[0].difference,
                                      simplex[2].difference - simplex[0].difference);
    if (std::fabs(triangleOrientation) >
        256 * realEpsilon() * std::max<Real>(1, norm2(simplex[0].difference) +
                                                 norm2(simplex[1].difference) +
                                                 norm2(simplex[2].difference))) {
        Real d1 = cross(simplex[1].difference - simplex[0].difference,
                        Vec2<Real>{0, 0} - simplex[0].difference);
        Real d2 = cross(simplex[2].difference - simplex[1].difference,
                        Vec2<Real>{0, 0} - simplex[1].difference);
        Real d3 = cross(simplex[0].difference - simplex[2].difference,
                        Vec2<Real>{0, 0} - simplex[2].difference);
        bool positive = d1 >= 0 && d2 >= 0 && d3 >= 0;
        bool negative = d1 <= 0 && d2 <= 0 && d3 <= 0;
        if (positive || negative) {
            result.inside = true;
            result.point = {0, 0};
            result.distance2 = 0;
            return result;
        }
    }

    static const std::array<std::pair<int, int>, 3> edges = {
        std::make_pair(0, 1), std::make_pair(1, 2), std::make_pair(2, 0)};
    int bestI = 0;
    int bestJ = 1;
    PointSegmentClosest bestClosest;
    bestClosest.distance2 = std::numeric_limits<Real>::infinity();

    for (auto [i, j] : edges) {
        PointSegmentClosest candidate = closestPointOnSegment(
            Vec2<Real>{0, 0}, simplex[i].difference, simplex[j].difference);
        if (candidate.distance2 < bestClosest.distance2) {
            bestClosest = candidate;
            bestI = i;
            bestJ = j;
        }
    }

    MinkowskiPoint first = simplex[bestI];
    MinkowskiPoint second = simplex[bestJ];
    simplex[0] = first;
    simplex[1] = second;
    count = 2;
    result.count = 2;
    result.point = bestClosest.point;
    result.distance2 = bestClosest.distance2;
    result.weight[0] = 1 - bestClosest.parameter;
    result.weight[1] = bestClosest.parameter;
    return result;
}

template <class T>
MinkowskiPoint supportMinkowski(const ConvexPolygon<T>& first,
                                 const ConvexPolygon<T>& second,
                                 Vec2<Real> direction) {
    int firstIndex = supportMaxIndex(first, direction);
    Vec2<Real> opposite{-direction.x, -direction.y};
    int secondIndex = supportMaxIndex(second, opposite);

    Vec2<Real> firstPoint = asReal(first.vertices()[firstIndex]);
    Vec2<Real> secondPoint = asReal(second.vertices()[secondIndex]);
    return {firstPoint - secondPoint, firstPoint, secondPoint};
}

struct GjkResult {
    bool collision = false;
    bool usedFallback = false;
    Real distance = 0;
    Vec2<Real> closestOnFirst{};
    Vec2<Real> closestOnSecond{};
};

template <class T>
GjkResult gjkDistance(const ConvexPolygon<T>& first,
                      const ConvexPolygon<T>& second) {
    std::array<MinkowskiPoint, 3> simplex{};
    int count = 0;
    simplex[count++] = supportMinkowski(first, second, {1, 0});

    Real coordinateScale = std::max<Real>(1, std::max(first.extent(), second.extent()));

    for (int iteration = 0; iteration < 128; ++iteration) {
        SimplexClosest closest = closestOnSimplex(simplex, count);
        if (closest.inside) {
            return {true, false, 0, {}, {}};
        }

        Real distance = std::sqrt(closest.distance2);
        Real touchTolerance = 256 * realEpsilon() * coordinateScale;
        if (distance <= touchTolerance) {
            Vec2<Real> pointOnFirst{};
            Vec2<Real> pointOnSecond{};
            for (int i = 0; i < closest.count; ++i) {
                pointOnFirst = pointOnFirst + simplex[i].firstPoint * closest.weight[i];
                pointOnSecond = pointOnSecond + simplex[i].secondPoint * closest.weight[i];
            }
            return {true, false, 0, pointOnFirst, pointOnSecond};
        }

        Vec2<Real> direction{-closest.point.x, -closest.point.y};
        MinkowskiPoint support = supportMinkowski(first, second, direction);
        Real directionLength = std::sqrt(dot(direction, direction));
        Real lowerBound = -dot(support.difference, direction) / directionLength;
        Real upperBound = distance;
        Real convergenceTolerance = 256 * realEpsilon() *
                                    std::max<Real>(coordinateScale, upperBound);

        if (upperBound - lowerBound <= convergenceTolerance) {
            Vec2<Real> pointOnFirst{};
            Vec2<Real> pointOnSecond{};
            for (int i = 0; i < closest.count; ++i) {
                pointOnFirst = pointOnFirst + simplex[i].firstPoint * closest.weight[i];
                pointOnSecond = pointOnSecond + simplex[i].secondPoint * closest.weight[i];
            }
            Real reportedDistance = std::max<Real>(0, upperBound);
            return {false, false, reportedDistance, pointOnFirst, pointOnSecond};
        }

        bool duplicate = false;
        for (int i = 0; i < count; ++i) {
            if (detail::sameCoordinate(simplex[i].difference, support.difference)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate || count >= 3) {
            break;
        }

        simplex[count++] = support;
    }

    Vec2<Real> closestOnFirst{};
    Vec2<Real> closestOnSecond{};
    Real distance = bruteForceDistance(first, second, &closestOnFirst,
                                       &closestOnSecond);
    return {false, true, distance, closestOnFirst, closestOnSecond};
}

}  // namespace detail

enum class PairStatus {
    Invalid,
    Separated,
    Touching,
    Overlapping
};

struct PairSolution {
    bool valid = false;
    PairStatus status = PairStatus::Invalid;
    ValidationCode error = ValidationCode::Ok;
    std::string message;

    bool collision = false;
    Real distance = 0;
    Real penetrationDepth = 0;

    // Translation applied to the first polygon to obtain first-touch separation.
    Vec2<Real> translation{};
    Vec2<Real> normal{};
    Vec2<Real> closestOnFirst{};
    Vec2<Real> closestOnSecond{};
    Vec2<Real> separationVector{};
};

template <class T>
PairSolution solvePair(const ConvexPolygon<T>& first,
                        const ConvexPolygon<T>& second) {
    PairSolution solution;
    solution.valid = true;

    detail::GjkResult gjk = detail::gjkDistance(first, second);
    solution.distance = gjk.distance;
    solution.closestOnFirst = gjk.closestOnFirst;
    solution.closestOnSecond = gjk.closestOnSecond;
    solution.separationVector = gjk.closestOnSecond - gjk.closestOnFirst;

    Real touchTolerance = 256 * realEpsilon() *
                          std::max<Real>(1, std::max(first.extent(), second.extent()));

    // The common disjoint query is answered directly by GJK. SAT is reserved
    // for intersecting/touching pairs, where it supplies the minimum MTV.
    if (!gjk.collision && !gjk.usedFallback) {
        solution.status = PairStatus::Separated;
        solution.collision = false;
        return solution;
    }

    SatResult sat = detail::analyzeSatAxes(first, second);
    if (!sat.separated) {
        solution.status = sat.penetrationDepth <= touchTolerance
                              ? PairStatus::Touching
                              : PairStatus::Overlapping;
        solution.collision = true;
        solution.distance = 0;
        solution.penetrationDepth = sat.penetrationDepth;
        solution.translation = sat.translation;
        solution.normal = sat.normal;
        return solution;
    }

    if (gjk.collision) {
        solution.status = PairStatus::Touching;
        solution.collision = true;
        solution.distance = 0;
        return solution;
    }

    solution.status = PairStatus::Separated;
    solution.collision = false;
    return solution;
}

template <class T>
PairSolution solvePair(std::span<const Vec2<T>> first,
                        std::span<const Vec2<T>> second,
                        ValidationReport* firstReport = nullptr,
                        ValidationReport* secondReport = nullptr) {
    ValidationReport localFirst;
    ValidationReport localSecond;
    auto firstPolygon = ConvexPolygon<T>::create(first, &localFirst);
    if (firstReport != nullptr) {
        *firstReport = localFirst;
    }
    if (!firstPolygon.has_value()) {
        PairSolution invalid;
        invalid.error = localFirst.code;
        invalid.message = localFirst.message;
        return invalid;
    }

    auto secondPolygon = ConvexPolygon<T>::create(second, &localSecond);
    if (secondReport != nullptr) {
        *secondReport = localSecond;
    }
    if (!secondPolygon.has_value()) {
        PairSolution invalid;
        invalid.error = localSecond.code;
        invalid.message = localSecond.message;
        return invalid;
    }

    return solvePair(*firstPolygon, *secondPolygon);
}

template <class T>
Real minimumDistance(std::span<const Vec2<T>> first,
                      std::span<const Vec2<T>> second) {
    return solvePair(first, second).distance;
}

template <class T>
bool polygonsIntersect(std::span<const Vec2<T>> first,
                      std::span<const Vec2<T>> second) {
    return solvePair(first, second).collision;
}

template <class T>
PairSolution penetrationVector(std::span<const Vec2<T>> first,
                                std::span<const Vec2<T>> second) {
    return solvePair(first, second);
}

}  // namespace gsb::conv2d

#endif
