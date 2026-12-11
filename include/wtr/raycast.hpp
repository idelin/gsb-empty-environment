#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace wtr {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    constexpr Vec3() noexcept = default;
    constexpr Vec3(double x_, double y_, double z_) noexcept
        : x(x_), y(y_), z(z_) {}
};

struct TriangleIndices {
    std::uint32_t v0 = 0;
    std::uint32_t v1 = 0;
    std::uint32_t v2 = 0;

    constexpr TriangleIndices() noexcept = default;
    constexpr TriangleIndices(std::uint32_t a, std::uint32_t b,
                              std::uint32_t c) noexcept
        : v0(a), v1(b), v2(c) {}
};

struct Mesh {
    std::vector<Vec3> vertices;
    std::vector<TriangleIndices> triangles;

    void clear() noexcept {
        vertices.clear();
        triangles.clear();
    }

    [[nodiscard]] bool empty() const noexcept {
        return vertices.empty() || triangles.empty();
    }
};

inline constexpr std::uint32_t kInvalidTriangle =
    std::numeric_limits<std::uint32_t>::max();

enum class Status : std::uint8_t {
    ok = 0,
    zero_direction = 1,
    invalid_interval = 2,
    non_finite_input = 3,
    invalid_mesh = 4,
    size_mismatch = 5
};

[[nodiscard]] const char* status_message(Status status) noexcept;

struct Ray {
    Vec3 origin{};
    Vec3 direction{};
    double t_min = 0.0;
    double t_max = std::numeric_limits<double>::infinity();

    constexpr Ray() noexcept = default;
    constexpr Ray(Vec3 origin_, Vec3 direction_, double t_min_ = 0.0,
                  double t_max_ = std::numeric_limits<double>::infinity())
        : origin(origin_), direction(direction_), t_min(t_min_),
          t_max(t_max_) {}
};

struct RayHit {
    std::uint32_t triangle_index = kInvalidTriangle;
    double t = 0.0;
    std::array<double, 3> barycentric{0.0, 0.0, 0.0};
};

struct RayResult {
    Status status = Status::ok;
    bool has_hit = false;
    RayHit first_hit{};
    std::uint64_t penetration_count = 0;
};

class Scene {
public:
    Scene();
    ~Scene();

    Scene(Scene&&) noexcept;
    Scene& operator=(Scene&&) noexcept;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    // Builds an immutable acceleration structure. The mesh may be moved into
    // the scene, avoiding a second copy of the vertex and index arrays.
    [[nodiscard]] Status build(Mesh&& mesh);
    [[nodiscard]] Status build(const Mesh& mesh);

    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] std::size_t vertex_count() const noexcept;
    [[nodiscard]] std::size_t triangle_count() const noexcept;

    // Includes the owned mesh, topology bits, BVH nodes and triangle
    // references. It does not include caller-owned ray/result arrays.
    [[nodiscard]] std::size_t byte_size() const noexcept;

    [[nodiscard]] RayResult intersect(const Ray& ray) const;

    [[nodiscard]] std::vector<RayResult>
    intersect_batch(std::span<const Ray> rays) const;

    // Writes one result per ray. throws std::invalid_argument if the spans
    // differ in size.
    void intersect_batch(std::span<const Ray> rays,
                         std::span<RayResult> results) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wtr
