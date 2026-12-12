#ifndef PLANAR_PLANAR_HPP
#define PLANAR_PLANAR_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace planar {

struct Point2 {
    double x = 0.0;
    double y = 0.0;
};

inline bool operator==(Point2 a, Point2 b) noexcept {
    return a.x == b.x && a.y == b.y;
}

inline bool operator!=(Point2 a, Point2 b) noexcept {
    return !(a == b);
}

struct Segment {
    Point2 a{};
    Point2 b{};
};

struct Line {
    Point2 p{};
    Point2 q{};
};

enum class PrimitiveKind : std::uint8_t {
    segment = 0,
    line = 1
};

struct Primitive {
    PrimitiveKind kind = PrimitiveKind::segment;
    Point2 a{};
    Point2 b{};

    static Primitive segment(Point2 a, Point2 b) noexcept {
        return {PrimitiveKind::segment, a, b};
    }

    static Primitive line(Point2 p, Point2 q) noexcept {
        return {PrimitiveKind::line, p, q};
    }
};

enum class Location : std::uint8_t {
    inside = 0,
    edge = 1,
    vertex = 2,
    unbounded = 3
};

enum class ErrorCode : std::uint8_t {
    non_finite_coordinate = 0,
    degenerate_segment = 1,
    degenerate_line = 2,
    invalid_argument = 3
};

class GeometryError : public std::invalid_argument {
public:
    GeometryError(ErrorCode code, std::size_t object_index, const std::string& message);

    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    [[nodiscard]] std::size_t object_index() const noexcept { return object_index_; }

private:
    ErrorCode code_;
    std::size_t object_index_;
};

struct Vertex {
    std::size_t id = 0;
    double x = 0.0;
    double y = 0.0;
};

struct HalfEdge {
    std::size_t id = 0;
    std::size_t twin = 0;
    std::size_t next = 0;
    std::size_t prev = 0;
    std::size_t origin = 0;
    std::size_t target = 0;
    std::size_t edge = 0;
    std::size_t face = 0;
    bool boundary = false;
};

struct Ring {
    std::vector<std::size_t> half_edges;
    double signed_area = 0.0;
};

struct Face {
    std::size_t id = 0;
    bool bounded = true;
    bool outer = false;
    std::size_t outer_ring = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> inner_rings;
    std::vector<Ring> rings;
    double area = 0.0;
};

struct QueryResult {
    Location location = Location::unbounded;
    std::size_t face = 0;
    std::size_t edge = std::numeric_limits<std::size_t>::max();
    std::size_t vertex = std::numeric_limits<std::size_t>::max();
    std::size_t left_face = 0;
    std::size_t right_face = 0;
    double distance = 0.0;
};

struct Solution;

struct BuildOptions {
    bool add_bounding_box = true;
    bool keep_bounding_box = false;
    double box_padding = 0.25;
};

class Arrangement {
public:
    Arrangement() = default;

    [[nodiscard]] const std::vector<Vertex>& vertices() const noexcept { return vertices_; }
    [[nodiscard]] const std::vector<HalfEdge>& half_edges() const noexcept { return half_edges_; }
    [[nodiscard]] const std::vector<Face>& faces() const noexcept { return faces_; }
    [[nodiscard]] std::size_t unbounded_face() const noexcept { return unbounded_face_; }
    [[nodiscard]] std::size_t vertex_count() const noexcept { return vertices_.size(); }
    [[nodiscard]] std::size_t edge_count() const noexcept { return half_edges_.size() / 2; }
    [[nodiscard]] std::size_t face_count() const noexcept { return faces_.size(); }
    [[nodiscard]] std::size_t connected_components() const noexcept { return components_; }
    [[nodiscard]] bool uses_clip_box() const noexcept { return uses_clip_box_; }
    [[nodiscard]] double euler_characteristic() const noexcept {
        return static_cast<double>(vertices_.size())
             - static_cast<double>(half_edges_.size() / 2)
             + static_cast<double>(faces_.size());
    }

    [[nodiscard]] QueryResult locate(Point2 point) const;

private:
    friend Arrangement build(const std::vector<Primitive>&, const BuildOptions&);
    friend Arrangement build(
        const std::vector<Primitive>&,
        const std::vector<Point2>&,
        const BuildOptions&);
    friend Solution solve(
        const std::vector<Primitive>&,
        const std::vector<Point2>&,
        const BuildOptions&);

    std::vector<Vertex> vertices_;
    std::vector<HalfEdge> half_edges_;
    std::vector<Face> faces_;
    std::size_t unbounded_face_ = 0;
    std::size_t components_ = 0;
    bool uses_clip_box_ = false;

    Point2 origin_{};

    struct Locator;
    struct Impl;
    void build_locator() const;
    void ensure_locator() const;
    mutable std::shared_ptr<const Locator> locator_;
};

struct Solution {
    Arrangement arrangement;
    std::vector<QueryResult> queries;
};

[[nodiscard]] Arrangement build(
    const std::vector<Primitive>& primitives,
    const BuildOptions& options = {});

[[nodiscard]] Arrangement build(
    const std::vector<Segment>& segments,
    const std::vector<Line>& lines,
    const BuildOptions& options = {});

[[nodiscard]] Arrangement build(
    const std::vector<Segment>& segments,
    const BuildOptions& options = {});

[[nodiscard]] Arrangement build(
    const std::vector<Primitive>& primitives,
    const std::vector<Point2>& query_points,
    const BuildOptions& options = {});

[[nodiscard]] Solution solve(
    const std::vector<Primitive>& primitives,
    const std::vector<Point2>& query_points,
    const BuildOptions& options = {});

[[nodiscard]] Solution solve(
    const std::vector<Segment>& segments,
    const std::vector<Line>& lines,
    const std::vector<Point2>& query_points,
    const BuildOptions& options = {});

[[nodiscard]] const char* to_string(Location location) noexcept;
[[nodiscard]] const char* to_string(ErrorCode code) noexcept;

} // namespace planar

#endif
