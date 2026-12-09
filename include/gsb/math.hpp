#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace gsb {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kScaleEps = 1.0e-14;

inline bool finite_double(double value) noexcept {
    return std::isfinite(value);
}

struct Vec2 {
    double x = 0.0;
    double y = 0.0;

    constexpr Vec2() = default;
    constexpr Vec2(double x_, double y_) : x(x_), y(y_) {}

    Vec2 operator+(const Vec2& other) const { return {x + other.x, y + other.y}; }
    Vec2 operator-(const Vec2& other) const { return {x - other.x, y - other.y}; }
    Vec2 operator*(double scale) const { return {x * scale, y * scale}; }
    bool operator==(const Vec2& other) const { return x == other.x && y == other.y; }
    bool operator!=(const Vec2& other) const { return !(*this == other); }
    Vec2& operator+=(const Vec2& other) { x += other.x; y += other.y; return *this; }
    Vec2& operator-=(const Vec2& other) { x -= other.x; y -= other.y; return *this; }

    double dot(const Vec2& other) const { return x * other.x + y * other.y; }
    double cross(const Vec2& other) const { return x * other.y - y * other.x; }
    double norm2() const { return dot(*this); }
    double norm() const { return std::sqrt(norm2()); }
    bool finite() const { return finite_double(x) && finite_double(y); }
};

inline Vec2 operator*(double scale, const Vec2& v) { return v * scale; }

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    constexpr Vec3() = default;
    constexpr Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}

    Vec3 operator+(const Vec3& other) const { return {x + other.x, y + other.y, z + other.z}; }
    Vec3 operator-(const Vec3& other) const { return {x - other.x, y - other.y, z - other.z}; }
    Vec3 operator*(double scale) const { return {x * scale, y * scale, z * scale}; }
    bool operator==(const Vec3& other) const {
        return x == other.x && y == other.y && z == other.z;
    }
    bool operator!=(const Vec3& other) const { return !(*this == other); }
    Vec3 operator-() const { return {-x, -y, -z}; }
    double& operator[](int index) {
        return index == 0 ? x : (index == 1 ? y : z);
    }
    double operator[](int index) const {
        return index == 0 ? x : (index == 1 ? y : z);
    }
    Vec3& operator+=(const Vec3& other) {
        x += other.x; y += other.y; z += other.z; return *this;
    }
    Vec3& operator-=(const Vec3& other) {
        x -= other.x; y -= other.y; z -= other.z; return *this;
    }

    double dot(const Vec3& other) const { return x * other.x + y * other.y + z * other.z; }
    Vec3 cross(const Vec3& other) const {
        return {y * other.z - z * other.y,
                z * other.x - x * other.z,
                x * other.y - y * other.x};
    }
    double norm2() const { return dot(*this); }
    double norm() const { return std::sqrt(norm2()); }
    Vec3 normalized(const Vec3& fallback = Vec3{1.0, 0.0, 0.0}) const {
        const double length = norm();
        if (!(length > 0.0) || !finite_double(length)) return fallback;
        return *this * (1.0 / length);
    }
    bool finite() const {
        return finite_double(x) && finite_double(y) && finite_double(z);
    }
};

inline Vec3 operator*(double scale, const Vec3& v) { return v * scale; }

struct Box3 {
    Vec3 min{std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::infinity()};
    Vec3 max{-std::numeric_limits<double>::infinity(),
             -std::numeric_limits<double>::infinity(),
             -std::numeric_limits<double>::infinity()};

    void add(const Vec3& p) {
        min.x = std::min(min.x, p.x); min.y = std::min(min.y, p.y); min.z = std::min(min.z, p.z);
        max.x = std::max(max.x, p.x); max.y = std::max(max.y, p.y); max.z = std::max(max.z, p.z);
    }
    void add(const Box3& other) {
        if (!other.empty()) {
            min.x = std::min(min.x, other.min.x); min.y = std::min(min.y, other.min.y);
            min.z = std::min(min.z, other.min.z);
            max.x = std::max(max.x, other.max.x); max.y = std::max(max.y, other.max.y);
            max.z = std::max(max.z, other.max.z);
        }
    }
    bool empty() const { return !(min.x <= max.x && min.y <= max.y && min.z <= max.z); }
    Vec3 center() const { return (min + max) * 0.5; }
    Vec3 size() const { return max - min; }
    double diagonal() const { return empty() ? 0.0 : size().norm(); }
    bool contains(const Vec3& p, double eps = 0.0) const {
        return p.x >= min.x - eps && p.x <= max.x + eps &&
               p.y >= min.y - eps && p.y <= max.y + eps &&
               p.z >= min.z - eps && p.z <= max.z + eps;
    }
};

inline double clamp_double(double value, double low, double high) {
    return std::max(low, std::min(high, value));
}

inline double relative_coincidence_error(const Vec3& a, const Vec3& b, double scale) {
    const double absolute = (a - b).norm();
    const double denominator = std::max(scale, std::max(a.norm(), b.norm()));
    return absolute / denominator;
}

} // namespace gsb
