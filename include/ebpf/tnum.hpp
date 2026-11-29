#ifndef EBPF_TNUM_HPP
#define EBPF_TNUM_HPP

#include <cstdint>

namespace ebpf {

// Tristate number from the Linux BPF verifier.
//
// A tnum denotes every value v such that (v & ~mask) == value.  The
// representation invariant is (value & mask) == 0: mask bits are unknown,
// while ~mask bits are fixed to the corresponding bits of value.
struct tnum {
    std::uint64_t value;
    std::uint64_t mask;

    static constexpr tnum constant(std::uint64_t v) noexcept
    {
        return tnum{v, 0};
    }

    static constexpr tnum unknown() noexcept
    {
        return tnum{0, ~std::uint64_t{0}};
    }

    constexpr bool is_const() const noexcept { return mask == 0; }

    constexpr bool is_unknown() const noexcept
    {
        return mask == ~std::uint64_t{0};
    }

    constexpr bool well_formed() const noexcept
    {
        return (value & mask) == 0;
    }

    constexpr bool contains(std::uint64_t v) const noexcept
    {
        return (v & ~mask) == value;
    }

    constexpr std::uint64_t min_value() const noexcept { return value; }

    constexpr std::uint64_t max_value() const noexcept
    {
        return value | mask;
    }
};

using Tnum = tnum;

constexpr bool operator==(tnum a, tnum b) noexcept
{
    return a.value == b.value && a.mask == b.mask;
}

constexpr bool operator!=(tnum a, tnum b) noexcept
{
    return !(a == b);
}

constexpr tnum tnum_const(std::uint64_t v) noexcept
{
    return tnum::constant(v);
}

constexpr tnum tnum_unknown() noexcept
{
    return tnum::unknown();
}

inline tnum tnum_add(tnum a, tnum b) noexcept
{
    const std::uint64_t sm = a.mask + b.mask;
    const std::uint64_t sv = a.value + b.value;
    const std::uint64_t sigma = sm + sv;
    const std::uint64_t chi = sigma ^ sv;
    const std::uint64_t mu = chi | a.mask | b.mask;
    return tnum{sv & ~mu, mu};
}

inline tnum tnum_sub(tnum a, tnum b) noexcept
{
    const std::uint64_t dv = a.value - b.value;
    const std::uint64_t alpha = dv + a.mask;
    const std::uint64_t beta = dv - b.mask;
    const std::uint64_t chi = alpha ^ beta;
    const std::uint64_t mu = chi | a.mask | b.mask;
    return tnum{dv & ~mu, mu};
}

inline tnum tnum_and(tnum a, tnum b) noexcept
{
    const std::uint64_t alpha = a.value | a.mask;
    const std::uint64_t beta = b.value | b.mask;
    const std::uint64_t v = a.value & b.value;
    return tnum{v, alpha & beta & ~v};
}

inline tnum tnum_or(tnum a, tnum b) noexcept
{
    const std::uint64_t alpha = a.value | a.mask;
    const std::uint64_t beta = b.value | b.mask;
    const std::uint64_t v = a.value | b.value;
    return tnum{v, (alpha | beta) & ~v};
}

inline tnum tnum_xor(tnum a, tnum b) noexcept
{
    const std::uint64_t v = a.value ^ b.value;
    const std::uint64_t mu = a.mask | b.mask;
    return tnum{v & ~mu, mu};
}

inline std::uint64_t tnum_arshift_bits(std::uint64_t x,
                                       unsigned int shift) noexcept
{
    constexpr std::uint64_t sign = std::uint64_t{1} << 63;
    if (shift == 0)
        return x;
    if (shift >= 64)
        return (x & sign) != 0 ? ~std::uint64_t{0} : 0;
    const std::uint64_t fill =
        (x & sign) != 0 ? (~std::uint64_t{0} << (64u - shift)) : 0;
    return (x >> shift) | fill;
}

inline std::uint32_t tnum_arshift_bits32(std::uint32_t x,
                                         unsigned int shift) noexcept
{
    constexpr std::uint32_t sign = std::uint32_t{1} << 31;
    if (shift == 0)
        return x;
    if (shift >= 32)
        return (x & sign) != 0 ? ~std::uint32_t{0} : 0;
    const std::uint32_t fill =
        (x & sign) != 0 ? (~std::uint32_t{0} << (32u - shift)) : 0;
    return (x >> shift) | fill;
}

// Shift helpers follow eBPF's masking of the shift amount: 6 bits for
// 64-bit operations and 5 bits for 32-bit subregister operations.
inline tnum tnum_lshift(tnum a, unsigned int shift,
                        unsigned int width = 64) noexcept
{
    if (width == 32) {
        const unsigned int s = shift & 31u;
        const std::uint32_t v = static_cast<std::uint32_t>(a.value) << s;
        const std::uint32_t m = static_cast<std::uint32_t>(a.mask) << s;
        return tnum{v, m};
    }
    const unsigned int s = shift & 63u;
    return tnum{a.value << s, a.mask << s};
}

inline tnum tnum_rshift(tnum a, unsigned int shift,
                        unsigned int width = 64) noexcept
{
    if (width == 32) {
        const unsigned int s = shift & 31u;
        return tnum{static_cast<std::uint32_t>(a.value) >> s,
                    static_cast<std::uint32_t>(a.mask) >> s};
    }
    const unsigned int s = shift & 63u;
    return tnum{a.value >> s, a.mask >> s};
}

inline tnum tnum_arshift(tnum a, unsigned int shift,
                         unsigned int width = 64) noexcept
{
    if (width == 32) {
        const unsigned int s = shift & 31u;
        return tnum{tnum_arshift_bits32(static_cast<std::uint32_t>(a.value), s),
                    tnum_arshift_bits32(static_cast<std::uint32_t>(a.mask), s)};
    }
    const unsigned int s = shift & 63u;
    return tnum{tnum_arshift_bits(a.value, s),
                tnum_arshift_bits(a.mask, s)};
}

// Kernel helper for tnum_mul: add x shifted by each set bit of y to acc.
// Because x is passed as a mask-only tnum {0, x}, this accumulates only the
// uncertain component of the partial products.
inline tnum tnum_hma(tnum acc, std::uint64_t x,
                     std::uint64_t y) noexcept
{
    while (y != 0) {
        if ((y & 1u) != 0)
            acc = tnum_add(acc, tnum{0, x});
        y >>= 1;
        x <<= 1;
    }
    return acc;
}

// Kernel tnum_mul: start from the product of the known values, then use two
// high-multiply-add passes over the uncertainty masks.
inline tnum tnum_mul(tnum a, tnum b) noexcept
{
    const std::uint64_t product = a.value * b.value;
    tnum acc = tnum::constant(product);
    acc = tnum_hma(acc, a.mask, b.mask | b.value);
    return tnum_hma(acc, b.mask, a.value);
}

// Smallest power-of-two aligned tnum whose unknown suffix starts at the
// highest bit in which a and b differ.  Bits above that point form the fixed
// common prefix and are copied into value.
inline tnum tnum_range(std::uint64_t a, std::uint64_t b) noexcept
{
    if (a > b)
        return tnum::unknown();

    const std::uint64_t chi = a ^ b;
    if (chi == 0)
        return tnum::constant(a);

    unsigned int high = 0;
    for (std::uint64_t x = chi; x > 1; x >>= 1)
        ++high;

    const std::uint64_t mask =
        high == 63 ? ~std::uint64_t{0}
                   : ((std::uint64_t{1} << (high + 1)) - 1);
    return tnum{a & ~mask, mask};
}

inline tnum tnum_subreg(tnum a) noexcept
{
    return tnum{static_cast<std::uint32_t>(a.value),
                static_cast<std::uint32_t>(a.mask)};
}

// Precise tnum intersection.  A bit fixed in either operand is fixed in the
// intersection; conflicting fixed bits make the intersection empty.
inline bool tnum_intersect_precise(tnum a, tnum b, tnum& out) noexcept
{
    const std::uint64_t fixed_a = ~a.mask;
    const std::uint64_t fixed_b = ~b.mask;
    const std::uint64_t known = fixed_a | fixed_b;
    const std::uint64_t va = a.value & fixed_a;
    const std::uint64_t vb = b.value & fixed_b;
    const std::uint64_t conflict = (va ^ vb) & fixed_a & fixed_b;

    if (conflict != 0) {
        out = tnum::unknown();
        return false;
    }

    const std::uint64_t value = (va | vb) & known;
    const std::uint64_t mask = ~known;
    out = tnum{value & ~mask, mask};
    return true;
}

// Kernel tnum_intersect.  This is a conservative hull: if the operands
// disagree on a known bit the result keeps that bit unknown rather than
// reporting emptiness.
inline tnum tnum_intersect(tnum a, tnum b) noexcept
{
    const std::uint64_t v = a.value | b.value;
    const std::uint64_t mu = a.mask | b.mask;
    return tnum{v & ~mu, mu};
}

inline bool tnum_intersect(tnum a, tnum b, tnum& out) noexcept
{
    return tnum_intersect_precise(a, b, out);
}

// Least tnum containing both input sets.
inline tnum tnum_union(tnum a, tnum b) noexcept
{
    const std::uint64_t mask =
        a.mask | b.mask | (a.value ^ b.value);
    const std::uint64_t value = (a.value & b.value) & ~mask;
    return tnum{value, mask};
}

inline bool tnum_is_subset(tnum a, tnum b) noexcept
{
    return (a.mask & ~b.mask) == 0 &&
           (a.value & ~b.mask) == b.value;
}

} // namespace ebpf

#endif
