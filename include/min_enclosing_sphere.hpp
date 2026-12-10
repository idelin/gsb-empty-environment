#pragma once

#include <cstddef>
#include <span>
#include <stdexcept>

namespace geom {

struct Point3 {
    double x;
    double y;
    double z;
};

struct Sphere3 {
    Point3 center;
    double radius;
};

class InvalidPointSetError : public std::domain_error {
public:
    using std::domain_error::domain_error;
};

class NonFiniteCoordinateError : public std::domain_error {
public:
    using std::domain_error::domain_error;
};

Sphere3 minimumEnclosingSphere(std::span<const Point3> points);

template <typename Container>
Sphere3 minimumEnclosingSphere(const Container& points) {
    return minimumEnclosingSphere(std::span<const Point3>(points));
}

}  // namespace geom
