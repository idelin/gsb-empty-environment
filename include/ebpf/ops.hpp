#ifndef EBPF_OPS_HPP
#define EBPF_OPS_HPP

#include "reg.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace ebpf {

enum class AluOp : std::uint8_t {
    Add,
    Sub,
    Mul,
    And,
    Or,
    Xor,
    Lsh,
    Rsh,
    Arsh,
    Neg,
    Mov,
};

struct U64Range {
    std::uint64_t lo;
    std::uint64_t hi;
};

struct S64Range {
    std::int64_t lo;
    std::int64_t hi;
};

struct U32Range {
    std::uint32_t lo;
    std::uint32_t hi;
};

struct S32Range {
    std::int32_t lo;
    std::int32_t hi;
};

constexpr U64Range full_u64() noexcept
{
    return U64Range{0, U64_MAX_VALUE};
}

constexpr S64Range full_s64() noexcept
{
    return S64Range{std::numeric_limits<std::int64_t>::min(),
                    std::numeric_limits<std::int64_t>::max()};
}

constexpr U32Range full_u32() noexcept
{
    return U32Range{0, U32_MAX_VALUE};
}

constexpr S32Range full_s32() noexcept
{
    return S32Range{std::numeric_limits<std::int32_t>::min(),
                    std::numeric_limits<std::int32_t>::max()};
}

inline U64Range u64_add_range(U64Range a, U64Range b) noexcept
{
    const std::uint64_t lo = a.lo + b.lo;
    const std::uint64_t hi = a.hi + b.hi;
    if (lo < a.lo || hi < a.hi)
        return full_u64();
    return U64Range{lo, hi};
}

inline U64Range u64_sub_range(U64Range a, U64Range b) noexcept
{
    if (a.hi < b.lo) {
        // Every a is smaller than every b: the result wraps into the high
        // half, and both endpoints already are the wrapped extrema.
        return U64Range{a.lo - b.hi, a.hi - b.lo};
    }
    if (a.lo >= b.hi)
        return U64Range{a.lo - b.hi, a.hi - b.lo};
    return full_u64();
}

inline U64Range u64_mul_range(U64Range a, U64Range b) noexcept
{
    if (a.hi != 0 && b.hi > U64_MAX_VALUE / a.hi)
        return full_u64();
    return U64Range{a.lo * b.lo, a.hi * b.hi};
}

inline S64Range s64_add_range(S64Range a, S64Range b) noexcept
{
    std::int64_t lo;
    std::int64_t hi;
    if (__builtin_add_overflow(a.lo, b.lo, &lo) ||
        __builtin_add_overflow(a.hi, b.hi, &hi))
        return full_s64();
    return S64Range{lo, hi};
}

inline S64Range s64_sub_range(S64Range a, S64Range b) noexcept
{
    std::int64_t lo;
    std::int64_t hi;
    if (__builtin_sub_overflow(a.lo, b.hi, &lo) ||
        __builtin_sub_overflow(a.hi, b.lo, &hi))
        return full_s64();
    return S64Range{lo, hi};
}

inline S64Range s64_mul_range(S64Range a, S64Range b) noexcept
{
    std::int64_t p0;
    std::int64_t p1;
    std::int64_t p2;
    std::int64_t p3;
    if (__builtin_mul_overflow(a.lo, b.lo, &p0) ||
        __builtin_mul_overflow(a.lo, b.hi, &p1) ||
        __builtin_mul_overflow(a.hi, b.lo, &p2) ||
        __builtin_mul_overflow(a.hi, b.hi, &p3))
        return full_s64();
    return S64Range{std::min(std::min(p0, p1), std::min(p2, p3)),
                    std::max(std::max(p0, p1), std::max(p2, p3))};
}

inline U32Range u32_add_range(U32Range a, U32Range b) noexcept
{
    const std::uint64_t lo =
        static_cast<std::uint64_t>(a.lo) + b.lo;
    const std::uint64_t hi =
        static_cast<std::uint64_t>(a.hi) + b.hi;
    if (lo > U32_MAX_VALUE || hi > U32_MAX_VALUE)
        return full_u32();
    return U32Range{static_cast<std::uint32_t>(lo),
                    static_cast<std::uint32_t>(hi)};
}

inline U32Range u32_sub_range(U32Range a, U32Range b) noexcept
{
    if (a.hi < b.lo) {
        return U32Range{static_cast<std::uint32_t>(a.lo - b.hi),
                        static_cast<std::uint32_t>(a.hi - b.lo)};
    }
    if (a.lo >= b.hi) {
        return U32Range{static_cast<std::uint32_t>(a.lo - b.hi),
                        static_cast<std::uint32_t>(a.hi - b.lo)};
    }
    return full_u32();
}

inline U32Range u32_mul_range(U32Range a, U32Range b) noexcept
{
    const std::uint64_t hi =
        static_cast<std::uint64_t>(a.hi) * b.hi;
    if (hi > U32_MAX_VALUE)
        return full_u32();
    return U32Range{static_cast<std::uint32_t>(
                        static_cast<std::uint64_t>(a.lo) * b.lo),
                    static_cast<std::uint32_t>(hi)};
}

inline S32Range s32_add_range(S32Range a, S32Range b) noexcept
{
    const std::int64_t lo =
        static_cast<std::int64_t>(a.lo) + b.lo;
    const std::int64_t hi =
        static_cast<std::int64_t>(a.hi) + b.hi;
    if (lo < std::numeric_limits<std::int32_t>::min() ||
        lo > std::numeric_limits<std::int32_t>::max() ||
        hi < std::numeric_limits<std::int32_t>::min() ||
        hi > std::numeric_limits<std::int32_t>::max())
        return full_s32();
    return S32Range{static_cast<std::int32_t>(lo),
                    static_cast<std::int32_t>(hi)};
}

inline S32Range s32_sub_range(S32Range a, S32Range b) noexcept
{
    const std::int64_t lo =
        static_cast<std::int64_t>(a.lo) - b.hi;
    const std::int64_t hi =
        static_cast<std::int64_t>(a.hi) - b.lo;
    if (lo < std::numeric_limits<std::int32_t>::min() ||
        lo > std::numeric_limits<std::int32_t>::max() ||
        hi < std::numeric_limits<std::int32_t>::min() ||
        hi > std::numeric_limits<std::int32_t>::max())
        return full_s32();
    return S32Range{static_cast<std::int32_t>(lo),
                    static_cast<std::int32_t>(hi)};
}

inline S32Range s32_mul_range(S32Range a, S32Range b) noexcept
{
    const std::int64_t p0 =
        static_cast<std::int64_t>(a.lo) * b.lo;
    const std::int64_t p1 =
        static_cast<std::int64_t>(a.lo) * b.hi;
    const std::int64_t p2 =
        static_cast<std::int64_t>(a.hi) * b.lo;
    const std::int64_t p3 =
        static_cast<std::int64_t>(a.hi) * b.hi;
    const std::int64_t lo =
        std::min(std::min(p0, p1), std::min(p2, p3));
    const std::int64_t hi =
        std::max(std::max(p0, p1), std::max(p2, p3));
    if (lo < std::numeric_limits<std::int32_t>::min() ||
        lo > std::numeric_limits<std::int32_t>::max() ||
        hi < std::numeric_limits<std::int32_t>::min() ||
        hi > std::numeric_limits<std::int32_t>::max())
        return full_s32();
    return S32Range{static_cast<std::int32_t>(lo),
                    static_cast<std::int32_t>(hi)};
}

inline U64Range u64_lshift_range(U64Range a, unsigned int shift) noexcept
{
    shift &= 63u;
    if (shift == 0)
        return a;
    if (a.hi > (U64_MAX_VALUE >> shift))
        return full_u64();
    return U64Range{a.lo << shift, a.hi << shift};
}

inline U32Range u32_lshift_range(U32Range a, unsigned int shift) noexcept
{
    shift &= 31u;
    if (shift == 0)
        return a;
    if (shift >= 32)
        return U32Range{0, 0};
    const std::uint64_t lo =
        static_cast<std::uint64_t>(a.lo) << shift;
    const std::uint64_t hi =
        static_cast<std::uint64_t>(a.hi) << shift;
    if (hi > U32_MAX_VALUE)
        return full_u32();
    return U32Range{static_cast<std::uint32_t>(lo),
                    static_cast<std::uint32_t>(hi)};
}

inline U64Range u64_rshift_range(U64Range a, unsigned int shift) noexcept
{
    shift &= 63u;
    return U64Range{a.lo >> shift, a.hi >> shift};
}

inline U32Range u32_rshift_range(U32Range a, unsigned int shift) noexcept
{
    shift &= 31u;
    if (shift == 0)
        return a;
    if (shift >= 32)
        return U32Range{0, 0};
    return U32Range{static_cast<std::uint32_t>(a.lo >> shift),
                    static_cast<std::uint32_t>(a.hi >> shift)};
}

inline S64Range s64_arshift_range(S64Range a, unsigned int shift) noexcept
{
    shift &= 63u;
    if (shift == 0)
        return a;
    return S64Range{
        u64_as_s64(tnum_arshift_bits(s64_as_u64(a.lo), shift)),
        u64_as_s64(tnum_arshift_bits(s64_as_u64(a.hi), shift))};
}

inline S32Range s32_arshift_range(S32Range a, unsigned int shift) noexcept
{
    shift &= 31u;
    if (shift == 0)
        return a;
    return S32Range{
        u32_as_s32(tnum_arshift_bits32(s32_as_u32(a.lo), shift)),
        u32_as_s32(tnum_arshift_bits32(s32_as_u32(a.hi), shift))};
}

inline RegState make_state(tnum t, U64Range u, S64Range s,
                           U32Range u32, S32Range s32)
{
    RegState out;
    out.var_off = t;
    out.bounds.umin_value = u.lo;
    out.bounds.umax_value = u.hi;
    out.bounds.smin_value = s.lo;
    out.bounds.smax_value = s.hi;
    out.bounds.u32_min_value = u32.lo;
    out.bounds.u32_max_value = u32.hi;
    out.bounds.s32_min_value = s32.lo;
    out.bounds.s32_max_value = s32.hi;
    if (u.lo > u.hi || s.lo > s.hi || u32.lo > u32.hi ||
        s32.lo > s32.hi)
        out.valid = false;
    out.sync();
    return out;
}

inline RegState make_full_state(tnum t)
{
    return make_state(t, full_u64(), full_s64(), full_u32(), full_s32());
}

inline RegState make_zero_extended32(tnum t32, U32Range u32,
                                     S32Range s32)
{
    return make_state(tnum_subreg(t32), U64Range{u32.lo, u32.hi},
                      S64Range{0, static_cast<std::int64_t>(u32.hi)},
                      u32, s32);
}

inline RegState join_states(const RegState& a, const RegState& b)
{
    if (!a.valid)
        return b;
    if (!b.valid)
        return a;

    RegState out;
    out.var_off = tnum_union(a.var_off, b.var_off);
    out.bounds.umin_value =
        std::min(a.bounds.umin_value, b.bounds.umin_value);
    out.bounds.umax_value =
        std::max(a.bounds.umax_value, b.bounds.umax_value);
    out.bounds.smin_value =
        std::min(a.bounds.smin_value, b.bounds.smin_value);
    out.bounds.smax_value =
        std::max(a.bounds.smax_value, b.bounds.smax_value);
    out.bounds.u32_min_value =
        std::min(a.bounds.u32_min_value, b.bounds.u32_min_value);
    out.bounds.u32_max_value =
        std::max(a.bounds.u32_max_value, b.bounds.u32_max_value);
    out.bounds.s32_min_value =
        std::min(a.bounds.s32_min_value, b.bounds.s32_min_value);
    out.bounds.s32_max_value =
        std::max(a.bounds.s32_max_value, b.bounds.s32_max_value);
    out.sync();
    return out;
}

inline U64Range as_u64_range(const RegState& s) noexcept
{
    return U64Range{s.bounds.umin_value, s.bounds.umax_value};
}

inline S64Range as_s64_range(const RegState& s) noexcept
{
    return S64Range{s.bounds.smin_value, s.bounds.smax_value};
}

inline U32Range as_u32_range(const RegState& s) noexcept
{
    return U32Range{s.bounds.u32_min_value, s.bounds.u32_max_value};
}

inline S32Range as_s32_range(const RegState& s) noexcept
{
    return S32Range{s.bounds.s32_min_value, s.bounds.s32_max_value};
}

inline void apply_bitwise_bounds64(RegState& out, const RegState& a,
                                   const RegState& b, AluOp op) noexcept
{
    const std::uint64_t a_hi = a.bounds.umax_value;
    const std::uint64_t b_hi = b.bounds.umax_value;
    const std::uint64_t a_lo = a.bounds.umin_value;
    const std::uint64_t b_lo = b.bounds.umin_value;
    const bool a_nonneg = a.bounds.smin_value >= 0;
    const bool b_nonneg = b.bounds.smin_value >= 0;
    const bool a_neg = a.bounds.smax_value < 0;
    const bool b_neg = b.bounds.smax_value < 0;

    switch (op) {
    case AluOp::And:
        out.tighten_u(0, std::min(a_hi, b_hi));
        if (a_nonneg && b_nonneg) {
            out.tighten_s(0, std::min(a.bounds.smax_value,
                                      b.bounds.smax_value));
        } else if (a_neg && b_neg) {
            out.tighten_s(std::numeric_limits<std::int64_t>::min(), -1);
        }
        break;
    case AluOp::Or:
        out.tighten_u(std::max(a_lo, b_lo), U64_MAX_VALUE);
        if (a_nonneg && b_nonneg) {
            out.tighten_s(std::max(a.bounds.smin_value,
                                   b.bounds.smin_value),
                          std::numeric_limits<std::int64_t>::max());
        } else if (a_neg && b_neg) {
            out.tighten_s(std::max(a.bounds.smin_value,
                                   b.bounds.smin_value),
                          -1);
        }
        break;
    case AluOp::Xor:
        if ((a_nonneg && b_nonneg) || (a_neg && b_neg))
            out.tighten_s(0, std::numeric_limits<std::int64_t>::max());
        break;
    default:
        break;
    }
}

inline void apply_bitwise_bounds32(RegState& out, const RegState& a,
                                   const RegState& b, AluOp op) noexcept
{
    const std::uint32_t a_hi = a.bounds.u32_max_value;
    const std::uint32_t b_hi = b.bounds.u32_max_value;
    const std::uint32_t a_lo = a.bounds.u32_min_value;
    const std::uint32_t b_lo = b.bounds.u32_min_value;
    const bool a_nonneg = a.bounds.s32_min_value >= 0;
    const bool b_nonneg = b.bounds.s32_min_value >= 0;
    const bool a_neg = a.bounds.s32_max_value < 0;
    const bool b_neg = b.bounds.s32_max_value < 0;

    switch (op) {
    case AluOp::And:
        out.tighten_u32(0, std::min(a_hi, b_hi));
        if (a_nonneg && b_nonneg) {
            out.tighten_s32(0, std::min(a.bounds.s32_max_value,
                                        b.bounds.s32_max_value));
        } else if (a_neg && b_neg) {
            out.tighten_s32(std::numeric_limits<std::int32_t>::min(), -1);
        }
        break;
    case AluOp::Or:
        out.tighten_u32(std::max(a_lo, b_lo), U32_MAX_VALUE);
        if (a_nonneg && b_nonneg) {
            out.tighten_s32(std::max(a.bounds.s32_min_value,
                                     b.bounds.s32_min_value),
                            std::numeric_limits<std::int32_t>::max());
        } else if (a_neg && b_neg) {
            out.tighten_s32(std::max(a.bounds.s32_min_value,
                                     b.bounds.s32_min_value),
                            -1);
        }
        break;
    case AluOp::Xor:
        if ((a_nonneg && b_nonneg) || (a_neg && b_neg))
            out.tighten_s32(0, std::numeric_limits<std::int32_t>::max());
        break;
    default:
        break;
    }
}

inline RegState fixed_shift64(const RegState& dst, unsigned int shift,
                              AluOp op)
{
    shift &= 63u;
    if (shift == 0)
        return dst;

    const tnum t = op == AluOp::Lsh
                       ? tnum_lshift(dst.var_off, shift, 64)
                       : (op == AluOp::Rsh
                              ? tnum_rshift(dst.var_off, shift, 64)
                              : tnum_arshift(dst.var_off, shift, 64));

    U64Range u = full_u64();
    S64Range s = full_s64();
    U32Range u32 = full_u32();
    S32Range s32 = full_s32();

    if (op == AluOp::Lsh) {
        u = u64_lshift_range(as_u64_range(dst), shift);
        if (shift >= 32)
            u32 = U32Range{0, 0};
        else
            u32 = u32_lshift_range(as_u32_range(dst), shift);
    } else if (op == AluOp::Rsh) {
        u = u64_rshift_range(as_u64_range(dst), shift);
        s = S64Range{0, static_cast<std::int64_t>(u.hi)};
    } else {
        s = s64_arshift_range(as_s64_range(dst), shift);
        if (dst.bounds.smax_value < 0) {
            u = U64Range{
                tnum_arshift_bits(dst.bounds.umin_value, shift),
                tnum_arshift_bits(dst.bounds.umax_value, shift)};
        } else if (dst.bounds.smin_value >= 0) {
            u = U64Range{dst.bounds.umin_value >> shift,
                         dst.bounds.umax_value >> shift};
        }
    }

    return make_state(t, u, s, u32, s32);
}

inline RegState fixed_shift32(const RegState& dst, unsigned int shift,
                              AluOp op)
{
    const unsigned int s = shift & 31u;
    const tnum low = tnum_subreg(dst.var_off);
    const U32Range in_u32 = as_u32_range(dst);
    const S32Range in_s32 = as_s32_range(dst);

    if (op == AluOp::Lsh) {
        const tnum t = tnum_lshift(low, s, 32);
        const U32Range u32 = u32_lshift_range(in_u32, s);
        S32Range s32 = full_s32();
        if (s == 0)
            s32 = in_s32;
        return make_zero_extended32(t, u32, s32);
    }
    if (op == AluOp::Rsh) {
        const tnum t = tnum_rshift(low, s, 32);
        const U32Range u32 =
            s == 0 ? in_u32 : u32_rshift_range(in_u32, s);
        S32Range s32 = full_s32();
        if (s == 0)
            s32 = in_s32;
        else
            s32 = S32Range{0, static_cast<std::int32_t>(u32.hi)};
        return make_zero_extended32(t, u32, s32);
    }

    const tnum t = tnum_arshift(low, s, 32);
    if (s == 0)
        return make_zero_extended32(t, in_u32, in_s32);
    const S32Range s32 = s32_arshift_range(in_s32, s);
    return make_zero_extended32(t, full_u32(), s32);
}

inline RegState alu64(const RegState& dst, const RegState& src, AluOp op);

inline RegState alu32(const RegState& dst, const RegState& src, AluOp op);

inline RegState alu64(const RegState& dst, const RegState& src, AluOp op)
{
    if (!dst.valid || !src.valid)
        return RegState{{0, 0}, ScalarBounds{}, false};

    if (op == AluOp::Mov)
        return src;
    if (op == AluOp::Neg)
        return alu64(RegState::constant(0), dst, AluOp::Sub);

    if (op == AluOp::Lsh || op == AluOp::Rsh || op == AluOp::Arsh) {
        if (src.is_const()) {
            if (op == AluOp::Lsh)
                return fixed_shift64(dst, low32(src.var_off.value) & 63u, op);
            return fixed_shift64(
                dst, static_cast<unsigned int>(src.var_off.value & 63u),
                op);
        }
        RegState acc = fixed_shift64(dst, 0, op);
        for (unsigned int amount = 1; amount < 64; ++amount)
            acc = join_states(acc, fixed_shift64(dst, amount, op));
        return acc;
    }

    if (op == AluOp::And || op == AluOp::Or || op == AluOp::Xor) {
        const tnum t = op == AluOp::And
                           ? tnum_and(dst.var_off, src.var_off)
                           : (op == AluOp::Or
                                  ? tnum_or(dst.var_off, src.var_off)
                                  : tnum_xor(dst.var_off, src.var_off));
        RegState out = make_full_state(t);
        if (out.valid)
            apply_bitwise_bounds64(out, dst, src, op);
        if (out.valid)
            apply_bitwise_bounds32(out, dst, src, op);
        if (out.valid)
            out.sync();
        return out;
    }

    const tnum t = op == AluOp::Add
                       ? tnum_add(dst.var_off, src.var_off)
                       : (op == AluOp::Sub
                              ? tnum_sub(dst.var_off, src.var_off)
                              : tnum_mul(dst.var_off, src.var_off));
    const U64Range u =
        op == AluOp::Add
            ? u64_add_range(as_u64_range(dst), as_u64_range(src))
            : (op == AluOp::Sub
                   ? u64_sub_range(as_u64_range(dst), as_u64_range(src))
                   : u64_mul_range(as_u64_range(dst), as_u64_range(src)));
    const S64Range s =
        op == AluOp::Add
            ? s64_add_range(as_s64_range(dst), as_s64_range(src))
            : (op == AluOp::Sub
                   ? s64_sub_range(as_s64_range(dst), as_s64_range(src))
                   : s64_mul_range(as_s64_range(dst), as_s64_range(src)));
    const U32Range u32 =
        op == AluOp::Add
            ? u32_add_range(as_u32_range(dst), as_u32_range(src))
            : (op == AluOp::Sub
                   ? u32_sub_range(as_u32_range(dst), as_u32_range(src))
                   : u32_mul_range(as_u32_range(dst), as_u32_range(src)));
    const S32Range s32 =
        op == AluOp::Add
            ? s32_add_range(as_s32_range(dst), as_s32_range(src))
            : (op == AluOp::Sub
                   ? s32_sub_range(as_s32_range(dst), as_s32_range(src))
                   : s32_mul_range(as_s32_range(dst), as_s32_range(src)));
    return make_state(t, u, s, u32, s32);
}

inline RegState alu32(const RegState& dst, const RegState& src, AluOp op)
{
    if (!dst.valid || !src.valid)
        return RegState{{0, 0}, ScalarBounds{}, false};

    const tnum d32 = tnum_subreg(dst.var_off);
    const tnum s32_t = tnum_subreg(src.var_off);
    const U32Range du = as_u32_range(dst);
    const U32Range su = as_u32_range(src);
    const S32Range ds = as_s32_range(dst);
    const S32Range ss = as_s32_range(src);

    if (op == AluOp::Mov)
        return make_zero_extended32(s32_t, su, ss);
    if (op == AluOp::Neg) {
        const tnum t =
            tnum_subreg(tnum_sub(tnum::constant(0), d32));
        return make_zero_extended32(
            t, u32_sub_range(U32Range{0, 0}, du),
            s32_sub_range(S32Range{0, 0}, ds));
    }

    if (op == AluOp::Lsh || op == AluOp::Rsh || op == AluOp::Arsh) {
        if (src.is_const())
            return fixed_shift32(
                dst,
                static_cast<unsigned int>(low32(src.var_off.value) & 31u),
                op);
        RegState acc = fixed_shift32(dst, 0, op);
        for (unsigned int amount = 1; amount < 32; ++amount)
            acc = join_states(acc, fixed_shift32(dst, amount, op));
        return acc;
    }

    if (op == AluOp::And || op == AluOp::Or || op == AluOp::Xor) {
        const tnum t =
            op == AluOp::And
                ? tnum_subreg(tnum_and(d32, s32_t))
                : (op == AluOp::Or
                       ? tnum_subreg(tnum_or(d32, s32_t))
                       : tnum_subreg(tnum_xor(d32, s32_t)));
        RegState out =
            make_zero_extended32(t, full_u32(), full_s32());
        if (out.valid)
            apply_bitwise_bounds32(out, dst, src, op);
        if (out.valid)
            out.sync();
        return out;
    }

    const tnum t = op == AluOp::Add
                       ? tnum_subreg(tnum_add(d32, s32_t))
                       : (op == AluOp::Sub
                              ? tnum_subreg(tnum_sub(d32, s32_t))
                              : tnum_subreg(tnum_mul(d32, s32_t)));
    const U32Range u32 =
        op == AluOp::Add
            ? u32_add_range(du, su)
            : (op == AluOp::Sub ? u32_sub_range(du, su)
                                : u32_mul_range(du, su));
    const S32Range s32 =
        op == AluOp::Add
            ? s32_add_range(ds, ss)
            : (op == AluOp::Sub ? s32_sub_range(ds, ss)
                                : s32_mul_range(ds, ss));
    return make_zero_extended32(t, u32, s32);
}

inline RegState apply_alu(const RegState& dst, const RegState& src,
                          AluOp op, bool is32)
{
    return is32 ? alu32(dst, src, op) : alu64(dst, src, op);
}

inline RegState apply_alu_imm(const RegState& dst, std::uint64_t imm,
                              AluOp op, bool is32)
{
    return apply_alu(dst, RegState::constant(imm), op, is32);
}

} // namespace ebpf

#endif
