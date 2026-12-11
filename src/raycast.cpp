#include "wtr/raycast.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace wtr {
namespace {

constexpr double kEps = std::numeric_limits<double>::epsilon();
constexpr double kZeroRel = 1.0e-26;
constexpr std::uint32_t kLeafSize = 4;

struct DD {
    double hi;
    double lo;
};

[[nodiscard]] inline DD quick_two_sum(double a, double b) noexcept {
    const double s = a + b;
    const double e = b - (s - a);
    return {s, e};
}

[[nodiscard]] inline DD two_sum(double a, double b) noexcept {
    const double s = a + b;
    const double bv = s - a;
    const double av = s - bv;
    const double e = (a - av) + (b - bv);
    return {s, e};
}

[[nodiscard]] inline DD two_diff(double a, double b) noexcept {
    const double s = a - b;
    const double bv = a - s;
    const double av = s + bv;
    const double e = (a - av) + (bv - b);
    return {s, e};
}

[[nodiscard]] inline DD two_product(double a, double b) noexcept {
    const double p = a * b;
    const double e = std::fma(a, b, -p);
    return {p, e};
}

[[nodiscard]] inline DD dd_add(DD a, DD b) noexcept {
    const DD s = two_sum(a.hi, b.hi);
    const double e = s.lo + a.lo + b.lo;
    return quick_two_sum(s.hi, e);
}

[[nodiscard]] inline DD dd_sub(DD a, DD b) noexcept {
    return dd_add(a, {-b.hi, -b.lo});
}

[[nodiscard]] inline DD dd_neg(DD a) noexcept {
    return {-a.hi, -a.lo};
}

[[nodiscard]] inline DD dd_mul(DD a, DD b) noexcept {
    const DD p = two_product(a.hi, b.hi);
    const double e = p.lo + a.hi * b.lo + a.lo * b.hi;
    return quick_two_sum(p.hi, e);
}

[[nodiscard]] inline DD dd_div(DD a, DD b) noexcept {
    const double q1 = a.hi / b.hi;
    DD r = dd_sub(a, dd_mul(b, {q1, 0.0}));
    const double q2 = (r.hi + r.lo) / b.hi;
    r = dd_sub(r, dd_mul(b, {q2, 0.0}));
    const double q3 = (r.hi + r.lo) / b.hi;
    return dd_add(dd_add({q1, 0.0}, {q2, 0.0}), {q3, 0.0});
}

[[nodiscard]] inline double dd_to_double(DD a) noexcept {
    return a.hi + a.lo;
}

[[nodiscard]] inline double dd_abs_value(DD a) noexcept {
    return std::abs(a.hi) + std::abs(a.lo);
}

struct DVec {
    DD x;
    DD y;
    DD z;
};

[[nodiscard]] inline DVec dvec_diff(const Vec3& a, const Vec3& b) noexcept {
    return {two_diff(a.x, b.x), two_diff(a.y, b.y), two_diff(a.z, b.z)};
}

[[nodiscard]] inline DVec dvec_cross(const DVec& a, const DVec& b) noexcept {
    return {
        dd_sub(dd_mul(a.y, b.z), dd_mul(a.z, b.y)),
        dd_sub(dd_mul(a.z, b.x), dd_mul(a.x, b.z)),
        dd_sub(dd_mul(a.x, b.y), dd_mul(a.y, b.x)),
    };
}

[[nodiscard]] inline DD det3(const DVec& a, const DVec& b,
                             const DVec& c) noexcept {
    const DD bc = dd_sub(dd_mul(b.y, c.z), dd_mul(b.z, c.y));
    const DD ca = dd_sub(dd_mul(b.z, c.x), dd_mul(b.x, c.z));
    const DD ab = dd_sub(dd_mul(b.x, c.y), dd_mul(b.y, c.x));
    return dd_add(dd_add(dd_mul(a.x, bc), dd_mul(a.y, ca)),
                  dd_mul(a.z, ab));
}

[[nodiscard]] inline double det_permanent(const DVec& a, const DVec& b,
                                          const DVec& c) noexcept {
    const double ax = dd_abs_value(a.x);
    const double ay = dd_abs_value(a.y);
    const double az = dd_abs_value(a.z);
    const double bx = dd_abs_value(b.x);
    const double by = dd_abs_value(b.y);
    const double bz = dd_abs_value(b.z);
    const double cx = dd_abs_value(c.x);
    const double cy = dd_abs_value(c.y);
    const double cz = dd_abs_value(c.z);
    return ax * (by * cz + bz * cy) + ay * (bz * cx + bx * cz) +
           az * (bx * cy + by * cx);
}

[[nodiscard]] inline bool near_zero(DD value, double permanent) noexcept {
    if (permanent == 0.0) {
        return value.hi == 0.0 && value.lo == 0.0;
    }
    return std::abs(value.hi) <= kZeroRel * permanent;
}

[[nodiscard]] inline int sign_of(DD value) noexcept {
    if (value.hi > 0.0) {
        return 1;
    }
    if (value.hi < 0.0) {
        return -1;
    }
    if (value.lo > 0.0) {
        return 1;
    }
    if (value.lo < 0.0) {
        return -1;
    }
    return 0;
}

[[nodiscard]] inline bool triangle_degenerate(const DVec& e1,
                                              const DVec& e2) noexcept {
    const DVec n = dvec_cross(e1, e2);
    const double px = dd_abs_value(e1.y) * dd_abs_value(e2.z) +
                      dd_abs_value(e1.z) * dd_abs_value(e2.y);
    const double py = dd_abs_value(e1.z) * dd_abs_value(e2.x) +
                      dd_abs_value(e1.x) * dd_abs_value(e2.z);
    const double pz = dd_abs_value(e1.x) * dd_abs_value(e2.y) +
                      dd_abs_value(e1.y) * dd_abs_value(e2.x);
    return near_zero(n.x, px) && near_zero(n.y, py) && near_zero(n.z, pz);
}

[[nodiscard]] inline bool interval_less(DD a, DD b) noexcept {
    if (a.hi < b.hi) {
        return true;
    }
    if (a.hi > b.hi) {
        return false;
    }
    return a.lo < b.lo;
}

[[nodiscard]] inline DD interval_max(DD a, DD b) noexcept {
    return interval_less(a, b) ? b : a;
}

[[nodiscard]] inline DD interval_min(DD a, DD b) noexcept {
    return interval_less(a, b) ? a : b;
}

[[nodiscard]] inline uint64_t edge_key(std::uint32_t a,
                                       std::uint32_t b) noexcept {
    if (a > b) {
        std::swap(a, b);
    }
    return (static_cast<std::uint64_t>(a) << 32) |
           static_cast<std::uint64_t>(b);
}

class EdgeSet {
public:
    explicit EdgeSet(std::size_t expected) {
        std::size_t capacity = 8;
        while (capacity < expected + expected / 3 + 1) {
            capacity <<= 1;
        }
        table_.assign(capacity, kEmpty);
        mask_ = capacity - 1;
    }

    [[nodiscard]] bool insert_if_absent(std::uint64_t key) noexcept {
        std::size_t slot = hash(key) & mask_;
        while (table_[slot] != kEmpty) {
            if (table_[slot] == key) {
                return false;
            }
            slot = (slot + 1) & mask_;
        }
        table_[slot] = key;
        return true;
    }

    [[nodiscard]] std::size_t byte_size() const noexcept {
        return table_.size() * sizeof(std::uint64_t);
    }

private:
    static constexpr std::uint64_t kEmpty =
        std::numeric_limits<std::uint64_t>::max();

    [[nodiscard]] static std::uint64_t hash(std::uint64_t x) noexcept {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    }

    std::vector<std::uint64_t> table_;
    std::size_t mask_ = 0;
};

struct BvhNode {
    double lo[3]{};
    double hi[3]{};
    std::uint32_t first = 0;
    std::uint32_t count = 0;
};

struct WorkRay {
    Vec3 origin;
    Vec3 direction;
    double direction_scale = 1.0;
    double s_min = 0.0;
    double s_max = 0.0;
};

inline void triangle_vertices(const Mesh& mesh, std::uint32_t tri, Vec3& a,
                              Vec3& b, Vec3& c) noexcept {
    const TriangleIndices& t = mesh.triangles[tri];
    a = mesh.vertices[t.v0];
    b = mesh.vertices[t.v1];
    c = mesh.vertices[t.v2];
}

[[nodiscard]] inline double scaled_bound(double value,
                                         double scale) noexcept {
    if (std::isinf(value)) {
        return value;
    }
    return value * scale;
}

[[nodiscard]] inline bool prepare_ray(const Ray& ray, WorkRay& out,
                                      Status& status) noexcept {
    if (!std::isfinite(ray.origin.x) || !std::isfinite(ray.origin.y) ||
        !std::isfinite(ray.origin.z) || !std::isfinite(ray.direction.x) ||
        !std::isfinite(ray.direction.y) ||
        !std::isfinite(ray.direction.z)) {
        status = Status::non_finite_input;
        return false;
    }

    const double ax = std::abs(ray.direction.x);
    const double ay = std::abs(ray.direction.y);
    const double az = std::abs(ray.direction.z);
    const double scale = std::max(ax, std::max(ay, az));
    if (scale == 0.0) {
        status = Status::zero_direction;
        return false;
    }
    if (std::isnan(ray.t_min) || std::isnan(ray.t_max) ||
        ray.t_min > ray.t_max) {
        status = Status::invalid_interval;
        return false;
    }

    out.origin = ray.origin;
    out.direction = {ray.direction.x / scale, ray.direction.y / scale,
                     ray.direction.z / scale};
    out.direction_scale = scale;
    out.s_min = scaled_bound(ray.t_min, scale);
    out.s_max = scaled_bound(ray.t_max, scale);
    status = Status::ok;
    return true;
}

[[nodiscard]] inline bool ray_box(const BvhNode& node,
                                  const WorkRay& ray) noexcept {
    double t0 = ray.s_min;
    double t1 = ray.s_max;
    const double origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const double direction[3] = {ray.direction.x, ray.direction.y,
                                 ray.direction.z};
    for (int axis = 0; axis < 3; ++axis) {
        const double o = origin[axis];
        const double d = direction[axis];
        const double lo = node.lo[axis];
        const double hi = node.hi[axis];
        if (d == 0.0) {
            if (o < lo || o > hi) {
                return false;
            }
            continue;
        }
        double a = (lo - o) / d;
        double b = (hi - o) / d;
        if (a > b) {
            std::swap(a, b);
        }
        if (a > t0) {
            t0 = a;
        }
        if (b < t1) {
            t1 = b;
        }
        if (!(t0 <= t1)) {
            return false;
        }
    }
    return true;
}

struct Candidate {
    std::uint32_t triangle = kInvalidTriangle;
    DD s;
    double t = 0.0;
    std::array<double, 3> barycentric{0.0, 0.0, 0.0};
};

[[nodiscard]] inline double boundary_tolerance(double permanent) noexcept {
    return kZeroRel * permanent;
}

[[nodiscard]] inline bool candidate_in_interval(DD s, double lo,
                                                double hi) noexcept {
    const double tol =
        8.0 * kEps *
        std::max({std::abs(lo), std::abs(hi), std::abs(s.hi),
                  std::numeric_limits<double>::min()});
    if (s.hi < lo - tol) {
        return false;
    }
    if (s.hi > hi + tol) {
        return false;
    }
    return true;
}

[[nodiscard]] inline bool dd_in_interval(DD s, double lo,
                                         double hi) noexcept {
    const double tol =
        8.0 * kEps *
        std::max({std::abs(lo), std::abs(hi), std::abs(s.hi),
                  std::numeric_limits<double>::min()});
    const DD lo_dd{lo, 0.0};
    const DD hi_dd{hi, 0.0};
    if (interval_less(s, lo_dd) && std::abs(s.hi - lo) > tol) {
        return false;
    }
    if (interval_less(hi_dd, s) && std::abs(s.hi - hi) > tol) {
        return false;
    }
    return true;
}

[[nodiscard]] inline bool is_point_interval(DD lo, DD hi,
                                            double coordinate_scale) noexcept {
    const double tol =
        kZeroRel * std::max(coordinate_scale,
                            std::numeric_limits<double>::min());
    const DD delta = dd_sub(hi, lo);
    return std::abs(delta.hi + delta.lo) <= tol;
}

struct CoplanarResult {
    bool hit = false;
    bool boundary_edge = false;
    bool boundary_vertex = false;
    std::uint32_t edge_local = 0;
    std::uint32_t vertex_local = 0;
    DD s = {0.0, 0.0};
    std::array<double, 3> barycentric{0.0, 0.0, 0.0};
};

struct DVec2 {
    DD x;
    DD y;
};

[[nodiscard]] inline DD cross2(const DVec2& a, const DVec2& b) noexcept {
    return dd_sub(dd_mul(a.x, b.y), dd_mul(a.y, b.x));
}

[[nodiscard]] inline DVec2 sub2(const DVec2& a, const DVec2& b) noexcept {
    return {dd_sub(a.x, b.x), dd_sub(a.y, b.y)};
}

[[nodiscard]] inline DVec2 neg2(const DVec2& a) noexcept {
    return {dd_neg(a.x), dd_neg(a.y)};
}

[[nodiscard]] inline DVec2 scale2(DD scale, const DVec2& a) noexcept {
    return {dd_mul(scale, a.x), dd_mul(scale, a.y)};
}

[[nodiscard]] inline CoplanarResult intersect_coplanar(
    const WorkRay& ray, const Vec3& a, const Vec3& b, const Vec3& c,
    const DVec& normal) noexcept {
    CoplanarResult out;

    int drop_axis = 0;
    double best = std::abs(normal.x.hi + normal.x.lo);
    const double ny = std::abs(normal.y.hi + normal.y.lo);
    const double nz = std::abs(normal.z.hi + normal.z.lo);
    if (ny > best) {
        best = ny;
        drop_axis = 1;
    }
    if (nz > best) {
        drop_axis = 2;
    }
    const int j = (drop_axis + 1) % 3;
    const int k = (drop_axis + 2) % 3;

    const auto component = [](const Vec3& v, int axis) noexcept {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    };
    const auto origin_component = [&](int axis) noexcept {
        return component(ray.origin, axis);
    };
    const auto direction_component = [&](int axis) noexcept {
        return component(ray.direction, axis);
    };
    const auto project = [&](const Vec3& v) noexcept {
        return DVec2{two_diff(component(v, j), origin_component(j)),
                     two_diff(component(v, k), origin_component(k))};
    };
    const DVec2 A = project(a);
    const DVec2 B = project(b);
    const DVec2 C = project(c);
    const DVec2 D{{direction_component(j), 0.0},
                  {direction_component(k), 0.0}};
    const DD area = cross2(sub2(B, A), sub2(C, A));
    const double area_permanent =
        dd_abs_value(sub2(B, A).x) * dd_abs_value(sub2(C, A).y) +
        dd_abs_value(sub2(B, A).y) * dd_abs_value(sub2(C, A).x);
    if (near_zero(area, area_permanent)) {
        return out;
    }
    const int orientation = sign_of(area);

    DD low{ray.s_min, 0.0};
    DD high{ray.s_max, 0.0};
    bool empty = false;
    std::array<DD, 3> f0;
    std::array<DD, 3> f1;
    std::array<double, 3> f0_permanent;
    std::array<double, 3> f1_permanent;

    const DVec2 tri2[3] = {A, B, C};
    for (int edge = 0; edge < 3; ++edge) {
        const DVec2& p = tri2[edge];
        const DVec2& q = tri2[(edge + 1) % 3];
        const DVec2 e = sub2(q, p);
        f0[edge] = dd_mul({static_cast<double>(orientation), 0.0},
                          cross2(e, neg2(p)));
        f1[edge] = dd_mul({static_cast<double>(orientation), 0.0},
                          cross2(e, D));
        f0_permanent[edge] =
            dd_abs_value(e.x) * dd_abs_value(p.y) +
            dd_abs_value(e.y) * dd_abs_value(p.x);
        f1_permanent[edge] = dd_abs_value(e.x) * dd_abs_value(D.y) +
                             dd_abs_value(e.y) * dd_abs_value(D.x);

        if (near_zero(f1[edge], f1_permanent[edge])) {
            if (sign_of(f0[edge]) < 0 &&
                !near_zero(f0[edge], f0_permanent[edge])) {
                empty = true;
                break;
            }
            continue;
        }
        const DD root = dd_div(dd_neg(f0[edge]), f1[edge]);
        if (sign_of(f1[edge]) > 0) {
            low = interval_max(low, root);
        } else {
            high = interval_min(high, root);
        }
        if (interval_less(high, low)) {
            empty = true;
            break;
        }
    }
    if (empty || interval_less(high, low)) {
        return out;
    }

    const double s_scale =
        std::max({std::abs(low.hi), std::abs(high.hi),
                  std::numeric_limits<double>::min()});
    const bool point_contact = is_point_interval(low, high, s_scale);

    bool collinear_edge = false;
    std::uint32_t local_edge = 0;
    for (int edge = 0; edge < 3; ++edge) {
        if (near_zero(f1[edge], f1_permanent[edge]) &&
            near_zero(f0[edge], f0_permanent[edge])) {
            collinear_edge = true;
            local_edge = static_cast<std::uint32_t>(edge);
            break;
        }
    }

    if (point_contact && !(ray.s_min == ray.s_max)) {
        return out;
    }
    if (collinear_edge && !point_contact) {
        out.boundary_edge = true;
        out.edge_local = local_edge;
    }

    out.hit = true;
    out.s = low;

    const DVec2 P = scale2(low, D);
    const DD ub = dd_div(cross2(sub2(P, A), sub2(C, A)), area);
    const DD vc = dd_div(cross2(sub2(B, A), sub2(P, A)), area);
    DD ba = dd_sub({1.0, 0.0}, dd_add(ub, vc));
    out.barycentric = {std::clamp(dd_to_double(ba), -1.0, 2.0),
                       std::clamp(dd_to_double(ub), -1.0, 2.0),
                       std::clamp(dd_to_double(vc), -1.0, 2.0)};
    const double bary_sum = out.barycentric[0] + out.barycentric[1] +
                            out.barycentric[2];
    if (bary_sum != 0.0) {
        out.barycentric[0] /= bary_sum;
        out.barycentric[1] /= bary_sum;
        out.barycentric[2] /= bary_sum;
    }
    if (point_contact && ray.s_min == ray.s_max) {
        constexpr double kBaryZero = 1.0e-20;
        std::uint32_t zero_mask = 0;
        for (int i = 0; i < 3; ++i) {
            if (std::abs(out.barycentric[i]) <= kBaryZero) {
                zero_mask |= static_cast<std::uint32_t>(1u << i);
            }
        }
        const int count = static_cast<int>(zero_mask & 1u) +
                          static_cast<int>((zero_mask >> 1) & 1u) +
                          static_cast<int>((zero_mask >> 2) & 1u);
        if (count == 1) {
            out.boundary_edge = true;
            if (zero_mask & 1u) {
                out.edge_local = 1;
            } else if (zero_mask & 2u) {
                out.edge_local = 2;
            } else {
                out.edge_local = 0;
            }
        } else if (count == 2) {
            out.boundary_vertex = true;
            if (!(zero_mask & 1u)) {
                out.vertex_local = 0;
            } else if (!(zero_mask & 2u)) {
                out.vertex_local = 1;
            } else {
                out.vertex_local = 2;
            }
        }
    }
    return out;
}

void expand_bounds(double lo[3], double hi[3]) noexcept {
    for (int axis = 0; axis < 3; ++axis) {
        const double pad =
            16.0 * kEps *
            std::max({1.0, std::abs(lo[axis]), std::abs(hi[axis])});
        lo[axis] = std::nextafter(lo[axis] - pad,
                                  -std::numeric_limits<double>::infinity());
        hi[axis] = std::nextafter(hi[axis] + pad,
                                  std::numeric_limits<double>::infinity());
    }
}

[[nodiscard]] inline double centroid_component(const Vec3& a, const Vec3& b,
                                               const Vec3& c,
                                               int axis) noexcept {
    const double va = axis == 0 ? a.x : (axis == 1 ? a.y : a.z);
    const double vb = axis == 0 ? b.x : (axis == 1 ? b.y : b.z);
    const double vc = axis == 0 ? c.x : (axis == 1 ? c.y : c.z);
    return (va + vb + vc) / 3.0;
}

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
    case Status::ok:
        return "ok";
    case Status::zero_direction:
        return "ray direction is the zero vector";
    case Status::invalid_interval:
        return "invalid ray interval (t_min > t_max or NaN bound)";
    case Status::non_finite_input:
        return "ray or mesh contains a non-finite coordinate";
    case Status::invalid_mesh:
        return "mesh has an out-of-range vertex index";
    case Status::size_mismatch:
        return "input and output spans have different sizes";
    }
    return "unknown status";
}

struct Scene::Impl {
    Mesh mesh;
    std::vector<std::uint8_t> ownership;
    std::vector<BvhNode> nodes;
    std::vector<std::uint32_t> refs;
    std::uint32_t root = 0;
    bool ready = false;

    [[nodiscard]] Status validate() const {
        if (mesh.vertices.size() >
                static_cast<std::size_t>(kInvalidTriangle) ||
            mesh.triangles.size() >
                static_cast<std::size_t>(kInvalidTriangle)) {
            return Status::invalid_mesh;
        }
        for (const Vec3& v : mesh.vertices) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) ||
                !std::isfinite(v.z)) {
                return Status::non_finite_input;
            }
        }
        const std::uint32_t vertex_limit =
            static_cast<std::uint32_t>(mesh.vertices.size());
        for (const TriangleIndices& t : mesh.triangles) {
            if (t.v0 >= vertex_limit || t.v1 >= vertex_limit ||
                t.v2 >= vertex_limit) {
                return Status::invalid_mesh;
            }
        }
        return Status::ok;
    }

    void build_ownership() {
        const std::size_t tri_count = mesh.triangles.size();
        ownership.assign(tri_count, 0);
        if (tri_count == 0) {
            return;
        }

        std::vector<std::uint32_t> vertex_owner(
            mesh.vertices.size(), kInvalidTriangle);
        EdgeSet edges(tri_count * 3);

        for (std::uint32_t tri = 0;
             tri < static_cast<std::uint32_t>(tri_count); ++tri) {
            const TriangleIndices& t = mesh.triangles[tri];
            const std::uint32_t v[3] = {t.v0, t.v1, t.v2};
            for (int i = 0; i < 3; ++i) {
                if (vertex_owner[v[i]] == kInvalidTriangle) {
                    vertex_owner[v[i]] = tri;
                    ownership[tri] |= static_cast<std::uint8_t>(1u << i);
                }
            }
            for (int edge = 0; edge < 3; ++edge) {
                const std::uint32_t a = v[edge];
                const std::uint32_t b = v[(edge + 1) % 3];
                const std::uint64_t key = edge_key(a, b);
                if (edges.insert_if_absent(key)) {
                    ownership[tri] |=
                        static_cast<std::uint8_t>(1u << (3 + edge));
                }
            }
        }
    }

    void fill_node(std::uint32_t node_index, std::uint32_t first,
                   std::uint32_t count) {
        BvhNode& node = nodes[node_index];
        double lo[3] = {std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::infinity()};
        double hi[3] = {-std::numeric_limits<double>::infinity(),
                        -std::numeric_limits<double>::infinity(),
                        -std::numeric_limits<double>::infinity()};
        for (std::uint32_t i = first; i < first + count; ++i) {
            Vec3 a, b, c;
            triangle_vertices(mesh, refs[i], a, b, c);
            const double tx[3] = {a.x, b.x, c.x};
            const double ty[3] = {a.y, b.y, c.y};
            const double tz[3] = {a.z, b.z, c.z};
            const double tlo[3] = {
                std::min(tx[0], std::min(tx[1], tx[2])),
                std::min(ty[0], std::min(ty[1], ty[2])),
                std::min(tz[0], std::min(tz[1], tz[2]))};
            const double thi[3] = {
                std::max(tx[0], std::max(tx[1], tx[2])),
                std::max(ty[0], std::max(ty[1], ty[2])),
                std::max(tz[0], std::max(tz[1], tz[2]))};
            for (int axis = 0; axis < 3; ++axis) {
                lo[axis] = std::min(lo[axis], tlo[axis]);
                hi[axis] = std::max(hi[axis], thi[axis]);
            }
        }
        expand_bounds(lo, hi);
        for (int axis = 0; axis < 3; ++axis) {
            node.lo[axis] = lo[axis];
            node.hi[axis] = hi[axis];
        }

        if (count <= kLeafSize) {
            node.first = first;
            node.count = count;
            return;
        }

        double cmin[3] = {std::numeric_limits<double>::infinity(),
                          std::numeric_limits<double>::infinity(),
                          std::numeric_limits<double>::infinity()};
        double cmax[3] = {-std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity()};
        for (std::uint32_t i = first; i < first + count; ++i) {
            Vec3 a, b, c;
            triangle_vertices(mesh, refs[i], a, b, c);
            const double ctr[3] = {
                centroid_component(a, b, c, 0),
                centroid_component(a, b, c, 1),
                centroid_component(a, b, c, 2)};
            for (int axis = 0; axis < 3; ++axis) {
                cmin[axis] = std::min(cmin[axis], ctr[axis]);
                cmax[axis] = std::max(cmax[axis], ctr[axis]);
            }
        }

        int axis = 0;
        if (cmax[1] - cmin[1] > cmax[0] - cmin[0]) {
            axis = 1;
        }
        if (cmax[2] - cmin[2] > cmax[axis] - cmin[axis]) {
            axis = 2;
        }

        const std::uint32_t mid = first + count / 2;
        const auto begin = refs.begin() + static_cast<std::ptrdiff_t>(first);
        const auto middle = refs.begin() + static_cast<std::ptrdiff_t>(mid);
        const auto end = refs.begin() + static_cast<std::ptrdiff_t>(first + count);
        std::nth_element(begin, middle, end,
                         [&](std::uint32_t lhs, std::uint32_t rhs) {
                             Vec3 la, lb, lc, ra, rb, rc;
                             triangle_vertices(mesh, lhs, la, lb, lc);
                             triangle_vertices(mesh, rhs, ra, rb, rc);
                             const double left =
                                 centroid_component(la, lb, lc, axis);
                             const double right =
                                 centroid_component(ra, rb, rc, axis);
                             if (left != right) {
                                 return left < right;
                             }
                             return lhs < rhs;
                         });

        const std::uint32_t child = static_cast<std::uint32_t>(nodes.size());
        nodes.resize(nodes.size() + 2);
        nodes[node_index].first = child;
        nodes[node_index].count = 0;
        fill_node(child, first, mid - first);
        fill_node(child + 1, mid, count - (mid - first));
    }

    void build_bvh() {
        nodes.clear();
        refs.clear();
        const std::size_t tri_count = mesh.triangles.size();
        if (tri_count == 0) {
            root = 0;
            return;
        }
        refs.resize(tri_count);
        for (std::size_t i = 0; i < tri_count; ++i) {
            refs[i] = static_cast<std::uint32_t>(i);
        }
        nodes.resize(1);
        root = 0;
        fill_node(0, 0, static_cast<std::uint32_t>(tri_count));
    }

    [[nodiscard]] Candidate intersect_triangle(const WorkRay& ray,
                                               std::uint32_t tri) const noexcept {
        Vec3 a, b, c;
        triangle_vertices(mesh, tri, a, b, c);

        const DVec e1 = dvec_diff(b, a);
        const DVec e2 = dvec_diff(c, a);
        const DVec q = dvec_diff(ray.origin, a);
        const DVec d{{ray.direction.x, 0.0}, {ray.direction.y, 0.0},
                     {ray.direction.z, 0.0}};
        const DVec normal = dvec_cross(e1, e2);

        if (triangle_degenerate(e1, e2)) {
            return {};
        }

        const DD det = det3(e1, e2, d);
        const double det_permanent_value = det_permanent(e1, e2, d);
        if (near_zero(det, det_permanent_value)) {
            const DD plane_side = det3(q, e1, e2);
            const double plane_permanent = det_permanent(q, e1, e2);
            if (!near_zero(plane_side, plane_permanent)) {
                return {};
            }
            const CoplanarResult cp = intersect_coplanar(ray, a, b, c, normal);
            if (!cp.hit) {
                return {};
            }
            if (cp.boundary_vertex &&
                (ownership[tri] &
                 static_cast<std::uint8_t>(1u << cp.vertex_local)) == 0) {
                return {};
            }
            if (cp.boundary_edge &&
                (ownership[tri] &
                 static_cast<std::uint8_t>(1u << (3 + cp.edge_local))) == 0) {
                return {};
            }
            Candidate cand;
            cand.triangle = tri;
            cand.s = cp.s;
            cand.t = dd_to_double(dd_div(cp.s, {ray.direction_scale, 0.0}));
            cand.barycentric = cp.barycentric;
            if (!candidate_in_interval(cand.s, ray.s_min, ray.s_max)) {
                return {};
            }
            return cand;
        }

        const DD t_num = det3(q, e1, e2);
        const DD s = dd_div(dd_neg(t_num), det);
        if (!dd_in_interval(s, ray.s_min, ray.s_max)) {
            return {};
        }

        const DD u = det3(q, e2, d);
        const DD v = det3(e1, q, d);
        const DVec qc = dvec_diff(ray.origin, c);
        const DVec e2c = dvec_diff(b, c);
        const DD w = det3(qc, e2c, d);
        const double up = det_permanent(q, e2, d);
        const double vp = det_permanent(e1, q, d);
        const double wp = det_permanent(qc, e2c, d);
        const int side = sign_of(det);
        const double ut = boundary_tolerance(up);
        const double vt = boundary_tolerance(vp);
        const double wt = boundary_tolerance(wp);

        if (side > 0) {
            if (u.hi < -ut || v.hi < -vt || w.hi < -wt) {
                return {};
            }
        } else if (side < 0) {
            if (u.hi > ut || v.hi > vt || w.hi > wt) {
                return {};
            }
        } else {
            return {};
        }

        std::uint32_t zero_mask = 0;
        if (near_zero(u, up)) {
            zero_mask |= 1u;
        }
        if (near_zero(v, vp)) {
            zero_mask |= 2u;
        }
        if (near_zero(w, wp)) {
            zero_mask |= 4u;
        }
        const int zero_count = static_cast<int>(zero_mask & 1u) +
                               static_cast<int>((zero_mask >> 1) & 1u) +
                               static_cast<int>((zero_mask >> 2) & 1u);

        if (zero_count == 1) {
            int local_edge = 0;
            if (zero_mask & 1u) {
                local_edge = 2;  // u is bary v1: edge (v2,v0)
            } else if (zero_mask & 2u) {
                local_edge = 0;  // v is bary v2: edge (v0,v1)
            } else {
                local_edge = 1;  // w is bary v0: edge (v1,v2)
            }
            if ((ownership[tri] &
                 static_cast<std::uint8_t>(1u << (3 + local_edge))) == 0) {
                return {};
            }
        } else if (zero_count >= 2) {
            int local_vertex = -1;
            if (!(zero_mask & 4u)) {
                local_vertex = 0;  // w is bary v0
            } else if (!(zero_mask & 1u)) {
                local_vertex = 1;  // u is bary v1
            } else if (!(zero_mask & 2u)) {
                local_vertex = 2;  // v is bary v2
            }
            if (local_vertex < 0) {
                return {};
            }
            if ((ownership[tri] &
                 static_cast<std::uint8_t>(1u << local_vertex)) == 0) {
                return {};
            }
        }

        const DD sum = dd_add(dd_add(u, v), w);
        if (near_zero(sum, det_permanent_value)) {
            return {};
        }
        std::array<double, 3> bary{0.0, 0.0, 0.0};
        if (!(zero_mask & 4u)) {
            bary[0] = dd_to_double(dd_div(w, sum));
        }
        if (!(zero_mask & 1u)) {
            bary[1] = dd_to_double(dd_div(u, sum));
        }
        if (!(zero_mask & 2u)) {
            bary[2] = dd_to_double(dd_div(v, sum));
        }
        const double bary_sum = bary[0] + bary[1] + bary[2];
        if (bary_sum == 0.0) {
            return {};
        }
        bary[0] /= bary_sum;
        bary[1] /= bary_sum;
        bary[2] /= bary_sum;

        Candidate cand;
        cand.triangle = tri;
        cand.s = s;
        cand.t = dd_to_double(dd_div(s, {ray.direction_scale, 0.0}));
        cand.barycentric = bary;
        return cand;
    }

    [[nodiscard]] RayResult intersect(const Ray& input_ray) const {
        RayResult result;
        WorkRay ray;
        if (!prepare_ray(input_ray, ray, result.status)) {
            return result;
        }
        if (!ready || nodes.empty()) {
            return result;
        }
        if (!ray_box(nodes[root], ray)) {
            return result;
        }

        std::array<std::uint32_t, 128> stack{};
        std::size_t stack_size = 0;
        stack[stack_size++] = root;
        DD first_s{0.0, 0.0};

        while (stack_size != 0) {
            const std::uint32_t node_index = stack[--stack_size];
            const BvhNode& node = nodes[node_index];
            if (node.count == 0) {
                const std::uint32_t left = node.first;
                if (ray_box(nodes[left], ray)) {
                    stack[stack_size++] = left;
                }
                if (ray_box(nodes[left + 1], ray)) {
                    stack[stack_size++] = left + 1;
                }
                continue;
            }

            for (std::uint32_t i = node.first; i < node.first + node.count;
                 ++i) {
                const std::uint32_t tri = refs[i];
                const Candidate candidate = intersect_triangle(ray, tri);
                if (candidate.triangle == kInvalidTriangle) {
                    continue;
                }
                ++result.penetration_count;
                if (!result.has_hit ||
                    interval_less(candidate.s, first_s) ||
                    (!interval_less(first_s, candidate.s) &&
                     candidate.triangle < result.first_hit.triangle_index)) {
                    result.has_hit = true;
                    first_s = candidate.s;
                    result.first_hit.triangle_index = candidate.triangle;
                    result.first_hit.t = candidate.t;
                    result.first_hit.barycentric = candidate.barycentric;
                }
            }
        }
        return result;
    }
};

Scene::Scene() : impl_(std::make_unique<Impl>()) {}
Scene::~Scene() = default;
Scene::Scene(Scene&&) noexcept = default;
Scene& Scene::operator=(Scene&&) noexcept = default;

Status Scene::build(Mesh&& mesh) {
    auto fresh = std::make_unique<Impl>();
    fresh->mesh = std::move(mesh);
    Status status = fresh->validate();
    if (status != Status::ok) {
        impl_ = std::make_unique<Impl>();
        return status;
    }
    fresh->build_ownership();
    fresh->build_bvh();
    fresh->ready = true;
    impl_ = std::move(fresh);
    return Status::ok;
}

Status Scene::build(const Mesh& mesh) {
    Mesh copy = mesh;
    return build(std::move(copy));
}

bool Scene::empty() const noexcept {
    return !impl_ || impl_->mesh.triangles.empty();
}

std::size_t Scene::vertex_count() const noexcept {
    return impl_ ? impl_->mesh.vertices.size() : 0;
}

std::size_t Scene::triangle_count() const noexcept {
    return impl_ ? impl_->mesh.triangles.size() : 0;
}

std::size_t Scene::byte_size() const noexcept {
    if (!impl_) {
        return 0;
    }
    return impl_->mesh.vertices.size() * sizeof(Vec3) +
           impl_->mesh.triangles.size() * sizeof(TriangleIndices) +
           impl_->ownership.size() * sizeof(std::uint8_t) +
           impl_->nodes.size() * sizeof(BvhNode) +
           impl_->refs.size() * sizeof(std::uint32_t);
}

RayResult Scene::intersect(const Ray& ray) const {
    if (!impl_) {
        RayResult result;
        result.status = Status::invalid_mesh;
        return result;
    }
    return impl_->intersect(ray);
}

std::vector<RayResult> Scene::intersect_batch(std::span<const Ray> rays) const {
    std::vector<RayResult> results(rays.size());
    intersect_batch(rays, results);
    return results;
}

void Scene::intersect_batch(std::span<const Ray> rays,
                            std::span<RayResult> results) const {
    if (rays.size() != results.size()) {
        throw std::invalid_argument(status_message(Status::size_mismatch));
    }
    for (std::size_t i = 0; i < rays.size(); ++i) {
        results[i] = intersect(rays[i]);
    }
}

}  // namespace wtr
