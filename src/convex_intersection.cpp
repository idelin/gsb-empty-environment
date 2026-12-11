#include "convex_intersection.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

namespace polytope {
namespace {

using Real = long double;

constexpr Real kRealEps = std::numeric_limits<Real>::epsilon();
constexpr std::uint32_t kNone = kInvalidIndex;

// Error-free double-double arithmetic used for translation-sensitive
// subtractions.  Inputs and outputs remain binary64; this is not a general
// exact rational layer.
struct DD {
    double hi = 0;
    double lo = 0;
};

[[nodiscard]] DD dd_from(double value) { return {value, 0}; }

[[nodiscard]] DD dd_quick_two_sum(double a, double b) {
    const double s = a + b;
    return {s, b - (s - a)};
}

[[nodiscard]] DD dd_two_sum(double a, double b) {
    const double s = a + b;
    const double bb = s - a;
    return {s, (a - (s - bb)) + (b - bb)};
}

[[nodiscard]] DD dd_add(DD a, DD b) {
    DD s = dd_two_sum(a.hi, b.hi);
    return dd_quick_two_sum(s.hi, s.lo + a.lo + b.lo);
}

[[nodiscard]] DD dd_neg(DD a) { return {-a.hi, -a.lo}; }

[[nodiscard]] DD dd_sub(DD a, DD b) { return dd_add(a, dd_neg(b)); }

[[nodiscard]] DD dd_mul(DD a, DD b) {
    const double p = a.hi * b.hi;
    const double e = std::fma(a.hi, b.hi, -p);
    return dd_quick_two_sum(p, e + a.hi * b.lo + a.lo * b.hi);
}

[[nodiscard]] DD dd_div(DD a, DD b) {
    double q1 = a.hi / b.hi;
    DD r = dd_sub(a, dd_mul(b, dd_from(q1)));
    double q2 = r.hi / b.hi;
    r = dd_sub(r, dd_mul(b, dd_from(q2)));
    const double q3 = r.hi / b.hi;
    return dd_add(dd_quick_two_sum(q1, q2), dd_from(q3));
}

[[nodiscard]] double dd_to_double(DD a) { return a.hi + a.lo; }

[[nodiscard]] DD dd_from_real(Real value) {
    const double hi = static_cast<double>(value);
    return {hi, static_cast<double>(value - static_cast<Real>(hi))};
}

struct L3;
[[nodiscard]] DD dd_dot(const L3& a, const L3& b);

struct L3 {
    Real x = 0;
    Real y = 0;
    Real z = 0;
};

[[nodiscard]] DD dd_dot(const L3& a, const L3& b) {
    DD sum = dd_from(0);
    sum = dd_add(sum, dd_mul(dd_from_real(a.x), dd_from(static_cast<double>(b.x))));
    sum = dd_add(sum, dd_mul(dd_from_real(a.y), dd_from(static_cast<double>(b.y))));
    sum = dd_add(sum, dd_mul(dd_from_real(a.z), dd_from(static_cast<double>(b.z))));
    return sum;
}

[[nodiscard]] L3 operator+(const L3& a, const L3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
[[nodiscard]] L3 operator-(const L3& a, const L3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
[[nodiscard]] L3 operator*(const L3& a, Real s) {
    return {a.x * s, a.y * s, a.z * s};
}
[[nodiscard]] L3 operator/(const L3& a, Real s) {
    return {a.x / s, a.y / s, a.z / s};
}
[[nodiscard]] Real dot(const L3& a, const L3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
[[nodiscard]] L3 cross(const L3& a, const L3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
[[nodiscard]] Real length2(const L3& a) { return dot(a, a); }
[[nodiscard]] Real length(const L3& a) { return std::sqrt(length2(a)); }
[[nodiscard]] Real max_abs(const L3& a) {
    return std::max({std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)});
}
[[nodiscard]] bool finite(const L3& a) {
    return std::isfinite(static_cast<double>(a.x)) &&
           std::isfinite(static_cast<double>(a.y)) &&
           std::isfinite(static_cast<double>(a.z));
}
[[nodiscard]] L3 normalized(const L3& a) {
    const Real n = length(a);
    if (!(n > 0) || !std::isfinite(static_cast<double>(n))) {
        return {};
    }
    return a / n;
}
[[nodiscard]] Vec3 to_vec3(const L3& a) {
    return {static_cast<double>(a.x), static_cast<double>(a.y),
            static_cast<double>(a.z)};
}
[[nodiscard]] bool lex_less(const L3& a, const L3& b) {
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}
[[nodiscard]] bool lex_less(const Vec3& a, const Vec3& b) {
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}

struct Plane {
    L3 n{};
    Real b = 0;
    L3 raw_n{};
    Real raw_b = 0;
    std::size_t source = 0;
};

struct SolveStatus {
    enum Kind { Infeasible, Unbounded, Optimal } kind = Infeasible;
    Real objective = 0;
    std::vector<Real> x;
};

// Two-phase simplex for A x <= b, x >= 0, maximize c . x.  It is used only
// with at most seven variables, while row count grows with the input size.
class Simplex {
public:
    Simplex(const std::vector<std::vector<Real>>& A,
            const std::vector<Real>& b, const std::vector<Real>& c)
        : m_(static_cast<int>(b.size())),
          n_(static_cast<int>(c.size())),
          B_(static_cast<std::size_t>(m_)),
          N_(static_cast<std::size_t>(n_ + 1)),
          D_(static_cast<std::size_t>(m_ + 2),
             std::vector<Real>(static_cast<std::size_t>(n_ + 2), 0)) {
        for (int i = 0; i < m_; ++i) {
            for (int j = 0; j < n_; ++j) {
                D_[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)] =
                    A[static_cast<std::size_t>(i)]
                     [static_cast<std::size_t>(j)];
            }
            B_[static_cast<std::size_t>(i)] = n_ + i;
            D_[static_cast<std::size_t>(i)][static_cast<std::size_t>(n_)] =
                -1;
            D_[static_cast<std::size_t>(i)]
              [static_cast<std::size_t>(n_ + 1)] =
                b[static_cast<std::size_t>(i)];
        }
        for (int j = 0; j < n_; ++j) {
            N_[static_cast<std::size_t>(j)] = j;
            D_[static_cast<std::size_t>(m_)]
              [static_cast<std::size_t>(j)] =
                -c[static_cast<std::size_t>(j)];
        }
        N_[static_cast<std::size_t>(n_)] = -1;
        D_[static_cast<std::size_t>(m_ + 1)]
          [static_cast<std::size_t>(n_)] = 1;
    }

    [[nodiscard]] SolveStatus solve() {
        SolveStatus result;
        if (m_ == 0) {
            bool unbounded = false;
            for (int j = 0; j < n_; ++j) {
                if (D_[static_cast<std::size_t>(m_)]
                      [static_cast<std::size_t>(j)] < -kLpEps) {
                    unbounded = true;
                    break;
                }
            }
            result.kind = unbounded ? SolveStatus::Unbounded
                                    : SolveStatus::Optimal;
            result.objective = 0;
            result.x.assign(static_cast<std::size_t>(n_), 0);
            return result;
        }

        int r = 0;
        for (int i = 1; i < m_; ++i) {
            if (D_[static_cast<std::size_t>(i)]
                  [static_cast<std::size_t>(n_ + 1)] <
                D_[static_cast<std::size_t>(r)]
                  [static_cast<std::size_t>(n_ + 1)] -
                    kLpEps) {
                r = i;
            }
        }

        if (D_[static_cast<std::size_t>(r)]
              [static_cast<std::size_t>(n_ + 1)] < -kLpEps) {
            pivot(r, n_);
            if (!simplex(1)) {
                result.kind = SolveStatus::Infeasible;
                return result;
            }
            if (D_[static_cast<std::size_t>(m_ + 1)]
                  [static_cast<std::size_t>(n_ + 1)] < -kLpEps) {
                result.kind = SolveStatus::Infeasible;
                return result;
            }
            if (std::fabs(D_[static_cast<std::size_t>(m_ + 1)]
                            [static_cast<std::size_t>(n_ + 1)]) <=
                kLpEps) {
                for (int i = 0; i < m_; ++i) {
                    if (B_[static_cast<std::size_t>(i)] != -1) continue;
                    int s = 0;
                    for (int j = 1; j <= n_; ++j) {
                        const Real v =
                            D_[static_cast<std::size_t>(i)]
                              [static_cast<std::size_t>(j)];
                        const Real best =
                            D_[static_cast<std::size_t>(i)]
                              [static_cast<std::size_t>(s)];
                        if (v < best - kLpEps ||
                            (std::fabs(v - best) <= kLpEps &&
                             N_[static_cast<std::size_t>(j)] <
                                 N_[static_cast<std::size_t>(s)])) {
                            s = j;
                        }
                    }
                    if (std::fabs(
                            D_[static_cast<std::size_t>(i)]
                              [static_cast<std::size_t>(s)]) > kLpEps) {
                        pivot(i, s);
                    }
                    break;
                }
            }
        }

        if (!simplex(2)) {
            result.kind = SolveStatus::Unbounded;
            result.objective = std::numeric_limits<Real>::infinity();
            result.x.assign(static_cast<std::size_t>(n_), 0);
            for (int i = 0; i < m_; ++i) {
                const int basic = B_[static_cast<std::size_t>(i)];
                if (basic >= 0 && basic < n_) {
                    result.x[static_cast<std::size_t>(basic)] =
                        D_[static_cast<std::size_t>(i)]
                          [static_cast<std::size_t>(n_ + 1)];
                }
            }
            return result;
        }

        result.kind = SolveStatus::Optimal;
        result.objective =
            D_[static_cast<std::size_t>(m_)]
              [static_cast<std::size_t>(n_ + 1)];
        result.x.assign(static_cast<std::size_t>(n_), 0);
        for (int i = 0; i < m_; ++i) {
            const int basic = B_[static_cast<std::size_t>(i)];
            if (basic >= 0 && basic < n_) {
                result.x[static_cast<std::size_t>(basic)] =
                    D_[static_cast<std::size_t>(i)]
                      [static_cast<std::size_t>(n_ + 1)];
            }
        }
        return result;
    }

private:
    static constexpr Real kLpEps = 1.0e-15L;

    void pivot(int r, int s) {
        const Real inv =
            1 / D_[static_cast<std::size_t>(r)][static_cast<std::size_t>(s)];
        for (int i = 0; i < m_ + 2; ++i) {
            if (i == r) continue;
            const Real factor =
                D_[static_cast<std::size_t>(i)]
                  [static_cast<std::size_t>(s)] *
                inv;
            if (factor == 0) continue;
            for (int j = 0; j < n_ + 2; ++j) {
                if (j == s) continue;
                D_[static_cast<std::size_t>(i)]
                  [static_cast<std::size_t>(j)] -=
                    D_[static_cast<std::size_t>(r)]
                      [static_cast<std::size_t>(j)] *
                    factor;
            }
        }
        for (int j = 0; j < n_ + 2; ++j) {
            if (j == s) continue;
            D_[static_cast<std::size_t>(r)][static_cast<std::size_t>(j)] *=
                inv;
        }
        for (int i = 0; i < m_ + 2; ++i) {
            if (i == r) continue;
            D_[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] *=
                -inv;
        }
        D_[static_cast<std::size_t>(r)][static_cast<std::size_t>(s)] = inv;
        std::swap(B_[static_cast<std::size_t>(r)],
                  N_[static_cast<std::size_t>(s)]);
    }

    [[nodiscard]] bool simplex(int phase) {
        const int objective_row = phase == 1 ? m_ + 1 : m_;
        while (true) {
            int s = -1;
            for (int j = 0; j <= n_; ++j) {
                if (phase == 2 && N_[static_cast<std::size_t>(j)] == -1) {
                    continue;
                }
                const Real v =
                    D_[static_cast<std::size_t>(objective_row)]
                      [static_cast<std::size_t>(j)];
                if (s == -1) {
                    s = j;
                    continue;
                }
                const Real best =
                    D_[static_cast<std::size_t>(objective_row)]
                      [static_cast<std::size_t>(s)];
                if (v < best - kLpEps ||
                    (std::fabs(v - best) <= kLpEps &&
                     N_[static_cast<std::size_t>(j)] <
                         N_[static_cast<std::size_t>(s)])) {
                    s = j;
                }
            }
            if (s == -1 ||
                D_[static_cast<std::size_t>(objective_row)]
                  [static_cast<std::size_t>(s)] >= -kLpEps) {
                return true;
            }

            int r = -1;
            for (int i = 0; i < m_; ++i) {
                const Real a =
                    D_[static_cast<std::size_t>(i)]
                      [static_cast<std::size_t>(s)];
                if (a <= kLpEps) continue;
                if (r == -1) {
                    r = i;
                    continue;
                }
                const Real lhs =
                    D_[static_cast<std::size_t>(i)]
                      [static_cast<std::size_t>(n_ + 1)] /
                    a;
                const Real rhs =
                    D_[static_cast<std::size_t>(r)]
                      [static_cast<std::size_t>(n_ + 1)] /
                    D_[static_cast<std::size_t>(r)]
                      [static_cast<std::size_t>(s)];
                if (lhs < rhs - kLpEps ||
                    (std::fabs(lhs - rhs) <= kLpEps &&
                     B_[static_cast<std::size_t>(i)] <
                         B_[static_cast<std::size_t>(r)])) {
                    r = i;
                }
            }
            if (r == -1) return false;
            pivot(r, s);
        }
    }

    int m_ = 0;
    int n_ = 0;
    std::vector<int> B_;
    std::vector<int> N_;
    std::vector<std::vector<Real>> D_;
};

[[nodiscard]] SolveStatus solve_lp(
    const std::vector<std::vector<Real>>& A, const std::vector<Real>& b,
    const std::vector<Real>& c) {
    Simplex simplex(A, b, c);
    return simplex.solve();
}

[[nodiscard]] std::vector<Plane> normalize_planes(
    std::span<const Halfspace> input) {
    std::vector<Plane> planes;
    planes.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const Halfspace& hs = input[i];
        if (!std::isfinite(hs.normal.x) || !std::isfinite(hs.normal.y) ||
            !std::isfinite(hs.normal.z) || !std::isfinite(hs.offset)) {
            return {};
        }
        L3 n{static_cast<Real>(hs.normal.x), static_cast<Real>(hs.normal.y),
             static_cast<Real>(hs.normal.z)};
        const Real scale =
            std::max({max_abs(n), std::fabs(static_cast<Real>(hs.offset)),
                      static_cast<Real>(1)});
        if (!(scale > 0) || !std::isfinite(static_cast<double>(scale))) {
            return {};
        }
        n = n / scale;
        Real b = static_cast<Real>(hs.offset) / scale;
        const Real len = length(n);
        if (!(len > 0) || !std::isfinite(static_cast<double>(len))) {
            return {};
        }
        n = n / len;
        b /= len;
        if (!finite(n) || !std::isfinite(static_cast<double>(b))) {
            return {};
        }
        planes.push_back(
            {n, b,
             L3{static_cast<Real>(hs.normal.x),
                static_cast<Real>(hs.normal.y),
                static_cast<Real>(hs.normal.z)},
             static_cast<Real>(hs.offset), i});
    }
    return planes;
}

[[nodiscard]] bool plane_key_less(const Plane& a, const Plane& b) {
    if (a.n.x != b.n.x) return a.n.x < b.n.x;
    if (a.n.y != b.n.y) return a.n.y < b.n.y;
    if (a.n.z != b.n.z) return a.n.z < b.n.z;
    return a.b < b.b;
}

// Exact-coordinate normalization makes identical inputs bit-identical.  This
// removes repeated and same-direction nested constraints without merging two
// genuinely near-parallel planes.
[[nodiscard]] std::vector<Plane> reduce_parallel_duplicates(
    std::vector<Plane> planes) {
    std::sort(planes.begin(), planes.end(), plane_key_less);
    std::vector<Plane> out;
    out.reserve(planes.size());
    for (const Plane& plane : planes) {
        if (!out.empty()) {
            Plane& last = out.back();
            if (last.n.x == plane.n.x && last.n.y == plane.n.y &&
                last.n.z == plane.n.z) {
                if (plane.b < last.b) {
                    last = plane;
                }
                continue;
            }
        }
        out.push_back(plane);
    }
    return out;
}

[[nodiscard]] bool validate_input(std::span<const Halfspace> input,
                                  Status& error) {
    for (const Halfspace& hs : input) {
        if (!std::isfinite(hs.normal.x) || !std::isfinite(hs.normal.y) ||
            !std::isfinite(hs.normal.z) || !std::isfinite(hs.offset)) {
            error = Status::InvalidNonFinite;
            return false;
        }
        const Real nx = static_cast<Real>(hs.normal.x);
        const Real ny = static_cast<Real>(hs.normal.y);
        const Real nz = static_cast<Real>(hs.normal.z);
        if (nx == 0 && ny == 0 && nz == 0) {
            error = Status::InvalidZeroNormal;
            return false;
        }
        const Real scale =
            std::max({std::fabs(nx), std::fabs(ny), std::fabs(nz),
                      std::fabs(static_cast<Real>(hs.offset)),
                      static_cast<Real>(1)});
        if (!std::isfinite(static_cast<double>(scale))) {
            error = Status::InvalidNonFinite;
            return false;
        }
        const Real ln = std::sqrt((nx / scale) * (nx / scale) +
                                  (ny / scale) * (ny / scale) +
                                  (nz / scale) * (nz / scale));
        if (!(ln > 0) || !std::isfinite(static_cast<double>(ln))) {
            error = Status::InvalidZeroNormal;
            return false;
        }
    }
    return true;
}

[[nodiscard]] Real max_offset(const std::vector<Plane>& planes) {
    Real result = 0;
    for (const Plane& p : planes) {
        result = std::max(result, std::fabs(p.b));
    }
    return result;
}

[[nodiscard]] std::vector<Plane> translate_planes(
    const std::vector<Plane>& planes, const L3& base) {
    std::vector<Plane> local;
    local.reserve(planes.size());
    for (const Plane& plane : planes) {
        const DD raw_offset =
            dd_sub(dd_from_real(plane.raw_b), dd_dot(plane.raw_n, base));
        const Real norm = length(plane.raw_n);
        Real normalized_offset = 0;
        if (norm > 0) {
            normalized_offset = static_cast<Real>(
                dd_to_double(dd_div(raw_offset, dd_from_real(norm))));
        }
        local.push_back({plane.n, normalized_offset, plane.raw_n,
                         static_cast<Real>(dd_to_double(raw_offset)),
                         plane.source});
    }
    return local;
}

struct RadiusSolution {
    SolveStatus::Kind kind = SolveStatus::Infeasible;
    Real radius = 0;
    L3 point{};
};

[[nodiscard]] RadiusSolution solve_chebyshev_offsets(
    const std::vector<Plane>& planes, const std::vector<Real>& offsets,
    bool raw_coefficients = false) {
    // The LP is a dimension test, not a request for the true Chebyshev radius.
    // Capping at half of the coefficient scale keeps a translated large body's
    // center usefully close to its actual center while avoiding a degenerate
    // optimal face when many planes are tangent to the same large sphere.
    Real offset_scale = 1;
    for (Real offset : offsets) {
        offset_scale = std::max(offset_scale, std::fabs(offset));
    }
    const Real radius_cap =
        std::max<Real>(1.0e-3L, 0.5L * offset_scale);
    std::vector<std::vector<Real>> A;
    std::vector<Real> b;
    A.reserve(planes.size() + 1);
    b.reserve(planes.size() + 1);
    for (std::size_t i = 0; i < planes.size(); ++i) {
        const Plane& plane = planes[i];
        const L3& n = raw_coefficients ? plane.raw_n : plane.n;
        const Real row_scale =
            std::max({static_cast<Real>(1), std::fabs(offsets[i]),
                      std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)});
        A.push_back({n.x / row_scale, n.y / row_scale, n.z / row_scale,
                     -n.x / row_scale, -n.y / row_scale, -n.z / row_scale,
                     1 / row_scale});
        b.push_back(offsets[i] / row_scale);
    }
    A.push_back({0, 0, 0, 0, 0, 0, 1});
    b.push_back(radius_cap);

    std::vector<Real> c(7, 0);
    c[6] = 1;
    SolveStatus solution = solve_lp(A, b, c);
    RadiusSolution out;
    out.kind = solution.kind;
    if (solution.kind == SolveStatus::Optimal ||
        solution.kind == SolveStatus::Unbounded) {
        out.radius = std::max<Real>(0, solution.x[6]);
        out.point = {solution.x[0] - solution.x[3],
                     solution.x[1] - solution.x[4],
                     solution.x[2] - solution.x[5]};
    }
    return out;
}

[[nodiscard]] RadiusSolution solve_chebyshev(
    const std::vector<Plane>& planes) {
    std::vector<Real> offsets;
    offsets.reserve(planes.size());
    for (const Plane& plane : planes) offsets.push_back(plane.b);
    return solve_chebyshev_offsets(planes, offsets);
}

[[nodiscard]] bool recession_direction(const std::vector<Plane>& planes,
                                       L3& direction) {
    for (int fixed_axis = 0; fixed_axis < 3; ++fixed_axis) {
        for (int sign : {1, -1}) {
            int free_axis[2] = {-1, -1};
            int at = 0;
            for (int axis = 0; axis < 3; ++axis) {
                if (axis != fixed_axis) free_axis[at++] = axis;
            }

            std::vector<std::vector<Real>> A;
            std::vector<Real> b;
            A.reserve(planes.size());
            b.reserve(planes.size());
            for (const Plane& p : planes) {
                const Real n[3] = {p.n.x, p.n.y, p.n.z};
                const Real fixed = n[fixed_axis] * static_cast<Real>(sign);
                A.push_back({n[free_axis[0]], n[free_axis[1]],
                             -n[free_axis[0]], -n[free_axis[1]]});
                b.push_back(-fixed);
            }
            std::vector<Real> c(4, 0);
            SolveStatus solution = solve_lp(A, b, c);
            if (solution.kind == SolveStatus::Infeasible) continue;
            if (solution.x.size() < 4) continue;

            Real d[3] = {0, 0, 0};
            d[fixed_axis] = static_cast<Real>(sign);
            d[free_axis[0]] = solution.x[0] - solution.x[2];
            d[free_axis[1]] = solution.x[1] - solution.x[3];
            L3 candidate{d[0], d[1], d[2]};
            const Real dscale = std::max<Real>(1, max_abs(candidate));
            bool valid = true;
            for (const Plane& p : planes) {
                const Real violation = dot(p.n, candidate);
                if (violation >
                    std::max<Real>(1.0e-12L, 256 * kRealEps) * dscale) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                direction = normalized(candidate);
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] L3 relative_interior_point(const std::vector<Plane>& planes,
                                         bool& feasible) {
    std::vector<std::vector<Real>> A;
    std::vector<Real> b;
    A.reserve(planes.size());
    b.reserve(planes.size());
    Real sx = 0;
    Real sy = 0;
    Real sz = 0;
    for (const Plane& p : planes) {
        A.push_back({p.n.x, p.n.y, p.n.z, -p.n.x, -p.n.y, -p.n.z});
        b.push_back(p.b);
        sx += p.n.x;
        sy += p.n.y;
        sz += p.n.z;
    }
    std::vector<Real> c = {-sx, -sy, -sz, sx, sy, sz};
    SolveStatus solution = solve_lp(A, b, c);
    feasible = solution.kind != SolveStatus::Infeasible;
    if (!feasible || solution.x.size() < 6) return {};
    return {solution.x[0] - solution.x[3], solution.x[1] - solution.x[4],
            solution.x[2] - solution.x[5]};
}

[[nodiscard]] std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<std::uint64_t>(a) << 32) | b;
}

struct HullFace {
    std::array<int, 3> v{-1, -1, -1};
    L3 normal{};
    Real offset = 0;
    bool alive = true;
    bool queued = false;
    std::vector<int> outside;
};

struct HorizonEdge {
    int a = -1;
    int b = -1;
};

struct HullEdge {
    int f0 = -1;
    int f1 = -1;
};

class Hull3D {
public:
    explicit Hull3D(std::vector<L3> points) : points_(std::move(points)) {
        hull_vertex_.assign(points_.size(), false);
        coordinate_scale_ = 1;
        for (const L3& p : points_) {
            coordinate_scale_ = std::max(coordinate_scale_, max_abs(p));
        }
        faces_.reserve(points_.size() * 2 + 16);
        edges_.reserve(points_.size() * 6 + 32);
        seen_.assign(16, 0);
    }

    // Returns 3 for a three-dimensional hull, or the affine dimension of a
    // degenerate point set.  The dual construction only needs the former.
    [[nodiscard]] int build() {
        if (points_.size() < 4) return degenerate_dimension();
        if (!choose_initial_tetrahedron()) {
            return degenerate_dimension_from_seed();
        }

        interior_ = (points_[static_cast<std::size_t>(seed_[0])] +
                     points_[static_cast<std::size_t>(seed_[1])] +
                     points_[static_cast<std::size_t>(seed_[2])] +
                     points_[static_cast<std::size_t>(seed_[3])]) /
                    4;

        const int faces[4][3] = {{0, 1, 2},
                                 {0, 1, 3},
                                 {0, 2, 3},
                                 {1, 2, 3}};
        for (const auto& f : faces) {
            const int id = add_face(seed_[static_cast<std::size_t>(f[0])],
                                    seed_[static_cast<std::size_t>(f[1])],
                                    seed_[static_cast<std::size_t>(f[2])]);
            if (id < 0) return degenerate_dimension_from_seed();
        }
        if (faces_.size() != 4) return degenerate_dimension_from_seed();

        for (int index = 0; index < static_cast<int>(points_.size()); ++index) {
            if (is_seed(index)) continue;
            for (int f = 0; f < static_cast<int>(faces_.size()); ++f) {
                if (orientation(faces_[static_cast<std::size_t>(f)],
                                index) > plane_epsilon(
                                      faces_[static_cast<std::size_t>(f)],
                                      points_[static_cast<std::size_t>(
                                          index)])) {
                    faces_[static_cast<std::size_t>(f)].outside.push_back(
                        index);
                    break;
                }
            }
        }
        for (int f = 0; f < static_cast<int>(faces_.size()); ++f) {
            offer_face(f);
        }

        int guard = 0;
        const int guard_limit =
            std::max(64, static_cast<int>(points_.size()) * 16);
        while (true) {
            if (pending_faces_.empty()) break;
            const int seed_face = pending_faces_.back();
            pending_faces_.pop_back();
            if (seed_face < 0 ||
                seed_face >= static_cast<int>(faces_.size())) {
                continue;
            }
            HullFace& candidate =
                faces_[static_cast<std::size_t>(seed_face)];
            if (!candidate.alive || candidate.outside.empty()) {
                candidate.queued = false;
                continue;
            }
            candidate.queued = false;
            if (++guard > guard_limit) return 2;
            if (!expand(seed_face)) return 2;
        }
        return 3;
    }

    [[nodiscard]] const std::vector<HullFace>& faces() const { return faces_; }
    [[nodiscard]] const std::vector<L3>& points() const { return points_; }
    [[nodiscard]] const std::vector<bool>& hull_vertices() const {
        return hull_vertex_;
    }

private:
    [[nodiscard]] Real plane_epsilon(const HullFace& face,
                                     const L3& point) const {
        const Real magnitude =
            std::max({static_cast<Real>(1), std::fabs(face.offset),
                      std::fabs(dot(face.normal, point))});
        return std::max<Real>(32 * kRealEps * magnitude,
                              1.0e-15L * coordinate_scale_);
    }

    [[nodiscard]] Real orientation(const HullFace& face, int point_index) const {
        return dot(face.normal, points_[static_cast<std::size_t>(point_index)]) -
               face.offset;
    }

    [[nodiscard]] bool is_seed(int index) const {
        return std::find(seed_.begin(), seed_.end(), index) != seed_.end();
    }

    [[nodiscard]] int degenerate_dimension() const {
        if (points_.empty()) return 0;
        int i1 = 0;
        Real best_d2 = 0;
        for (int i = 1; i < static_cast<int>(points_.size()); ++i) {
            const Real d2 = length2(points_[static_cast<std::size_t>(i)] -
                                    points_[0]);
            if (d2 > best_d2) {
                best_d2 = d2;
                i1 = i;
            }
        }
        if (!(best_d2 > 0)) return 0;
        int i2 = -1;
        Real best_area = 0;
        const L3 base = points_[static_cast<std::size_t>(i1)] - points_[0];
        for (int i = 1; i < static_cast<int>(points_.size()); ++i) {
            const L3 area = cross(
                base, points_[static_cast<std::size_t>(i)] - points_[0]);
            const Real value = length2(area);
            if (value > best_area) {
                best_area = value;
                i2 = i;
            }
        }
        if (i2 < 0 || !(best_area > 0)) return 1;
        const L3 normal = normalized(cross(
            base, points_[static_cast<std::size_t>(i2)] - points_[0]));
        for (const L3& p : points_) {
            if (std::fabs(dot(normal, p - points_[0])) > 0) return 2;
        }
        return 2;
    }

    [[nodiscard]] bool choose_initial_tetrahedron() {
        seed_[0] = 0;
        int i1 = 0;
        Real best = 0;
        for (int i = 1; i < static_cast<int>(points_.size()); ++i) {
            const Real value = length2(points_[static_cast<std::size_t>(i)] -
                                       points_[0]);
            if (value > best) {
                best = value;
                i1 = i;
            }
        }
        if (!(best > 0)) return false;

        int i2 = -1;
        Real best_area = 0;
        const L3 base = points_[static_cast<std::size_t>(i1)] - points_[0];
        for (int i = 1; i < static_cast<int>(points_.size()); ++i) {
            const Real value = length2(cross(
                base, points_[static_cast<std::size_t>(i)] - points_[0]));
            if (value > best_area) {
                best_area = value;
                i2 = i;
            }
        }
        if (i2 < 0 || !(best_area > 0)) return false;

        L3 normal = cross(base, points_[static_cast<std::size_t>(i2)] -
                                    points_[0]);
        int i3 = -1;
        Real best_volume = 0;
        for (int i = 1; i < static_cast<int>(points_.size()); ++i) {
            const Real value = std::fabs(
                dot(normal, points_[static_cast<std::size_t>(i)] - points_[0]));
            if (value > best_volume) {
                best_volume = value;
                i3 = i;
            }
        }
        if (i3 < 0 || !(best_volume > 0)) return false;
        seed_ = {0, i1, i2, i3};
        hull_vertex_[0] = true;
        hull_vertex_[static_cast<std::size_t>(i1)] = true;
        hull_vertex_[static_cast<std::size_t>(i2)] = true;
        hull_vertex_[static_cast<std::size_t>(i3)] = true;
        return true;
    }

    [[nodiscard]] int degenerate_dimension_from_seed() const {
        return degenerate_dimension();
    }

    [[nodiscard]] int add_face(int a, int b, int c) {
        if (a == b || b == c || a == c) return -1;
        const L3& pa = points_[static_cast<std::size_t>(a)];
        const L3& pb = points_[static_cast<std::size_t>(b)];
        const L3& pc = points_[static_cast<std::size_t>(c)];
        L3 normal = cross(pb - pa, pc - pa);
        const Real area2 = length2(normal);
        if (!(area2 > 0)) return -1;
        normal = normal / std::sqrt(area2);
        if (dot(normal, interior_ - pa) > 0) {
            std::swap(b, c);
            normal = normal * static_cast<Real>(-1);
        }

        HullFace face;
        face.v = {a, b, c};
        face.normal = normal;
        face.offset = dot(normal, pa);
        const int id = static_cast<int>(faces_.size());
        faces_.push_back(std::move(face));
        add_edges(id);
        return id;
    }

    void offer_face(int face_id) {
        if (face_id < 0 || face_id >= static_cast<int>(faces_.size())) return;
        HullFace& face = faces_[static_cast<std::size_t>(face_id)];
        if (!face.alive || face.outside.empty() || face.queued) return;
        face.queued = true;
        pending_faces_.push_back(face_id);
    }

    void add_edges(int face_id) {
        const HullFace& face = faces_[static_cast<std::size_t>(face_id)];
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a =
                static_cast<std::uint32_t>(face.v[static_cast<std::size_t>(k)]);
            const std::uint32_t b = static_cast<std::uint32_t>(
                face.v[static_cast<std::size_t>((k + 1) % 3)]);
            HullEdge& edge = edges_[edge_key(a, b)];
            if (edge.f0 == -1) {
                edge.f0 = face_id;
            } else if (edge.f1 == -1) {
                edge.f1 = face_id;
            }
        }
    }

    void remove_edges(int face_id) {
        const HullFace& face = faces_[static_cast<std::size_t>(face_id)];
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a =
                static_cast<std::uint32_t>(face.v[static_cast<std::size_t>(k)]);
            const std::uint32_t b = static_cast<std::uint32_t>(
                face.v[static_cast<std::size_t>((k + 1) % 3)]);
            auto it = edges_.find(edge_key(a, b));
            if (it == edges_.end()) continue;
            if (it->second.f0 == face_id) {
                it->second.f0 = it->second.f1;
                it->second.f1 = -1;
            } else if (it->second.f1 == face_id) {
                it->second.f1 = -1;
            }
            if (it->second.f0 == -1 && it->second.f1 == -1) {
                edges_.erase(it);
            }
        }
    }

    [[nodiscard]] int adjacent_face(int face_id, int a, int b) const {
        auto it = edges_.find(edge_key(static_cast<std::uint32_t>(a),
                                       static_cast<std::uint32_t>(b)));
        if (it == edges_.end()) return -1;
        if (it->second.f0 == face_id) return it->second.f1;
        if (it->second.f1 == face_id) return it->second.f0;
        return -1;
    }

    [[nodiscard]] bool expand(int seed_face) {
        HullFace& seed = faces_[static_cast<std::size_t>(seed_face)];
        if (seed.outside.empty()) return false;

        int apex = seed.outside.front();
        Real farthest = orientation(seed, apex);
        for (int point : seed.outside) {
            const Real value = orientation(seed, point);
            if (value > farthest) {
                farthest = value;
                apex = point;
            }
        }

        std::vector<int>& visible = visible_scratch_;
        visible.clear();
        if (seen_.size() < faces_.size()) seen_.resize(faces_.size(), 0);
        if (++stamp_ == std::numeric_limits<int>::max()) {
            std::fill(seen_.begin(), seen_.end(), 0);
            stamp_ = 1;
        }
        std::vector<int>& stack = stack_scratch_;
        stack.clear();
        stack.push_back(seed_face);
        seen_[static_cast<std::size_t>(seed_face)] = stamp_;
        while (!stack.empty()) {
            const int f = stack.back();
            stack.pop_back();
            visible.push_back(f);
            const HullFace& face = faces_[static_cast<std::size_t>(f)];
            for (int k = 0; k < 3; ++k) {
                const int a = face.v[static_cast<std::size_t>(k)];
                const int b = face.v[static_cast<std::size_t>((k + 1) % 3)];
                const int next = adjacent_face(f, a, b);
                if (next < 0 || next >= static_cast<int>(faces_.size())) {
                    continue;
                }
                if (seen_[static_cast<std::size_t>(next)] == stamp_ ||
                    !faces_[static_cast<std::size_t>(next)].alive) {
                    continue;
                }
                if (orientation(faces_[static_cast<std::size_t>(next)], apex) >
                    plane_epsilon(faces_[static_cast<std::size_t>(next)],
                                  points_[static_cast<std::size_t>(apex)])) {
                    seen_[static_cast<std::size_t>(next)] = stamp_;
                    stack.push_back(next);
                }
            }
        }
        std::vector<HorizonEdge>& horizon = horizon_scratch_;
        horizon.clear();
        for (int f : visible) {
            const HullFace& face = faces_[static_cast<std::size_t>(f)];
            for (int k = 0; k < 3; ++k) {
                const int a = face.v[static_cast<std::size_t>(k)];
                const int b = face.v[static_cast<std::size_t>((k + 1) % 3)];
                auto it = edges_.find(edge_key(static_cast<std::uint32_t>(a),
                                               static_cast<std::uint32_t>(b)));
                if (it == edges_.end()) continue;
                const int other = it->second.f0 == f ? it->second.f1
                                                     : it->second.f0;
                const bool other_visible =
                    other >= 0 && other < static_cast<int>(seen_.size()) &&
                    seen_[static_cast<std::size_t>(other)] == stamp_;
                if (!other_visible) {
                    const std::uint64_t key = edge_key(
                        static_cast<std::uint32_t>(a),
                        static_cast<std::uint32_t>(b));
                    bool duplicate = false;
                    for (const HorizonEdge& existing : horizon) {
                        if (edge_key(static_cast<std::uint32_t>(existing.a),
                                     static_cast<std::uint32_t>(existing.b)) ==
                            key) {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate) {
                        horizon.push_back({a, b});
                    }
                }
            }
        }
        std::vector<int>& candidates = candidate_scratch_;
        candidates.clear();
        for (int f : visible) {
            HullFace& face = faces_[static_cast<std::size_t>(f)];
            candidates.insert(candidates.end(), face.outside.begin(),
                              face.outside.end());
            face.outside.clear();
            face.alive = false;
            face.queued = false;
            remove_edges(f);
        }
        std::vector<int>& new_faces = new_face_scratch_;
        new_faces.clear();
        new_faces.reserve(horizon.size());
        for (const HorizonEdge& edge : horizon) {
            const int face = add_face(edge.a, edge.b, apex);
            if (face >= 0) new_faces.push_back(face);
        }
        hull_vertex_[static_cast<std::size_t>(apex)] = true;

        for (int point : candidates) {
            if (point == apex) continue;
            for (int f : new_faces) {
                HullFace& face = faces_[static_cast<std::size_t>(f)];
                if (!face.alive) continue;
                if (orientation(face, point) >
                    plane_epsilon(face,
                                  points_[static_cast<std::size_t>(point)])) {
                    face.outside.push_back(point);
                    offer_face(f);
                    break;
                }
            }
        }
        return true;
    }

    std::vector<L3> points_;
    std::array<int, 4> seed_{-1, -1, -1, -1};
    L3 interior_{};
    std::vector<HullFace> faces_;
    std::unordered_map<std::uint64_t, HullEdge> edges_;
    std::vector<bool> hull_vertex_;
    std::vector<int> visible_scratch_;
    std::vector<int> stack_scratch_;
    std::vector<HorizonEdge> horizon_scratch_;
    std::vector<int> candidate_scratch_;
    std::vector<int> new_face_scratch_;
    std::vector<int> pending_faces_;
    std::vector<int> seen_;
    int stamp_ = 0;
    Real coordinate_scale_ = 1;
};

struct Point2 {
    Real x = 0;
    Real y = 0;
    std::size_t source = 0;
};

[[nodiscard]] Real cross2(const Point2& a, const Point2& b, const Point2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

[[nodiscard]] std::vector<Point2> convex_hull_2d(std::vector<Point2> points) {
    std::sort(points.begin(), points.end(), [](const Point2& a,
                                               const Point2& b) {
        if (a.x != b.x) return a.x < b.x;
        if (a.y != b.y) return a.y < b.y;
        return a.source < b.source;
    });
    points.erase(
        std::unique(points.begin(), points.end(),
                    [](const Point2& a, const Point2& b) {
                        return a.x == b.x && a.y == b.y;
                    }),
        points.end());
    if (points.size() <= 2) return points;

    std::vector<Point2> hull;
    hull.reserve(points.size() * 2);
    for (const Point2& p : points) {
        while (hull.size() >= 2 &&
               cross2(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    const std::size_t lower_size = hull.size();
    for (std::size_t i = points.size() - 1; i-- > 0;) {
        const Point2& p = points[i];
        while (hull.size() > lower_size &&
               cross2(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    hull.pop_back();
    return hull;
}

struct BinKey {
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;
    bool operator==(const BinKey&) const = default;
};

struct BinHash {
    [[nodiscard]] std::size_t operator()(const BinKey& key) const noexcept {
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](std::uint64_t value) {
            h ^= value;
            h *= 1099511628211ull;
            h ^= h >> 32;
        };
        mix(static_cast<std::uint64_t>(key.x));
        mix(static_cast<std::uint64_t>(key.y));
        mix(static_cast<std::uint64_t>(key.z));
        return static_cast<std::size_t>(h);
    }
};

struct VertexPool {
    std::vector<L3> points;
    Real tolerance = 0;
    std::unordered_map<BinKey, std::vector<std::uint32_t>, BinHash> bins;

    [[nodiscard]] BinKey key(const L3& p) const {
        auto quantize = [this](Real value) -> std::int64_t {
            const Real scaled = std::floor(value / tolerance);
            if (scaled <=
                static_cast<Real>(std::numeric_limits<std::int64_t>::min())) {
                return std::numeric_limits<std::int64_t>::min();
            }
            if (scaled >=
                static_cast<Real>(std::numeric_limits<std::int64_t>::max())) {
                return std::numeric_limits<std::int64_t>::max();
            }
            return static_cast<std::int64_t>(scaled);
        };
        return {quantize(p.x), quantize(p.y), quantize(p.z)};
    }

    [[nodiscard]] std::uint32_t insert(const L3& p) {
        const BinKey base = key(p);
        const Real tol2 = tolerance * tolerance;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    auto it = bins.find({base.x + dx, base.y + dy,
                                         base.z + dz});
                    if (it == bins.end()) continue;
                    for (std::uint32_t index : it->second) {
                        if (length2(points[static_cast<std::size_t>(index)] -
                                    p) <= tol2) {
                            return index;
                        }
                    }
                }
            }
        }
        const std::uint32_t index =
            static_cast<std::uint32_t>(points.size());
        points.push_back(p);
        bins[base].push_back(index);
        return index;
    }
};

struct AffineBasis {
    // rank 1 means a planar set, rank 2 a line, rank 3 a point.
    int rank = 0;
    // For rank 1 this is the plane normal; for rank 2 it is the line direction.
    L3 normal{};
};

[[nodiscard]] Real coordinate_scale(const L3& x0, Real offset_scale) {
    return std::max({static_cast<Real>(1), offset_scale, std::fabs(x0.x),
                     std::fabs(x0.y), std::fabs(x0.z), max_abs(x0)});
}

void rotate_smallest_first(std::vector<std::uint32_t>& vertices) {
    if (vertices.empty()) return;
    const auto it =
        std::min_element(vertices.begin(), vertices.end());
    std::rotate(vertices.begin(), it, vertices.end());
}

void canonicalize_mesh(Mesh& mesh) {
    if (mesh.vertices.empty()) return;
    std::vector<std::uint32_t> order(mesh.vertices.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(),
              [&mesh](std::uint32_t a, std::uint32_t b) {
                  return lex_less(mesh.vertices[static_cast<std::size_t>(a)],
                                  mesh.vertices[static_cast<std::size_t>(b)]);
              });
    std::vector<std::uint32_t> remap(mesh.vertices.size(), kNone);
    std::vector<Vec3> sorted;
    sorted.reserve(mesh.vertices.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) {
        remap[static_cast<std::size_t>(order[i])] = i;
        sorted.push_back(mesh.vertices[static_cast<std::size_t>(order[i])]);
    }
    mesh.vertices = std::move(sorted);
    for (Face& face : mesh.faces) {
        for (std::uint32_t& vertex : face.vertices) {
            vertex = remap[static_cast<std::size_t>(vertex)];
        }
        rotate_smallest_first(face.vertices);
    }
    std::sort(mesh.faces.begin(), mesh.faces.end(),
              [](const Face& a, const Face& b) {
                  return a.vertices < b.vertices;
              });
}

void build_edges(Mesh& mesh) {
    mesh.edges.clear();
    for (Face& face : mesh.faces) face.edges.clear();
    std::unordered_map<std::uint64_t, std::uint32_t> lookup;
    lookup.reserve(mesh.faces.size() * 2);
    for (std::uint32_t f = 0; f < mesh.faces.size(); ++f) {
        Face& face = mesh.faces[static_cast<std::size_t>(f)];
        if (face.vertices.size() < 2) continue;
        face.edges.reserve(face.vertices.size());
        for (std::size_t i = 0; i < face.vertices.size(); ++i) {
            const std::uint32_t a = face.vertices[i];
            const std::uint32_t b =
                face.vertices[(i + 1) % face.vertices.size()];
            const std::uint64_t key = edge_key(a, b);
            auto it = lookup.find(key);
            std::uint32_t edge_id;
            if (it == lookup.end()) {
                edge_id = static_cast<std::uint32_t>(mesh.edges.size());
                mesh.edges.push_back(
                    {std::min(a, b), std::max(a, b), f, kNone});
                lookup.emplace(key, edge_id);
            } else {
                edge_id = it->second;
                Edge& edge = mesh.edges[static_cast<std::size_t>(edge_id)];
                if (edge.f0 == kNone) {
                    edge.f0 = f;
                } else if (edge.f1 == kNone) {
                    edge.f1 = f;
                }
            }
            face.edges.push_back(edge_id);
        }
    }
}

[[nodiscard]] double mesh_volume(const Mesh& mesh) {
    if (mesh.vertices.empty()) return 0;
    L3 center{};
    for (const Vec3& vertex : mesh.vertices) {
        center = center + L3{vertex.x, vertex.y, vertex.z};
    }
    center = center / static_cast<Real>(mesh.vertices.size());
    Real volume = 0;
    for (const Face& face : mesh.faces) {
        if (face.vertices.size() < 3) continue;
        const L3 a{mesh.vertices[static_cast<std::size_t>(face.vertices[0])].x -
                       center.x,
                   mesh.vertices[static_cast<std::size_t>(face.vertices[0])].y -
                       center.y,
                   mesh.vertices[static_cast<std::size_t>(face.vertices[0])].z -
                       center.z};
        for (std::size_t i = 1; i + 1 < face.vertices.size(); ++i) {
            const L3 b{
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].x -
                    center.x,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].y -
                    center.y,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].z -
                    center.z};
            const L3 c{mesh.vertices[static_cast<std::size_t>(
                                   face.vertices[i + 1])]
                               .x -
                           center.x,
                       mesh.vertices[static_cast<std::size_t>(
                                   face.vertices[i + 1])]
                               .y -
                           center.y,
                       mesh.vertices[static_cast<std::size_t>(
                                   face.vertices[i + 1])]
                               .z -
                           center.z};
            volume += dot(a, cross(b, c)) / 6;
        }
    }
    return static_cast<double>(std::fabs(volume));
}

[[nodiscard]] double mesh_area(const Mesh& mesh) {
    Real area = 0;
    for (const Face& face : mesh.faces) {
        if (face.vertices.size() < 3) continue;
        const L3 a{mesh.vertices[static_cast<std::size_t>(face.vertices[0])].x,
                   mesh.vertices[static_cast<std::size_t>(face.vertices[0])].y,
                   mesh.vertices[static_cast<std::size_t>(face.vertices[0])].z};
        for (std::size_t i = 1; i + 1 < face.vertices.size(); ++i) {
            const L3 b{
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].x,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].y,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i])].z};
            const L3 c{
                mesh.vertices[static_cast<std::size_t>(face.vertices[i + 1])]
                    .x,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i + 1])]
                    .y,
                mesh.vertices[static_cast<std::size_t>(face.vertices[i + 1])]
                    .z};
            area += length(cross(b - a, c - a)) / 2;
        }
    }
    return static_cast<double>(area);
}

struct BoundedBuild {
    bool ok = false;
    bool unbounded = false;
    double volume = 0;
    double area = 0;
    Mesh mesh;
};

[[nodiscard]] BoundedBuild build_dual_mesh(
    const std::vector<Plane>& planes, const L3& base,
    const L3& local_origin, const std::vector<DD>& base_offsets,
    Real minimum_radius, const Options& options) {
    std::vector<L3> dual_points;
    dual_points.reserve(planes.size());
    for (std::size_t i = 0; i < planes.size(); ++i) {
        const Plane& plane = planes[i];
        const Real slack = static_cast<Real>(dd_to_double(
            dd_sub(base_offsets[i], dd_dot(plane.raw_n, local_origin))));
        if (!(slack > 0)) return {};
        dual_points.push_back(plane.raw_n / slack);
    }

    Hull3D hull(std::move(dual_points));
    if (hull.build() != 3) {
        BoundedBuild out;
        out.ok = true;
        out.unbounded = true;
        return out;
    }
    const std::vector<HullFace>& hull_faces = hull.faces();

    const Real origin_tolerance =
        std::max<Real>(static_cast<Real>(options.epsilon),
                       256 * kRealEps * coordinate_scale(
                                                local_origin,
                                                max_abs(local_origin)));
    bool origin_strictly_inside = true;
    for (const HullFace& face : hull_faces) {
        if (face.alive && face.offset <= origin_tolerance) {
            origin_strictly_inside = false;
            break;
        }
    }
    if (!origin_strictly_inside) {
        BoundedBuild out;
        out.ok = true;
        out.unbounded = true;
        return out;
    }

    std::vector<L3> raw_vertices;
    std::vector<std::uint32_t> face_raw(hull_faces.size(), kNone);
    Real scale = std::max<Real>(1, max_abs(base) + max_abs(local_origin));
    for (std::size_t f = 0; f < hull_faces.size(); ++f) {
        const HullFace& face = hull_faces[f];
        if (!face.alive) continue;
        if (!(face.offset > 0)) return {};
        const L3 vertex = face.normal / face.offset;
        const L3 world = base + local_origin + vertex;
        raw_vertices.push_back(vertex);
        face_raw[f] = static_cast<std::uint32_t>(raw_vertices.size() - 1);
        scale = std::max(scale, max_abs(world));
    }
    if (raw_vertices.size() < 4) return {};

    const Real merge_tolerance =
        std::max<Real>(static_cast<Real>(options.epsilon),
                       128 * kRealEps * std::max(scale, minimum_radius));
    VertexPool pool;
    pool.tolerance = merge_tolerance;
    pool.points.reserve(raw_vertices.size());
    std::vector<std::uint32_t> raw_to_vertex(raw_vertices.size(), kNone);
    for (std::size_t i = 0; i < raw_vertices.size(); ++i) {
        raw_to_vertex[i] = pool.insert(raw_vertices[i]);
    }

    std::vector<std::vector<std::uint32_t>> incident(planes.size());
    for (std::size_t f = 0; f < hull_faces.size(); ++f) {
        if (!hull_faces[f].alive) continue;
        const std::uint32_t vertex = raw_to_vertex[face_raw[f]];
        for (int q : hull_faces[f].v) {
            incident[static_cast<std::size_t>(q)].push_back(vertex);
        }
    }

    Mesh mesh;
    mesh.vertices.reserve(pool.points.size());
    for (const L3& vertex : pool.points) mesh.vertices.push_back(to_vec3(vertex));

    const std::vector<bool>& is_hull_vertex = hull.hull_vertices();
    for (std::size_t q = 0; q < planes.size(); ++q) {
        if (q >= is_hull_vertex.size() || !is_hull_vertex[q]) continue;
        std::vector<std::uint32_t>& ids = incident[q];
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        if (ids.size() < 3) continue;

        const L3 normal = planes[q].n;
        L3 centroid{};
        for (std::uint32_t id : ids) {
            centroid = centroid + L3{
                                      mesh.vertices[static_cast<std::size_t>(id)]
                                          .x,
                                      mesh.vertices[static_cast<std::size_t>(id)]
                                          .y,
                                      mesh.vertices[static_cast<std::size_t>(id)]
                                          .z};
        }
        centroid = centroid / static_cast<Real>(ids.size());
        const L3 axis =
            std::fabs(normal.x) <= std::fabs(normal.y) &&
                    std::fabs(normal.x) <= std::fabs(normal.z)
                ? L3{1, 0, 0}
                : (std::fabs(normal.y) <= std::fabs(normal.z)
                       ? L3{0, 1, 0}
                       : L3{0, 0, 1});
        const L3 e1 = normalized(cross(axis, normal));
        const L3 e2 = cross(normal, e1);

        std::sort(ids.begin(), ids.end(),
                  [&mesh, &centroid, &e1, &e2](std::uint32_t a,
                                               std::uint32_t b) {
                      const L3 pa{
                          mesh.vertices[static_cast<std::size_t>(a)].x,
                          mesh.vertices[static_cast<std::size_t>(a)].y,
                          mesh.vertices[static_cast<std::size_t>(a)].z};
                      const L3 pb{
                          mesh.vertices[static_cast<std::size_t>(b)].x,
                          mesh.vertices[static_cast<std::size_t>(b)].y,
                          mesh.vertices[static_cast<std::size_t>(b)].z};
                      const Real aa =
                          std::atan2(dot(pa - centroid, e2),
                                     dot(pa - centroid, e1));
                      const Real ab =
                          std::atan2(dot(pb - centroid, e2),
                                     dot(pb - centroid, e1));
                      if (aa != ab) return aa < ab;
                      return a < b;
                  });

        Face face;
        face.vertices = ids;
        face.normal = to_vec3(normal);
        face.offset = static_cast<double>(dot(normal, centroid));
        face.source_halfspace =
            static_cast<std::uint32_t>(planes[q].source);
        mesh.faces.push_back(std::move(face));
    }
    if (mesh.faces.size() < 4) return {};

    if (options.canonicalize) canonicalize_mesh(mesh);
    build_edges(mesh);
    BoundedBuild out;
    out.ok = true;
    out.volume = mesh_volume(mesh);
    out.area = mesh_area(mesh);

    const Vec3 origin = to_vec3(base + local_origin);
    for (Vec3& vertex : mesh.vertices) {
        vertex.x += origin.x;
        vertex.y += origin.y;
        vertex.z += origin.z;
    }
    for (Face& face : mesh.faces) {
        const DD world_offset = dd_add(
            dd_from(face.offset),
            dd_dot(L3{face.normal.x, face.normal.y, face.normal.z},
                   base + local_origin));
        face.offset = dd_to_double(world_offset);
    }
    out.mesh = std::move(mesh);
    return out;
}

[[nodiscard]] Result point_result(const L3& point, const Options& options) {
    Result result;
    result.status = Status::DegeneratePoint;
    result.dimension = 0;
    result.bounded = true;
    result.volume = 0;
    result.measure = 0;
    result.mesh.vertices.push_back(to_vec3(point));
    if (options.canonicalize) canonicalize_mesh(result.mesh);
    return result;
}

[[nodiscard]] Result segment_result(const L3& origin, const L3& direction,
                                    Real lo, Real hi,
                                    const Options& options) {
    if (!(hi >= lo)) {
        Result empty;
        empty.status = Status::Empty;
        return empty;
    }
    Result result;
    result.dimension = 1;
    result.bounded = true;
    result.volume = 0;
    L3 a = origin + direction * lo;
    L3 b = origin + direction * hi;
    if (length2(b - a) <=
        options.epsilon * options.epsilon) {
        return point_result((a + b) / 2, options);
    }
    result.status = Status::DegenerateSegment;
    result.measure = static_cast<double>(length(b - a));
    result.mesh.vertices = {to_vec3(a), to_vec3(b)};
    if (options.canonicalize) canonicalize_mesh(result.mesh);
    result.mesh.edges.push_back(
        {0, 1, kNone, kNone});
    return result;
}

[[nodiscard]] Result polygon_result(const std::vector<Plane>& planes,
                                    const L3& origin, const AffineBasis& basis,
                                    Real tolerance,
                                    const Options& options) {
    const L3 normal = normalized(basis.normal);
    const L3 u = normalized(cross(
        std::fabs(normal.x) <= std::fabs(normal.y) &&
                std::fabs(normal.x) <= std::fabs(normal.z)
            ? L3{1, 0, 0}
            : (std::fabs(normal.y) <= std::fabs(normal.z) ? L3{0, 1, 0}
                                                           : L3{0, 0, 1}),
        normal));
    const L3 v = cross(normal, u);

    struct Constraint2 {
        Real a = 0;
        Real b = 0;
        Real c = 0;
    };
    std::vector<Constraint2> constraints;
    constraints.reserve(planes.size());
    std::vector<Point2> dual;
    dual.reserve(planes.size());
    for (std::size_t i = 0; i < planes.size(); ++i) {
        const Plane& p = planes[i];
        const Real a = dot(p.n, u);
        const Real b = dot(p.n, v);
        const Real c = p.b - dot(p.n, origin);
        const Real scale = std::max<Real>(1, std::fabs(c));
        if (std::fabs(a) <= kRealEps * 256 * scale &&
            std::fabs(b) <= kRealEps * 256 * scale) {
            if (c < -tolerance) {
                Result empty;
                empty.status = Status::Empty;
                return empty;
            }
            continue;
        }
        if (c < -tolerance) {
            Result empty;
            empty.status = Status::Empty;
            return empty;
        }
        if (c <= 0) {
            Result unbounded;
            unbounded.status = Status::Unbounded;
            unbounded.dimension = 2;
            unbounded.bounded = false;
            unbounded.volume = std::numeric_limits<double>::infinity();
            return unbounded;
        }
        constraints.push_back({a, b, c});
        dual.push_back({a / c, b / c, constraints.size() - 1});
    }

    std::vector<Point2> hull = convex_hull_2d(std::move(dual));
    if (hull.size() < 3) {
        Result unbounded;
        unbounded.status = Status::Unbounded;
        unbounded.dimension = 2;
        unbounded.bounded = false;
        unbounded.volume = std::numeric_limits<double>::infinity();
        return unbounded;
    }

    std::vector<L3> polygon;
    for (std::size_t i = 0; i < hull.size(); ++i) {
        const std::size_t j = (i + 1) % hull.size();
        const Constraint2& ca =
            constraints[static_cast<std::size_t>(hull[i].source)];
        const Constraint2& cb =
            constraints[static_cast<std::size_t>(hull[j].source)];
        const Real det = ca.a * cb.b - cb.a * ca.b;
        if (std::fabs(det) <= 512 * kRealEps) {
            Result result;
            result.status = Status::NumericalFailure;
            return result;
        }
        const Real alpha = (ca.c * cb.b - cb.c * ca.b) / det;
        const Real beta = (ca.a * cb.c - cb.a * ca.c) / det;
        polygon.push_back(origin + u * alpha + v * beta);
    }

    L3 centroid{};
    for (const L3& p : polygon) centroid = centroid + p;
    centroid = centroid / static_cast<Real>(polygon.size());
    std::sort(polygon.begin(), polygon.end(),
              [&centroid, &u, &v](const L3& a, const L3& b) {
                  const Real aa =
                      std::atan2(dot(a - centroid, v), dot(a - centroid, u));
                  const Real ab =
                      std::atan2(dot(b - centroid, v), dot(b - centroid, u));
                  if (aa != ab) return aa < ab;
                  return lex_less(a, b);
              });

    Result result;
    result.status = Status::DegeneratePolygon;
    result.dimension = 2;
    result.bounded = true;
    result.volume = 0;
    result.mesh.vertices.reserve(polygon.size());
    for (const L3& p : polygon) {
        result.mesh.vertices.push_back(to_vec3(p));
    }
    Face face;
    face.vertices.resize(polygon.size());
    std::iota(face.vertices.begin(), face.vertices.end(), 0u);
    face.normal = to_vec3(normal);
    face.offset = static_cast<double>(dot(normal, centroid));
    result.mesh.faces.push_back(std::move(face));
    if (options.canonicalize) canonicalize_mesh(result.mesh);
    // canonicalize_mesh also reorders the single polygon's first vertex.
    result.measure = mesh_area(result.mesh);
    build_edges(result.mesh);
    if (!result.mesh.faces.empty()) {
        // A two-dimensional cell has only one incident face per boundary edge.
        for (Edge& edge : result.mesh.edges) edge.f1 = kNone;
    }
    return result;
}

[[nodiscard]] Result lower_dimensional_result(
    const std::vector<Plane>& planes, const L3& point,
    const AffineBasis& basis, Real tolerance, const Options& options) {
    if (basis.rank >= 3) return point_result(point, options);
    if (basis.rank == 1) {
        return polygon_result(planes, point, basis, tolerance, options);
    }
    if (basis.rank == 2) {
        const L3 direction = normalized(basis.normal);
        if (!finite(direction) || length2(direction) == 0) {
            return point_result(point, options);
        }
        Real lo = -std::numeric_limits<Real>::infinity();
        Real hi = std::numeric_limits<Real>::infinity();
        for (const Plane& p : planes) {
            const Real slope = dot(p.n, direction);
            const Real slack = p.b - dot(p.n, point);
            const Real scale =
                std::max<Real>(1, std::max(std::fabs(p.b), std::fabs(slack)));
            const Real tiny = 512 * kRealEps * scale;
            if (std::fabs(slope) <= tiny) {
                if (slack < -tolerance) {
                    Result empty;
                    empty.status = Status::Empty;
                    return empty;
                }
                continue;
            }
            const Real bound = slack / slope;
            if (slope > 0) {
                hi = std::min(hi, bound);
            } else {
                lo = std::max(lo, bound);
            }
        }
        if (!std::isfinite(static_cast<double>(lo)) ||
            !std::isfinite(static_cast<double>(hi))) {
            Result unbounded;
            unbounded.status = Status::Unbounded;
            unbounded.dimension = 1;
            unbounded.bounded = false;
            unbounded.volume = std::numeric_limits<double>::infinity();
            return unbounded;
        }
        return segment_result(point, direction, lo, hi, options);
    }
    return point_result(point, options);
}

[[nodiscard]] Result compact_affine_result(
    const std::vector<Plane>& planes, Real tolerance,
    const Options& options) {
    std::vector<L3> samples;
    samples.reserve(32);

    bool feasible = false;
    const L3 any = relative_interior_point(planes, feasible);
    if (!feasible) {
        Result result;
        result.status = Status::Empty;
        return result;
    }
    samples.push_back(any);

    std::vector<L3> directions = {
        {1, 0, 0},  {-1, 0, 0}, {0, 1, 0},  {0, -1, 0},
        {0, 0, 1},  {0, 0, -1}, {1, 1, 1},  {1, 1, -1},
        {1, -1, 1}, {-1, 1, 1}, {1, -1, -1}, {-1, 1, -1},
        {-1, -1, 1}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}};
    std::mt19937_64 rng(0x5EED1234);
    std::uniform_real_distribution<double> component(-1.0, 1.0);
    for (int i = 0; i < 8; ++i) {
        L3 d{static_cast<Real>(component(rng)),
             static_cast<Real>(component(rng)),
             static_cast<Real>(component(rng))};
        const Real len = length(d);
        if (len > 0) directions.push_back(d / len);
    }

    for (const L3& direction : directions) {
        std::vector<std::vector<Real>> A;
        std::vector<Real> b;
        A.reserve(planes.size());
        b.reserve(planes.size());
        for (const Plane& plane : planes) {
            A.push_back({plane.n.x, plane.n.y, plane.n.z, -plane.n.x,
                         -plane.n.y, -plane.n.z});
            b.push_back(plane.b);
        }
        std::vector<Real> objective = {
            direction.x,  direction.y,  direction.z,
            -direction.x, -direction.y, -direction.z};
        SolveStatus solution = solve_lp(A, b, objective);
        if (solution.kind == SolveStatus::Infeasible) {
            Result result;
            result.status = Status::Empty;
            return result;
        }
        if (solution.kind == SolveStatus::Unbounded) {
            Result result;
            result.status = Status::Unbounded;
            result.bounded = false;
            result.volume = std::numeric_limits<double>::infinity();
            return result;
        }
        if (solution.x.size() >= 6) {
            samples.push_back({solution.x[0] - solution.x[3],
                               solution.x[1] - solution.x[4],
                               solution.x[2] - solution.x[5]});
        }
    }

    L3 origin{};
    for (const L3& sample : samples) origin = origin + sample;
    origin = origin / static_cast<Real>(samples.size());
    int far_index = 0;
    Real far_distance = 0;
    for (int i = 1; i < static_cast<int>(samples.size()); ++i) {
        const Real distance = length2(samples[static_cast<std::size_t>(i)] -
                                      origin);
        if (distance > far_distance) {
            far_distance = distance;
            far_index = i;
        }
    }
    const Real length_tolerance =
        std::max<Real>(tolerance * tolerance,
                       256 * kRealEps * kRealEps * (1 + length2(origin)));
    if (far_distance <= length_tolerance) {
        return point_result(origin, options);
    }
    const L3 first_direction = normalized(
        samples[static_cast<std::size_t>(far_index)] - origin);

    int plane_index = -1;
    Real max_cross = 0;
    for (int i = 1; i < static_cast<int>(samples.size()); ++i) {
        const Real value = length2(cross(
            first_direction, samples[static_cast<std::size_t>(i)] - origin));
        if (value > max_cross) {
            max_cross = value;
            plane_index = i;
        }
    }
    if (plane_index < 0 ||
        max_cross <=
            std::max<Real>(tolerance * tolerance,
                           256 * kRealEps * kRealEps *
                               (1 + length2(origin)))) {
        AffineBasis basis;
        basis.rank = 2;
        basis.normal = first_direction;
        return lower_dimensional_result(planes, origin, basis, tolerance,
                                        options);
    }

    AffineBasis basis;
    basis.rank = 1;
    basis.normal = normalized(cross(
        first_direction,
        samples[static_cast<std::size_t>(plane_index)] - origin));
    return lower_dimensional_result(planes, origin, basis, tolerance, options);
}

void translate_result(Result& result, const L3& base) {
    const Vec3 world = to_vec3(base);
    for (Vec3& vertex : result.mesh.vertices) {
        vertex.x += world.x;
        vertex.y += world.y;
        vertex.z += world.z;
    }
    for (Face& face : result.mesh.faces) {
        const DD offset = dd_add(
            dd_from(face.offset),
            dd_dot(L3{face.normal.x, face.normal.y, face.normal.z}, base));
        face.offset = dd_to_double(offset);
    }
}

[[nodiscard]] Result intersect_impl(std::span<const Halfspace> input,
                                    const Options& options) {
    Status validation_error = Status::NumericalFailure;
    if (!validate_input(input, validation_error)) {
        Result result;
        result.status = validation_error;
        return result;
    }
    if (input.empty()) {
        Result result;
        result.status = Status::Unbounded;
        result.dimension = 3;
        result.bounded = false;
        result.volume = std::numeric_limits<double>::infinity();
        result.recession_direction = {0, 0, 1};
        return result;
    }

    std::vector<Plane> planes =
        reduce_parallel_duplicates(normalize_planes(input));

    const Real offset_scale = max_offset(planes);
    const Real dimension_tolerance =
        std::max<Real>(static_cast<Real>(options.epsilon),
                       128 * kRealEps * std::max<Real>(1, offset_scale));

    RadiusSolution radius = solve_chebyshev(planes);
    if (radius.kind == SolveStatus::Infeasible) {
        Result result;
        result.status = Status::Empty;
        return result;
    }

    if (radius.kind == SolveStatus::Optimal &&
        radius.radius > dimension_tolerance) {
        const L3 base = radius.point;
        std::vector<DD> base_offsets;
        std::vector<Real> local_offsets;
        base_offsets.reserve(planes.size());
        local_offsets.reserve(planes.size());
        for (const Plane& plane : planes) {
            const DD offset =
                dd_sub(dd_from_real(plane.raw_b), dd_dot(plane.raw_n, base));
            base_offsets.push_back(offset);
            local_offsets.push_back(
                static_cast<Real>(dd_to_double(offset)));
        }
        const RadiusSolution local_radius =
            solve_chebyshev_offsets(planes, local_offsets, true);
        if (local_radius.kind == SolveStatus::Infeasible) {
            Result result;
            result.status = Status::NumericalFailure;
            return result;
        }
        if (local_radius.radius <= dimension_tolerance) {
            Result result;
            result.status = Status::NumericalFailure;
            return result;
        }
        BoundedBuild built = build_dual_mesh(
            planes, base, local_radius.point, base_offsets,
            std::max<Real>(local_radius.radius, 1.0e-300L), options);
        if (built.unbounded) {
            L3 ray{};
            const bool has_ray = recession_direction(planes, ray);
            Result result;
            result.status = Status::Unbounded;
            result.dimension = 3;
            result.bounded = false;
            result.volume = std::numeric_limits<double>::infinity();
            if (has_ray) result.recession_direction = to_vec3(ray);
            return result;
        }
        if (!built.ok) {
            Result result;
            result.status = Status::NumericalFailure;
            return result;
        }
        Result result;
        result.status = Status::Ok;
        result.dimension = 3;
        result.bounded = true;
        result.volume = built.volume;
        result.measure = built.area;
        result.mesh = std::move(built.mesh);
        return result;
    }

    L3 ray{};
    if (recession_direction(planes, ray)) {
        Result result;
        result.status = Status::Unbounded;
        result.dimension = -1;
        result.bounded = false;
        result.volume = std::numeric_limits<double>::infinity();
        result.recession_direction = to_vec3(ray);
        return result;
    }

    const L3 base = radius.point;
    const std::vector<Plane> local_planes = translate_planes(planes, base);
    Real local_offset_scale = 0;
    for (const Plane& plane : local_planes) {
        local_offset_scale =
            std::max(local_offset_scale, std::fabs(plane.b));
    }
    const Real point_scale = coordinate_scale(radius.point, local_offset_scale);
    const Real active_tolerance =
        std::max<Real>(static_cast<Real>(options.epsilon) * 8,
                       512 * kRealEps * point_scale);
    Result result =
        compact_affine_result(local_planes, active_tolerance, options);
    if (result.status != Status::Empty &&
        result.status != Status::NumericalFailure) {
        translate_result(result, base);
    }
    return result;
}

}  // namespace

Result intersect(std::span<const Halfspace> halfspaces,
                 const Options& options) {
    try {
        return intersect_impl(halfspaces, options);
    } catch (const std::bad_alloc&) {
        Result result;
        result.status = Status::NumericalFailure;
        return result;
    } catch (...) {
        Result result;
        result.status = Status::NumericalFailure;
        return result;
    }
}

Result intersect(const double* normals_xyz, const double* offsets,
                 std::size_t count, const Options& options) {
    if (count != 0 && (normals_xyz == nullptr || offsets == nullptr)) {
        Result result;
        result.status = Status::InvalidArgument;
        return result;
    }
    std::vector<Halfspace> halfspaces;
    try {
        halfspaces.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            halfspaces.push_back(
                {{normals_xyz[3 * i], normals_xyz[3 * i + 1],
                  normals_xyz[3 * i + 2]},
                 offsets[i]});
        }
    } catch (const std::bad_alloc&) {
        Result result;
        result.status = Status::NumericalFailure;
        return result;
    }
    return intersect(std::span<const Halfspace>(halfspaces), options);
}

Result intersect(std::span<const double> normals_xyz,
                 std::span<const double> offsets, const Options& options) {
    if (normals_xyz.size() != offsets.size() * 3) {
        Result result;
        result.status = Status::InvalidArgument;
        return result;
    }
    return intersect(normals_xyz.data(), offsets.data(), offsets.size(),
                     options);
}

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::Empty:
            return "empty";
        case Status::Unbounded:
            return "unbounded";
        case Status::DegeneratePoint:
            return "degenerate_point";
        case Status::DegenerateSegment:
            return "degenerate_segment";
        case Status::DegeneratePolygon:
            return "degenerate_polygon";
        case Status::InvalidZeroNormal:
            return "invalid_zero_normal";
        case Status::InvalidNonFinite:
            return "invalid_non_finite";
        case Status::InvalidArgument:
            return "invalid_argument";
        case Status::NumericalFailure:
            return "numerical_failure";
    }
    return "unknown";
}

}  // namespace polytope
