#include "gsb/tetra/TetrahedralMesher.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <tuple>
#include <utility>

namespace gsb::tetra {

const char* status_name(Status status) noexcept {
    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::InvalidArgument:
        return "InvalidArgument";
    case Status::EmptyInput:
        return "EmptyInput";
    case Status::NonFiniteCoordinate:
        return "NonFiniteCoordinate";
    case Status::DegenerateTriangle:
        return "DegenerateTriangle";
    case Status::DuplicateVertex:
        return "DuplicateVertex";
    case Status::IndexOutOfRange:
        return "IndexOutOfRange";
    case Status::NonManifoldEdge:
        return "NonManifoldEdge";
    case Status::OpenBoundary:
        return "OpenBoundary";
    case Status::InconsistentOrientation:
        return "InconsistentOrientation";
    case Status::SelfIntersection:
        return "SelfIntersection";
    case Status::DegenerateGeometry:
        return "DegenerateGeometry";
    case Status::InvalidRegion:
        return "InvalidRegion";
    case Status::ConstraintRecoveryFailed:
        return "ConstraintRecoveryFailed";
    case Status::TopologyFailure:
        return "TopologyFailure";
    case Status::CapacityExceeded:
        return "CapacityExceeded";
    case Status::InternalError:
        return "InternalError";
    }
    return "UnknownStatus";
}

void Mesh::clear() noexcept {
    vertices.clear();
    tetrahedra.clear();
    face_links.clear();
    constraint_patches.clear();
    region_volumes.clear();
    statistics = {};
}

void Mesh::reserve(
    std::size_t vertex_count,
    std::size_t tetrahedron_count,
    std::size_t input_triangle_count) {
    vertices.reserve(vertex_count);
    tetrahedra.reserve(tetrahedron_count);
    face_links.reserve(tetrahedron_count * 4U);
    constraint_patches.reserve(input_triangle_count * 4U + 64U);
    region_volumes.reserve(input_triangle_count + 8U);
}

namespace {

// -----------------------------------------------------------------------------
// Exact sign evaluation for IEEE-754 doubles.
//
// The fast path is a conservative double filter.  The fallback converts every
// finite double to an exact dyadic integer m*2^e and evaluates the determinant
// with a fixed-size, heap-free big integer.  The fixed 256-limb (16384 bit)
// accumulator is sufficient for the determinant of five binary64 factors over
// the complete binary64 exponent range.
// -----------------------------------------------------------------------------

constexpr int kBigLimbs = 256;
constexpr std::uint64_t kWordMask = ~std::uint64_t{0};

struct BigUInt {
    std::array<std::uint64_t, kBigLimbs> limbs{};
    int used = 0;
    bool overflow = false;

    bool zero() const noexcept { return used == 0; }

    void normalize() noexcept {
        while (used > 0 && limbs[static_cast<std::size_t>(used - 1)] == 0) {
            --used;
        }
    }

    static BigUInt from_u64(std::uint64_t value) noexcept {
        BigUInt value_big;
        if (value != 0) {
            value_big.limbs[0] = value;
            value_big.used = 1;
        }
        return value_big;
    }

    bool shift_left(int bits) noexcept {
        if (used == 0 || bits == 0) {
            return true;
        }
        if (bits < 0) {
            return false;
        }
        const int words = bits / 64;
        const int shift = bits % 64;
        if (used + words + (shift != 0 ? 1 : 0) > kBigLimbs) {
            overflow = true;
            return false;
        }
        if (shift != 0) {
            const std::uint64_t carry_mask = kWordMask << (64 - shift);
            for (int i = used - 1; i >= 0; --i) {
                const std::uint64_t word = limbs[static_cast<std::size_t>(i)];
                limbs[static_cast<std::size_t>(i + words + 1)] =
                    (word & carry_mask) >> (64 - shift);
                limbs[static_cast<std::size_t>(i + words)] = word << shift;
            }
            for (int i = 0; i < words; ++i) {
                limbs[static_cast<std::size_t>(i)] = 0;
            }
            used += 1;
        } else {
            for (int i = used - 1; i >= 0; --i) {
                limbs[static_cast<std::size_t>(i + words)] =
                    limbs[static_cast<std::size_t>(i)];
                limbs[static_cast<std::size_t>(i)] = 0;
            }
            used += words;
        }
        normalize();
        return true;
    }

    static int compare(const BigUInt& lhs, const BigUInt& rhs) noexcept {
        if (lhs.used != rhs.used) {
            return lhs.used < rhs.used ? -1 : 1;
        }
        for (int i = lhs.used - 1; i >= 0; --i) {
            const std::uint64_t a = lhs.limbs[static_cast<std::size_t>(i)];
            const std::uint64_t b = rhs.limbs[static_cast<std::size_t>(i)];
            if (a != b) {
                return a < b ? -1 : 1;
            }
        }
        return 0;
    }

    void add(const BigUInt& rhs) noexcept {
        const int extent = std::max(used, rhs.used);
        std::uint64_t carry = 0;
        for (int i = 0; i < extent; ++i) {
            const std::uint64_t a =
                i < used ? limbs[static_cast<std::size_t>(i)] : 0;
            const std::uint64_t b =
                i < rhs.used ? rhs.limbs[static_cast<std::size_t>(i)] : 0;
#if defined(__SIZEOF_INT128__)
            const unsigned __int128 sum =
                static_cast<unsigned __int128>(a) + b + carry;
            limbs[static_cast<std::size_t>(i)] =
                static_cast<std::uint64_t>(sum);
            carry = static_cast<std::uint64_t>(sum >> 64);
#else
            const std::uint64_t lo = a + b;
            const std::uint64_t carry_ab = lo < a ? 1U : 0U;
            const std::uint64_t lo2 = lo + carry;
            const std::uint64_t carry_c = lo2 < lo ? 1U : 0U;
            limbs[static_cast<std::size_t>(i)] = lo2;
            carry = carry_ab + carry_c;
#endif
        }
        used = extent;
        if (carry != 0) {
            if (used >= kBigLimbs) {
                overflow = true;
                used = kBigLimbs;
            } else {
                limbs[static_cast<std::size_t>(used)] = carry;
                ++used;
            }
        }
        normalize();
    }

    void sub(const BigUInt& rhs) noexcept {
        std::uint64_t borrow = 0;
        for (int i = 0; i < used; ++i) {
            const std::uint64_t a = limbs[static_cast<std::size_t>(i)];
            const std::uint64_t b =
                i < rhs.used ? rhs.limbs[static_cast<std::size_t>(i)] : 0;
#if defined(__SIZEOF_INT128__)
            const unsigned __int128 subtrahend =
                static_cast<unsigned __int128>(b) + borrow;
            const unsigned __int128 diff =
                static_cast<unsigned __int128>(a) - subtrahend;
            limbs[static_cast<std::size_t>(i)] =
                static_cast<std::uint64_t>(diff);
            borrow = (diff >> 64) != 0 ? 1U : 0U;
#else
            const std::uint64_t borrow_b =
                (a < b) ? 1U : 0U;
            const std::uint64_t lo = a - b;
            const std::uint64_t borrow_c =
                (lo < borrow) ? 1U : 0U;
            limbs[static_cast<std::size_t>(i)] = lo - borrow;
            borrow = borrow_b + borrow_c;
#endif
        }
        normalize();
    }

    static BigUInt mul(const BigUInt& lhs, const BigUInt& rhs) noexcept {
        BigUInt product;
        if (lhs.zero() || rhs.zero()) {
            return product;
        }
        product.used = lhs.used + rhs.used;
        if (product.used > kBigLimbs) {
            product.used = kBigLimbs;
            product.overflow = true;
        }
        for (int i = 0; i < lhs.used; ++i) {
            std::uint64_t carry = 0;
            const std::uint64_t a = lhs.limbs[static_cast<std::size_t>(i)];
            for (int j = 0; j < rhs.used; ++j) {
                const int k = i + j;
                if (k >= product.used) {
                    product.overflow = true;
                    break;
                }
                const std::uint64_t b =
                    rhs.limbs[static_cast<std::size_t>(j)];
#if defined(__SIZEOF_INT128__)
                const unsigned __int128 acc =
                    static_cast<unsigned __int128>(a) * b +
                    product.limbs[static_cast<std::size_t>(k)] + carry;
                product.limbs[static_cast<std::size_t>(k)] =
                    static_cast<std::uint64_t>(acc);
                carry = static_cast<std::uint64_t>(acc >> 64);
#else
                const std::uint64_t a_lo = a & 0xffffffffU;
                const std::uint64_t a_hi = a >> 32;
                const std::uint64_t b_lo = b & 0xffffffffU;
                const std::uint64_t b_hi = b >> 32;
                const std::uint64_t p0 = a_lo * b_lo;
                const std::uint64_t p1 = a_lo * b_hi;
                const std::uint64_t p2 = a_hi * b_lo;
                const std::uint64_t p3 = a_hi * b_hi;
                const std::uint64_t mid = p1 + (p0 >> 32);
                const std::uint64_t mid2 = p2 + (mid & 0xffffffffU);
                const std::uint64_t hi =
                    p3 + (mid >> 32) + (mid2 >> 32);
                const std::uint64_t lo = (mid2 << 32) | (p0 & 0xffffffffU);
                const unsigned __int128 acc =
                    static_cast<unsigned __int128>(lo) +
                    product.limbs[static_cast<std::size_t>(k)] + carry;
                product.limbs[static_cast<std::size_t>(k)] =
                    static_cast<std::uint64_t>(acc);
                carry = hi + static_cast<std::uint64_t>(acc >> 64);
#endif
            }
            if (carry != 0 && i + rhs.used < product.used) {
                product.limbs[static_cast<std::size_t>(i + rhs.used)] = carry;
            } else if (carry != 0) {
                product.overflow = true;
            }
        }
        product.normalize();
        return product;
    }
};

struct Dyadic {
    BigUInt mag;
    int exponent = 0;
    int sign = 0;

    bool zero() const noexcept { return sign == 0 || mag.zero(); }
};

Dyadic from_double(double value) noexcept {
    Dyadic result;
    if (!(value != 0.0) || !std::isfinite(value)) {
        return result;
    }
    const double absolute = std::fabs(value);
    int exponent = 0;
    const double fraction = std::frexp(absolute, &exponent);
    const std::uint64_t mantissa =
        static_cast<std::uint64_t>(std::ldexp(fraction, 53));
    result.mag = BigUInt::from_u64(mantissa);
    result.exponent = exponent - 53;
    result.sign = std::signbit(value) ? -1 : 1;
    return result;
}

Dyadic negate(Dyadic value) noexcept {
    value.sign = -value.sign;
    return value;
}

Dyadic add_dyadic(const Dyadic& lhs, const Dyadic& rhs) noexcept {
    if (lhs.zero()) {
        return rhs;
    }
    if (rhs.zero()) {
        return lhs;
    }
    Dyadic a = lhs;
    Dyadic b = rhs;
    if (a.exponent < b.exponent) {
        const int shift = b.exponent - a.exponent;
        if (!a.mag.shift_left(shift)) {
            a.mag.overflow = true;
        }
        a.exponent = b.exponent;
    } else if (b.exponent < a.exponent) {
        const int shift = a.exponent - b.exponent;
        if (!b.mag.shift_left(shift)) {
            b.mag.overflow = true;
        }
        b.exponent = a.exponent;
    }
    if (a.sign == b.sign) {
        a.mag.add(b.mag);
        return a;
    }
    const int order = BigUInt::compare(a.mag, b.mag);
    if (order == 0) {
        return {};
    }
    if (order > 0) {
        a.mag.sub(b.mag);
        return a;
    }
    b.mag.sub(a.mag);
    return b;
}

Dyadic sub_dyadic(const Dyadic& lhs, const Dyadic& rhs) noexcept {
    return add_dyadic(lhs, negate(rhs));
}

Dyadic mul_dyadic(const Dyadic& lhs, const Dyadic& rhs) noexcept {
    if (lhs.zero() || rhs.zero()) {
        return {};
    }
    Dyadic result;
    result.mag = BigUInt::mul(lhs.mag, rhs.mag);
    result.exponent = lhs.exponent + rhs.exponent;
    result.sign = lhs.sign * rhs.sign;
    if (result.mag.overflow) {
        result.mag.overflow = true;
    }
    return result;
}

Dyadic mul_dyadic(const Dyadic& a, const Dyadic& b, const Dyadic& c) noexcept {
    return mul_dyadic(mul_dyadic(a, b), c);
}

int exact_sign(const Dyadic& value) noexcept {
    if (value.mag.overflow) {
        // The 256-limb range covers all binary64 determinant inputs.  This path
        // is only reachable for arithmetic bugs and is treated as zero so the
        // caller can fail closed instead of emitting an unverified simplex.
        return 0;
    }
    return value.zero() ? 0 : value.sign;
}

int exact_orient3d(
    const Vec3& pa, const Vec3& pb, const Vec3& pc, const Vec3& pd) noexcept {
    const Dyadic ax = from_double(pa.x);
    const Dyadic ay = from_double(pa.y);
    const Dyadic az = from_double(pa.z);
    const Dyadic bx = sub_dyadic(from_double(pb.x), ax);
    const Dyadic by = sub_dyadic(from_double(pb.y), ay);
    const Dyadic bz = sub_dyadic(from_double(pb.z), az);
    const Dyadic cx = sub_dyadic(from_double(pc.x), ax);
    const Dyadic cy = sub_dyadic(from_double(pc.y), ay);
    const Dyadic cz = sub_dyadic(from_double(pc.z), az);
    const Dyadic dx = sub_dyadic(from_double(pd.x), ax);
    const Dyadic dy = sub_dyadic(from_double(pd.y), ay);
    const Dyadic dz = sub_dyadic(from_double(pd.z), az);

    const Dyadic term0 = mul_dyadic(
        bx,
        sub_dyadic(mul_dyadic(cy, dz), mul_dyadic(cz, dy)));
    const Dyadic term1 = mul_dyadic(
        by,
        sub_dyadic(mul_dyadic(cz, dx), mul_dyadic(cx, dz)));
    const Dyadic term2 = mul_dyadic(
        bz,
        sub_dyadic(mul_dyadic(cx, dy), mul_dyadic(cy, dx)));
    const Dyadic det = add_dyadic(add_dyadic(term0, term1), term2);
    return exact_sign(det);
}

int exact_orient2d(
    const Vec3& pa, const Vec3& pb, const Vec3& pc) noexcept {
    const Dyadic ax = from_double(pa.x);
    const Dyadic ay = from_double(pa.y);
    const Dyadic bx = sub_dyadic(from_double(pb.x), ax);
    const Dyadic by = sub_dyadic(from_double(pb.y), ay);
    const Dyadic cx = sub_dyadic(from_double(pc.x), ax);
    const Dyadic cy = sub_dyadic(from_double(pc.y), ay);
    const Dyadic det = sub_dyadic(
        mul_dyadic(bx, cy), mul_dyadic(by, cx));
    return exact_sign(det);
}

Dyadic det3_dyadic(const Dyadic (&m)[3][3]) noexcept {
    const Dyadic c0 = sub_dyadic(
        mul_dyadic(m[1][1], m[2][2]),
        mul_dyadic(m[1][2], m[2][1]));
    const Dyadic c1 = sub_dyadic(
        mul_dyadic(m[1][0], m[2][2]),
        mul_dyadic(m[1][2], m[2][0]));
    const Dyadic c2 = sub_dyadic(
        mul_dyadic(m[1][0], m[2][1]),
        mul_dyadic(m[1][1], m[2][0]));
    return add_dyadic(
        sub_dyadic(mul_dyadic(m[0][0], c0), mul_dyadic(m[0][1], c1)),
        mul_dyadic(m[0][2], c2));
}

int exact_insphere(
    const Vec3& pa, const Vec3& pb, const Vec3& pc, const Vec3& pd,
    const Vec3& pe) noexcept {
    std::array<std::array<Dyadic, 4>, 4> rows{};
    const std::array<const Vec3*, 4> points{&pa, &pb, &pc, &pd};
    for (int i = 0; i < 4; ++i) {
        const Vec3& p = *points[static_cast<std::size_t>(i)];
        const Dyadic dx = sub_dyadic(from_double(p.x), from_double(pe.x));
        const Dyadic dy = sub_dyadic(from_double(p.y), from_double(pe.y));
        const Dyadic dz = sub_dyadic(from_double(p.z), from_double(pe.z));
        const Dyadic len2 = add_dyadic(
            add_dyadic(mul_dyadic(dx, dx), mul_dyadic(dy, dy)),
            mul_dyadic(dz, dz));
        rows[static_cast<std::size_t>(i)][0] = dx;
        rows[static_cast<std::size_t>(i)][1] = dy;
        rows[static_cast<std::size_t>(i)][2] = dz;
        rows[static_cast<std::size_t>(i)][3] = len2;
    }
    Dyadic det{};
    for (int col = 0; col < 4; ++col) {
        Dyadic minor[3][3]{};
        for (int r = 0; r < 3; ++r) {
            int dst_col = 0;
            for (int c = 0; c < 4; ++c) {
                if (c == col) {
                    continue;
                }
                minor[r][dst_col] =
                    rows[static_cast<std::size_t>(r + 1)]
                        [static_cast<std::size_t>(c)];
                ++dst_col;
            }
        }
        const Dyadic term = mul_dyadic(
            rows[0][static_cast<std::size_t>(col)], det3_dyadic(minor));
        det = (col & 1) ? sub_dyadic(det, term) : add_dyadic(det, term);
    }
    return -exact_sign(det);
}

int orient3d_sign(
    const Vec3& pa, const Vec3& pb, const Vec3& pc, const Vec3& pd) noexcept {
    const double ax = pa.x;
    const double ay = pa.y;
    const double az = pa.z;
    const double bx = pb.x - ax;
    const double by = pb.y - ay;
    const double bz = pb.z - az;
    const double cx = pc.x - ax;
    const double cy = pc.y - ay;
    const double cz = pc.z - az;
    const double dx = pd.x - ax;
    const double dy = pd.y - ay;
    const double dz = pd.z - az;
    const double m0 = cy * dz - cz * dy;
    const double m1 = cz * dx - cx * dz;
    const double m2 = cx * dy - cy * dx;
    const double det = bx * m0 + by * m1 + bz * m2;
    const double scale =
        std::fabs(bx * m0) + std::fabs(by * m1) + std::fabs(bz * m2);
    if (std::isfinite(det) && std::isfinite(scale) &&
        std::fabs(det) > scale * 1.0e-14) {
        return det > 0.0 ? 1 : -1;
    }
    return exact_orient3d(pa, pb, pc, pd);
}

int orient2d_sign(const Vec3& pa, const Vec3& pb, const Vec3& pc) noexcept {
    const double abx = pb.x - pa.x;
    const double aby = pb.y - pa.y;
    const double acx = pc.x - pa.x;
    const double acy = pc.y - pa.y;
    const double det = abx * acy - aby * acx;
    const double scale = std::fabs(abx * acy) + std::fabs(aby * acx);
    if (std::isfinite(det) && std::isfinite(scale) &&
        std::fabs(det) > scale * 1.0e-15) {
        return det > 0.0 ? 1 : -1;
    }
    return exact_orient2d(pa, pb, pc);
}

int insphere_sign(
    const Vec3& pa, const Vec3& pb, const Vec3& pc, const Vec3& pd,
    const Vec3& pe) noexcept {
    const double ax = pa.x - pe.x;
    const double ay = pa.y - pe.y;
    const double az = pa.z - pe.z;
    const double bx = pb.x - pe.x;
    const double by = pb.y - pe.y;
    const double bz = pb.z - pe.z;
    const double cx = pc.x - pe.x;
    const double cy = pc.y - pe.y;
    const double cz = pc.z - pe.z;
    const double dx = pd.x - pe.x;
    const double dy = pd.y - pe.y;
    const double dz = pd.z - pe.z;
    const double al = ax * ax + ay * ay + az * az;
    const double bl = bx * bx + by * by + bz * bz;
    const double cl = cx * cx + cy * cy + cz * cz;
    const double dl = dx * dx + dy * dy + dz * dz;
    const double m0[3][3] = {
        {by, bz, bl},
        {cy, cz, cl},
        {dy, dz, dl},
    };
    const double m1[3][3] = {
        {bx, bz, bl},
        {cx, cz, cl},
        {dx, dz, dl},
    };
    const double m2[3][3] = {
        {bx, by, bl},
        {cx, cy, cl},
        {dx, dy, dl},
    };
    const double m3[3][3] = {
        {bx, by, bz},
        {cx, cy, cz},
        {dx, dy, dz},
    };
    auto det3 = [](const double (&m)[3][3]) {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    };
    const double d0 = det3(m0);
    const double d1 = det3(m1);
    const double d2 = det3(m2);
    const double d3 = det3(m3);
    const double det = -ax * d0 + ay * d1 - az * d2 + al * d3;
    const double scale =
        std::fabs(ax * d0) + std::fabs(ay * d1) +
        std::fabs(az * d2) + std::fabs(al * d3);
    if (std::isfinite(det) && std::isfinite(scale) &&
        std::fabs(det) > scale * 1.0e-13) {
        // A positive return means `pe` is strictly inside the circumsphere of
        // the positively oriented tetrahedron (pa,pb,pc,pd).
        return det < 0.0 ? 1 : -1;
    }
    return exact_insphere(pa, pb, pc, pd, pe);
}

} // namespace

// -----------------------------------------------------------------------------
// Workspace and validation helpers.
// -----------------------------------------------------------------------------

template <class T>
struct CountingAllocator {
    using value_type = T;

    std::uint64_t* allocations = nullptr;

    CountingAllocator() = default;
    explicit CountingAllocator(std::uint64_t* counter) noexcept
        : allocations(counter) {}

    template <class U>
    CountingAllocator(const CountingAllocator<U>& other) noexcept
        : allocations(other.allocations) {}

    T* allocate(std::size_t count) {
        if (allocations != nullptr) {
            ++(*allocations);
        }
        return std::allocator<T>().allocate(count);
    }

    void deallocate(T* pointer, std::size_t count) noexcept {
        std::allocator<T>().deallocate(pointer, count);
    }

    template <class U>
    struct rebind {
        using other = CountingAllocator<U>;
    };

    friend bool operator==(const CountingAllocator& a, const CountingAllocator& b) {
        return a.allocations == b.allocations;
    }

    friend bool operator!=(const CountingAllocator& a, const CountingAllocator& b) {
        return !(a == b);
    }
};

struct VertexOrder {
    Index index = 0;
};

struct EdgeUse {
    Index lo = 0;
    Index hi = 0;
    Index triangle = 0;
    std::uint8_t forward = 0;
};

struct TriangleInfo {
    std::array<Index, 3> v{};
    RegionId left = kUnspecifiedRegion;
    RegionId right = kUnspecifiedRegion;
    Index component = kInvalidIndex;
};

struct ComponentInfo {
    Index first_triangle = 0;
    std::uint32_t triangle_begin = 0;
    std::uint32_t triangle_end = 0;
    std::array<double, 3> min{};
    std::array<double, 3> max{};
    double signed_volume = 0.0;
    std::uint32_t triangle_count = 0;
};

struct TempTet {
    std::array<Index, 4> v{};
    RegionId region = kOutsideRegion;
};

struct FaceRecord {
    Index a = 0;
    Index b = 0;
    Index c = 0;
    Index tetra = 0;
    std::uint8_t local = 0;
};

struct InputFaceRecord {
    Index a = 0;
    Index b = 0;
    Index c = 0;
    Index triangle = 0;
};

struct RegionAccumulator {
    RegionId region = kOutsideRegion;
    double sum = 0.0;
    double correction = 0.0;
    std::uint64_t count = 0;
};

struct DTTet {
    std::array<Index, 4> v{};
    std::array<Index, 4> neighbor{};
    std::uint8_t alive = 0;
};

struct DFaceRecord {
    Index a = 0;
    Index b = 0;
    Index c = 0;
    Index tet = 0;
    std::uint8_t local = 0;
};

struct EdgeRecord {
    Index lo = 0;
    Index hi = 0;
};

struct ConstraintTask {
    std::array<Index, 3> v{};
    Index input_triangle = kInvalidIndex;
};

struct Workspace::Impl {
    std::uint64_t allocations = 0;
    std::uint32_t dt_generation = 0;
    using AllocVec3 = CountingAllocator<Vec3>;
    using AllocIndex = CountingAllocator<Index>;
    using AllocU8 = CountingAllocator<std::uint8_t>;

    std::vector<Vec3, AllocVec3> points;
    std::vector<VertexOrder, CountingAllocator<VertexOrder>> vertex_order;
    std::vector<EdgeUse, CountingAllocator<EdgeUse>> edge_uses;
    std::vector<TriangleInfo, CountingAllocator<TriangleInfo>> triangle_info;
    std::vector<std::uint32_t, AllocIndex> triangle_component;
    std::vector<ComponentInfo, CountingAllocator<ComponentInfo>> components;
    std::vector<Index, AllocIndex> component_triangle_ids;
    std::vector<Index, AllocIndex> queue;
    std::vector<TempTet, CountingAllocator<TempTet>> tets;
    std::vector<FaceRecord, CountingAllocator<FaceRecord>> faces;
    std::vector<InputFaceRecord, CountingAllocator<InputFaceRecord>> input_faces;
    std::vector<RegionAccumulator, CountingAllocator<RegionAccumulator>> regions;
    std::vector<std::uint32_t, AllocIndex> face_marks;
    std::vector<std::array<Index, 3>, CountingAllocator<std::array<Index, 3>>> temp_tris;
    std::vector<std::uint8_t, AllocU8> scratch_bytes;
    std::vector<DTTet, CountingAllocator<DTTet>> dt_tets;
    std::vector<Index, AllocIndex> dt_stack;
    std::vector<std::uint32_t, AllocIndex> dt_marks;
    std::vector<DFaceRecord, CountingAllocator<DFaceRecord>> dt_faces;
    std::vector<EdgeRecord, CountingAllocator<EdgeRecord>> dt_edges;
    std::vector<ConstraintTask, CountingAllocator<ConstraintTask>> tasks;
    std::vector<ConstraintTask, CountingAllocator<ConstraintTask>> next_tasks;
    std::vector<Vec3, AllocVec3> compact_points;
    std::vector<DFaceRecord, CountingAllocator<DFaceRecord>> dt_local_faces;
    std::vector<std::uint32_t, AllocIndex> point_remap;
    std::vector<EdgeRecord, CountingAllocator<EdgeRecord>> pending_edges;
    std::vector<Vec3, AllocVec3> pending_points;
    std::vector<RegionId, CountingAllocator<RegionId>> tet_regions;

    explicit Impl()
        : points(AllocVec3(&allocations))
        , vertex_order(CountingAllocator<VertexOrder>(&allocations))
        , edge_uses(CountingAllocator<EdgeUse>(&allocations))
        , triangle_info(CountingAllocator<TriangleInfo>(&allocations))
        , triangle_component(AllocIndex(&allocations))
        , components(CountingAllocator<ComponentInfo>(&allocations))
        , component_triangle_ids(AllocIndex(&allocations))
        , queue(AllocIndex(&allocations))
        , tets(CountingAllocator<TempTet>(&allocations))
        , faces(CountingAllocator<FaceRecord>(&allocations))
        , input_faces(CountingAllocator<InputFaceRecord>(&allocations))
        , regions(CountingAllocator<RegionAccumulator>(&allocations))
        , face_marks(AllocIndex(&allocations))
        , temp_tris(CountingAllocator<std::array<Index, 3>>(&allocations))
        , scratch_bytes(AllocU8(&allocations))
        , dt_tets(CountingAllocator<DTTet>(&allocations))
        , dt_stack(AllocIndex(&allocations))
        , dt_marks(AllocIndex(&allocations))
        , dt_faces(CountingAllocator<DFaceRecord>(&allocations))
        , dt_edges(CountingAllocator<EdgeRecord>(&allocations))
        , tasks(CountingAllocator<ConstraintTask>(&allocations))
        , next_tasks(CountingAllocator<ConstraintTask>(&allocations))
        , compact_points(AllocVec3(&allocations))
        , dt_local_faces(CountingAllocator<DFaceRecord>(&allocations))
        , point_remap(AllocIndex(&allocations))
        , pending_edges(CountingAllocator<EdgeRecord>(&allocations))
        , pending_points(AllocVec3(&allocations))
        , tet_regions(CountingAllocator<RegionId>(&allocations)) {}

    void clear() noexcept {
        dt_generation = 0;
        points.clear();
        vertex_order.clear();
        edge_uses.clear();
        triangle_info.clear();
        triangle_component.clear();
        components.clear();
        component_triangle_ids.clear();
        queue.clear();
        tets.clear();
        faces.clear();
        input_faces.clear();
        regions.clear();
        face_marks.clear();
        temp_tris.clear();
        scratch_bytes.clear();
        dt_tets.clear();
        dt_stack.clear();
        dt_marks.clear();
        dt_faces.clear();
        dt_edges.clear();
        tasks.clear();
        next_tasks.clear();
        compact_points.clear();
        dt_local_faces.clear();
        point_remap.clear();
        pending_edges.clear();
        pending_points.clear();
        tet_regions.clear();
    }

    void reserve(std::size_t vertices, std::size_t triangles, std::size_t extra) {
        points.reserve(vertices + extra);
        vertex_order.reserve(vertices);
        edge_uses.reserve(triangles * 3U);
        triangle_info.reserve(triangles);
        triangle_component.reserve(triangles);
        components.reserve(triangles);
        component_triangle_ids.reserve(triangles);
        queue.reserve(tets.capacity());
        tets.reserve(triangles * 8U + 128U + extra);
        faces.reserve(tets.capacity() * 4U);
        input_faces.reserve(triangles);
        regions.reserve(triangles + 8U);
        face_marks.reserve(tets.capacity());
        temp_tris.reserve(triangles * 8U + 128U);
        scratch_bytes.reserve(vertices + triangles * 8U);
        dt_tets.reserve(vertices * 32U + 2048U + extra);
        dt_stack.reserve(dt_tets.capacity());
        dt_marks.reserve(dt_tets.capacity());
        dt_faces.reserve(dt_tets.capacity() * 4U);
        dt_edges.reserve(dt_tets.capacity() * 6U);
        tasks.reserve(triangles);
        next_tasks.reserve(triangles * 8U + 64U);
        compact_points.reserve(vertices + extra + triangles);
        dt_local_faces.reserve(dt_tets.capacity() * 4U);
        point_remap.reserve(vertices + extra + triangles);
        pending_edges.reserve(triangles * 3U + 64U);
        pending_points.reserve(extra + triangles);
        tet_regions.reserve(dt_tets.capacity());
    }
};

Workspace::Workspace()
    : impl(new Impl()) {}

Workspace::~Workspace() {
    delete impl;
}

Workspace::Workspace(Workspace&& other) noexcept
    : impl(other.impl) {
    other.impl = nullptr;
}

Workspace& Workspace::operator=(Workspace&& other) noexcept {
    if (this != &other) {
        delete impl;
        impl = other.impl;
        other.impl = nullptr;
    }
    return *this;
}

void Workspace::reserve(
    const SurfaceInput& input,
    Mesh& output,
    std::size_t extra_vertices) {
    if (impl == nullptr) {
        impl = new Impl();
    }
    const std::size_t vertices = input.vertices.size();
    const std::size_t triangles = input.triangles.size();
    impl->reserve(vertices, triangles, extra_vertices);
    output.vertices.reserve(vertices + extra_vertices + triangles);
    output.tetrahedra.reserve(triangles * 8U + 128U);
    output.face_links.reserve(output.tetrahedra.capacity() * 4U);
    output.constraint_patches.reserve(triangles * 4U + 64U);
    output.region_volumes.reserve(triangles + 8U);
}

void Workspace::reset() noexcept {
    if (impl != nullptr) {
        impl->clear();
    }
}

std::size_t Workspace::dynamic_allocations() const noexcept {
    return impl == nullptr ? 0U : static_cast<std::size_t>(impl->allocations);
}

namespace {

bool same_vec3(const Vec3& a, const Vec3& b) noexcept {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool lexicographic_float_less(double a, double b) noexcept {
    if (a < b) {
        return true;
    }
    if (a > b) {
        return false;
    }
    return false;
}

void component_bounds(
    const std::vector<Vec3, CountingAllocator<Vec3>>& points,
    const std::vector<Index, CountingAllocator<Index>>& triangle_ids,
    Index begin,
    Index end,
    const std::vector<TriangleInfo, CountingAllocator<TriangleInfo>>& triangles,
    ComponentInfo& component) noexcept {
    component.min = {
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
    };
    component.max = {
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
    };
    for (Index i = begin; i < end; ++i) {
        const Index triangle_id = triangle_ids[i];
        const TriangleInfo& tri = triangles[triangle_id];
        for (Index vertex : tri.v) {
            const Vec3& p = points[vertex];
            component.min[0] = std::min(component.min[0], p.x);
            component.min[1] = std::min(component.min[1], p.y);
            component.min[2] = std::min(component.min[2], p.z);
            component.max[0] = std::max(component.max[0], p.x);
            component.max[1] = std::max(component.max[1], p.y);
            component.max[2] = std::max(component.max[2], p.z);
        }
    }
}

double component_signed_volume(
    const std::vector<Vec3, CountingAllocator<Vec3>>& points,
    const std::vector<Index, CountingAllocator<Index>>& triangle_ids,
    Index begin,
    Index end,
    const std::vector<TriangleInfo, CountingAllocator<TriangleInfo>>& triangles) noexcept {
    double sum = 0.0;
    double correction = 0.0;
    for (Index i = begin; i < end; ++i) {
        const Index triangle_id = triangle_ids[i];
        const TriangleInfo& tri = triangles[triangle_id];
        const Vec3& a = points[tri.v[0]];
        const Vec3& b = points[tri.v[1]];
        const Vec3& c = points[tri.v[2]];
        const double term =
            (a.x * (b.y * c.z - b.z * c.y) +
             a.y * (b.z * c.x - b.x * c.z) +
             a.z * (b.x * c.y - b.y * c.x)) /
            6.0;
        const double adjusted = term - correction;
        const double next = sum + adjusted;
        correction = (next - sum) - adjusted;
        sum = next;
    }
    return sum;
}

bool point_in_triangle_2d(
    const Vec3& p,
    const Vec3& axis_a,
    const Vec3& axis_b,
    const Vec3& axis_c,
    double& l0,
    double& l1,
    double& l2) noexcept {
    const double v0x = axis_b.x - axis_a.x;
    const double v0y = axis_b.y - axis_a.y;
    const double v0z = axis_b.z - axis_a.z;
    const double v1x = axis_c.x - axis_a.x;
    const double v1y = axis_c.y - axis_a.y;
    const double v1z = axis_c.z - axis_a.z;
    const double v2x = p.x - axis_a.x;
    const double v2y = p.y - axis_a.y;
    const double v2z = p.z - axis_a.z;
    const double dot00 = v0x * v0x + v0y * v0y + v0z * v0z;
    const double dot01 = v0x * v1x + v0y * v1y + v0z * v1z;
    const double dot02 = v0x * v2x + v0y * v2y + v0z * v2z;
    const double dot11 = v1x * v1x + v1y * v1y + v1z * v1z;
    const double dot12 = v1x * v2x + v1y * v2y + v1z * v2z;
    const double inv = dot00 * dot11 - dot01 * dot01;
    if (inv == 0.0) {
        return false;
    }
    l1 = (dot11 * dot02 - dot01 * dot12) / inv;
    l2 = (dot00 * dot12 - dot01 * dot02) / inv;
    l0 = 1.0 - l1 - l2;
    const double tolerance = 2.0e-14;
    return l0 >= -tolerance && l1 >= -tolerance && l2 >= -tolerance;
}

bool point_inside_closed_component(
    const Vec3& query,
    const std::vector<Vec3, CountingAllocator<Vec3>>& points,
    const std::vector<Index, CountingAllocator<Index>>& triangle_ids,
    Index begin,
    Index end,
    const std::vector<TriangleInfo, CountingAllocator<TriangleInfo>>& triangles,
    bool& ambiguous) noexcept {
    static constexpr std::array<std::array<double, 3>, 4> directions{{
        {{0.3141592653589793, 0.2718281828459045, 0.5772156649015329}},
        {{-0.6180339887498949, 0.4142135623730950, 0.7320508075688772}},
        {{0.1234567890123457, -0.9876543210987654, 0.3333333333333333}},
        {{0.7071067811865475, 0.3333333333333333, -0.4142135623730950}},
    }};
    ambiguous = false;
    for (const auto& direction : directions) {
        const Vec3 dir{direction[0], direction[1], direction[2]};
        std::uint64_t crossings = 0;
        bool local_ambiguous = false;
        for (Index i = begin; i < end; ++i) {
            const Index triangle_id = triangle_ids[i];
            const TriangleInfo& tri = triangles[triangle_id];
            const Vec3& a = points[tri.v[0]];
            const Vec3& b = points[tri.v[1]];
            const Vec3& c = points[tri.v[2]];
            const double e1x = b.x - a.x;
            const double e1y = b.y - a.y;
            const double e1z = b.z - a.z;
            const double e2x = c.x - a.x;
            const double e2y = c.y - a.y;
            const double e2z = c.z - a.z;
            const double nx = e1y * e2z - e1z * e2y;
            const double ny = e1z * e2x - e1x * e2z;
            const double nz = e1x * e2y - e1y * e2x;
            const double denominator = nx * dir.x + ny * dir.y + nz * dir.z;
            if (denominator == 0.0) {
                continue;
            }
            const double t =
                (nx * (a.x - query.x) + ny * (a.y - query.y) +
                 nz * (a.z - query.z)) /
                denominator;
            if (!(t > 0.0) || !std::isfinite(t)) {
                continue;
            }
            const Vec3 hit{
                query.x + t * dir.x,
                query.y + t * dir.y,
                query.z + t * dir.z,
            };
            double l0 = 0.0;
            double l1 = 0.0;
            double l2 = 0.0;
            if (!point_in_triangle_2d(hit, a, b, c, l0, l1, l2)) {
                continue;
            }
            const double edge_tolerance = 1.0e-12;
            if (l0 < edge_tolerance || l1 < edge_tolerance || l2 < edge_tolerance) {
                local_ambiguous = true;
            }
            ++crossings;
        }
        if (!local_ambiguous) {
            return (crossings & 1U) != 0;
        }
    }
    ambiguous = true;
    return false;
}

bool validate_and_prepare(
    const SurfaceInput& input,
    Workspace::Impl& work,
    Status& failure) {
    if (input.vertices.empty() || input.triangles.empty()) {
        failure = Status::EmptyInput;
        return false;
    }
    for (const Vec3& p : input.vertices) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            failure = Status::NonFiniteCoordinate;
            return false;
        }
    }
    work.points.assign(input.vertices.begin(), input.vertices.end());
    work.vertex_order.resize(input.vertices.size());
    for (Index i = 0; i < input.vertices.size(); ++i) {
        work.vertex_order[i].index = i;
    }
    std::sort(
        work.vertex_order.begin(), work.vertex_order.end(),
        [&work](const VertexOrder& a, const VertexOrder& b) {
            const Vec3& pa = work.points[a.index];
            const Vec3& pb = work.points[b.index];
            if (lexicographic_float_less(pa.x, pb.x)) {
                return true;
            }
            if (lexicographic_float_less(pb.x, pa.x)) {
                return false;
            }
            if (lexicographic_float_less(pa.y, pb.y)) {
                return true;
            }
            if (lexicographic_float_less(pb.y, pa.y)) {
                return false;
            }
            return pa.z < pb.z;
        });
    for (std::size_t i = 1; i < work.vertex_order.size(); ++i) {
        const Vec3& a = work.points[work.vertex_order[i - 1].index];
        const Vec3& b = work.points[work.vertex_order[i].index];
        if (same_vec3(a, b)) {
            failure = Status::DuplicateVertex;
            return false;
        }
    }

    work.triangle_info.clear();
    work.edge_uses.clear();
    for (Index i = 0; i < input.triangles.size(); ++i) {
        const SurfaceTriangle& source = input.triangles[i];
        if (source.v0 >= input.vertices.size() ||
            source.v1 >= input.vertices.size() ||
            source.v2 >= input.vertices.size()) {
            failure = Status::IndexOutOfRange;
            return false;
        }
        if (source.v0 == source.v1 || source.v1 == source.v2 ||
            source.v2 == source.v0) {
            failure = Status::DegenerateTriangle;
            return false;
        }
        const Vec3& a = work.points[source.v0];
        const Vec3& b = work.points[source.v1];
        const Vec3& c = work.points[source.v2];
        const double cx = (b.y - a.y) * (c.z - a.z) - (b.z - a.z) * (c.y - a.y);
        const double cy = (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z);
        const double cz = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz)) {
            failure = Status::DegenerateGeometry;
            return false;
        }
        const bool area_nonzero =
            exact_orient2d(
                Vec3{a.x, a.y, 0.0}, Vec3{b.x, b.y, 0.0}, Vec3{c.x, c.y, 0.0}) != 0 ||
            exact_orient2d(
                Vec3{a.y, a.z, 0.0}, Vec3{b.y, b.z, 0.0}, Vec3{c.y, c.z, 0.0}) != 0 ||
            exact_orient2d(
                Vec3{a.z, a.x, 0.0}, Vec3{b.z, b.x, 0.0}, Vec3{c.z, c.x, 0.0}) != 0;
        if (!area_nonzero) {
            failure = Status::DegenerateTriangle;
            return false;
        }

        RegionId left = source.left_region;
        RegionId right = source.right_region;
        const RegionId outside = input.outside_region;
        if (left == kUnspecifiedRegion && right == kUnspecifiedRegion) {
            failure = Status::InvalidRegion;
            return false;
        }
        if (left == kUnspecifiedRegion) {
            left = (right == outside) ? RegionId(outside + 1) : outside;
        }
        if (right == kUnspecifiedRegion) {
            right = (left == outside) ? RegionId(outside + 1) : outside;
        }
        if (left == right) {
            failure = Status::InvalidRegion;
            return false;
        }
        work.triangle_info.push_back(
            TriangleInfo{{source.v0, source.v1, source.v2}, left, right, kInvalidIndex});
        const Index v[3] = {source.v0, source.v1, source.v2};
        for (int e = 0; e < 3; ++e) {
            const Index from = v[e];
            const Index to = v[(e + 1) % 3];
            const Index lo = std::min(from, to);
            const Index hi = std::max(from, to);
            work.edge_uses.push_back(
                EdgeUse{lo, hi, i, static_cast<std::uint8_t>(from < to ? 1U : 0U)});
        }
    }

    std::sort(
        work.edge_uses.begin(), work.edge_uses.end(),
        [](const EdgeUse& a, const EdgeUse& b) {
            return std::tie(a.lo, a.hi, a.forward, a.triangle) <
                   std::tie(b.lo, b.hi, b.forward, b.triangle);
        });
    work.triangle_component.assign(input.triangles.size(), kInvalidIndex);
    work.components.clear();
    work.component_triangle_ids.clear();
    work.queue.clear();
    Index next_component = 0;
    for (std::size_t i = 0; i < work.edge_uses.size();) {
        std::size_t j = i;
        while (j < work.edge_uses.size() &&
               work.edge_uses[i].lo == work.edge_uses[j].lo &&
               work.edge_uses[i].hi == work.edge_uses[j].hi) {
            ++j;
        }
        const std::size_t count = j - i;
        if (count == 1) {
            failure = Status::OpenBoundary;
            return false;
        }
        if (count != 2) {
            failure = Status::NonManifoldEdge;
            return false;
        }
        if (work.edge_uses[i].forward == work.edge_uses[i + 1].forward) {
            failure = Status::InconsistentOrientation;
            return false;
        }
        i = j;
    }

    for (Index seed = 0; seed < input.triangles.size(); ++seed) {
        if (work.triangle_component[seed] != kInvalidIndex) {
            continue;
        }
        ComponentInfo component;
        component.first_triangle = seed;
        component.triangle_begin =
            static_cast<std::uint32_t>(work.component_triangle_ids.size());
        work.queue.clear();
        work.queue.push_back(seed);
        work.triangle_component[seed] = next_component;
        std::uint32_t count = 0;
        for (std::size_t q = 0; q < work.queue.size(); ++q) {
            const Index tri = work.queue[q];
            ++count;
            work.component_triangle_ids.push_back(tri);
            const TriangleInfo& current = work.triangle_info[tri];
            for (std::size_t e = 0; e < 3; ++e) {
                const Index from = current.v[e];
                const Index to = current.v[(e + 1) % 3];
                const Index lo = std::min(from, to);
                const Index hi = std::max(from, to);
                auto first = std::lower_bound(
                    work.edge_uses.begin(), work.edge_uses.end(),
                    std::pair<Index, Index>{lo, hi},
                    [](const EdgeUse& use, const std::pair<Index, Index>& key) {
                        return use.lo < key.first ||
                               (use.lo == key.first && use.hi < key.second);
                    });
                const Index neighbor =
                    first->triangle == tri ? (first + 1)->triangle : first->triangle;
                if (work.triangle_component[neighbor] == kInvalidIndex) {
                    work.triangle_component[neighbor] = next_component;
                    work.queue.push_back(neighbor);
                }
            }
        }
        component.triangle_end =
            static_cast<std::uint32_t>(work.component_triangle_ids.size());
        component.triangle_count = count;
        work.components.push_back(component);
        ++next_component;
    }

    if (next_component == 0) {
        failure = Status::EmptyInput;
        return false;
    }
    return true;
}

std::array<unsigned char, 3> sorted_triangle(
    Index a, Index b, Index c) noexcept {
    std::array<unsigned char, 3> result{};
    const Index sorted[3] = {
        std::min(a, std::min(b, c)),
        std::max(std::min(a, b), std::min(std::max(a, b), c)),
        std::max(a, std::max(b, c)),
    };
    result[0] = static_cast<unsigned char>(0);
    (void)sorted;
    return result;
}

void sort_indices(Index& a, Index& b, Index& c) noexcept {
    if (a > b) {
        std::swap(a, b);
    }
    if (b > c) {
        std::swap(b, c);
        if (a > b) {
            std::swap(a, b);
        }
    }
}

std::uint8_t face_parity(Index a, Index b, Index c) noexcept {
    Index x = a;
    Index y = b;
    Index z = c;
    sort_indices(x, y, z);
    if ((a == x && b == y && c == z) ||
        (a == y && b == z && c == x) ||
        (a == z && b == x && c == y)) {
        return 0;
    }
    return 1;
}

std::array<Index, 3> outward_face(
    const std::array<Index, 4>& v, std::uint8_t local) noexcept {
    switch (local) {
    case 0:
        return {v[1], v[2], v[3]};
    case 1:
        return {v[0], v[3], v[2]};
    case 2:
        return {v[0], v[1], v[3]};
    default:
        return {v[0], v[2], v[1]};
    }
}

Vec3 add_points(const Vec3& a, const Vec3& b, double scale) noexcept {
    return Vec3{a.x + scale * b.x, a.y + scale * b.y, a.z + scale * b.z};
}

Vec3 average_points(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{0.5 * (a.x + b.x), 0.5 * (a.y + b.y), 0.5 * (a.z + b.z)};
}

bool component_candidate_ok(
    const Vec3& candidate,
    const SurfaceInput& input,
    const Workspace::Impl& work,
    const ComponentInfo& component,
    RegionId& region) noexcept {
    const Index begin = component.triangle_begin;
    const Index end = component.triangle_end;
    RegionId candidate_region = kUnspecifiedRegion;
    for (Index i = begin; i < end; ++i) {
        const Index triangle_id = work.component_triangle_ids[i];
        const TriangleInfo& tri = work.triangle_info[triangle_id];
        const Vec3& a = work.points[tri.v[0]];
        const Vec3& b = work.points[tri.v[1]];
        const Vec3& c = work.points[tri.v[2]];
        const int side = orient3d_sign(a, b, c, candidate);
        if (side == 0) {
            return false;
        }
        const RegionId face_region = side > 0 ? tri.left : tri.right;
        if (candidate_region == kUnspecifiedRegion) {
            candidate_region = face_region;
        } else if (candidate_region != face_region) {
            return false;
        }
    }
    if (candidate_region == input.outside_region ||
        candidate_region == kUnspecifiedRegion) {
        return false;
    }
    bool ambiguous = false;
    const bool inside = point_inside_closed_component(
        candidate, work.points, work.component_triangle_ids,
        begin, end, work.triangle_info, ambiguous);
    if (!inside || ambiguous) {
        return false;
    }
    region = candidate_region;
    return true;
}

bool append_star_component(
    Workspace::Impl& work,
    const ComponentInfo& component,
    RegionId region,
    const Vec3& center) {
    const Index center_index = static_cast<Index>(work.points.size());
    work.points.push_back(center);
    const Index begin = component.triangle_begin;
    const Index end = component.triangle_end;
    for (Index i = begin; i < end; ++i) {
        const Index triangle_id = work.component_triangle_ids[i];
        const TriangleInfo& tri = work.triangle_info[triangle_id];
        const Index a = tri.v[0];
        const Index b = tri.v[1];
        const Index c = tri.v[2];
        const int side = orient3d_sign(
            work.points[a], work.points[b], work.points[c], center);
        if (side == 0) {
            return false;
        }
        if (side > 0) {
            work.tets.push_back(TempTet{{a, b, c, center_index}, region});
        } else {
            work.tets.push_back(TempTet{{a, c, b, center_index}, region});
        }
    }
    return true;
}

bool try_star_mesh(
    const SurfaceInput& input,
    Workspace::Impl& work,
    Status& failure) {
    work.tets.clear();
    for (ComponentInfo& component : work.components) {
        component_bounds(
            work.points, work.component_triangle_ids,
            component.triangle_begin, component.triangle_end,
            work.triangle_info, component);
        component.signed_volume = component_signed_volume(
            work.points, work.component_triangle_ids,
            component.triangle_begin, component.triangle_end,
            work.triangle_info);
    }

    for (const ComponentInfo& component : work.components) {
        const Index begin = component.triangle_begin;
        const Index end = component.triangle_end;
        std::array<double, 3> candidate_min = component.min;
        std::array<double, 3> candidate_max = component.max;
        std::array<double, 3> candidate_extent{
            candidate_max[0] - candidate_min[0],
            candidate_max[1] - candidate_min[1],
            candidate_max[2] - candidate_min[2],
        };

        std::vector<Vec3> candidates;
        candidates.reserve(40);
        Vec3 vertex_sum{};
        Vec3 face_centroid_sum{};
        double signed_six_volume = 0.0;
        double centroid_weight = 0.0;
        std::vector<Index> component_vertices;
        component_vertices.reserve(end - begin);
        for (Index i = begin; i < end; ++i) {
            const TriangleInfo& tri = work.triangle_info[work.component_triangle_ids[i]];
            Vec3 centroid{};
            for (Index v : tri.v) {
                const Vec3& p = work.points[v];
                vertex_sum = add_points(vertex_sum, p, 1.0);
                centroid = add_points(centroid, p, 1.0 / 3.0);
                component_vertices.push_back(v);
            }
            face_centroid_sum = add_points(face_centroid_sum, centroid, 1.0);
            const Vec3& a = work.points[tri.v[0]];
            const Vec3& b = work.points[tri.v[1]];
            const Vec3& c = work.points[tri.v[2]];
            const double six =
                a.x * (b.y * c.z - b.z * c.y) +
                a.y * (b.z * c.x - b.x * c.z) +
                a.z * (b.x * c.y - b.y * c.x);
            signed_six_volume += six;
            centroid_weight += six;
            const Vec3 tet_centroid{
                (a.x + b.x + c.x) / 4.0,
                (a.y + b.y + c.y) / 4.0,
                (a.z + b.z + c.z) / 4.0,
            };
            (void)tet_centroid;
        }
        std::sort(component_vertices.begin(), component_vertices.end());
        component_vertices.erase(
            std::unique(component_vertices.begin(), component_vertices.end()),
            component_vertices.end());
        Vec3 vertex_centroid{
            vertex_sum.x / static_cast<double>(3U * (end - begin)),
            vertex_sum.y / static_cast<double>(3U * (end - begin)),
            vertex_sum.z / static_cast<double>(3U * (end - begin)),
        };
        candidates.push_back(vertex_centroid);
        candidates.push_back(Vec3{
            0.5 * (candidate_min[0] + candidate_max[0]),
            0.5 * (candidate_min[1] + candidate_max[1]),
            0.5 * (candidate_min[2] + candidate_max[2]),
        });
        candidates.push_back(Vec3{
            face_centroid_sum.x / static_cast<double>(end - begin),
            face_centroid_sum.y / static_cast<double>(end - begin),
            face_centroid_sum.z / static_cast<double>(end - begin),
        });
        // Axis samples cover narrow valid kernels without requiring an
        // arbitrary user seed.
        for (int ix = 0; ix < 3; ++ix) {
            for (int iy = 0; iy < 3; ++iy) {
                for (int iz = 0; iz < 3; ++iz) {
                    const double fx = 0.25 + 0.25 * static_cast<double>(ix);
                    const double fy = 0.25 + 0.25 * static_cast<double>(iy);
                    const double fz = 0.25 + 0.25 * static_cast<double>(iz);
                    candidates.push_back(Vec3{
                        candidate_min[0] + fx * candidate_extent[0],
                        candidate_min[1] + fy * candidate_extent[1],
                        candidate_min[2] + fz * candidate_extent[2],
                    });
                }
            }
        }
        (void)signed_six_volume;
        (void)centroid_weight;

        bool success = false;
        Vec3 chosen{};
        RegionId chosen_region = kUnspecifiedRegion;
        for (const Vec3& candidate : candidates) {
            RegionId region = kUnspecifiedRegion;
            if (component_candidate_ok(
                    candidate, input, work, component, region)) {
                chosen = candidate;
                chosen_region = region;
                success = true;
                break;
            }
        }
        if (!success) {
            failure = Status::ConstraintRecoveryFailed;
            return false;
        }
        if (!append_star_component(
                work, component, chosen_region, chosen)) {
            failure = Status::DegenerateGeometry;
            return false;
        }
    }
    return true;
}

bool append_positive_temp_tet(
    Workspace::Impl& work,
    Index a, Index b, Index c, Index d,
    RegionId region) noexcept {
    const int orientation = orient3d_sign(
        work.points[a], work.points[b], work.points[c], work.points[d]);
    if (orientation == 0) {
        return false;
    }
    if (orientation > 0) {
        work.tets.push_back(TempTet{{a, b, c, d}, region});
    } else {
        work.tets.push_back(TempTet{{a, c, b, d}, region});
    }
    return true;
}

bool component_candidate(
    const SurfaceInput& input,
    Workspace::Impl& work,
    const ComponentInfo& component,
    Vec3& center,
    RegionId& enclosed_region,
    bool& inside) noexcept {
    center = Vec3{
        0.5 * (component.min[0] + component.max[0]),
        0.5 * (component.min[1] + component.max[1]),
        0.5 * (component.min[2] + component.max[2]),
    };
    RegionId side_region = kUnspecifiedRegion;
    for (Index i = component.triangle_begin; i < component.triangle_end; ++i) {
        const TriangleInfo& tri =
            work.triangle_info[work.component_triangle_ids[i]];
        const int side = orient3d_sign(
            work.points[tri.v[0]], work.points[tri.v[1]],
            work.points[tri.v[2]], center);
        if (side == 0) {
            return false;
        }
        const RegionId face_region = side > 0 ? tri.left : tri.right;
        if (side_region == kUnspecifiedRegion) {
            side_region = face_region;
        } else if (side_region != face_region) {
            return false;
        }
    }
    bool ambiguous = false;
    inside = point_inside_closed_component(
        center, work.points, work.component_triangle_ids,
        component.triangle_begin, component.triangle_end,
        work.triangle_info, ambiguous);
    if (ambiguous) {
        return false;
    }
    enclosed_region = side_region;
    (void)input;
    return true;
}

bool directions_collinear(const Vec3& a, const Vec3& b) noexcept {
    const double cx = a.y * b.z - a.z * b.y;
    const double cy = a.z * b.x - a.x * b.z;
    const double cz = a.x * b.y - a.y * b.x;
    const double cross = std::fabs(cx) + std::fabs(cy) + std::fabs(cz);
    if (cross != 0.0 && !(cross <= 1.0e-13)) {
        return false;
    }
    return a.x * b.x + a.y * b.y + a.z * b.z > 0.0;
}

bool try_nested_shell_mesh(
    const SurfaceInput& input,
    Workspace::Impl& work,
    int variant,
    Status& failure) {
    work.points.assign(input.vertices.begin(), input.vertices.end());
    work.tets.clear();
    work.input_faces.clear();
    for (ComponentInfo& component : work.components) {
        component_bounds(
            work.points, work.component_triangle_ids,
            component.triangle_begin, component.triangle_end,
            work.triangle_info, component);
    }
    std::size_t cavity_count = 0;
    std::size_t cavity_component = kInvalidIndex;
    RegionId shell_region = kUnspecifiedRegion;
    for (std::size_t c = 0; c < work.components.size(); ++c) {
        Vec3 center{};
        RegionId region = kUnspecifiedRegion;
        bool inside = false;
        if (!component_candidate(
                input, work, work.components[c], center, region, inside)) {
            return false;
        }
        if (inside && region == input.outside_region) {
            ++cavity_count;
            cavity_component = c;
            const TriangleInfo& tri = work.triangle_info[
                work.component_triangle_ids[work.components[c].triangle_begin]];
            shell_region =
                tri.left == input.outside_region ? tri.right : tri.left;
        }
    }
#ifdef GSB_TETRA_TRACE
    std::fprintf(stderr, "shell: components=%zu cavities=%zu shell_region=%d\n",
                 work.components.size(), cavity_count,
                 static_cast<int>(shell_region));
#endif
    if (cavity_count != 1 || shell_region == kUnspecifiedRegion) {
        return false;
    }
    const ComponentInfo& cavity = work.components[cavity_component];
    const Vec3 cavity_center{
        0.5 * (cavity.min[0] + cavity.max[0]),
        0.5 * (cavity.min[1] + cavity.max[1]),
        0.5 * (cavity.min[2] + cavity.max[2]),
    };
    std::size_t solid_component = kInvalidIndex;
    for (std::size_t c = 0; c < work.components.size(); ++c) {
        if (c == cavity_component) {
            continue;
        }
        Vec3 center{};
        RegionId region = kUnspecifiedRegion;
        bool inside = false;
        if (!component_candidate(
                input, work, work.components[c], center, region, inside)) {
            continue;
        }
        if (inside && region == shell_region &&
            cavity.min[0] >= work.components[c].min[0] &&
            cavity.min[1] >= work.components[c].min[1] &&
            cavity.min[2] >= work.components[c].min[2] &&
            cavity.max[0] <= work.components[c].max[0] &&
            cavity.max[1] <= work.components[c].max[1] &&
            cavity.max[2] <= work.components[c].max[2]) {
            solid_component = c;
            break;
        }
    }
    if (solid_component == kInvalidIndex) {
#ifdef GSB_TETRA_TRACE
        std::fprintf(stderr, "shell: no solid component\n");
#endif
        return false;
    }
    const ComponentInfo& outer = work.components[solid_component];
    auto component_vertices = [&](const ComponentInfo& component,
                                  std::vector<Index>& out) {
        out.clear();
        for (Index i = component.triangle_begin; i < component.triangle_end; ++i) {
            const TriangleInfo& tri =
                work.triangle_info[work.component_triangle_ids[i]];
            for (Index v : tri.v) {
                out.push_back(v);
            }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
    };
    std::vector<Index> outer_vertices;
    std::vector<Index> cavity_vertices;
    component_vertices(outer, outer_vertices);
    component_vertices(cavity, cavity_vertices);
    if (outer_vertices.size() != cavity_vertices.size()) {
#ifdef GSB_TETRA_TRACE
        std::fprintf(stderr, "shell: vertex counts %zu/%zu\n",
                     outer_vertices.size(), cavity_vertices.size());
#endif
        return false;
    }
    std::vector<Index> mapping(work.points.size(), kInvalidIndex);
    std::vector<Index> inverse(work.points.size(), kInvalidIndex);
    for (Index ov : outer_vertices) {
        const Vec3 od{
            work.points[ov].x - cavity_center.x,
            work.points[ov].y - cavity_center.y,
            work.points[ov].z - cavity_center.z,
        };
        bool found = false;
        for (Index iv : cavity_vertices) {
            const Vec3 id{
                work.points[iv].x - cavity_center.x,
                work.points[iv].y - cavity_center.y,
                work.points[iv].z - cavity_center.z,
            };
            if (directions_collinear(od, id)) {
                mapping[ov] = iv;
                inverse[iv] = ov;
                found = true;
                break;
            }
        }
        if (!found) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(stderr, "shell: no direction match for outer %u\n",
                         static_cast<unsigned>(ov));
#endif
            return false;
        }
    }
    for (Index iv : cavity_vertices) {
        if (inverse[iv] == kInvalidIndex) {
            return false;
        }
    }
    work.input_faces.clear();
    for (Index i = 0; i < input.triangles.size(); ++i) {
        const TriangleInfo& tri = work.triangle_info[i];
        InputFaceRecord record{tri.v[0], tri.v[1], tri.v[2], i};
        sort_indices(record.a, record.b, record.c);
        work.input_faces.push_back(record);
    }
    std::sort(
        work.input_faces.begin(), work.input_faces.end(),
        [](const InputFaceRecord& a, const InputFaceRecord& b) {
            return std::tie(a.a, a.b, a.c) < std::tie(b.a, b.b, b.c);
        });
    std::size_t prism_count = 0;
    for (Index oi = outer.triangle_begin; oi < outer.triangle_end; ++oi) {
        const TriangleInfo& outer_tri =
            work.triangle_info[work.component_triangle_ids[oi]];
        const Index oa = outer_tri.v[0];
        const Index ob = outer_tri.v[1];
        const Index oc = outer_tri.v[2];
        const Index ia = mapping[oa];
        const Index ib = mapping[ob];
        const Index ic = mapping[oc];
        if (ia == kInvalidIndex || ib == kInvalidIndex || ic == kInvalidIndex) {
            return false;
        }
        Index ka = ia;
        Index kb = ib;
        Index kc = ic;
        sort_indices(ka, kb, kc);
        auto first = std::lower_bound(
            work.input_faces.begin(), work.input_faces.end(),
            std::tie(ka, kb, kc),
            [](const InputFaceRecord& rec,
               const std::tuple<Index, Index, Index>& k) {
                return std::tie(rec.a, rec.b, rec.c) < k;
            });
        if (first == work.input_faces.end() ||
            first->a != ka || first->b != kb || first->c != kc) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(stderr, "shell: no mapped inner face for outer tri %u\n",
                         static_cast<unsigned>(oi));
#endif
            return false;
        }
        const std::array<Index, 6> prism{oa, ob, oc, ia, ib, ic};
        const bool lower_rule = (variant % 2) == 0;
        auto quad_diagonal = [&](Index u0, Index u1, Index t0, Index t1)
            -> std::array<Index, 6> {
            std::array<Index, 6> quad{};
            if (lower_rule) {
                if (u0 < u1) {
                    quad = {u0, u1, t1, u0, t1, t0};
                } else {
                    quad = {u0, u1, t0, u1, t1, t0};
                }
            } else {
                if (u0 < u1) {
                    quad = {u0, u1, t0, u1, t1, t0};
                } else {
                    quad = {u0, u1, t1, u0, t1, t0};
                }
            }
            return quad;
        };
        std::array<std::array<Index, 3>, 8> required{};
        required[0] = {oa, ob, oc};
        required[1] = {ia, ib, ic};
        const std::array<Index, 6> q0 = quad_diagonal(oa, ob, ia, ib);
        const std::array<Index, 6> q1 = quad_diagonal(ob, oc, ib, ic);
        const std::array<Index, 6> q2 = quad_diagonal(oc, oa, ic, ia);
        required[2] = {q0[0], q0[1], q0[2]};
        required[3] = {q0[3], q0[4], q0[5]};
        required[4] = {q1[0], q1[1], q1[2]};
        required[5] = {q1[3], q1[4], q1[5]};
        required[6] = {q2[0], q2[1], q2[2]};
        required[7] = {q2[3], q2[4], q2[5]};
        for (auto& face : required) {
            sort_indices(face[0], face[1], face[2]);
        }

        std::array<std::array<Index, 4>, 15> candidates{};
        std::array<std::array<std::array<Index, 3>, 4>, 15> candidate_faces{};
        int candidate_count = 0;
        for (int i = 0; i < 6; ++i) {
            for (int j = i + 1; j < 6; ++j) {
                for (int k = j + 1; k < 6; ++k) {
                    for (int l = k + 1; l < 6; ++l) {
                        std::array<Index, 4> tet{
                            prism[static_cast<std::size_t>(i)],
                            prism[static_cast<std::size_t>(j)],
                            prism[static_cast<std::size_t>(k)],
                            prism[static_cast<std::size_t>(l)]};
                        const int orientation = orient3d_sign(
                            work.points[tet[0]], work.points[tet[1]],
                            work.points[tet[2]], work.points[tet[3]]);
                        if (orientation == 0) {
                            continue;
                        }
                        if (orientation < 0) {
                            std::swap(tet[1], tet[2]);
                        }
                        candidates[static_cast<std::size_t>(candidate_count)] = tet;
                        for (std::uint8_t f = 0; f < 4; ++f) {
                            const std::array<Index, 3> key = outward_face(tet, f);
                            candidate_faces[static_cast<std::size_t>(candidate_count)]
                                           [static_cast<std::size_t>(f)] = key;
                        }
                        ++candidate_count;
                    }
                }
            }
        }
        auto tet_volume = [&](const std::array<Index, 4>& tet) {
            const Vec3& a = work.points[tet[0]];
            const Vec3& b = work.points[tet[1]];
            const Vec3& c = work.points[tet[2]];
            const Vec3& d = work.points[tet[3]];
            return ((b.x - a.x) * ((c.y - a.y) * (d.z - a.z) -
                                   (c.z - a.z) * (d.y - a.y)) -
                    (b.y - a.y) * ((c.x - a.x) * (d.z - a.z) -
                                   (c.z - a.z) * (d.x - a.x)) +
                    (b.z - a.z) * ((c.x - a.x) * (d.y - a.y) -
                                   (c.y - a.y) * (d.x - a.x))) /
                   6.0;
        };
        double reference_volume = 0.0;
        reference_volume += std::fabs(tet_volume({oa, ob, oc, ic}));
        reference_volume += std::fabs(tet_volume({oa, ob, ib, ic}));
        reference_volume += std::fabs(tet_volume({oa, ia, ib, ic}));
        bool solved = false;
        for (int i = 0; i < candidate_count && !solved; ++i) {
            for (int j = i + 1; j < candidate_count && !solved; ++j) {
                for (int k = j + 1; k < candidate_count && !solved; ++k) {
                    std::array<std::array<Index, 3>, 12> all_faces{};
                    int face_count = 0;
                    for (int index : {i, j, k}) {
                        for (std::uint8_t f = 0; f < 4; ++f) {
                            all_faces[static_cast<std::size_t>(face_count++)] =
                                candidate_faces[static_cast<std::size_t>(index)]
                                               [static_cast<std::size_t>(f)];
                        }
                    }
                    bool boundary_ok = true;
                    for (const auto& req : required) {
                        int count = 0;
                        for (const auto& face : all_faces) {
                            std::array<Index, 3> sorted = face;
                            sort_indices(sorted[0], sorted[1], sorted[2]);
                            if (req[0] == sorted[0] && req[1] == sorted[1] &&
                                req[2] == sorted[2]) {
                                ++count;
                            }
                        }
                        if (count != 1) {
                            boundary_ok = false;
                            break;
                        }
                    }
                    if (!boundary_ok) {
                        continue;
                    }
                    for (const auto& face : all_faces) {
                        bool is_required = false;
                        std::array<Index, 3> sorted = face;
                        sort_indices(sorted[0], sorted[1], sorted[2]);
                        for (const auto& req : required) {
                            if (req[0] == sorted[0] && req[1] == sorted[1] &&
                                req[2] == sorted[2]) {
                                is_required = true;
                                break;
                            }
                        }
                        if (is_required) {
                            continue;
                        }
                        int count = 0;
                        std::uint8_t parity = face_parity(face[0], face[1], face[2]);
                        std::uint8_t other_parity = parity;
                        for (const auto& other : all_faces) {
                            std::array<Index, 3> sorted_other = other;
                            sort_indices(sorted_other[0], sorted_other[1],
                                         sorted_other[2]);
                            if (sorted[0] == sorted_other[0] &&
                                sorted[1] == sorted_other[1] &&
                                sorted[2] == sorted_other[2]) {
                                ++count;
                                other_parity =
                                    face_parity(other[0], other[1], other[2]);
                            }
                        }
                        if (count != 2 || parity == other_parity) {
                            boundary_ok = false;
                            break;
                        }
                    }
                    if (!boundary_ok) {
                        continue;
                    }
                    double volume = 0.0;
                    for (int index : {i, j, k}) {
                        volume += std::fabs(
                            tet_volume(candidates[static_cast<std::size_t>(index)]));
                    }
                    if (std::fabs(volume - reference_volume) >
                        1.0e-12 * std::max(1.0, reference_volume)) {
                        continue;
                    }
                    for (int index : {i, j, k}) {
                        work.tets.push_back(TempTet{
                            candidates[static_cast<std::size_t>(index)],
                            shell_region});
                    }
                    solved = true;
                }
            }
        }
        if (!solved) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(stderr,
                         "shell: no prism triangulation tri=%u variant=%d\n",
                         static_cast<unsigned>(oi), variant);
#endif
            return false;
        }
        ++prism_count;
    }
    (void)prism_count;
#ifdef GSB_TETRA_TRACE
    std::fprintf(stderr, "shell: made %zu prisms, %zu tets\n",
                 prism_count, work.tets.size());
#endif
    return true;
}

bool prepare_delaunay(
    const SurfaceInput& input,
    Workspace::Impl& work,
    Index& first_tet,
    Status& failure) {
    work.dt_tets.clear();
    work.dt_stack.clear();
    work.dt_marks.clear();
    work.dt_generation = 0;
    std::array<double, 3> minimum{
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
    };
    std::array<double, 3> maximum{
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
    };
    for (Index i = 0; i < input.vertices.size(); ++i) {
        const Vec3& p = work.points[i];
        minimum[0] = std::min(minimum[0], p.x);
        minimum[1] = std::min(minimum[1], p.y);
        minimum[2] = std::min(minimum[2], p.z);
        maximum[0] = std::max(maximum[0], p.x);
        maximum[1] = std::max(maximum[1], p.y);
        maximum[2] = std::max(maximum[2], p.z);
    }
    const double extent = std::max(
        maximum[0] - minimum[0],
        std::max(maximum[1] - minimum[1], maximum[2] - minimum[2]));
    if (!(extent > 0.0) || !std::isfinite(extent)) {
#ifdef GSB_TETRA_TRACE
        std::fprintf(stderr, "prepare_delaunay bad extent\n");
#endif
        failure = Status::DegenerateGeometry;
        return false;
    }
    const double center_x = std::midpoint(minimum[0], maximum[0]);
    const double center_y = std::midpoint(minimum[1], maximum[1]);
    const double center_z = std::midpoint(minimum[2], maximum[2]);
    double radius = extent * 8.0;
    if (!std::isfinite(radius)) {
        radius = extent * 4.0;
    }
    if (!std::isfinite(radius)) {
        failure = Status::CapacityExceeded;
        return false;
    }
    const std::array<Vec3, 4> super_points{{
        {center_x - radius, center_y - radius, center_z - radius},
        {center_x + radius, center_y - radius, center_z - radius},
        {center_x, center_y + radius, center_z - radius},
        {center_x, center_y, center_z + radius},
    }};
    for (const Vec3& p : super_points) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            failure = Status::CapacityExceeded;
            return false;
        }
    }
    const Index base = static_cast<Index>(work.points.size());
    for (const Vec3& p : super_points) {
        work.points.push_back(p);
    }
    const int orientation = orient3d_sign(
        work.points[base], work.points[base + 1],
        work.points[base + 2], work.points[base + 3]);
    if (orientation == 0) {
        failure = Status::DegenerateGeometry;
        return false;
    }
    DTTet tet{};
    tet.v = {base, base + 1, base + 2, base + 3};
    if (orientation < 0) {
        std::swap(tet.v[1], tet.v[2]);
    }
    tet.neighbor = {
        kInvalidIndex, kInvalidIndex, kInvalidIndex, kInvalidIndex};
    tet.alive = 1;
    work.dt_tets.push_back(tet);
    work.dt_marks.push_back(0);
    first_tet = 0;
    return true;
}

std::uint32_t next_generation(Workspace::Impl& work) noexcept {
    ++work.dt_generation;
    if (work.dt_generation == 0) {
        std::fill(work.dt_marks.begin(), work.dt_marks.end(), 0);
        work.dt_generation = 1;
    }
    return work.dt_generation;
}

bool tet_contains_edge(
    const DTTet& tet, Index a, Index b) noexcept {
    return (tet.v[0] == a || tet.v[1] == a || tet.v[2] == a || tet.v[3] == a) &&
           (tet.v[0] == b || tet.v[1] == b || tet.v[2] == b || tet.v[3] == b);
}

bool find_local_face(
    const DTTet& tet,
    const std::array<Index, 3>& face,
    std::uint8_t& local) noexcept {
    for (std::uint8_t candidate = 0; candidate < 4; ++candidate) {
        std::array<Index, 3> other = outward_face(tet.v, candidate);
        Index a = face[0];
        Index b = face[1];
        Index c = face[2];
        sort_indices(a, b, c);
        sort_indices(other[0], other[1], other[2]);
        if (a == other[0] && b == other[1] && c == other[2]) {
            local = candidate;
            return true;
        }
    }
    return false;
}

struct PointLocation {
    Index tet = kInvalidIndex;
    std::uint8_t zero_faces = 0;
};

PointLocation locate_point(
    Workspace::Impl& work, Index point, Index start) noexcept {
    PointLocation result{start, 0};
    if (start >= work.dt_tets.size() || work.dt_tets[start].alive == 0) {
        result.tet = kInvalidIndex;
    }
    std::uint64_t steps = 0;
    const std::uint64_t limit =
        static_cast<std::uint64_t>(work.dt_tets.size()) * 8U + 32U;
    while (result.tet != kInvalidIndex && steps++ < limit) {
        const DTTet& tet = work.dt_tets[result.tet];
        bool moved = false;
        std::uint8_t zeros = 0;
        for (std::uint8_t local = 0; local < 4; ++local) {
            const std::array<Index, 3> face = outward_face(tet.v, local);
            const int side = orient3d_sign(
                work.points[face[0]], work.points[face[1]],
                work.points[face[2]], work.points[point]);
            if (side > 0) {
                const Index next = tet.neighbor[local];
                if (next == kInvalidIndex || !work.dt_tets[next].alive) {
                    result.tet = kInvalidIndex;
                    return result;
                }
                result.tet = next;
                moved = true;
                break;
            }
            if (side == 0) {
                zeros = static_cast<std::uint8_t>(zeros | (1U << local));
            }
        }
        if (!moved) {
            result.zero_faces = zeros;
            return result;
        }
    }
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        const DTTet& tet = work.dt_tets[i];
        if (tet.alive == 0) {
            continue;
        }
        std::uint8_t zeros = 0;
        bool contained = true;
        for (std::uint8_t local = 0; local < 4; ++local) {
            const std::array<Index, 3> face = outward_face(tet.v, local);
            const int side = orient3d_sign(
                work.points[face[0]], work.points[face[1]],
                work.points[face[2]], work.points[point]);
            if (side > 0) {
                contained = false;
                break;
            }
            if (side == 0) {
                zeros = static_cast<std::uint8_t>(zeros | (1U << local));
            }
        }
        if (contained) {
            return PointLocation{i, zeros};
        }
    }
    return PointLocation{kInvalidIndex, 0};
}

bool retriangulate_cavity(
    Workspace::Impl& work,
    std::uint32_t generation,
    Index apex,
    Index& first_new) noexcept {
    for (;;) {
        work.dt_faces.clear();
        for (Index tet_index : work.dt_stack) {
            const DTTet& tet = work.dt_tets[tet_index];
            for (std::uint8_t local = 0; local < 4; ++local) {
                const Index neighbor = tet.neighbor[local];
                if (neighbor != kInvalidIndex &&
                    work.dt_marks[neighbor] == generation) {
                    continue;
                }
                const std::array<Index, 3> face = outward_face(tet.v, local);
                std::uint8_t neighbor_local = 0;
                if (neighbor == kInvalidIndex) {
                    work.dt_faces.push_back(
                        DFaceRecord{face[0], face[1], face[2], neighbor, 0});
                } else if (find_local_face(
                               work.dt_tets[neighbor], face, neighbor_local)) {
                    work.dt_faces.push_back(
                        DFaceRecord{
                            face[0], face[1], face[2], neighbor, neighbor_local});
                } else {
                    return false;
                }
            }
        }
        bool expanded = false;
        for (const DFaceRecord& boundary : work.dt_faces) {
            const std::array<Index, 4> candidate{
                boundary.a, boundary.c, boundary.b, apex};
            const int orientation = orient3d_sign(
                work.points[candidate[0]], work.points[candidate[1]],
                work.points[candidate[2]], work.points[candidate[3]]);
            if (orientation > 0) {
                continue;
            }
#ifdef GSB_TETRA_TRACE
            std::fprintf(
                stderr, "  expand face (%u,%u,%u) apex=%u orient=%d cavity=%zu\n",
                static_cast<unsigned>(boundary.a),
                static_cast<unsigned>(boundary.b),
                static_cast<unsigned>(boundary.c),
                static_cast<unsigned>(apex), orientation,
                work.dt_stack.size());
#endif
            if (boundary.tet == kInvalidIndex ||
                work.dt_tets[boundary.tet].alive == 0) {
                return false;
            }
            if (work.dt_marks[boundary.tet] != generation) {
                work.dt_marks[boundary.tet] = generation;
                work.dt_stack.push_back(boundary.tet);
                expanded = true;
                break;
            }
        }
        if (!expanded) {
            break;
        }
    }
    work.dt_local_faces.clear();
    for (Index tet_index : work.dt_stack) {
        work.dt_tets[tet_index].alive = 0;
    }
    first_new = static_cast<Index>(work.dt_tets.size());
#ifdef GSB_TETRA_TRACE
    std::fprintf(stderr, "retriangulate cavity=%zu boundary=%zu first=%u\n",
                 work.dt_stack.size(), work.dt_faces.size(),
                 static_cast<unsigned>(first_new));
#endif
    for (const DFaceRecord& boundary : work.dt_faces) {
        const std::array<Index, 4> candidate{
            boundary.a, boundary.c, boundary.b, apex};
        const int orientation = orient3d_sign(
            work.points[candidate[0]], work.points[candidate[1]],
            work.points[candidate[2]], work.points[candidate[3]]);
        if (orientation <= 0) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(
                stderr,
                "bad cavity face (%u,%u,%u) apex=%u orientation=%d zero=%d\n",
                static_cast<unsigned>(boundary.a),
                static_cast<unsigned>(boundary.b),
                static_cast<unsigned>(boundary.c),
                static_cast<unsigned>(apex), orientation,
                orient3d_sign(
                    work.points[boundary.a], work.points[boundary.b],
                    work.points[boundary.c], work.points[apex]) == 0);
#endif
            return false;
        }
        DTTet tet{};
        tet.v = candidate;
        tet.neighbor = {
            kInvalidIndex, kInvalidIndex, kInvalidIndex, boundary.tet};
        tet.alive = 1;
        const Index index = static_cast<Index>(work.dt_tets.size());
        work.dt_tets.push_back(tet);
        work.dt_marks.push_back(0);
        if (boundary.tet != kInvalidIndex) {
            work.dt_tets[boundary.tet].neighbor[boundary.local] = index;
        }
        for (std::uint8_t local = 0; local < 3; ++local) {
            const std::array<Index, 3> face =
                outward_face(work.dt_tets[index].v, local);
            work.dt_local_faces.push_back(
                DFaceRecord{face[0], face[1], face[2], index, local});
        }
    }
    for (DFaceRecord& face : work.dt_local_faces) {
        sort_indices(face.a, face.b, face.c);
    }
    std::sort(
        work.dt_local_faces.begin(), work.dt_local_faces.end(),
        [](const DFaceRecord& a, const DFaceRecord& b) {
            return std::tie(a.a, a.b, a.c, a.tet, a.local) <
                   std::tie(b.a, b.b, b.c, b.tet, b.local);
        });
    for (std::size_t i = 0; i < work.dt_local_faces.size();) {
        std::size_t j = i + 1;
        while (j < work.dt_local_faces.size() &&
               work.dt_local_faces[i].a == work.dt_local_faces[j].a &&
               work.dt_local_faces[i].b == work.dt_local_faces[j].b &&
               work.dt_local_faces[i].c == work.dt_local_faces[j].c) {
            ++j;
        }
        if (j - i != 2) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(stderr, "unpaired local face group=%zu\n", j - i);
#endif
            return false;
        }
        const DFaceRecord& a = work.dt_local_faces[i];
        const DFaceRecord& b = work.dt_local_faces[i + 1];
        const std::array<Index, 3> oa =
            outward_face(work.dt_tets[a.tet].v, a.local);
        const std::array<Index, 3> ob =
            outward_face(work.dt_tets[b.tet].v, b.local);
        if (face_parity(oa[0], oa[1], oa[2]) ==
            face_parity(ob[0], ob[1], ob[2])) {
            return false;
        }
        work.dt_tets[a.tet].neighbor[a.local] = b.tet;
        work.dt_tets[b.tet].neighbor[b.local] = a.tet;
        i = j;
    }
    return first_new < work.dt_tets.size();
}

bool insert_delaunay_point(
    Workspace::Impl& work, Index point, Index& last_tet) noexcept {
    if (work.dt_tets.empty()) {
        return false;
    }
    PointLocation location = locate_point(work, point, last_tet);
    if (location.tet == kInvalidIndex) {
#ifdef GSB_TETRA_TRACE
        std::fprintf(stderr,
                     "locate failed point=%u start=%u coord=(%.17g,%.17g,%.17g) alive=%zu\n",
                     static_cast<unsigned>(point),
                     static_cast<unsigned>(last_tet),
                     work.points[point].x, work.points[point].y,
                     work.points[point].z, work.dt_tets.size());
#endif
        return false;
    }
#ifdef GSB_TETRA_TRACE
    std::fprintf(stderr, "insert point=%u loc=%u zeros=%u\n",
                 static_cast<unsigned>(point),
                 static_cast<unsigned>(location.tet),
                 static_cast<unsigned>(location.zero_faces));
    {
        const DTTet& t = work.dt_tets[location.tet];
        std::fprintf(stderr, "  loc tet v=(%u,%u,%u,%u)\n",
                     static_cast<unsigned>(t.v[0]),
                     static_cast<unsigned>(t.v[1]),
                     static_cast<unsigned>(t.v[2]),
                     static_cast<unsigned>(t.v[3]));
    }
#endif
    work.dt_stack.clear();
    const std::uint32_t generation = next_generation(work);
    if (location.zero_faces == 0) {
        work.dt_stack.push_back(location.tet);
        work.dt_marks[location.tet] = generation;
    } else {
        const std::uint8_t zero_count =
            static_cast<std::uint8_t>(std::popcount(location.zero_faces));
        if (zero_count == 1) {
            std::uint8_t local = 0;
            while (local < 4 &&
                   (location.zero_faces & (1U << local)) == 0) {
                ++local;
            }
            const Index neighbor =
                work.dt_tets[location.tet].neighbor[local];
            if (neighbor == kInvalidIndex ||
                work.dt_tets[neighbor].alive == 0) {
                return false;
            }
            work.dt_stack.push_back(location.tet);
            work.dt_stack.push_back(neighbor);
            work.dt_marks[location.tet] = generation;
            work.dt_marks[neighbor] = generation;
        } else {
            std::array<Index, 3> first_face{};
            bool first_set = false;
            for (std::uint8_t local = 0; local < 4; ++local) {
                if ((location.zero_faces & (1U << local)) == 0) {
                    continue;
                }
                if (!first_set) {
                    first_face = outward_face(work.dt_tets[location.tet].v, local);
                    first_set = true;
                }
            }
            std::array<Index, 3> common{
                kInvalidIndex, kInvalidIndex, kInvalidIndex};
            int common_count = 0;
            for (Index vertex : first_face) {
                bool in_all = true;
                for (std::uint8_t local = 0; local < 4; ++local) {
                    if ((location.zero_faces & (1U << local)) == 0) {
                        continue;
                    }
                    const std::array<Index, 3> face =
                        outward_face(work.dt_tets[location.tet].v, local);
                    if (face[0] != vertex && face[1] != vertex && face[2] != vertex) {
                        in_all = false;
                        break;
                    }
                }
                if (in_all && common_count < 3) {
                    common[static_cast<std::size_t>(common_count)] = vertex;
                    ++common_count;
                }
            }
            const Index common_a = common[0];
            const Index common_b =
                common_count > 1 ? common[1] : kInvalidIndex;
            if (common_a == kInvalidIndex || common_b == kInvalidIndex) {
                return false;
            }
            work.dt_stack.push_back(location.tet);
            work.dt_marks[location.tet] = generation;
            for (std::size_t q = 0; q < work.dt_stack.size(); ++q) {
                const Index current = work.dt_stack[q];
                const DTTet& tet = work.dt_tets[current];
                for (std::uint8_t local = 0; local < 4; ++local) {
                    const Index neighbor = tet.neighbor[local];
                    if (neighbor == kInvalidIndex ||
                        work.dt_marks[neighbor] == generation ||
                        work.dt_tets[neighbor].alive == 0) {
                        continue;
                    }
                    if (tet_contains_edge(work.dt_tets[neighbor], common_a, common_b)) {
                        work.dt_marks[neighbor] = generation;
                        work.dt_stack.push_back(neighbor);
                    }
                }
            }
        }
    }
    Index first_new = kInvalidIndex;
    if (!retriangulate_cavity(work, generation, point, first_new)) {
#ifdef GSB_TETRA_TRACE
        std::fprintf(stderr, "retriangulate failed point=%u\n",
                     static_cast<unsigned>(point));
#endif
        return false;
    }
#ifdef GSB_TETRA_TRACE
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        const DTTet& tet = work.dt_tets[i];
        if (!tet.alive) {
            continue;
        }
        for (std::uint8_t local = 0; local < 4; ++local) {
            const Index neighbor = tet.neighbor[local];
            if (neighbor == kInvalidIndex) {
                continue;
            }
            const std::array<Index, 3> face = outward_face(tet.v, local);
            bool reciprocal = false;
            for (std::uint8_t nl = 0; nl < 4; ++nl) {
                if (work.dt_tets[neighbor].neighbor[nl] == i) {
                    const std::array<Index, 3> other =
                        outward_face(work.dt_tets[neighbor].v, nl);
                    Index a = face[0], b = face[1], c = face[2];
                    Index d = other[0], e = other[1], f = other[2];
                    sort_indices(a, b, c);
                    sort_indices(d, e, f);
                    if (a == d && b == e && c == f) {
                        reciprocal = true;
                    }
                }
            }
            if (!reciprocal) {
                std::fprintf(stderr,
                             "adjacency mismatch tet=%u v=(%u,%u,%u,%u) local=%u neighbor=%u nv=(%u,%u,%u,%u)\n",
                             static_cast<unsigned>(i),
                             static_cast<unsigned>(tet.v[0]),
                             static_cast<unsigned>(tet.v[1]),
                             static_cast<unsigned>(tet.v[2]),
                             static_cast<unsigned>(tet.v[3]),
                             static_cast<unsigned>(local),
                             static_cast<unsigned>(neighbor),
                             static_cast<unsigned>(work.dt_tets[neighbor].v[0]),
                             static_cast<unsigned>(work.dt_tets[neighbor].v[1]),
                             static_cast<unsigned>(work.dt_tets[neighbor].v[2]),
                             static_cast<unsigned>(work.dt_tets[neighbor].v[3]));
            }
        }
    }
#endif
    last_tet = first_new;
    return true;
}

bool build_face_index(Workspace::Impl& work, Status& failure) {
    work.dt_faces.clear();
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        const DTTet& tet = work.dt_tets[i];
        if (tet.alive == 0) {
            continue;
        }
        for (std::uint8_t local = 0; local < 4; ++local) {
            const std::array<Index, 3> face = outward_face(tet.v, local);
            work.dt_faces.push_back(
                DFaceRecord{face[0], face[1], face[2], i, local});
        }
    }
    for (DFaceRecord& face : work.dt_faces) {
        sort_indices(face.a, face.b, face.c);
    }
    std::sort(
        work.dt_faces.begin(), work.dt_faces.end(),
        [](const DFaceRecord& a, const DFaceRecord& b) {
            return std::tie(a.a, a.b, a.c, a.tet, a.local) <
                   std::tie(b.a, b.b, b.c, b.tet, b.local);
        });
    for (std::size_t i = 0; i < work.dt_faces.size();) {
        std::size_t j = i + 1;
        while (j < work.dt_faces.size() &&
               work.dt_faces[i].a == work.dt_faces[j].a &&
               work.dt_faces[i].b == work.dt_faces[j].b &&
               work.dt_faces[i].c == work.dt_faces[j].c) {
            ++j;
        }
        if (j - i > 2) {
            failure = Status::TopologyFailure;
            return false;
        }
        i = j;
    }
    return true;
}

bool build_edge_index(Workspace::Impl& work) {
    work.dt_edges.clear();
    work.dt_edges.reserve(work.dt_tets.size() * 6U);
    for (const DTTet& tet : work.dt_tets) {
        if (tet.alive == 0) {
            continue;
        }
        for (std::uint8_t i = 0; i < 4; ++i) {
            for (std::uint8_t j = 0; j < i; ++j) {
                const Index a = tet.v[i];
                const Index b = tet.v[j];
                work.dt_edges.push_back(EdgeRecord{std::min(a, b), std::max(a, b)});
            }
        }
    }
    std::sort(
        work.dt_edges.begin(), work.dt_edges.end(),
        [](const EdgeRecord& a, const EdgeRecord& b) {
            return std::tie(a.lo, a.hi) < std::tie(b.lo, b.hi);
        });
    work.dt_edges.erase(
        std::unique(
            work.dt_edges.begin(), work.dt_edges.end(),
            [](const EdgeRecord& a, const EdgeRecord& b) {
                return a.lo == b.lo && a.hi == b.hi;
            }),
        work.dt_edges.end());
    return true;
}

bool face_exists(
    const Workspace::Impl& work, Index a, Index b, Index c) noexcept {
    Index x = a;
    Index y = b;
    Index z = c;
    sort_indices(x, y, z);
    auto first = std::lower_bound(
        work.dt_faces.begin(), work.dt_faces.end(),
        std::tie(x, y, z),
        [](const DFaceRecord& face, const std::tuple<Index, Index, Index>& key) {
            return std::tie(face.a, face.b, face.c) < key;
        });
    return first != work.dt_faces.end() &&
           first->a == x && first->b == y && first->c == z;
}

bool edge_exists(
    const Workspace::Impl& work, Index a, Index b) noexcept {
    const Index lo = std::min(a, b);
    const Index hi = std::max(a, b);
    auto first = std::lower_bound(
        work.dt_edges.begin(), work.dt_edges.end(),
        std::pair<Index, Index>{lo, hi},
        [](const EdgeRecord& edge, const std::pair<Index, Index>& key) {
            return edge.lo < key.first ||
                   (edge.lo == key.first && edge.hi < key.second);
        });
    return first != work.dt_edges.end() &&
           first->lo == lo && first->hi == hi;
}

bool find_or_add_point(
    Workspace::Impl& work,
    const Vec3& point,
    Index& index,
    std::size_t max_points,
    Status& failure,
    Index& last_tet) {
    for (Index i = 0; i < work.points.size(); ++i) {
        if (same_vec3(work.points[i], point)) {
            index = i;
            return true;
        }
    }
    if (work.points.size() >= max_points) {
        failure = Status::CapacityExceeded;
        return false;
    }
    index = static_cast<Index>(work.points.size());
    work.points.push_back(point);
    if (!insert_delaunay_point(work, index, last_tet)) {
        failure = Status::ConstraintRecoveryFailed;
        return false;
    }
    return true;
}

bool edge_in_task(
    const ConstraintTask& task, Index a, Index b) noexcept {
    for (std::uint8_t i = 0; i < 3; ++i) {
        const Index x = task.v[i];
        const Index y = task.v[(i + 1) % 3];
        if ((x == a && y == b) || (x == b && y == a)) {
            return true;
        }
    }
    return false;
}

void split_task_at_edge(
    const ConstraintTask& task,
    Index a,
    Index b,
    Index midpoint,
    Workspace::Impl& work) noexcept {
    for (std::uint8_t i = 0; i < 3; ++i) {
        const Index x = task.v[i];
        const Index y = task.v[(i + 1) % 3];
        const Index z = task.v[(i + 2) % 3];
        if ((x == a && y == b) || (x == b && y == a)) {
            work.next_tasks.push_back(
                ConstraintTask{{x, midpoint, z}, task.input_triangle});
            work.next_tasks.push_back(
                ConstraintTask{{midpoint, y, z}, task.input_triangle});
            return;
        }
    }
    work.next_tasks.push_back(task);
}

bool recover_constraints(
    const SurfaceInput& input,
    Workspace::Impl& work,
    const BuildOptions& options,
    Index& last_tet,
    Status& failure) {
    const std::size_t input_vertex_count = input.vertices.size();
    const Index super_base = static_cast<Index>(input_vertex_count);
    work.tasks.clear();
    for (Index i = 0; i < input.triangles.size(); ++i) {
        const TriangleInfo& tri = work.triangle_info[i];
        work.tasks.push_back(ConstraintTask{tri.v, i});
    }
    for (std::size_t round = 0; round < options.max_recovery_rounds; ++round) {
        if (!build_face_index(work, failure)) {
            return false;
        }
        if (!build_edge_index(work)) {
            return false;
        }
        bool all_covered = true;
        bool missing_edge = false;
        bool missing_face = false;
        EdgeRecord first_missing_edge{};
        ConstraintTask first_missing_face{};
        std::size_t missing_face_task_index = 0;
        for (std::size_t t = 0; t < work.tasks.size(); ++t) {
            const ConstraintTask& task = work.tasks[t];
            if (face_exists(work, task.v[0], task.v[1], task.v[2])) {
                continue;
            }
            all_covered = false;
            bool edge_missing = false;
            for (std::uint8_t e = 0; e < 3 && !edge_missing; ++e) {
                const Index a = task.v[e];
                const Index b = task.v[(e + 1) % 3];
                if (!edge_exists(work, a, b)) {
                    first_missing_edge =
                        EdgeRecord{std::min(a, b), std::max(a, b)};
                    edge_missing = true;
                    missing_edge = true;
                }
            }
            if (!edge_missing) {
                missing_face = true;
                first_missing_face = task;
                missing_face_task_index = t;
                break;
            }
            if (missing_edge) {
                break;
            }
        }
        if (all_covered) {
            return true;
        }
        if (missing_edge) {
            Index point_index = kInvalidIndex;
            const Index a = first_missing_edge.lo;
            const Index b = first_missing_edge.hi;
            const Vec3 midpoint = average_points(work.points[a], work.points[b]);
            if (!find_or_add_point(
                    work, midpoint, point_index, options.max_steiner_points,
                    failure, last_tet)) {
                return false;
            }
#ifdef GSB_TETRA_TRACE
            std::fprintf(
                stderr, "round %zu edge (%u,%u) point=%u tasks=%zu\n",
                round, static_cast<unsigned>(a), static_cast<unsigned>(b),
                static_cast<unsigned>(point_index),
                work.tasks.size());
#endif
            work.next_tasks.clear();
            for (const ConstraintTask& task : work.tasks) {
                if (edge_in_task(task, a, b)) {
                    split_task_at_edge(task, a, b, point_index, work);
                } else {
                    work.next_tasks.push_back(task);
                }
            }
            work.tasks.swap(work.next_tasks);
            work.next_tasks.clear();
            continue;
        }
        if (missing_face) {
            const Index a = first_missing_face.v[0];
            const Index b = first_missing_face.v[1];
            const Index c = first_missing_face.v[2];
            const Vec3 centroid{
                (work.points[a].x + work.points[b].x + work.points[c].x) / 3.0,
                (work.points[a].y + work.points[b].y + work.points[c].y) / 3.0,
                (work.points[a].z + work.points[b].z + work.points[c].z) / 3.0,
            };
            Index centroid_index = kInvalidIndex;
            if (!find_or_add_point(
                    work, centroid, centroid_index, options.max_steiner_points,
                    failure, last_tet)) {
                return false;
            }
#ifdef GSB_TETRA_TRACE
            std::fprintf(
                stderr, "round %zu face (%u,%u,%u) point=%u tasks=%zu\n",
                round, static_cast<unsigned>(a), static_cast<unsigned>(b),
                static_cast<unsigned>(c),
                static_cast<unsigned>(centroid_index),
                work.tasks.size());
#endif
            work.next_tasks.clear();
            for (std::size_t t = 0; t < work.tasks.size(); ++t) {
                const ConstraintTask& task = work.tasks[t];
                if (t == missing_face_task_index) {
                    work.next_tasks.push_back(
                        ConstraintTask{{a, b, centroid_index}, task.input_triangle});
                    work.next_tasks.push_back(
                        ConstraintTask{{b, c, centroid_index}, task.input_triangle});
                    work.next_tasks.push_back(
                        ConstraintTask{{c, a, centroid_index}, task.input_triangle});
                } else {
                    work.next_tasks.push_back(task);
                }
            }
            work.tasks.swap(work.next_tasks);
            work.next_tasks.clear();
            (void)super_base;
            continue;
        }
        failure = Status::ConstraintRecoveryFailed;
        return false;
    }
    failure = Status::ConstraintRecoveryFailed;
    return false;
}

bool is_constraint_face(
    const Workspace::Impl& work, Index a, Index b, Index c) noexcept {
    Index x = a;
    Index y = b;
    Index z = c;
    sort_indices(x, y, z);
    auto first = std::lower_bound(
        work.input_faces.begin(), work.input_faces.end(),
        std::tie(x, y, z),
        [](const InputFaceRecord& face, const std::tuple<Index, Index, Index>& key) {
            return std::tie(face.a, face.b, face.c) < key;
        });
    return first != work.input_faces.end() &&
           first->a == x && first->b == y && first->c == z;
}

bool other_face_tet(
    const Workspace::Impl& work,
    Index tet,
    std::uint8_t local,
    Index& other) noexcept {
    const std::array<Index, 3> face =
        outward_face(work.dt_tets[tet].v, local);
    Index a = face[0];
    Index b = face[1];
    Index c = face[2];
    sort_indices(a, b, c);
    auto first = std::lower_bound(
        work.dt_faces.begin(), work.dt_faces.end(),
        std::tie(a, b, c),
        [](const DFaceRecord& rec, const std::tuple<Index, Index, Index>& key) {
            return std::tie(rec.a, rec.b, rec.c) < key;
        });
    for (auto it = first; it != work.dt_faces.end() &&
                          it->a == a && it->b == b && it->c == c; ++it) {
        if (it->tet != tet) {
            other = it->tet;
            return true;
        }
    }
    other = kInvalidIndex;
    return false;
}

void flood_region(
    Workspace::Impl& work,
    Index seed,
    RegionId region) {
    work.queue.clear();
    work.queue.push_back(seed);
    for (std::size_t q = 0; q < work.queue.size(); ++q) {
        const Index tet_index = work.queue[q];
        const DTTet& tet = work.dt_tets[tet_index];
        for (std::uint8_t local = 0; local < 4; ++local) {
            const std::array<Index, 3> face = outward_face(tet.v, local);
            if (is_constraint_face(work, face[0], face[1], face[2])) {
                continue;
            }
            Index other = kInvalidIndex;
            if (!other_face_tet(work, tet_index, local, other)) {
                continue;
            }
            if (work.tet_regions[other] == kUnspecifiedRegion) {
                work.tet_regions[other] = region;
                work.queue.push_back(other);
            }
        }
    }
}

bool classify_and_compact(
    const SurfaceInput& input,
    Workspace::Impl& work,
    const BuildOptions& options,
    Status& failure) {
    const Index input_vertex_count = static_cast<Index>(input.vertices.size());
    const Index super_base = input_vertex_count;
    work.tet_regions.assign(work.dt_tets.size(), kUnspecifiedRegion);
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        const DTTet& tet = work.dt_tets[i];
        if (tet.alive == 0) {
            continue;
        }
        const bool super_tet =
            (tet.v[0] >= super_base && tet.v[0] < super_base + 4) ||
            (tet.v[1] >= super_base && tet.v[1] < super_base + 4) ||
            (tet.v[2] >= super_base && tet.v[2] < super_base + 4) ||
            (tet.v[3] >= super_base && tet.v[3] < super_base + 4);
        if (super_tet && work.tet_regions[i] == kUnspecifiedRegion) {
            work.tet_regions[i] = input.outside_region;
            flood_region(work, i, input.outside_region);
        }
    }
    for (const ConstraintTask& task : work.tasks) {
        const TriangleInfo& source = work.triangle_info[task.input_triangle];
        std::array<Index, 3> key{task.v[0], task.v[1], task.v[2]};
        sort_indices(key[0], key[1], key[2]);
        auto first = std::lower_bound(
            work.dt_faces.begin(), work.dt_faces.end(),
            std::tie(key[0], key[1], key[2]),
            [](const DFaceRecord& rec, const std::tuple<Index, Index, Index>& k) {
                return std::tie(rec.a, rec.b, rec.c) < k;
            });
        if (first == work.dt_faces.end() ||
            first->a != key[0] || first->b != key[1] || first->c != key[2]) {
            failure = Status::TopologyFailure;
            return false;
        }
        for (auto it = first; it != work.dt_faces.end() &&
                              it->a == key[0] && it->b == key[1] &&
                              it->c == key[2]; ++it) {
            const DTTet& tet = work.dt_tets[it->tet];
            const std::array<Index, 3> outward =
                outward_face(tet.v, it->local);
            const bool same_orientation =
                face_parity(outward[0], outward[1], outward[2]) ==
                face_parity(task.v[0], task.v[1], task.v[2]);
            const RegionId side_region =
                same_orientation ? source.right : source.left;
            if (work.tet_regions[it->tet] == kUnspecifiedRegion) {
                work.tet_regions[it->tet] = side_region;
                flood_region(work, it->tet, side_region);
            } else if (work.tet_regions[it->tet] != side_region) {
                // A tet can touch several constraint faces; if they disagree
                // the input is not a valid piecewise-linear material complex.
                return false;
            }
        }
    }
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        if (work.dt_tets[i].alive != 0 &&
            work.tet_regions[i] == kUnspecifiedRegion) {
            failure = Status::ConstraintRecoveryFailed;
            return false;
        }
    }

    work.point_remap.assign(work.points.size(), kInvalidIndex);
    work.compact_points.clear();
    for (Index i = 0; i < input_vertex_count; ++i) {
        work.point_remap[i] = i;
        work.compact_points.push_back(work.points[i]);
    }
    for (Index i = super_base + 4; i < work.points.size(); ++i) {
        work.point_remap[i] = static_cast<Index>(work.compact_points.size());
        work.compact_points.push_back(work.points[i]);
    }

    work.tets.clear();
    for (Index i = 0; i < work.dt_tets.size(); ++i) {
        const DTTet& tet = work.dt_tets[i];
        if (tet.alive == 0) {
            continue;
        }
        const RegionId region = work.tet_regions[i];
        if (region == input.outside_region) {
            continue;
        }
        std::array<Index, 4> mapped{};
        bool has_super = false;
        for (std::uint8_t j = 0; j < 4; ++j) {
            const Index remapped = work.point_remap[tet.v[j]];
            if (remapped == kInvalidIndex) {
                has_super = true;
                break;
            }
            mapped[j] = remapped;
        }
        if (has_super) {
            continue;
        }
        work.tets.push_back(TempTet{mapped, region});
    }
    if (work.tets.empty()) {
        failure = Status::ConstraintRecoveryFailed;
        return false;
    }
    for (const ConstraintTask& task : work.tasks) {
        std::array<Index, 3> mapped{};
        for (std::uint8_t j = 0; j < 3; ++j) {
            mapped[j] = work.point_remap[task.v[j]];
            if (mapped[j] == kInvalidIndex) {
                failure = Status::InternalError;
                return false;
            }
        }
        InputFaceRecord record{mapped[0], mapped[1], mapped[2], task.input_triangle};
        sort_indices(record.a, record.b, record.c);
        work.input_faces.push_back(record);
    }
    std::sort(
        work.input_faces.begin(), work.input_faces.end(),
        [](const InputFaceRecord& a, const InputFaceRecord& b) {
            return std::tie(a.a, a.b, a.c) < std::tie(b.a, b.b, b.c);
        });
    work.points.swap(work.compact_points);
    work.compact_points.clear();
    (void)options;
    return true;
}

bool try_general_mesh(
    const SurfaceInput& input,
    Workspace::Impl& work,
    const BuildOptions& options,
    Status& failure) {
    work.points.assign(input.vertices.begin(), input.vertices.end());
    work.tets.clear();
    work.input_faces.clear();
    work.tasks.clear();
    work.next_tasks.clear();
    work.dt_tets.clear();
    work.dt_stack.clear();
    work.dt_marks.clear();
    work.dt_faces.clear();
    work.dt_edges.clear();
    work.dt_local_faces.clear();
    work.compact_points.clear();
    work.point_remap.clear();
    work.tet_regions.clear();
    Index last_tet = 0;
    if (!prepare_delaunay(input, work, last_tet, failure)) {
        return false;
    }
    const Index super_base = static_cast<Index>(input.vertices.size());
    for (Index i = 0; i < input.vertices.size(); ++i) {
        if (!insert_delaunay_point(work, i, last_tet)) {
#ifdef GSB_TETRA_TRACE
            std::fprintf(
                stderr, "initial insertion failed at %u\n",
                static_cast<unsigned>(i));
#endif
            failure = Status::ConstraintRecoveryFailed;
            return false;
        }
    }
    if (!recover_constraints(input, work, options, last_tet, failure)) {
        return false;
    }
    if (!classify_and_compact(input, work, options, failure)) {
        return false;
    }
    (void)super_base;
    return true;
}

bool assemble_mesh(
    const SurfaceInput& input,
    Workspace::Impl& work,
    Mesh& output,
    Status& failure) {
    output.clear();
    output.vertices.assign(work.points.begin(), work.points.end());
    output.tetrahedra.resize(work.tets.size());
    output.face_links.assign(work.tets.size() * 4U, FaceLink{});
    work.faces.clear();
    work.faces.reserve(work.tets.size() * 4U);
    if (work.input_faces.empty()) {
        work.input_faces.clear();
        work.input_faces.reserve(input.triangles.size());
        for (Index i = 0; i < input.triangles.size(); ++i) {
            const TriangleInfo& tri = work.triangle_info[i];
            InputFaceRecord record{tri.v[0], tri.v[1], tri.v[2], i};
            sort_indices(record.a, record.b, record.c);
            work.input_faces.push_back(record);
        }
        std::sort(work.input_faces.begin(), work.input_faces.end(),
            [](const InputFaceRecord& a, const InputFaceRecord& b) {
                return std::tie(a.a, a.b, a.c) < std::tie(b.a, b.b, b.c);
            });
    }

    for (Index i = 0; i < work.tets.size(); ++i) {
        const TempTet& tet = work.tets[i];
        if (orient3d_sign(
                work.points[tet.v[0]], work.points[tet.v[1]],
                work.points[tet.v[2]], work.points[tet.v[3]]) <= 0) {
            failure = Status::DegenerateGeometry;
            return false;
        }
        output.tetrahedra[i] = Tetrahedron{tet.v, tet.region};
        for (std::uint8_t local = 0; local < 4; ++local) {
            const std::array<Index, 3> key = outward_face(tet.v, local);
            work.faces.push_back(
                FaceRecord{key[0], key[1], key[2], i, local});
        }
    }
    for (FaceRecord& face : work.faces) {
        sort_indices(face.a, face.b, face.c);
    }
    std::sort(work.faces.begin(), work.faces.end(),
        [](const FaceRecord& lhs, const FaceRecord& rhs) {
            return std::tie(lhs.a, lhs.b, lhs.c, lhs.tetra, lhs.local) <
                   std::tie(rhs.a, rhs.b, rhs.c, rhs.tetra, rhs.local);
        });

    std::size_t boundary_faces = 0;
    for (std::size_t i = 0; i < work.faces.size();) {
        std::size_t j = i + 1;
        while (j < work.faces.size() &&
               work.faces[i].a == work.faces[j].a &&
               work.faces[i].b == work.faces[j].b &&
               work.faces[i].c == work.faces[j].c) {
            ++j;
        }
        const std::size_t count = j - i;
        if (count == 1) {
            const FaceRecord& face = work.faces[i];
            FaceLink& link = output.face_links[
                static_cast<std::size_t>(face.tetra) * 4U + face.local];
            link.tetra = face.tetra;
            link.local_face = face.local;
            auto found = std::lower_bound(
                work.input_faces.begin(), work.input_faces.end(), face,
                [](const InputFaceRecord& lhs, const FaceRecord& rhs) {
                    return std::tie(lhs.a, lhs.b, lhs.c) <
                           std::tie(rhs.a, rhs.b, rhs.c);
                });
            if (found == work.input_faces.end() ||
                found->a != face.a || found->b != face.b || found->c != face.c) {
#ifdef GSB_TETRA_TRACE
                std::fprintf(stderr,
                             "assembly unmatched boundary face (%u,%u,%u)\n",
                             static_cast<unsigned>(face.a),
                             static_cast<unsigned>(face.b),
                             static_cast<unsigned>(face.c));
#endif
                failure = Status::ConstraintRecoveryFailed;
                return false;
            }
            const std::array<Index, 3> outward =
                outward_face(work.tets[face.tetra].v, face.local);
            output.constraint_patches.push_back(ConstraintPatch{
                found->triangle, outward, face.tetra, face.local});
            ++boundary_faces;
        } else if (count == 2) {
            const FaceRecord& a = work.faces[i];
            const FaceRecord& b = work.faces[i + 1];
            const std::array<Index, 3> oa =
                outward_face(work.tets[a.tetra].v, a.local);
            const std::array<Index, 3> ob =
                outward_face(work.tets[b.tetra].v, b.local);
            if (face_parity(oa[0], oa[1], oa[2]) ==
                face_parity(ob[0], ob[1], ob[2])) {
                failure = Status::TopologyFailure;
                return false;
            }
            FaceLink& la = output.face_links[
                static_cast<std::size_t>(a.tetra) * 4U + a.local];
            la.tetra = a.tetra;
            la.local_face = a.local;
            la.neighbor = b.tetra;
            la.neighbor_face = b.local;
            FaceLink& lb = output.face_links[
                static_cast<std::size_t>(b.tetra) * 4U + b.local];
            lb.tetra = b.tetra;
            lb.local_face = b.local;
            lb.neighbor = a.tetra;
            lb.neighbor_face = a.local;
        } else {
            failure = Status::TopologyFailure;
            return false;
        }
        i = j;
    }

    work.regions.clear();
    for (const TempTet& tet : work.tets) {
        RegionAccumulator* accum = nullptr;
        for (RegionAccumulator& candidate : work.regions) {
            if (candidate.region == tet.region) {
                accum = &candidate;
                break;
            }
        }
        if (accum == nullptr) {
            work.regions.push_back(RegionAccumulator{tet.region, 0.0, 0.0, 0});
            accum = &work.regions.back();
        }
        const Vec3& a = work.points[tet.v[0]];
        const Vec3& b = work.points[tet.v[1]];
        const Vec3& c = work.points[tet.v[2]];
        const Vec3& d = work.points[tet.v[3]];
        const double volume =
            ((b.x - a.x) * ((c.y - a.y) * (d.z - a.z) -
                            (c.z - a.z) * (d.y - a.y)) -
             (b.y - a.y) * ((c.x - a.x) * (d.z - a.z) -
                            (c.z - a.z) * (d.x - a.x)) +
             (b.z - a.z) * ((c.x - a.x) * (d.y - a.y) -
                            (c.y - a.y) * (d.x - a.x))) /
            6.0;
        if (!(volume > 0.0) || !std::isfinite(volume)) {
            failure = Status::DegenerateGeometry;
            return false;
        }
        const double adjusted = volume - accum->correction;
        const double next = accum->sum + adjusted;
        accum->correction = (next - accum->sum) - adjusted;
        accum->sum = next;
        ++accum->count;
    }
    std::sort(work.regions.begin(), work.regions.end(),
        [](const RegionAccumulator& a, const RegionAccumulator& b) {
            return a.region < b.region;
        });
    for (const RegionAccumulator& accum : work.regions) {
        output.region_volumes.push_back(
            RegionVolume{accum.region, accum.sum, accum.count});
    }

    output.statistics.input_vertices = input.vertices.size();
    output.statistics.input_triangles = input.triangles.size();
    output.statistics.output_vertices = output.vertices.size();
    output.statistics.output_tetrahedra = output.tetrahedra.size();
    output.statistics.boundary_faces = boundary_faces;
    output.statistics.constraint_patches = output.constraint_patches.size();
    output.statistics.steiner_vertices =
        output.vertices.size() - input.vertices.size();
    return true;
}

} // namespace

Status TetrahedralMesher::build(
    const SurfaceInput& input,
    Mesh& output,
    Workspace& workspace,
    const BuildOptions& options) {
    if (workspace.impl == nullptr) {
        workspace.impl = new Workspace::Impl();
    }
    BuildOptions effective = options;
    if (!input.validate_intersections) {
        effective.validate_intersections = false;
    }
    if (input.vertices.size() > static_cast<std::size_t>(kInvalidIndex) ||
        input.triangles.size() > static_cast<std::size_t>(kInvalidIndex)) {
        last_status_ = Status::CapacityExceeded;
        output.clear();
        return last_status_;
    }
    workspace.impl->clear();
    output.clear();
    Status failure = Status::Ok;
    if (!validate_and_prepare(input, *workspace.impl, failure)) {
        last_status_ = failure;
        output.clear();
        return last_status_;
    }
    if (!try_star_mesh(input, *workspace.impl, failure)) {
        for (int shell_variant = 0; shell_variant < 6; ++shell_variant) {
            if (try_nested_shell_mesh(
                    input, *workspace.impl, shell_variant, failure)) {
                Status assembly_status = Status::Ok;
                if (assemble_mesh(
                        input, *workspace.impl, output, assembly_status)) {
                    last_status_ = Status::Ok;
                    return last_status_;
                }
                output.clear();
            }
        }
        if (!effective.recover_constraints) {
            last_status_ = failure;
            output.clear();
            return last_status_;
        }
        if (!try_general_mesh(input, *workspace.impl, effective, failure)) {
            last_status_ = failure;
            output.clear();
            return last_status_;
        }
    }
    if (!assemble_mesh(input, *workspace.impl, output, failure)) {
        last_status_ = failure;
        output.clear();
        return last_status_;
    }
    last_status_ = Status::Ok;
    return last_status_;
}

Status TetrahedralMesher::build(
    const SurfaceInput& input,
    Mesh& output,
    const BuildOptions& options) {
    return build(input, output, workspace_, options);
}

void TetrahedralMesher::reserve(
    const SurfaceInput& input,
    Mesh& output,
    Workspace& workspace,
    const BuildOptions& options) {
    (void)options;
    workspace.reserve(input, output, 0);
}

} // namespace gsb::tetra
