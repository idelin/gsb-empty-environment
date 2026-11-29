#ifndef EBPF_BRANCH_HPP
#define EBPF_BRANCH_HPP

#include "ops.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace ebpf {

enum class CompareOp : std::uint8_t {
    JGT,
    JGE,
    JLT,
    JLE,
    JSGT,
    JSGE,
    JSLT,
    JSLE,
    JEQ,
    JNE,
};

struct BranchPaths {
    RegState dst_true;
    RegState src_true;
    RegState dst_false;
    RegState src_false;
    bool true_possible{false};
    bool false_possible{false};
};

enum class Relation : std::uint8_t {
    Lt,
    Le,
    Gt,
    Ge,
    Eq,
    Ne,
};

inline Relation relation_of(CompareOp op, bool taken) noexcept
{
    switch (op) {
    case CompareOp::JGT:
        return taken ? Relation::Gt : Relation::Le;
    case CompareOp::JGE:
        return taken ? Relation::Ge : Relation::Lt;
    case CompareOp::JLT:
        return taken ? Relation::Lt : Relation::Ge;
    case CompareOp::JLE:
        return taken ? Relation::Le : Relation::Gt;
    case CompareOp::JSGT:
        return taken ? Relation::Gt : Relation::Le;
    case CompareOp::JSGE:
        return taken ? Relation::Ge : Relation::Lt;
    case CompareOp::JSLT:
        return taken ? Relation::Lt : Relation::Ge;
    case CompareOp::JSLE:
        return taken ? Relation::Le : Relation::Gt;
    case CompareOp::JEQ:
        return taken ? Relation::Eq : Relation::Ne;
    case CompareOp::JNE:
        return taken ? Relation::Ne : Relation::Eq;
    }
    return Relation::Eq;
}

inline bool is_signed_compare(CompareOp op) noexcept
{
    return op == CompareOp::JSGT || op == CompareOp::JSGE ||
           op == CompareOp::JSLT || op == CompareOp::JSLE;
}

inline void mark_dead(RegState& a, RegState& b) noexcept
{
    a.valid = false;
    b.valid = false;
}

inline bool u64_plus_one(std::uint64_t x, std::uint64_t& out) noexcept
{
    if (x == U64_MAX_VALUE)
        return false;
    out = x + 1;
    return true;
}

inline bool u64_minus_one(std::uint64_t x, std::uint64_t& out) noexcept
{
    if (x == 0)
        return false;
    out = x - 1;
    return true;
}

inline bool s64_plus_one(std::int64_t x, std::int64_t& out) noexcept
{
    if (x == std::numeric_limits<std::int64_t>::max())
        return false;
    out = x + 1;
    return true;
}

inline bool s64_minus_one(std::int64_t x, std::int64_t& out) noexcept
{
    if (x == std::numeric_limits<std::int64_t>::min())
        return false;
    out = x - 1;
    return true;
}

inline bool u32_plus_one(std::uint32_t x, std::uint32_t& out) noexcept
{
    if (x == U32_MAX_VALUE)
        return false;
    out = x + 1;
    return true;
}

inline bool u32_minus_one(std::uint32_t x, std::uint32_t& out) noexcept
{
    if (x == 0)
        return false;
    out = x - 1;
    return true;
}

inline bool s32_plus_one(std::int32_t x, std::int32_t& out) noexcept
{
    if (x == std::numeric_limits<std::int32_t>::max())
        return false;
    out = x + 1;
    return true;
}

inline bool s32_minus_one(std::int32_t x, std::int32_t& out) noexcept
{
    if (x == std::numeric_limits<std::int32_t>::min())
        return false;
    out = x - 1;
    return true;
}

inline bool narrow_unsigned64(RegState& x, RegState& y,
                              Relation rel) noexcept
{
    switch (rel) {
    case Relation::Lt: {
        std::uint64_t xmax;
        if (!u64_minus_one(y.bounds.umax_value, xmax)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_u(x.bounds.umin_value, xmax);
        if (!x.valid) {
            mark_dead(x, y);
            return false;
        }
        std::uint64_t ymin;
        if (!u64_plus_one(x.bounds.umin_value, ymin)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_u(ymin, y.bounds.umax_value);
        break;
    }
    case Relation::Le: {
        const std::uint64_t xmax =
            std::min(x.bounds.umax_value, y.bounds.umax_value);
        const std::uint64_t ymin =
            std::max(y.bounds.umin_value, x.bounds.umin_value);
        x.tighten_u(x.bounds.umin_value, xmax);
        y.tighten_u(ymin, y.bounds.umax_value);
        break;
    }
    case Relation::Gt: {
        std::uint64_t ymax;
        if (!u64_minus_one(x.bounds.umax_value, ymax)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_u(y.bounds.umin_value, ymax);
        if (!y.valid) {
            mark_dead(x, y);
            return false;
        }
        std::uint64_t xmin;
        if (!u64_plus_one(y.bounds.umin_value, xmin)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_u(xmin, x.bounds.umax_value);
        break;
    }
    case Relation::Ge: {
        const std::uint64_t xmin =
            std::max(x.bounds.umin_value, y.bounds.umin_value);
        const std::uint64_t ymax =
            std::min(y.bounds.umax_value, x.bounds.umax_value);
        x.tighten_u(xmin, x.bounds.umax_value);
        y.tighten_u(y.bounds.umin_value, ymax);
        break;
    }
    default:
        break;
    }
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool narrow_signed64(RegState& x, RegState& y,
                            Relation rel) noexcept
{
    switch (rel) {
    case Relation::Lt: {
        std::int64_t xmax;
        if (!s64_minus_one(y.bounds.smax_value, xmax)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_s(x.bounds.smin_value, xmax);
        if (!x.valid) {
            mark_dead(x, y);
            return false;
        }
        std::int64_t ymin;
        if (!s64_plus_one(x.bounds.smin_value, ymin)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_s(ymin, y.bounds.smax_value);
        break;
    }
    case Relation::Le: {
        const std::int64_t xmax =
            std::min(x.bounds.smax_value, y.bounds.smax_value);
        const std::int64_t ymin =
            std::max(y.bounds.smin_value, x.bounds.smin_value);
        x.tighten_s(x.bounds.smin_value, xmax);
        y.tighten_s(ymin, y.bounds.smax_value);
        break;
    }
    case Relation::Gt: {
        std::int64_t ymax;
        if (!s64_minus_one(x.bounds.smax_value, ymax)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_s(y.bounds.smin_value, ymax);
        if (!y.valid) {
            mark_dead(x, y);
            return false;
        }
        std::int64_t xmin;
        if (!s64_plus_one(y.bounds.smin_value, xmin)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_s(xmin, x.bounds.smax_value);
        break;
    }
    case Relation::Ge: {
        const std::int64_t xmin =
            std::max(x.bounds.smin_value, y.bounds.smin_value);
        const std::int64_t ymax =
            std::min(y.bounds.smax_value, x.bounds.smax_value);
        x.tighten_s(xmin, x.bounds.smax_value);
        y.tighten_s(y.bounds.smin_value, ymax);
        break;
    }
    default:
        break;
    }
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool narrow_unsigned32(RegState& x, RegState& y,
                              Relation rel) noexcept
{
    switch (rel) {
    case Relation::Lt: {
        std::uint32_t xmax;
        if (!u32_minus_one(y.bounds.u32_max_value, xmax)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_u32(x.bounds.u32_min_value, xmax);
        if (!x.valid) {
            mark_dead(x, y);
            return false;
        }
        std::uint32_t ymin;
        if (!u32_plus_one(x.bounds.u32_min_value, ymin)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_u32(ymin, y.bounds.u32_max_value);
        break;
    }
    case Relation::Le: {
        const std::uint32_t xmax =
            std::min(x.bounds.u32_max_value, y.bounds.u32_max_value);
        const std::uint32_t ymin =
            std::max(y.bounds.u32_min_value, x.bounds.u32_min_value);
        x.tighten_u32(x.bounds.u32_min_value, xmax);
        y.tighten_u32(ymin, y.bounds.u32_max_value);
        break;
    }
    case Relation::Gt: {
        std::uint32_t ymax;
        if (!u32_minus_one(x.bounds.u32_max_value, ymax)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_u32(y.bounds.u32_min_value, ymax);
        if (!y.valid) {
            mark_dead(x, y);
            return false;
        }
        std::uint32_t xmin;
        if (!u32_plus_one(y.bounds.u32_min_value, xmin)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_u32(xmin, x.bounds.u32_max_value);
        break;
    }
    case Relation::Ge: {
        const std::uint32_t xmin =
            std::max(x.bounds.u32_min_value, y.bounds.u32_min_value);
        const std::uint32_t ymax =
            std::min(y.bounds.u32_max_value, x.bounds.u32_max_value);
        x.tighten_u32(xmin, x.bounds.u32_max_value);
        y.tighten_u32(y.bounds.u32_min_value, ymax);
        break;
    }
    default:
        break;
    }
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool narrow_signed32(RegState& x, RegState& y,
                            Relation rel) noexcept
{
    switch (rel) {
    case Relation::Lt: {
        std::int32_t xmax;
        if (!s32_minus_one(y.bounds.s32_max_value, xmax)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_s32(x.bounds.s32_min_value, xmax);
        if (!x.valid) {
            mark_dead(x, y);
            return false;
        }
        std::int32_t ymin;
        if (!s32_plus_one(x.bounds.s32_min_value, ymin)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_s32(ymin, y.bounds.s32_max_value);
        break;
    }
    case Relation::Le: {
        const std::int32_t xmax =
            std::min(x.bounds.s32_max_value, y.bounds.s32_max_value);
        const std::int32_t ymin =
            std::max(y.bounds.s32_min_value, x.bounds.s32_min_value);
        x.tighten_s32(x.bounds.s32_min_value, xmax);
        y.tighten_s32(ymin, y.bounds.s32_max_value);
        break;
    }
    case Relation::Gt: {
        std::int32_t ymax;
        if (!s32_minus_one(x.bounds.s32_max_value, ymax)) {
            mark_dead(x, y);
            return false;
        }
        y.tighten_s32(y.bounds.s32_min_value, ymax);
        if (!y.valid) {
            mark_dead(x, y);
            return false;
        }
        std::int32_t xmin;
        if (!s32_plus_one(y.bounds.s32_min_value, xmin)) {
            mark_dead(x, y);
            return false;
        }
        x.tighten_s32(xmin, x.bounds.s32_max_value);
        break;
    }
    case Relation::Ge: {
        const std::int32_t xmin =
            std::max(x.bounds.s32_min_value, y.bounds.s32_min_value);
        const std::int32_t ymax =
            std::min(y.bounds.s32_max_value, x.bounds.s32_max_value);
        x.tighten_s32(xmin, x.bounds.s32_max_value);
        y.tighten_s32(y.bounds.s32_min_value, ymax);
        break;
    }
    default:
        break;
    }
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool merge_low32(RegState& state, tnum low) noexcept
{
    const tnum constraint{low.value,
                          low.mask | 0xffffffff00000000ULL};
    tnum merged{};
    if (!tnum_intersect(state.var_off, constraint, merged)) {
        state.valid = false;
        return false;
    }
    state.var_off = merged;
    state.sync();
    return state.valid;
}

inline bool exclude_from_tnum64(RegState& state,
                                std::uint64_t v) noexcept
{
    if (!state.valid || !state.var_off.contains(v))
        return state.valid;
    if (state.var_off.mask == 0) {
        state.valid = false;
        return false;
    }
    const std::uint64_t mask = state.var_off.mask;
    if ((mask & (mask - 1)) == 0) {
        state.var_off = tnum::constant(state.var_off.value ^ mask);
        state.sync();
    }
    return state.valid;
}

inline bool exclude_from_tnum32(RegState& state,
                                std::uint32_t v) noexcept
{
    if (!state.valid)
        return false;
    tnum low = tnum_subreg(state.var_off);
    if (!low.contains(v))
        return state.valid;
    if (low.mask == 0) {
        state.valid = false;
        return false;
    }
    const std::uint32_t mask = static_cast<std::uint32_t>(low.mask);
    if ((mask & (mask - 1)) == 0) {
        const tnum other{static_cast<std::uint32_t>(low.value) ^ mask, 0};
        return merge_low32(state, other);
    }
    return state.valid;
}

inline bool narrow_equality64(RegState& x, RegState& y) noexcept
{
    const std::uint64_t ulo =
        std::max(x.bounds.umin_value, y.bounds.umin_value);
    const std::uint64_t uhi =
        std::min(x.bounds.umax_value, y.bounds.umax_value);
    const std::int64_t slo =
        std::max(x.bounds.smin_value, y.bounds.smin_value);
    const std::int64_t shi =
        std::min(x.bounds.smax_value, y.bounds.smax_value);
    const std::uint32_t u32lo =
        std::max(x.bounds.u32_min_value, y.bounds.u32_min_value);
    const std::uint32_t u32hi =
        std::min(x.bounds.u32_max_value, y.bounds.u32_max_value);
    const std::int32_t s32lo =
        std::max(x.bounds.s32_min_value, y.bounds.s32_min_value);
    const std::int32_t s32hi =
        std::min(x.bounds.s32_max_value, y.bounds.s32_max_value);

    if (ulo > uhi || slo > shi || u32lo > u32hi || s32lo > s32hi) {
        mark_dead(x, y);
        return false;
    }

    tnum inter{};
    if (!tnum_intersect(x.var_off, y.var_off, inter)) {
        mark_dead(x, y);
        return false;
    }
    x.var_off = inter;
    y.var_off = inter;
    x.tighten_u(ulo, uhi);
    y.tighten_u(ulo, uhi);
    x.tighten_s(slo, shi);
    y.tighten_s(slo, shi);
    x.tighten_u32(u32lo, u32hi);
    y.tighten_u32(u32lo, u32hi);
    x.tighten_s32(s32lo, s32hi);
    y.tighten_s32(s32lo, s32hi);
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool narrow_equality32(RegState& x, RegState& y) noexcept
{
    const std::uint32_t ulo =
        std::max(x.bounds.u32_min_value, y.bounds.u32_min_value);
    const std::uint32_t uhi =
        std::min(x.bounds.u32_max_value, y.bounds.u32_max_value);
    const std::int32_t slo =
        std::max(x.bounds.s32_min_value, y.bounds.s32_min_value);
    const std::int32_t shi =
        std::min(x.bounds.s32_max_value, y.bounds.s32_max_value);
    if (ulo > uhi || slo > shi) {
        mark_dead(x, y);
        return false;
    }

    const tnum xl = tnum_subreg(x.var_off);
    const tnum yl = tnum_subreg(y.var_off);
    tnum inter{};
    if (!tnum_intersect(xl, yl, inter)) {
        mark_dead(x, y);
        return false;
    }

    x.tighten_u32(ulo, uhi);
    y.tighten_u32(ulo, uhi);
    x.tighten_s32(slo, shi);
    y.tighten_s32(slo, shi);
    if (!x.valid || !y.valid) {
        mark_dead(x, y);
        return false;
    }
    if (!merge_low32(x, inter) || !merge_low32(y, inter)) {
        mark_dead(x, y);
        return false;
    }
    x.sync();
    y.sync();
    return x.valid && y.valid;
}

inline bool narrow_inequality64(RegState& x, RegState& y) noexcept
{
    if (x.is_const() && y.is_const()) {
        if (x.var_off.value == y.var_off.value) {
            mark_dead(x, y);
            return false;
        }
        return true;
    }
    if (x.is_const() && !exclude_from_tnum64(y, x.var_off.value)) {
        mark_dead(x, y);
        return false;
    }
    if (y.is_const() && !exclude_from_tnum64(x, y.var_off.value)) {
        mark_dead(x, y);
        return false;
    }
    return x.valid && y.valid;
}

inline bool narrow_inequality32(RegState& x, RegState& y) noexcept
{
    std::uint32_t xv = 0;
    std::uint32_t yv = 0;
    const bool xc = x.is_const32(xv);
    const bool yc = y.is_const32(yv);
    if (xc && yc) {
        if (xv == yv) {
            mark_dead(x, y);
            return false;
        }
        return true;
    }
    if (xc && !exclude_from_tnum32(y, xv)) {
        mark_dead(x, y);
        return false;
    }
    if (yc && !exclude_from_tnum32(x, yv)) {
        mark_dead(x, y);
        return false;
    }
    return x.valid && y.valid;
}

inline bool narrow_relation(RegState& x, RegState& y, Relation rel,
                            bool is32) noexcept
{
    switch (rel) {
    case Relation::Lt:
    case Relation::Le:
    case Relation::Gt:
    case Relation::Ge:
        if (is32)
            return narrow_unsigned32(x, y, rel);
        return narrow_unsigned64(x, y, rel);
    case Relation::Eq:
        return is32 ? narrow_equality32(x, y)
                    : narrow_equality64(x, y);
    case Relation::Ne:
        return is32 ? narrow_inequality32(x, y)
                    : narrow_inequality64(x, y);
    }
    return false;
}

inline bool narrow_signed_relation(RegState& x, RegState& y,
                                   Relation rel, bool is32) noexcept
{
    switch (rel) {
    case Relation::Lt:
    case Relation::Le:
    case Relation::Gt:
    case Relation::Ge:
        if (is32)
            return narrow_signed32(x, y, rel);
        return narrow_signed64(x, y, rel);
    case Relation::Eq:
        return is32 ? narrow_equality32(x, y)
                    : narrow_equality64(x, y);
    case Relation::Ne:
        return is32 ? narrow_inequality32(x, y)
                    : narrow_inequality64(x, y);
    }
    return false;
}

inline BranchPaths branch_same_register(const RegState& state,
                                        CompareOp op, bool is32)
{
    (void)is32;
    BranchPaths result{};
    result.dst_true = state;
    result.src_true = state;
    result.dst_false = state;
    result.src_false = state;

    switch (op) {
    case CompareOp::JGT:
    case CompareOp::JLT:
    case CompareOp::JSGT:
    case CompareOp::JSLT:
    case CompareOp::JNE:
        result.true_possible = false;
        result.false_possible = state.valid;
        result.dst_true.valid = false;
        result.src_true.valid = false;
        break;
    case CompareOp::JGE:
    case CompareOp::JLE:
    case CompareOp::JSGE:
    case CompareOp::JSLE:
    case CompareOp::JEQ:
        result.true_possible = state.valid;
        result.false_possible = false;
        result.dst_false.valid = false;
        result.src_false.valid = false;
        break;
    }
    return result;
}

inline BranchPaths branch_narrow(const RegState& dst, const RegState& src,
                                 CompareOp op, bool is32 = false,
                                 bool same_value = false)
{
    if (same_value)
        return branch_same_register(dst, op, is32);

    BranchPaths result{};
    result.dst_true = dst;
    result.src_true = src;
    result.dst_false = dst;
    result.src_false = src;

    const Relation true_rel = relation_of(op, true);
    const Relation false_rel = relation_of(op, false);
    const bool signed_cmp = is_signed_compare(op);

    const bool true_ok =
        signed_cmp
            ? narrow_signed_relation(result.dst_true, result.src_true,
                                     true_rel, is32)
            : narrow_relation(result.dst_true, result.src_true,
                              true_rel, is32);
    result.true_possible =
        true_ok && result.dst_true.valid && result.src_true.valid &&
        result.dst_true.has_concrete_value() &&
        result.src_true.has_concrete_value();

    const bool false_ok =
        signed_cmp
            ? narrow_signed_relation(result.dst_false, result.src_false,
                                     false_rel, is32)
            : narrow_relation(result.dst_false, result.src_false,
                              false_rel, is32);
    result.false_possible =
        false_ok && result.dst_false.valid && result.src_false.valid &&
        result.dst_false.has_concrete_value() &&
        result.src_false.has_concrete_value();

    return result;
}

// Kernel-style immediate-comparison helper.  true_reg and false_reg are the
// two path clones of the destination register before the branch; each one is
// narrowed independently against the immediate.
inline void reg_set_min_max(RegState& true_reg, RegState& false_reg,
                            std::uint64_t val, std::uint32_t val32,
                            CompareOp op, bool is_jmp32)
{
    const std::uint64_t imm =
        is_jmp32 ? static_cast<std::uint64_t>(val32) : val;
    const RegState source = RegState::constant(imm);
    const BranchPaths true_path =
        branch_narrow(true_reg, source, op, is_jmp32);
    const BranchPaths false_path =
        branch_narrow(false_reg, source, op, is_jmp32);
    true_reg = true_path.dst_true;
    false_reg = false_path.dst_false;
}

inline bool evaluate_compare(std::uint64_t x, std::uint64_t y,
                             CompareOp op, bool is32) noexcept
{
    if (is32) {
        const std::uint32_t a = low32(x);
        const std::uint32_t b = low32(y);
        const std::int32_t sa = u32_as_s32(a);
        const std::int32_t sb = u32_as_s32(b);
        switch (op) {
        case CompareOp::JGT:
            return a > b;
        case CompareOp::JGE:
            return a >= b;
        case CompareOp::JLT:
            return a < b;
        case CompareOp::JLE:
            return a <= b;
        case CompareOp::JSGT:
            return sa > sb;
        case CompareOp::JSGE:
            return sa >= sb;
        case CompareOp::JSLT:
            return sa < sb;
        case CompareOp::JSLE:
            return sa <= sb;
        case CompareOp::JEQ:
            return a == b;
        case CompareOp::JNE:
            return a != b;
        }
        return false;
    }

    const std::int64_t sx = u64_as_s64(x);
    const std::int64_t sy = u64_as_s64(y);
    switch (op) {
    case CompareOp::JGT:
        return x > y;
    case CompareOp::JGE:
        return x >= y;
    case CompareOp::JLT:
        return x < y;
    case CompareOp::JLE:
        return x <= y;
    case CompareOp::JSGT:
        return sx > sy;
    case CompareOp::JSGE:
        return sx >= sy;
    case CompareOp::JSLT:
        return sx < sy;
    case CompareOp::JSLE:
        return sx <= sy;
    case CompareOp::JEQ:
        return x == y;
    case CompareOp::JNE:
        return x != y;
    }
    return false;
}

} // namespace ebpf

#endif
