#ifndef SPHERICAL_GEOMETRY_SPHERICAL_POLYGON_HPP
#define SPHERICAL_GEOMETRY_SPHERICAL_POLYGON_HPP

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace spherical {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;
    Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Vec3 operator-(const Vec3& a, const Vec3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline Vec3 operator*(const Vec3& a, double s) {
    return {a.x * s, a.y * s, a.z * s};
}
inline Vec3 operator*(double s, const Vec3& a) {
    return a * s;
}
inline Vec3 operator/(const Vec3& a, double s) {
    return {a.x / s, a.y / s, a.z / s};
}
inline double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
double norm(const Vec3& v);
Vec3 normalized(const Vec3& v, double* original_norm = nullptr);

struct GeoPoint {
    double longitude_degrees = 0.0;
    double latitude_degrees = 0.0;
};

Vec3 fromLonLatDegrees(double longitude_degrees, double latitude_degrees);
GeoPoint toLonLatDegrees(const Vec3& unit_direction);

struct Ring {
    std::vector<Vec3> vertices;
};

struct Polygon {
    Ring exterior;
    std::vector<Ring> holes;
};

Polygon makePolygon(const std::vector<GeoPoint>& exterior,
                    const std::vector<std::vector<GeoPoint>>& holes = {});

enum class Status {
    ok = 0,
    empty,
    invalid_input,
    non_unit_direction,
    degenerate_arc,
    self_intersection,
    numerically_unsupported
};

const char* statusMessage(Status status);
inline bool statusOk(Status status) {
    return status == Status::ok || status == Status::empty;
}

struct AreaResult {
    double area = 0.0;
    Status status = Status::ok;
    std::string message;

    bool ok() const { return statusOk(status); }
    explicit operator bool() const { return ok(); }
};

struct ResultRing {
    std::vector<Vec3> vertices;
    bool is_hole = false;
    int parent = -1;
    int depth = 0;
    double signed_area = 0.0;
};

struct IntersectionResult {
    std::vector<ResultRing> rings;
    double area = 0.0;
    Status status = Status::ok;
    std::string message;

    bool ok() const { return statusOk(status); }
    bool empty() const { return rings.empty() || area == 0.0; }
    explicit operator bool() const { return ok(); }
};

struct Options {
    bool validate_input = true;
    bool normalize_orientation = true;
};

AreaResult polygonArea(const Polygon& polygon, const Options& options = {});

IntersectionResult intersect(const Polygon& a,
                             const Polygon& b,
                             const Options& options = {});

// A prepared polygon avoids repeated normalization, validation and
// stereographic-view construction in batch workloads.
class PreparedPolygon {
public:
    struct Impl;

    PreparedPolygon() = default;
    explicit PreparedPolygon(const Polygon& polygon, const Options& options = {});

    bool valid() const { return valid_; }
    Status status() const { return status_; }
    const std::string& message() const { return message_; }
    double area() const { return area_; }
    const Polygon& polygon() const { return polygon_; }

private:
    Polygon polygon_;
    Status status_ = Status::invalid_input;
    std::string message_;
    double area_ = 0.0;
    bool valid_ = false;
    std::shared_ptr<Impl> impl_;

    friend IntersectionResult intersect(const PreparedPolygon&,
                                        const PreparedPolygon&,
                                        const Options&);
};

IntersectionResult intersect(const PreparedPolygon& a,
                             const PreparedPolygon& b,
                             const Options& options = {});

}  // namespace spherical

#ifndef SPHERICAL_GEOMETRY_NO_COMPAT_NAMESPACE
namespace sph = spherical;
#endif

#endif
