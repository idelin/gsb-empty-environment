#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <span>
#include <vector>

namespace pgsb {

struct Point2 {
    double x = 0.0;
    double y = 0.0;
};

struct Triangle {
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;

    [[nodiscard]] constexpr std::uint32_t operator[](std::size_t i) const noexcept {
        return i == 0 ? a : (i == 1 ? b : c);
    }

    [[nodiscard]] constexpr std::uint32_t& operator[](std::size_t i) noexcept {
        return i == 0 ? a : (i == 1 ? b : c);
    }
};

enum class BuildStatus : std::uint8_t {
    Ok = 0,
    EmptyInput,
    TooFewPoints,
    DegenerateCollinear,
    InvalidNonFinite,
    InternalError
};

enum class LocationStatus : std::uint8_t {
    Inside = 0,
    Boundary,
    Outside,
    InvalidQuery
};

struct PointLocation {
    LocationStatus status = LocationStatus::Outside;
    std::uint32_t triangle = std::numeric_limits<std::uint32_t>::max();
    double w0 = 0.0;
    double w1 = 0.0;
    double w2 = 0.0;
    std::uint32_t edge0 = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t edge1 = std::numeric_limits<std::uint32_t>::max();

    [[nodiscard]] double weight(std::size_t i) const noexcept {
        return i == 0 ? w0 : (i == 1 ? w1 : w2);
    }
};

struct LocatorWorkspace {
    std::uint32_t last_triangle = std::numeric_limits<std::uint32_t>::max();
    double last_x = 0.0;
    double last_y = 0.0;
};

namespace detail {

constexpr std::uint32_t kInvalid = std::numeric_limits<std::uint32_t>::max();

inline bool same_point(const Point2& a, const Point2& b) noexcept {
    return a.x == b.x && a.y == b.y;
}

inline void two_sum(double a, double b, double& x, double& y) noexcept {
    x = a + b;
    const double bvirt = x - a;
    const double avirt = x - bvirt;
    const double bround = b - bvirt;
    const double around = a - avirt;
    y = around + bround;
}

inline void two_diff(double a, double b, double& x, double& y) noexcept {
    x = a - b;
    const double bvirt = a - x;
    const double avirt = x + bvirt;
    const double bround = bvirt - b;
    const double around = a - avirt;
    y = around + bround;
}

inline void two_product(double a, double b, double& x, double& y) noexcept {
    x = a * b;
    y = std::fma(a, b, -x);
}

struct Expansion {
    static constexpr int kCapacity = 512;
    double v[kCapacity]{};
    int n = 0;

    void push_nonzero(double x) noexcept {
        if (x != 0.0 && n < kCapacity) {
            v[n++] = x;
        }
    }

    void normalize() noexcept {
        while (n > 0 && v[n - 1] == 0.0) {
            --n;
        }
    }
};

inline Expansion expansion_from_pair(double lo, double hi) noexcept {
    Expansion e;
    e.push_nonzero(lo);
    e.push_nonzero(hi);
    return e;
}

inline void grow_expansion(const Expansion& e, double b, Expansion& out) noexcept {
    out.n = 0;
    double q = b;
    for (int i = 0; i < e.n; ++i) {
        double sum;
        double err;
        two_sum(q, e.v[i], sum, err);
        q = sum;
        if (err != 0.0 && out.n < Expansion::kCapacity) {
            out.v[out.n++] = err;
        }
    }
    if (q != 0.0 && out.n < Expansion::kCapacity) {
        out.v[out.n++] = q;
    }
}

inline Expansion add_expansion(const Expansion& a, const Expansion& b) noexcept {
    Expansion out = a;
    Expansion tmp;
    for (int i = 0; i < b.n; ++i) {
        grow_expansion(out, b.v[i], tmp);
        out = tmp;
    }
    out.normalize();
    return out;
}

inline Expansion negate_expansion(const Expansion& a) noexcept {
    Expansion out = a;
    for (int i = 0; i < out.n; ++i) {
        out.v[i] = -out.v[i];
    }
    return out;
}

inline Expansion multiply_expansion(const Expansion& a, const Expansion& b) noexcept {
    Expansion out;
    for (int i = 0; i < a.n; ++i) {
        for (int j = 0; j < b.n; ++j) {
            double hi;
            double lo;
            two_product(a.v[i], b.v[j], hi, lo);
            if (hi != 0.0) {
                Expansion tmp;
                grow_expansion(out, hi, tmp);
                out = tmp;
            }
            if (lo != 0.0) {
                Expansion tmp;
                grow_expansion(out, lo, tmp);
                out = tmp;
            }
        }
    }
    out.normalize();
    return out;
}

inline Expansion exact_diff(double a, double b) noexcept {
    double hi;
    double lo;
    two_diff(a, b, hi, lo);
    return expansion_from_pair(lo, hi);
}

inline Expansion exact_square_sum(double x, double y) noexcept {
    const Expansion dx = exact_diff(x, 0.0);
    const Expansion dy = exact_diff(y, 0.0);
    const Expansion xx = multiply_expansion(dx, dx);
    const Expansion yy = multiply_expansion(dy, dy);
    return add_expansion(xx, yy);
}

inline int expansion_sign(const Expansion& e) noexcept {
    for (int i = e.n - 1; i >= 0; --i) {
        if (e.v[i] > 0.0) {
            return 1;
        }
        if (e.v[i] < 0.0) {
            return -1;
        }
    }
    return 0;
}

inline bool finite_predicate_inputs(double a, double b, double c, double d) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c) && std::isfinite(d);
}

inline int exact_orient2d(double ax, double ay, double bx, double by, double cx, double cy) noexcept {
    const Expansion axcx = exact_diff(ax, cx);
    const Expansion aycy = exact_diff(ay, cy);
    const Expansion bxcy = exact_diff(bx, cx);
    const Expansion bycy = exact_diff(by, cy);
    const Expansion left = multiply_expansion(axcx, bycy);
    const Expansion right = multiply_expansion(aycy, bxcy);
    const Expansion det = add_expansion(left, negate_expansion(right));
    return expansion_sign(det);
}

inline int orient2d_sign(double ax, double ay, double bx, double by, double cx, double cy) noexcept {
    const double detleft = (ax - cx) * (by - cy);
    const double detright = (ay - cy) * (bx - cx);
    const double det = detleft - detright;
    if (std::isfinite(det) && std::isfinite(detleft) && std::isfinite(detright)) {
        const double detsum = std::abs(detleft) + std::abs(detright);
        const double errbound = 3.3306690738754716e-16 * detsum;
        if (det > errbound) {
            return 1;
        }
        if (-det > errbound) {
            return -1;
        }
    }
    if (!finite_predicate_inputs(ax, ay, bx, by) ||
        !finite_predicate_inputs(cx, cy, cx, cy)) {
        return 0;
    }
    return exact_orient2d(ax, ay, bx, by, cx, cy);
}

inline double orient2d_value(double ax, double ay, double bx, double by, double cx, double cy) noexcept {
    return (ax - cx) * (by - cy) - (ay - cy) * (bx - cx);
}

inline int exact_incircle(double ax, double ay, double bx, double by, double cx, double cy,
                          double dx, double dy) noexcept {
    const Expansion adx = exact_diff(ax, dx);
    const Expansion ady = exact_diff(ay, dy);
    const Expansion bdx = exact_diff(bx, dx);
    const Expansion bdy = exact_diff(by, dy);
    const Expansion cdx = exact_diff(cx, dx);
    const Expansion cdy = exact_diff(cy, dy);

    const Expansion ad2 = add_expansion(multiply_expansion(adx, adx),
                                        multiply_expansion(ady, ady));
    const Expansion bd2 = add_expansion(multiply_expansion(bdx, bdx),
                                        multiply_expansion(bdy, bdy));
    const Expansion cd2 = add_expansion(multiply_expansion(cdx, cdx),
                                        multiply_expansion(cdy, cdy));

    const Expansion bcc = add_expansion(multiply_expansion(bdx, cdy),
                                        negate_expansion(multiply_expansion(bdy, cdx)));
    const Expansion caa = add_expansion(multiply_expansion(cdx, ady),
                                        negate_expansion(multiply_expansion(cdy, adx)));
    const Expansion abb = add_expansion(multiply_expansion(adx, bdy),
                                        negate_expansion(multiply_expansion(ady, bdx)));

    const Expansion t1 = multiply_expansion(ad2, bcc);
    const Expansion t2 = multiply_expansion(bd2, caa);
    const Expansion t3 = multiply_expansion(cd2, abb);
    const Expansion det = add_expansion(add_expansion(t1, t2), t3);
    return expansion_sign(det);
}

inline int incircle_sign(double ax, double ay, double bx, double by, double cx, double cy,
                         double dx, double dy) noexcept {
    const double adx = ax - dx;
    const double ady = ay - dy;
    const double bdx = bx - dx;
    const double bdy = by - dy;
    const double cdx = cx - dx;
    const double cdy = cy - dy;

    const double ad2 = adx * adx + ady * ady;
    const double bd2 = bdx * bdx + bdy * bdy;
    const double cd2 = cdx * cdx + cdy * cdy;
    const double bcc = bdx * cdy - bdy * cdx;
    const double caa = cdx * ady - cdy * adx;
    const double abb = adx * bdy - ady * bdx;
    const double t1 = ad2 * bcc;
    const double t2 = bd2 * caa;
    const double t3 = cd2 * abb;
    const double det = t1 + t2 + t3;

    if (std::isfinite(det) && std::isfinite(t1) && std::isfinite(t2) && std::isfinite(t3)) {
        const double magnitude = std::abs(t1) + std::abs(t2) + std::abs(t3);
        const double errbound = 1.1102230246251565e-15 * magnitude;
        if (det > errbound) {
            return 1;
        }
        if (-det > errbound) {
            return -1;
        }
    }
    if (!finite_predicate_inputs(ax, ay, bx, by) ||
        !finite_predicate_inputs(cx, cy, dx, dy)) {
        return 0;
    }
    return exact_incircle(ax, ay, bx, by, cx, cy, dx, dy);
}

}  // namespace detail

class DelaunayTriangulation {
public:
    using index_type = std::uint32_t;

    DelaunayTriangulation() = default;

    explicit DelaunayTriangulation(std::size_t max_points) {
        reserve(max_points);
    }

    void reserve(std::size_t max_points, std::size_t /*max_queries*/ = 0) {
        if (max_points == 0) {
            return;
        }
        points_.reserve(max_points);
        triangles_.reserve(max_points * 2 + 8);
        neighbors_.reserve((max_points * 2 + 8) * 3);
        hull_.reserve(max_points);
        order_.reserve(max_points);
        legal_stack_.reserve(max_points * 2 + 8);
        cell_head_.reserve(max_points);
        cell_work_.reserve(max_points);
        is_hull_.reserve(max_points);
    }

    void clear() noexcept {
        points_.clear();
        triangles_.clear();
        neighbors_.clear();
        hull_.clear();
        order_.clear();
        legal_stack_.clear();
        cell_head_.clear();
        cell_work_.clear();
        is_hull_.clear();
        status_ = BuildStatus::EmptyInput;
        triangle_count_ = 0;
        unique_count_ = 0;
        grid_size_ = 0;
        min_x_ = min_y_ = max_x_ = max_y_ = 0.0;
        line_a_ = line_b_ = detail::kInvalid;
    }

    bool build(std::span<const Point2> input) {
        clear();
        if (input.empty()) {
            status_ = BuildStatus::EmptyInput;
            return true;
        }
        for (const Point2& p : input) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
                status_ = BuildStatus::InvalidNonFinite;
                points_.clear();
                return false;
            }
        }

        try {
            reserve(input.size());
            points_.assign(input.begin(), input.end());
            build_impl();
            return status_ != BuildStatus::InvalidNonFinite &&
                   status_ != BuildStatus::InternalError;
        } catch (const std::bad_alloc&) {
            clear_after_bad_alloc();
            return false;
        }
    }

    bool build(const Point2* points, std::size_t n) {
        return build(std::span<const Point2>(points, n));
    }

    bool build_interleaved(const double* xy, std::size_t n) {
        clear();
        if (n == 0) {
            status_ = BuildStatus::EmptyInput;
            return true;
        }
        if (xy == nullptr) {
            status_ = BuildStatus::InvalidNonFinite;
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (!std::isfinite(xy[2 * i]) || !std::isfinite(xy[2 * i + 1])) {
                status_ = BuildStatus::InvalidNonFinite;
                return false;
            }
        }
        try {
            reserve(n);
            points_.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                points_[i] = Point2{xy[2 * i], xy[2 * i + 1]};
            }
            build_impl();
            return status_ != BuildStatus::InternalError;
        } catch (const std::bad_alloc&) {
            clear_after_bad_alloc();
            return false;
        }
    }

    [[nodiscard]] std::span<const Point2> points() const noexcept { return points_; }
    [[nodiscard]] std::span<const Triangle> triangles() const noexcept {
        return std::span<const Triangle>(triangles_.data(), triangle_count_);
    }
    [[nodiscard]] std::span<const std::uint32_t> hull() const noexcept { return hull_; }
    [[nodiscard]] std::size_t triangle_count() const noexcept { return triangle_count_; }
    [[nodiscard]] std::size_t point_count() const noexcept { return points_.size(); }
    [[nodiscard]] std::size_t unique_point_count() const noexcept { return unique_count_; }
    [[nodiscard]] BuildStatus status() const noexcept { return status_; }
    [[nodiscard]] bool has_triangles() const noexcept { return triangle_count_ != 0; }
    [[nodiscard]] std::uint32_t neighbor_triangle(std::uint32_t t,
                                                  std::uint32_t e) const noexcept {
        if (t >= triangle_count_ || e > 2) {
            return detail::kInvalid;
        }
        return neighbors_[3 * static_cast<std::size_t>(t) + e];
    }

    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        return points_.capacity() * sizeof(Point2) +
               triangles_.capacity() * sizeof(Triangle) +
               neighbors_.capacity() * sizeof(std::uint32_t) +
               hull_.capacity() * sizeof(std::uint32_t) +
               order_.capacity() * sizeof(std::uint32_t) +
               legal_stack_.capacity() * sizeof(std::uint32_t) +
               cell_head_.capacity() * sizeof(std::uint32_t) +
               cell_work_.capacity() * sizeof(std::uint32_t) +
               is_hull_.capacity() * sizeof(std::uint8_t);
    }

    [[nodiscard]] PointLocation locate(double x, double y) const noexcept {
        return locate_impl(x, y, nullptr);
    }

    [[nodiscard]] PointLocation locate(const Point2& p) const noexcept {
        return locate_impl(p.x, p.y, nullptr);
    }

    [[nodiscard]] PointLocation locate(double x, double y, LocatorWorkspace& ws) const noexcept {
        return locate_impl(x, y, &ws);
    }

    void locate_batch(const Point2* queries, std::size_t n, PointLocation* out,
                      LocatorWorkspace* ws = nullptr) const noexcept {
        if (n == 0) {
            return;
        }
        LocatorWorkspace local_ws;
        LocatorWorkspace* active = ws != nullptr ? ws : &local_ws;
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = locate_impl(queries[i].x, queries[i].y, active);
        }
    }

    void locate_batch(const double* xy, std::size_t n, PointLocation* out,
                      LocatorWorkspace* ws = nullptr) const noexcept {
        if (n == 0) {
            return;
        }
        LocatorWorkspace local_ws;
        LocatorWorkspace* active = ws != nullptr ? ws : &local_ws;
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = locate_impl(xy[2 * i], xy[2 * i + 1], active);
        }
    }

private:
    using idx = std::uint32_t;

    struct WalkResult {
        std::uint32_t triangle = detail::kInvalid;
        std::array<int, 3> sign{-1, -1, -1};
        std::array<double, 3> value{-1.0, -1.0, -1.0};
        std::uint32_t outside_edge = detail::kInvalid;
        std::uint32_t outside_edge_start = detail::kInvalid;
        std::uint32_t outside_edge_end = detail::kInvalid;
    };

    std::vector<Point2> points_;
    std::vector<Triangle> triangles_;
    std::vector<std::uint32_t> neighbors_;
    std::vector<std::uint32_t> hull_;
    std::vector<std::uint32_t> order_;
    std::vector<std::uint32_t> legal_stack_;
    std::vector<std::uint32_t> cell_head_;
    std::vector<std::uint32_t> cell_work_;
    std::vector<std::uint8_t> is_hull_;

    BuildStatus status_ = BuildStatus::EmptyInput;
    std::size_t triangle_count_ = 0;
    std::size_t unique_count_ = 0;
    std::size_t grid_size_ = 0;
    double min_x_ = 0.0;
    double min_y_ = 0.0;
    double max_x_ = 0.0;
    double max_y_ = 0.0;
    std::uint32_t line_a_ = detail::kInvalid;
    std::uint32_t line_b_ = detail::kInvalid;

    void clear_after_bad_alloc() noexcept {
        points_.clear();
        triangles_.clear();
        neighbors_.clear();
        hull_.clear();
        order_.clear();
        legal_stack_.clear();
        cell_head_.clear();
        cell_work_.clear();
        is_hull_.clear();
        status_ = BuildStatus::InternalError;
        triangle_count_ = 0;
        unique_count_ = 0;
        grid_size_ = 0;
    }

    [[nodiscard]] static std::uint32_t next_edge(std::uint32_t e) noexcept {
        return e == 2 ? 0 : e + 1;
    }

    [[nodiscard]] static std::uint32_t prev_edge(std::uint32_t e) noexcept {
        return e == 0 ? 2 : e - 1;
    }

    [[nodiscard]] std::uint32_t tri_vertex(std::uint32_t t, std::uint32_t e) const noexcept {
        return triangles_[t][e];
    }

    [[nodiscard]] std::uint32_t tri_next_vertex(std::uint32_t t, std::uint32_t e) const noexcept {
        return triangles_[t][next_edge(e)];
    }

    [[nodiscard]] std::uint32_t tri_third_vertex(std::uint32_t t, std::uint32_t e) const noexcept {
        return triangles_[t][prev_edge(e)];
    }

    [[nodiscard]] std::uint32_t neighbor(std::uint32_t t, std::uint32_t e) const noexcept {
        return neighbors_[3 * static_cast<std::size_t>(t) + e];
    }

    void set_neighbor(std::uint32_t t, std::uint32_t e, std::uint32_t n) noexcept {
        neighbors_[3 * static_cast<std::size_t>(t) + e] = n;
    }

    std::uint32_t add_triangle(std::uint32_t a, std::uint32_t b, std::uint32_t c,
                               std::uint32_t na, std::uint32_t nb, std::uint32_t nc) noexcept {
        const std::uint32_t t = static_cast<std::uint32_t>(triangle_count_++);
        triangles_[t] = Triangle{a, b, c};
        set_neighbor(t, 0, na);
        set_neighbor(t, 1, nb);
        set_neighbor(t, 2, nc);
        return t;
    }

    void set_triangle(std::uint32_t t, std::uint32_t a, std::uint32_t b, std::uint32_t c,
                      std::uint32_t na, std::uint32_t nb, std::uint32_t nc) noexcept {
        triangles_[t] = Triangle{a, b, c};
        set_neighbor(t, 0, na);
        set_neighbor(t, 1, nb);
        set_neighbor(t, 2, nc);
    }

    [[nodiscard]] int orient_vertices(std::uint32_t a, std::uint32_t b, std::uint32_t c) const noexcept {
        const Point2& pa = points_[a];
        const Point2& pb = points_[b];
        const Point2& pc = points_[c];
        return detail::orient2d_sign(pa.x, pa.y, pb.x, pb.y, pc.x, pc.y);
    }

    [[nodiscard]] int orient_point(std::uint32_t a, std::uint32_t b, double x, double y) const noexcept {
        const Point2& pa = points_[a];
        const Point2& pb = points_[b];
        return detail::orient2d_sign(pa.x, pa.y, pb.x, pb.y, x, y);
    }

    [[nodiscard]] double orient_point_value(std::uint32_t a, std::uint32_t b,
                                            double x, double y) const noexcept {
        const Point2& pa = points_[a];
        const Point2& pb = points_[b];
        return detail::orient2d_value(pa.x, pa.y, pb.x, pb.y, x, y);
    }

    [[nodiscard]] int incircle_triangle(std::uint32_t a, std::uint32_t b,
                                        std::uint32_t c, std::uint32_t d) const noexcept {
        const Point2& pa = points_[a];
        const Point2& pb = points_[b];
        const Point2& pc = points_[c];
        const Point2& pd = points_[d];
        return detail::incircle_sign(pa.x, pa.y, pb.x, pb.y, pc.x, pc.y, pd.x, pd.y);
    }

    [[nodiscard]] static double cell_coordinate(double x, double lo, double hi,
                                                std::size_t g) noexcept {
        if (x <= lo) {
            return 0.0;
        }
        if (x >= hi) {
            return static_cast<double>(g - 1);
        }
        const double v = (x - lo) * static_cast<double>(g) / (hi - lo);
        if (!(v >= 0.0)) {
            return 0.0;
        }
        if (v > static_cast<double>(g - 1)) {
            return static_cast<double>(g - 1);
        }
        return v;
    }

    [[nodiscard]] std::size_t cell_index(double x, double y) const noexcept {
        const std::size_t g = grid_size_;
        const std::size_t ix = static_cast<std::size_t>(
            cell_coordinate(x, min_x_, max_x_, g));
        const std::size_t iy = static_cast<std::size_t>(
            cell_coordinate(y, min_y_, max_y_, g));
        return iy * g + ix;
    }

    void build_impl();
    void build_hull_and_fan();
    void build_insertion_grid();
    void insert_all_remaining();
    void build_final_hull();
    void build_locator_grid();
    void global_legalize();

    bool insert_point(std::uint32_t id, std::uint32_t& hint);
    void split_inside(std::uint32_t t, std::uint32_t p, std::uint32_t& hint);
    void split_edge(std::uint32_t t, std::uint32_t edge, std::uint32_t p, std::uint32_t& hint);
    void legalize_insertion(std::uint32_t p, std::uint32_t& hint);
    void push_legal(std::uint32_t t, std::uint32_t e);

    void flip_generic(std::uint32_t t, std::uint32_t e);
    void flip_insertion(std::uint32_t t, std::uint32_t e, std::uint32_t p);

    void retarget_neighbor(std::uint32_t external, std::uint32_t old_t,
                           std::uint32_t new_t);

    [[nodiscard]] WalkResult walk_to_triangle(double x, double y, std::uint32_t start) const noexcept;
    [[nodiscard]] WalkResult brute_locate(double x, double y) const noexcept;
    [[nodiscard]] PointLocation locate_impl(double x, double y,
                                            LocatorWorkspace* ws) const noexcept;
    [[nodiscard]] PointLocation locate_degenerate(double x, double y) const noexcept;
    [[nodiscard]] PointLocation make_location(std::uint32_t t,
                                              const std::array<int, 3>& signs,
                                              double x, double y) const noexcept;
};

inline void DelaunayTriangulation::build_impl() {
    const std::size_t n = points_.size();
    if (n == 0) {
        status_ = BuildStatus::EmptyInput;
        return;
    }

    order_.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        order_[i] = static_cast<std::uint32_t>(i);
    }
    std::sort(order_.begin(), order_.begin() + static_cast<std::ptrdiff_t>(n),
              [this](std::uint32_t a, std::uint32_t b) {
                  const Point2& pa = points_[a];
                  const Point2& pb = points_[b];
                  if (pa.x < pb.x) {
                      return true;
                  }
                  if (pb.x < pa.x) {
                      return false;
                  }
                  if (pa.y < pb.y) {
                      return true;
                  }
                  if (pb.y < pa.y) {
                      return false;
                  }
                  return a < b;
              });

    std::size_t unique = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t id = order_[i];
        if (unique == 0 ||
            !detail::same_point(points_[order_[unique - 1]], points_[id])) {
            order_[unique++] = id;
        }
    }
    order_.resize(unique);
    unique_count_ = unique;

    min_x_ = max_x_ = points_[order_[0]].x;
    min_y_ = max_y_ = points_[order_[0]].y;
    for (std::size_t i = 1; i < unique; ++i) {
        const Point2& p = points_[order_[i]];
        min_x_ = std::min(min_x_, p.x);
        min_y_ = std::min(min_y_, p.y);
        max_x_ = std::max(max_x_, p.x);
        max_y_ = std::max(max_y_, p.y);
    }

    if (n < 3) {
        status_ = BuildStatus::TooFewPoints;
        hull_ = order_;
        line_a_ = order_[0];
        line_b_ = order_[unique - 1];
        build_locator_grid();
        return;
    }

    build_hull_and_fan();
    if (status_ == BuildStatus::DegenerateCollinear) {
        line_a_ = order_[0];
        line_b_ = order_[unique - 1];
        hull_.clear();
        for (std::uint32_t id : order_) {
            hull_.push_back(id);
        }
        build_locator_grid();
        return;
    }
    if (status_ != BuildStatus::Ok) {
        return;
    }

    build_insertion_grid();
    insert_all_remaining();
    if (status_ != BuildStatus::Ok) {
        return;
    }

    global_legalize();
    build_final_hull();
    build_locator_grid();
    status_ = BuildStatus::Ok;
}

inline void DelaunayTriangulation::build_hull_and_fan() {
    const std::size_t u = unique_count_;
    hull_.clear();

    for (std::size_t i = 0; i < u; ++i) {
        const std::uint32_t id = order_[i];
        while (hull_.size() >= 2 &&
               orient_vertices(hull_[hull_.size() - 2], hull_.back(), id) <= 0) {
            hull_.pop_back();
        }
        hull_.push_back(id);
    }

    const std::size_t lower_size = hull_.size();
    for (std::size_t ri = u - 1; ri > 0; --ri) {
        const std::uint32_t id = order_[ri - 1];
        while (hull_.size() >= lower_size + 1 &&
               orient_vertices(hull_[hull_.size() - 2], hull_.back(), id) <= 0) {
            hull_.pop_back();
        }
        hull_.push_back(id);
    }
    if (!hull_.empty()) {
        hull_.pop_back();
    }

    if (hull_.size() < 3) {
        status_ = BuildStatus::DegenerateCollinear;
        return;
    }

    const std::size_t hull_size = hull_.size();
    const std::size_t triangle_capacity = 2 * points_.size() + 8;
    triangles_.resize(triangle_capacity);
    neighbors_.resize(triangle_capacity * 3);
    triangle_count_ = 0;

    is_hull_.assign(points_.size(), 0);
    for (std::uint32_t id : hull_) {
        is_hull_[id] = 1;
    }

    const std::uint32_t v0 = hull_[0];
    for (std::size_t i = 1; i + 1 < hull_size; ++i) {
        const std::uint32_t t = add_triangle(
            v0, hull_[i], hull_[i + 1],
            i == 1 ? detail::kInvalid : static_cast<std::uint32_t>(i - 2),
            detail::kInvalid,
            i + 1 < hull_size - 1 ? static_cast<std::uint32_t>(i) : detail::kInvalid);
        (void)t;
    }

    status_ = BuildStatus::Ok;
}

inline void DelaunayTriangulation::build_insertion_grid() {
    std::size_t g = static_cast<std::size_t>(std::sqrt(static_cast<double>(unique_count_)));
    if (g < 1) {
        g = 1;
    }
    grid_size_ = g;
    const std::size_t cells = g * g;
    cell_head_.assign(cells, detail::kInvalid);
    cell_work_.resize(points_.size());

    for (std::uint32_t id : order_) {
        if (is_hull_[id]) {
            continue;
        }
        const Point2& p = points_[id];
        const std::size_t c = cell_index(p.x, p.y);
        cell_work_[id] = cell_head_[c];
        cell_head_[c] = id;
    }
}

inline void DelaunayTriangulation::insert_all_remaining() {
    std::uint32_t hint = 0;
    for (std::size_t c = 0; c < cell_head_.size(); ++c) {
        std::uint32_t id = cell_head_[c];
        while (id != detail::kInvalid) {
            const std::uint32_t next_id = cell_work_[id];
            if (!insert_point(id, hint)) {
                status_ = BuildStatus::InternalError;
                return;
            }
            id = next_id;
        }
    }
}

inline bool DelaunayTriangulation::insert_point(std::uint32_t id, std::uint32_t& hint) {
    const Point2& p = points_[id];
    WalkResult wr = walk_to_triangle(p.x, p.y, hint);
    if (wr.triangle == detail::kInvalid) {
        wr = brute_locate(p.x, p.y);
    }
    if (wr.triangle == detail::kInvalid) {
        return false;
    }

    const std::uint32_t t = wr.triangle;
    std::uint32_t zero_edge = detail::kInvalid;
    std::uint32_t zero_count = 0;
    for (std::uint32_t e = 0; e < 3; ++e) {
        if (wr.sign[e] < 0) {
            return false;
        }
        if (wr.sign[e] == 0) {
            zero_edge = e;
            ++zero_count;
        }
    }

    if (zero_count == 0) {
        split_inside(t, id, hint);
        return true;
    }
    if (zero_count == 1) {
        split_edge(t, zero_edge, id, hint);
        return true;
    }
    return false;
}

inline void DelaunayTriangulation::split_inside(std::uint32_t t, std::uint32_t p,
                                                std::uint32_t& hint) {
    const std::uint32_t u = triangles_[t][0];
    const std::uint32_t v = triangles_[t][1];
    const std::uint32_t w = triangles_[t][2];
    const std::uint32_t n0 = neighbor(t, 0);
    const std::uint32_t n1 = neighbor(t, 1);
    const std::uint32_t n2 = neighbor(t, 2);

    const std::uint32_t t1 = add_triangle(v, w, p, n1, detail::kInvalid, t);
    const std::uint32_t t2 = add_triangle(w, u, p, n2, t, t1);
    set_triangle(t, u, v, p, n0, t1, t2);
    set_neighbor(t1, 1, t2);

    if (n1 != detail::kInvalid) {
        retarget_neighbor(n1, t, t1);
    }
    if (n2 != detail::kInvalid) {
        retarget_neighbor(n2, t, t2);
    }

    push_legal(t, 0);
    push_legal(t1, 0);
    push_legal(t2, 0);
    hint = t;
    legalize_insertion(p, hint);
}

inline void DelaunayTriangulation::split_edge(std::uint32_t t, std::uint32_t edge,
                                              std::uint32_t p, std::uint32_t& hint) {
    const std::uint32_t u = triangles_[t][edge];
    const std::uint32_t v = triangles_[t][next_edge(edge)];
    const std::uint32_t w = triangles_[t][prev_edge(edge)];
    const std::uint32_t b = neighbor(t, edge);

    if (b == detail::kInvalid) {
        const std::uint32_t n1 = neighbor(t, next_edge(edge));
        const std::uint32_t n2 = neighbor(t, prev_edge(edge));
        const std::uint32_t t1 = add_triangle(p, v, w, detail::kInvalid, n1, t);
        set_triangle(t, u, p, w, detail::kInvalid, t1, n2);
        if (n1 != detail::kInvalid) {
            retarget_neighbor(n1, t, t1);
        }
        push_legal(t, 2);
        push_legal(t1, 1);
        hint = t;
        legalize_insertion(p, hint);
        return;
    }

    const std::uint32_t u2 = u;
    const std::uint32_t v2 = v;
    std::uint32_t f = detail::kInvalid;
    for (std::uint32_t k = 0; k < 3; ++k) {
        if (triangles_[b][k] == v2 && triangles_[b][next_edge(k)] == u2) {
            f = k;
            break;
        }
    }
    if (f == detail::kInvalid) {
        status_ = BuildStatus::InternalError;
        return;
    }

    const std::uint32_t z = triangles_[b][prev_edge(f)];
    const std::uint32_t a1 = neighbor(t, next_edge(edge));
    const std::uint32_t a2 = neighbor(t, prev_edge(edge));
    const std::uint32_t b1 = neighbor(b, next_edge(f));
    const std::uint32_t b2 = neighbor(b, prev_edge(f));

    const std::uint32_t t2 = add_triangle(p, v, w, detail::kInvalid, a1, t);
    const std::uint32_t t4 = add_triangle(p, u, z, t, b2, b);

    set_triangle(t, u, p, w, t4, t2, a2);
    set_triangle(b, v, p, z, t2, t4, b1);
    set_neighbor(t2, 0, b);
    set_neighbor(t2, 1, a1);
    set_neighbor(t2, 2, t);
    set_neighbor(t4, 0, t);
    set_neighbor(t4, 1, b2);
    set_neighbor(t4, 2, b);

    if (a1 != detail::kInvalid) {
        retarget_neighbor(a1, t, t2);
    }
    if (b2 != detail::kInvalid) {
        retarget_neighbor(b2, b, t4);
    }

    push_legal(t, 2);
    push_legal(t2, 1);
    push_legal(b, 2);
    push_legal(t4, 1);
    hint = t;
    legalize_insertion(p, hint);
}

inline void DelaunayTriangulation::push_legal(std::uint32_t t, std::uint32_t e) {
    if (t >= triangle_count_ || neighbor(t, e) == detail::kInvalid) {
        return;
    }
    legal_stack_.push_back((t << 2U) | e);
}

inline void DelaunayTriangulation::retarget_neighbor(std::uint32_t external,
                                                     std::uint32_t old_t,
                                                     std::uint32_t new_t) {
    if (external == detail::kInvalid) {
        return;
    }
    std::uint32_t* base = neighbors_.data() + static_cast<std::size_t>(external) * 3;
    for (std::uint32_t e = 0; e < 3; ++e) {
        if (base[e] == old_t) {
            base[e] = new_t;
            return;
        }
    }
}

inline void DelaunayTriangulation::legalize_insertion(std::uint32_t p,
                                                      std::uint32_t& /*hint*/) {
    while (!legal_stack_.empty()) {
        const std::uint32_t encoded = legal_stack_.back();
        legal_stack_.pop_back();
        const std::uint32_t t = encoded >> 2U;
        const std::uint32_t e = encoded & 3U;
        if (t >= triangle_count_ || e > 2) {
            continue;
        }
        const std::uint32_t a = triangles_[t][e];
        const std::uint32_t b = triangles_[t][next_edge(e)];
        const std::uint32_t apex = triangles_[t][prev_edge(e)];
        if (apex != p) {
            continue;
        }
        const std::uint32_t nb = neighbor(t, e);
        if (nb == detail::kInvalid) {
            continue;
        }
        std::uint32_t f = detail::kInvalid;
        for (std::uint32_t k = 0; k < 3; ++k) {
            if (triangles_[nb][k] == b && triangles_[nb][next_edge(k)] == a) {
                f = k;
                break;
            }
        }
        if (f == detail::kInvalid) {
            continue;
        }
        const std::uint32_t other = triangles_[nb][prev_edge(f)];
        if (incircle_triangle(a, b, apex, other) <= 0) {
            continue;
        }
        flip_insertion(t, e, p);
        push_legal(t, 1);
        push_legal(nb, 2);
    }
}

inline void DelaunayTriangulation::flip_generic(std::uint32_t t, std::uint32_t e) {
    const std::uint32_t b = neighbor(t, e);
    if (b == detail::kInvalid) {
        return;
    }
    const std::uint32_t u = triangles_[t][e];
    const std::uint32_t v = triangles_[t][next_edge(e)];
    const std::uint32_t w = triangles_[t][prev_edge(e)];

    std::uint32_t f = detail::kInvalid;
    for (std::uint32_t k = 0; k < 3; ++k) {
        if (triangles_[b][k] == v && triangles_[b][next_edge(k)] == u) {
            f = k;
            break;
        }
    }
    if (f == detail::kInvalid) {
        return;
    }
    const std::uint32_t z = triangles_[b][prev_edge(f)];
    const std::uint32_t na1 = neighbor(t, next_edge(e));
    const std::uint32_t na2 = neighbor(t, prev_edge(e));
    const std::uint32_t nb1 = neighbor(b, next_edge(f));
    const std::uint32_t nb2 = neighbor(b, prev_edge(f));

    set_triangle(t, w, z, v, b, nb2, na1);
    set_triangle(b, z, w, u, t, na2, nb1);
    if (na2 != detail::kInvalid) {
        retarget_neighbor(na2, t, b);
    }
    if (nb2 != detail::kInvalid) {
        retarget_neighbor(nb2, b, t);
    }
}

inline void DelaunayTriangulation::flip_insertion(std::uint32_t t, std::uint32_t e,
                                                  std::uint32_t /*p*/) {
    const std::uint32_t b = neighbor(t, e);
    const std::uint32_t u = triangles_[t][e];
    const std::uint32_t v = triangles_[t][next_edge(e)];
    const std::uint32_t w = triangles_[t][prev_edge(e)];

    std::uint32_t f = detail::kInvalid;
    for (std::uint32_t k = 0; k < 3; ++k) {
        if (triangles_[b][k] == v && triangles_[b][next_edge(k)] == u) {
            f = k;
            break;
        }
    }
    if (f == detail::kInvalid) {
        return;
    }
    const std::uint32_t z = triangles_[b][prev_edge(f)];
    const std::uint32_t na1 = neighbor(t, next_edge(e));
    const std::uint32_t na2 = neighbor(t, prev_edge(e));
    const std::uint32_t nb1 = neighbor(b, next_edge(f));
    const std::uint32_t nb2 = neighbor(b, prev_edge(f));

    set_triangle(t, w, z, v, b, nb2, na1);
    set_triangle(b, z, w, u, t, na2, nb1);
    if (na2 != detail::kInvalid) {
        retarget_neighbor(na2, t, b);
    }
    if (nb2 != detail::kInvalid) {
        retarget_neighbor(nb2, b, t);
    }
}

inline void DelaunayTriangulation::global_legalize() {
    for (;;) {
        bool changed = false;
        for (std::uint32_t t = 0; t < triangle_count_; ++t) {
            for (std::uint32_t e = 0; e < 3; ++e) {
                const std::uint32_t nb = neighbor(t, e);
                if (nb == detail::kInvalid || nb <= t) {
                    continue;
                }
                const std::uint32_t a = triangles_[t][e];
                const std::uint32_t b = triangles_[t][next_edge(e)];
                const std::uint32_t c = triangles_[t][prev_edge(e)];
                std::uint32_t f = detail::kInvalid;
                for (std::uint32_t k = 0; k < 3; ++k) {
                    if (triangles_[nb][k] == b && triangles_[nb][next_edge(k)] == a) {
                        f = k;
                        break;
                    }
                }
                if (f == detail::kInvalid) {
                    continue;
                }
                const std::uint32_t d = triangles_[nb][prev_edge(f)];
                if (incircle_triangle(a, b, c, d) > 0) {
                    flip_generic(t, e);
                    changed = true;
                }
            }
        }
        if (!changed) {
            break;
        }
    }
}

inline void DelaunayTriangulation::build_final_hull() {
    order_.resize(points_.size());
    std::fill(order_.begin(), order_.end(), detail::kInvalid);

    for (std::uint32_t t = 0; t < triangle_count_; ++t) {
        for (std::uint32_t e = 0; e < 3; ++e) {
            if (neighbor(t, e) == detail::kInvalid) {
                const std::uint32_t u = triangles_[t][e];
                const std::uint32_t v = triangles_[t][next_edge(e)];
                order_[u] = v;
            }
        }
    }

    std::uint32_t start = detail::kInvalid;
    for (std::uint32_t id = 0; id < points_.size(); ++id) {
        if (order_[id] == detail::kInvalid) {
            continue;
        }
        if (start == detail::kInvalid) {
            start = id;
            continue;
        }
        const Point2& a = points_[id];
        const Point2& b = points_[start];
        if (a.x < b.x || (a.x == b.x && a.y < b.y)) {
            start = id;
        }
    }

    hull_.clear();
    if (start == detail::kInvalid) {
        return;
    }
    std::uint32_t cur = start;
    for (std::size_t guard = 0; guard <= points_.size(); ++guard) {
        hull_.push_back(cur);
        cur = order_[cur];
        if (cur == start) {
            return;
        }
        if (cur == detail::kInvalid) {
            status_ = BuildStatus::InternalError;
            return;
        }
    }
    status_ = BuildStatus::InternalError;
}

inline void DelaunayTriangulation::build_locator_grid() {
    std::size_t g = static_cast<std::size_t>(std::sqrt(static_cast<double>(unique_count_)));
    if (g < 1) {
        g = 1;
    }
    grid_size_ = g;
    const std::size_t cells = g * g;
    cell_head_.assign(cells, detail::kInvalid);
    if (triangle_count_ == 0) {
        return;
    }

    cell_work_.resize(cells);
    const float inf = std::numeric_limits<float>::infinity();
    const std::uint32_t inf_bits = std::bit_cast<std::uint32_t>(inf);
    std::fill(cell_work_.begin(), cell_work_.end(), inf_bits);

    const double span_x = max_x_ - min_x_;
    const double span_y = max_y_ - min_y_;
    const double inv_g = 1.0 / static_cast<double>(g);

    for (std::uint32_t t = 0; t < triangle_count_; ++t) {
        const Point2& pa = points_[triangles_[t].a];
        const Point2& pb = points_[triangles_[t].b];
        const Point2& pc = points_[triangles_[t].c];
        const double cx = (pa.x + pb.x + pc.x) / 3.0;
        const double cy = (pa.y + pb.y + pc.y) / 3.0;

        std::size_t ix;
        std::size_t iy;
        if (cx <= min_x_) {
            ix = 0;
        } else if (cx >= max_x_) {
            ix = g - 1;
        } else {
            ix = static_cast<std::size_t>((cx - min_x_) * static_cast<double>(g) / span_x);
        }
        if (cy <= min_y_) {
            iy = 0;
        } else if (cy >= max_y_) {
            iy = g - 1;
        } else {
            iy = static_cast<std::size_t>((cy - min_y_) * static_cast<double>(g) / span_y);
        }
        if (ix >= g) {
            ix = g - 1;
        }
        if (iy >= g) {
            iy = g - 1;
        }
        const double center_x = min_x_ + (static_cast<double>(ix) + 0.5) * inv_g * span_x;
        const double center_y = min_y_ + (static_cast<double>(iy) + 0.5) * inv_g * span_y;
        const double dx = cx - center_x;
        const double dy = cy - center_y;
        const float dist = static_cast<float>(dx * dx + dy * dy);
        const std::size_t c = iy * g + ix;
        const float old_dist = std::bit_cast<float>(cell_work_[c]);
        if (dist < old_dist) {
            cell_work_[c] = std::bit_cast<std::uint32_t>(dist);
            cell_head_[c] = t;
        }
    }

    for (std::size_t iy = 0; iy < g; ++iy) {
        for (std::size_t ix = 0; ix < g; ++ix) {
            const std::size_t c = iy * g + ix;
            if (cell_head_[c] != detail::kInvalid) {
                continue;
            }
            if (iy > 0 && cell_head_[c - g] != detail::kInvalid) {
                cell_head_[c] = cell_head_[c - g];
            } else if (ix > 0 && cell_head_[c - 1] != detail::kInvalid) {
                cell_head_[c] = cell_head_[c - 1];
            }
        }
    }
    for (std::size_t iy = g; iy-- > 0;) {
        for (std::size_t ix = g; ix-- > 0;) {
            const std::size_t c = iy * g + ix;
            if (cell_head_[c] != detail::kInvalid) {
                continue;
            }
            if (iy + 1 < g && cell_head_[c + g] != detail::kInvalid) {
                cell_head_[c] = cell_head_[c + g];
            } else if (ix + 1 < g && cell_head_[c + 1] != detail::kInvalid) {
                cell_head_[c] = cell_head_[c + 1];
            }
        }
    }
}

inline DelaunayTriangulation::WalkResult DelaunayTriangulation::walk_to_triangle(
    double x, double y, std::uint32_t start) const noexcept {
    WalkResult out;
    if (triangle_count_ == 0 || start >= triangle_count_) {
        return out;
    }

    std::uint32_t t = start;
    std::uint32_t previous = detail::kInvalid;
    constexpr std::uint32_t kMaxWalk = 4096;

    for (std::uint32_t step = 0; step < kMaxWalk; ++step) {
        const std::uint32_t v0 = triangles_[t].a;
        const std::uint32_t v1 = triangles_[t].b;
        const std::uint32_t v2 = triangles_[t].c;

        out.sign[0] = orient_point(v0, v1, x, y);
        out.sign[1] = orient_point(v1, v2, x, y);
        out.sign[2] = orient_point(v2, v0, x, y);
        out.value[0] = orient_point_value(v0, v1, x, y);
        out.value[1] = orient_point_value(v1, v2, x, y);
        out.value[2] = orient_point_value(v2, v0, x, y);

        if (out.sign[0] >= 0 && out.sign[1] >= 0 && out.sign[2] >= 0) {
            out.triangle = t;
            return out;
        }

        std::uint32_t target_edge = detail::kInvalid;
        double best_value = 0.0;
        for (std::uint32_t e = 0; e < 3; ++e) {
            if (out.sign[e] < 0) {
                const std::uint32_t nb = neighbor(t, e);
                if (nb != previous && nb != detail::kInvalid &&
                    (target_edge == detail::kInvalid || out.value[e] < best_value)) {
                    target_edge = e;
                    best_value = out.value[e];
                }
            }
        }
        if (target_edge == detail::kInvalid) {
            for (std::uint32_t e = 0; e < 3; ++e) {
                if (out.sign[e] < 0 &&
                    (target_edge == detail::kInvalid || out.value[e] < best_value)) {
                    target_edge = e;
                    best_value = out.value[e];
                }
            }
        }
        if (target_edge == detail::kInvalid) {
            out.triangle = t;
            return out;
        }

        const std::uint32_t nb = neighbor(t, target_edge);
        if (nb == detail::kInvalid) {
            out.outside_edge = target_edge;
            out.outside_edge_start = triangles_[t][target_edge];
            out.outside_edge_end = triangles_[t][next_edge(target_edge)];
            return out;
        }
        previous = t;
        t = nb;
    }

    return out;
}

inline DelaunayTriangulation::WalkResult DelaunayTriangulation::brute_locate(
    double x, double y) const noexcept {
    WalkResult out;
    for (std::uint32_t t = 0; t < triangle_count_; ++t) {
        const std::uint32_t v0 = triangles_[t].a;
        const std::uint32_t v1 = triangles_[t].b;
        const std::uint32_t v2 = triangles_[t].c;
        out.sign[0] = orient_point(v0, v1, x, y);
        out.sign[1] = orient_point(v1, v2, x, y);
        out.sign[2] = orient_point(v2, v0, x, y);
        out.value[0] = orient_point_value(v0, v1, x, y);
        out.value[1] = orient_point_value(v1, v2, x, y);
        out.value[2] = orient_point_value(v2, v0, x, y);
        if (out.sign[0] >= 0 && out.sign[1] >= 0 && out.sign[2] >= 0) {
            out.triangle = t;
            return out;
        }
    }
    return out;
}

inline PointLocation DelaunayTriangulation::make_location(
    std::uint32_t t, const std::array<int, 3>& signs, double x, double y) const noexcept {
    PointLocation result;
    result.triangle = t;

    const std::uint32_t v0 = triangles_[t].a;
    const std::uint32_t v1 = triangles_[t].b;
    const std::uint32_t v2 = triangles_[t].c;
    const Point2& p0 = points_[v0];
    const Point2& p1 = points_[v1];
    const Point2& p2 = points_[v2];

    const double den = detail::orient2d_value(p0.x, p0.y, p1.x, p1.y, p2.x, p2.y);
    double w0 = 0.0;
    double w1 = 0.0;
    double w2 = 0.0;
    if (den != 0.0 && std::isfinite(den)) {
        w0 = detail::orient2d_value(p1.x, p1.y, p2.x, p2.y, x, y) / den;
        w1 = detail::orient2d_value(p2.x, p2.y, p0.x, p0.y, x, y) / den;
        w2 = detail::orient2d_value(p0.x, p0.y, p1.x, p1.y, x, y) / den;
    }

    if (signs[0] >= 0 && w2 < 0.0) {
        w2 = 0.0;
    }
    if (signs[1] >= 0 && w0 < 0.0) {
        w0 = 0.0;
    }
    if (signs[2] >= 0 && w1 < 0.0) {
        w1 = 0.0;
    }
    if (w0 < 0.0) {
        w0 = 0.0;
    }
    if (w1 < 0.0) {
        w1 = 0.0;
    }
    if (w2 < 0.0) {
        w2 = 0.0;
    }
    const double sum = w0 + w1 + w2;
    if (sum != 0.0 && std::isfinite(sum)) {
        w0 /= sum;
        w1 /= sum;
        w2 /= sum;
    } else {
        w0 = 1.0;
        w1 = 0.0;
        w2 = 0.0;
    }
    result.w0 = w0;
    result.w1 = w1;
    result.w2 = w2;

    for (std::uint32_t e = 0; e < 3; ++e) {
        if (signs[e] == 0 && neighbor(t, e) == detail::kInvalid) {
            result.status = LocationStatus::Boundary;
            result.edge0 = triangles_[t][e];
            result.edge1 = triangles_[t][next_edge(e)];
            return result;
        }
    }
    result.status = LocationStatus::Inside;
    return result;
}

inline PointLocation DelaunayTriangulation::locate_degenerate(double x, double y) const noexcept {
    PointLocation out;
    if (line_a_ == detail::kInvalid) {
        out.status = LocationStatus::Outside;
        return out;
    }
    const std::uint32_t a = line_a_;
    const std::uint32_t b = line_b_;
    const Point2& pa = points_[a];
    const Point2& pb = points_[b];

    if (a == b) {
        if (pa.x == x && pa.y == y) {
            out.status = LocationStatus::Boundary;
            out.edge0 = a;
            out.edge1 = a;
        } else {
            out.status = LocationStatus::Outside;
        }
        return out;
    }

    if (orient_point(a, b, x, y) != 0) {
        out.status = LocationStatus::Outside;
        return out;
    }
    const double lo_x = std::min(pa.x, pb.x);
    const double hi_x = std::max(pa.x, pb.x);
    const double lo_y = std::min(pa.y, pb.y);
    const double hi_y = std::max(pa.y, pb.y);
    if (x < lo_x || x > hi_x || y < lo_y || y > hi_y) {
        out.status = LocationStatus::Outside;
        return out;
    }

    out.status = LocationStatus::Boundary;
    out.edge0 = a;
    out.edge1 = b;
    return out;
}

inline PointLocation DelaunayTriangulation::locate_impl(double x, double y,
                                                         LocatorWorkspace* ws) const noexcept {
    PointLocation out;
    if (!std::isfinite(x) || !std::isfinite(y)) {
        out.status = LocationStatus::InvalidQuery;
        return out;
    }
    if (triangle_count_ == 0) {
        out = locate_degenerate(x, y);
        if (ws != nullptr) {
            ws->last_triangle = detail::kInvalid;
        }
        return out;
    }

    if (x < min_x_ || x > max_x_ || y < min_y_ || y > max_y_) {
        out.status = LocationStatus::Outside;
        if (ws != nullptr) {
            ws->last_triangle = detail::kInvalid;
        }
        return out;
    }

    std::uint32_t start = detail::kInvalid;
    if (ws != nullptr && ws->last_triangle != detail::kInvalid &&
        ws->last_triangle < triangle_count_) {
        const double span = std::max(max_x_ - min_x_, max_y_ - min_y_);
        const double cell_width = span / static_cast<double>(grid_size_);
        const double dx = x - ws->last_x;
        const double dy = y - ws->last_y;
        if (dx * dx + dy * dy <= cell_width * cell_width) {
            start = ws->last_triangle;
        }
    }
    if (start == detail::kInvalid && grid_size_ != 0 && !cell_head_.empty()) {
        start = cell_head_[cell_index(x, y)];
    }
    if (start == detail::kInvalid || start >= triangle_count_) {
        start = 0;
    }

    WalkResult wr = walk_to_triangle(x, y, start);
    if (wr.triangle == detail::kInvalid && wr.outside_edge == detail::kInvalid) {
        wr = brute_locate(x, y);
    }
    if (wr.triangle == detail::kInvalid) {
        if (wr.outside_edge != detail::kInvalid) {
            out.status = LocationStatus::Outside;
            out.edge0 = wr.outside_edge_start;
            out.edge1 = wr.outside_edge_end;
        } else {
            out.status = LocationStatus::Outside;
        }
        if (ws != nullptr) {
            ws->last_triangle = detail::kInvalid;
        }
        return out;
    }

    out = make_location(wr.triangle, wr.sign, x, y);
    if (ws != nullptr) {
        ws->last_triangle = wr.triangle;
        ws->last_x = x;
        ws->last_y = y;
    }
    return out;
}

}  // namespace pgsb
