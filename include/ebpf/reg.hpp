#ifndef EBPF_REG_HPP
#define EBPF_REG_HPP

#include "bounds.hpp"
#include "tnum.hpp"

#include <algorithm>
#include <cstdint>

namespace ebpf {

// Scalar register state: a tnum plus the four interval views.  The concrete
// set is the intersection of all five constraints.  Every refinement below
// only removes a value when the removed value cannot satisfy all current
// constraints, so concrete members are preserved.
class RegState {
public:
    tnum var_off = tnum::unknown();
    ScalarBounds bounds{};
    bool valid = true;

    static RegState unknown()
    {
        return RegState{};
    }

    static RegState constant(std::uint64_t v)
    {
        RegState state;
        state.var_off = tnum::constant(v);
        state.bounds.umin_value = v;
        state.bounds.umax_value = v;
        state.bounds.smin_value = u64_as_s64(v);
        state.bounds.smax_value = u64_as_s64(v);
        const std::uint32_t v32 = low32(v);
        state.bounds.u32_min_value = v32;
        state.bounds.u32_max_value = v32;
        state.bounds.s32_min_value = u32_as_s32(v32);
        state.bounds.s32_max_value = u32_as_s32(v32);
        state.sync();
        return state;
    }

    bool is_valid() const noexcept
    {
        return valid && bounds.intervals_valid();
    }

    bool satisfies_full_bounds(std::uint64_t v) const noexcept
    {
        const std::uint32_t v32 = low32(v);
        return v >= bounds.umin_value && v <= bounds.umax_value &&
               u64_as_s64(v) >= bounds.smin_value &&
               u64_as_s64(v) <= bounds.smax_value &&
               v32 >= bounds.u32_min_value &&
               v32 <= bounds.u32_max_value &&
               u32_as_s32(v32) >= bounds.s32_min_value &&
               u32_as_s32(v32) <= bounds.s32_max_value;
    }

    bool contains(std::uint64_t v) const noexcept
    {
        return is_valid() && var_off.contains(v) &&
               satisfies_full_bounds(v);
    }

    bool is_const() const noexcept
    {
        if (!is_valid() || !var_off.is_const())
            return false;
        const std::uint64_t v = var_off.value;
        return bounds.umin_value == v && bounds.umax_value == v &&
               bounds.smin_value == u64_as_s64(v) &&
               bounds.smax_value == u64_as_s64(v) &&
               bounds.u32_min_value == low32(v) &&
               bounds.u32_max_value == low32(v) &&
               bounds.s32_min_value == u32_as_s32(low32(v)) &&
               bounds.s32_max_value == u32_as_s32(low32(v));
    }

    bool is_const32(std::uint32_t& value) const noexcept
    {
        if (!is_valid() || !has_concrete_value())
            return false;
        if (bounds.u32_min_value != bounds.u32_max_value)
            return false;
        const std::uint32_t v = bounds.u32_min_value;
        if (!tnum_subreg(var_off).contains(v))
            return false;
        if (u32_as_s32(v) < bounds.s32_min_value ||
            u32_as_s32(v) > bounds.s32_max_value)
            return false;
        value = v;
        return true;
    }

    bool tighten_u(std::uint64_t lo, std::uint64_t hi) noexcept
    {
        if (!valid)
            return false;
        if (lo > hi) {
            valid = false;
            return false;
        }
        const std::uint64_t nlo = std::max(bounds.umin_value, lo);
        const std::uint64_t nhi = std::min(bounds.umax_value, hi);
        if (nlo > nhi) {
            valid = false;
            return false;
        }
        const bool changed =
            nlo != bounds.umin_value || nhi != bounds.umax_value;
        bounds.umin_value = nlo;
        bounds.umax_value = nhi;
        return changed;
    }

    bool tighten_s(std::int64_t lo, std::int64_t hi) noexcept
    {
        if (!valid)
            return false;
        if (lo > hi) {
            valid = false;
            return false;
        }
        const std::int64_t nlo = std::max(bounds.smin_value, lo);
        const std::int64_t nhi = std::min(bounds.smax_value, hi);
        if (nlo > nhi) {
            valid = false;
            return false;
        }
        const bool changed =
            nlo != bounds.smin_value || nhi != bounds.smax_value;
        bounds.smin_value = nlo;
        bounds.smax_value = nhi;
        return changed;
    }

    bool tighten_u32(std::uint32_t lo, std::uint32_t hi) noexcept
    {
        if (!valid)
            return false;
        if (lo > hi) {
            valid = false;
            return false;
        }
        const std::uint32_t nlo =
            std::max(bounds.u32_min_value, lo);
        const std::uint32_t nhi =
            std::min(bounds.u32_max_value, hi);
        if (nlo > nhi) {
            valid = false;
            return false;
        }
        const bool changed =
            nlo != bounds.u32_min_value || nhi != bounds.u32_max_value;
        bounds.u32_min_value = nlo;
        bounds.u32_max_value = nhi;
        return changed;
    }

    bool tighten_s32(std::int32_t lo, std::int32_t hi) noexcept
    {
        if (!valid)
            return false;
        if (lo > hi) {
            valid = false;
            return false;
        }
        const std::int32_t nlo =
            std::max(bounds.s32_min_value, lo);
        const std::int32_t nhi =
            std::min(bounds.s32_max_value, hi);
        if (nlo > nhi) {
            valid = false;
            return false;
        }
        const bool changed =
            nlo != bounds.s32_min_value || nhi != bounds.s32_max_value;
        bounds.s32_min_value = nlo;
        bounds.s32_max_value = nhi;
        return changed;
    }

    // Derive all four interval views from the tnum.
    bool update_reg_bounds() noexcept
    {
        if (!valid)
            return false;

        bool changed = false;
        changed |= tighten_u(var_off.min_value(), var_off.max_value());
        if (!valid)
            return changed;

        const std::uint64_t signed_lo_bits =
            var_off.value | (var_off.mask & S64_SIGN_BIT);
        const std::uint64_t signed_hi_bits =
            var_off.value | (var_off.mask & ~S64_SIGN_BIT);
        changed |= tighten_s(u64_as_s64(signed_lo_bits),
                             u64_as_s64(signed_hi_bits));
        if (!valid)
            return changed;

        const std::uint32_t v32 = low32(var_off.value);
        const std::uint32_t m32 = low32(var_off.mask);
        changed |= tighten_u32(v32, v32 | m32);
        if (!valid)
            return changed;

        const std::uint32_t s32_lo_bits = v32 | (m32 & S32_SIGN_BIT);
        const std::uint32_t s32_hi_bits = v32 | (m32 & ~S32_SIGN_BIT);
        changed |= tighten_s32(u32_as_s32(s32_lo_bits),
                               u32_as_s32(s32_hi_bits));
        return changed;
    }

    // Kernel __reg_deduce_bounds: transfer information between signed and
    // unsigned intervals when one of them cannot cross the sign boundary.
    bool reg_deduce_bounds() noexcept
    {
        if (!valid)
            return false;

        bool changed = false;
        if (bounds.smin_value >= 0) {
            changed |= tighten_u(
                static_cast<std::uint64_t>(bounds.smin_value),
                static_cast<std::uint64_t>(bounds.smax_value));
            if (valid)
                changed |= tighten_s(u64_as_s64(bounds.umin_value),
                                     u64_as_s64(bounds.umax_value));
        } else if (bounds.smax_value < 0) {
            changed |= tighten_u(s64_as_u64(bounds.smin_value),
                                 s64_as_u64(bounds.smax_value));
            if (valid)
                changed |= tighten_s(u64_as_s64(bounds.umin_value),
                                     u64_as_s64(bounds.umax_value));
        } else {
            if (bounds.umax_value <= S64_MAX_VALUE) {
                changed |= tighten_s(
                    static_cast<std::int64_t>(bounds.umin_value),
                    static_cast<std::int64_t>(bounds.umax_value));
            } else if (bounds.umin_value >= S64_SIGN_BIT) {
                changed |= tighten_s(u64_as_s64(bounds.umin_value),
                                     u64_as_s64(bounds.umax_value));
            }
        }
        return changed;
    }

    // Kernel __reg_bound_offset: intersect the tnum with the aligned block
    // induced by the unsigned 64-bit and 32-bit subregister ranges.
    bool reg_bound_offset() noexcept
    {
        if (!valid)
            return false;

        bool changed = false;
        const tnum range64 = tnum_range(bounds.umin_value,
                                        bounds.umax_value);
        tnum next64{};
        if (!tnum_intersect(var_off, range64, next64)) {
            valid = false;
            return changed;
        }
        changed |= next64 != var_off;
        var_off = next64;

        const tnum low = tnum_subreg(var_off);
        const tnum range32 = tnum_range(
            static_cast<std::uint64_t>(bounds.u32_min_value),
            static_cast<std::uint64_t>(bounds.u32_max_value));
        tnum next32{};
        if (!tnum_intersect(low, range32, next32)) {
            valid = false;
            return changed;
        }

        const tnum low_constraint{
            next32.value, next32.mask | 0xffffffff00000000ULL};
        tnum merged{};
        if (!tnum_intersect(var_off, low_constraint, merged)) {
            valid = false;
            return changed;
        }
        changed |= merged != var_off;
        var_off = merged;
        return changed;
    }

    // A 64-bit interval contained in a single 2^32 block also constrains the
    // low 32 bits, and conversely a low-32 interval constrains such a 64-bit
    // interval.
    bool update_reg32_from_64() noexcept
    {
        if (!valid)
            return false;
        if ((bounds.umin_value >> 32) != (bounds.umax_value >> 32))
            return false;
        return tighten_u32(low32(bounds.umin_value),
                           low32(bounds.umax_value));
    }

    bool update_u_from_u32() noexcept
    {
        if (!valid)
            return false;
        if ((bounds.umin_value >> 32) != (bounds.umax_value >> 32))
            return false;
        const std::uint64_t base =
            bounds.umin_value & ~std::uint64_t{0xffffffff};
        const std::uint64_t lo =
            base + static_cast<std::uint64_t>(bounds.u32_min_value);
        const std::uint64_t hi =
            base + static_cast<std::uint64_t>(bounds.u32_max_value);
        return tighten_u(lo, hi);
    }

    // Kernel __reg32_deduce_bounds.
    bool reg32_deduce_bounds() noexcept
    {
        if (!valid)
            return false;

        bool changed = false;
        if (bounds.s32_min_value >= 0) {
            changed |= tighten_u32(
                static_cast<std::uint32_t>(bounds.s32_min_value),
                static_cast<std::uint32_t>(bounds.s32_max_value));
            if (valid)
                changed |= tighten_s32(
                    u32_as_s32(bounds.u32_min_value),
                    u32_as_s32(bounds.u32_max_value));
        } else if (bounds.s32_max_value < 0) {
            changed |= tighten_u32(
                s32_as_u32(bounds.s32_min_value),
                s32_as_u32(bounds.s32_max_value));
            if (valid)
                changed |= tighten_s32(
                    u32_as_s32(bounds.u32_min_value),
                    u32_as_s32(bounds.u32_max_value));
        } else {
            if (bounds.u32_max_value <= S32_MAX_VALUE) {
                changed |= tighten_s32(
                    u32_as_s32(bounds.u32_min_value),
                    u32_as_s32(bounds.u32_max_value));
            } else if (bounds.u32_min_value >= S32_SIGN_BIT) {
                changed |= tighten_s32(
                    u32_as_s32(bounds.u32_min_value),
                    u32_as_s32(bounds.u32_max_value));
            }
        }
        return changed;
    }

    void sync() noexcept
    {
        if (!bounds.intervals_valid())
            valid = false;
        if (!var_off.well_formed())
            valid = false;

        // The domain is finite and every step is an intersection, so this
        // reaches a fixed point.  The cap is defensive only.
        for (unsigned int round = 0; round < 64 && valid; ++round) {
            bool changed = false;
            changed |= update_reg_bounds();
            changed |= reg_deduce_bounds();
            changed |= reg_bound_offset();
            changed |= update_reg32_from_64();
            changed |= update_u_from_u32();
            changed |= reg32_deduce_bounds();
            if (!changed)
                break;
        }
    }

    // Necessary-condition emptiness test.  False means the state is
    // definitely empty; true is conservative.
    bool has_concrete_value() const noexcept
    {
        if (!is_valid())
            return false;
        if (!u_s_overlap64())
            return false;
        if (!u_s_overlap32())
            return false;
        if (var_off.is_const() && !satisfies_full_bounds(var_off.value))
            return false;
        return true;
    }

private:
    bool u_s_overlap64() const noexcept
    {
        if (bounds.smin_value >= 0) {
            return u64_overlap(
                bounds.umin_value, bounds.umax_value,
                static_cast<std::uint64_t>(bounds.smin_value),
                static_cast<std::uint64_t>(bounds.smax_value));
        }
        if (bounds.smax_value < 0) {
            return u64_overlap(bounds.umin_value, bounds.umax_value,
                               s64_as_u64(bounds.smin_value),
                               s64_as_u64(bounds.smax_value));
        }
        const bool negative_part = u64_overlap(
            bounds.umin_value, bounds.umax_value,
            s64_as_u64(bounds.smin_value), U64_MAX_VALUE);
        const bool positive_part = u64_overlap(
            bounds.umin_value, bounds.umax_value, 0,
            static_cast<std::uint64_t>(bounds.smax_value));
        return negative_part || positive_part;
    }

    bool u_s_overlap32() const noexcept
    {
        if (bounds.s32_min_value >= 0) {
            return u32_overlap(
                bounds.u32_min_value, bounds.u32_max_value,
                static_cast<std::uint32_t>(bounds.s32_min_value),
                static_cast<std::uint32_t>(bounds.s32_max_value));
        }
        if (bounds.s32_max_value < 0) {
            return u32_overlap(bounds.u32_min_value,
                               bounds.u32_max_value,
                               s32_as_u32(bounds.s32_min_value),
                               s32_as_u32(bounds.s32_max_value));
        }
        const bool negative_part = u32_overlap(
            bounds.u32_min_value, bounds.u32_max_value,
            s32_as_u32(bounds.s32_min_value), U32_MAX_VALUE);
        const bool positive_part = u32_overlap(
            bounds.u32_min_value, bounds.u32_max_value, 0,
            static_cast<std::uint32_t>(bounds.s32_max_value));
        return negative_part || positive_part;
    }

    static bool u64_overlap(std::uint64_t alo, std::uint64_t ahi,
                            std::uint64_t blo,
                            std::uint64_t bhi) noexcept
    {
        return alo <= bhi && blo <= ahi;
    }

    static bool u32_overlap(std::uint32_t alo, std::uint32_t ahi,
                            std::uint32_t blo,
                            std::uint32_t bhi) noexcept
    {
        return alo <= bhi && blo <= ahi;
    }
};

inline bool reg_deduce_bounds(RegState& state) noexcept
{
    return state.reg_deduce_bounds();
}

inline bool reg_bound_offset(RegState& state) noexcept
{
    return state.reg_bound_offset();
}

inline void reg_bounds_sync(RegState& state) noexcept
{
    state.sync();
}

} // namespace ebpf

#endif
