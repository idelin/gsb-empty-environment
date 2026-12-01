#include "ebpf_guard/verifier.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <limits>
#include <string>
#include <utility>

namespace ebpf_guard {

namespace {

using u128 = __uint128_t;
using i128 = __int128_t;

constexpr std::uint64_t U64_MAX = std::numeric_limits<std::uint64_t>::max();
constexpr std::int64_t I64_MIN = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t I64_MAX = std::numeric_limits<std::int64_t>::max();
constexpr std::uint64_t U32_MASK = 0xffffffffULL;
constexpr std::uint64_t SIGN64 = 1ULL << 63;

std::int16_t to_i16(std::uint16_t value) {
    std::int16_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::int32_t to_i32(std::uint32_t value) {
    std::int32_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::uint64_t bits_from_i64(std::int64_t value) {
    std::uint64_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

std::int64_t bits_from_u64(std::uint64_t value) {
    std::int64_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

const char* register_kind_name(RegisterKind kind) {
    switch (kind) {
        case RegisterKind::NotInitialized: return "NOT_INIT";
        case RegisterKind::Scalar: return "SCALAR_VALUE";
        case RegisterKind::ContextPointer: return "PTR_TO_CTX";
        case RegisterKind::StackPointer: return "PTR_TO_STACK";
        case RegisterKind::MapValuePointer: return "PTR_TO_MAP_VALUE";
        case RegisterKind::Mixed: return "MIXED";
    }
    return "UNKNOWN";
}

bool is_pointer_kind(RegisterKind kind) {
    return kind == RegisterKind::ContextPointer ||
           kind == RegisterKind::StackPointer ||
           kind == RegisterKind::MapValuePointer;
}

// Scalar abstraction.  The interval fields are hulls; tnum uses the kernel
// convention that t_value contains fixed one bits and t_mask contains bits
// that may be either zero or one.
struct ScalarDomain {
    std::int64_t s_lo = 0;
    std::int64_t s_hi = 0;
    std::uint64_t u_lo = 0;
    std::uint64_t u_hi = 0;
    std::uint64_t t_value = 0;
    std::uint64_t t_mask = U64_MAX;
};

ScalarDomain scalar_exact_u64(std::uint64_t value) {
    ScalarDomain domain;
    domain.s_lo = bits_from_u64(value);
    domain.s_hi = domain.s_lo;
    domain.u_lo = value;
    domain.u_hi = value;
    domain.t_value = value;
    domain.t_mask = 0;
    return domain;
}

ScalarDomain scalar_exact_i64(std::int64_t value) {
    return scalar_exact_u64(bits_from_i64(value));
}

ScalarDomain scalar_exact_u32(std::uint32_t value) {
    const std::uint64_t wide = value;
    ScalarDomain domain = scalar_exact_u64(wide);
    domain.s_lo = static_cast<std::int64_t>(wide);
    domain.s_hi = domain.s_lo;
    return domain;
}

ScalarDomain scalar_full_bits(unsigned bits) {
    ScalarDomain domain;
    if (bits == 64) {
        domain.s_lo = I64_MIN;
        domain.s_hi = I64_MAX;
        domain.u_lo = 0;
        domain.u_hi = U64_MAX;
        domain.t_value = 0;
        domain.t_mask = U64_MAX;
    } else {
        const std::uint64_t mask = (1ULL << bits) - 1ULL;
        domain.s_lo = 0;
        domain.s_hi = static_cast<std::int64_t>(mask);
        domain.u_lo = 0;
        domain.u_hi = mask;
        domain.t_value = 0;
        domain.t_mask = mask;
    }
    return domain;
}

void sync_signed_from_unsigned(ScalarDomain& domain) {
    if (domain.u_hi < SIGN64) {
        domain.s_lo = static_cast<std::int64_t>(domain.u_lo);
        domain.s_hi = static_cast<std::int64_t>(domain.u_hi);
    } else if (domain.u_lo >= SIGN64) {
        domain.s_lo = bits_from_u64(domain.u_lo);
        domain.s_hi = bits_from_u64(domain.u_hi);
    } else {
        domain.s_lo = I64_MIN;
        domain.s_hi = I64_MAX;
    }
}

ScalarDomain zero_extend_u32(std::uint64_t lo, std::uint64_t hi,
                            std::uint64_t t_value, std::uint64_t t_mask) {
    ScalarDomain domain;
    domain.u_lo = lo & U32_MASK;
    domain.u_hi = hi & U32_MASK;
    domain.s_lo = static_cast<std::int64_t>(domain.u_lo);
    domain.s_hi = static_cast<std::int64_t>(domain.u_hi);
    domain.t_value = t_value & U32_MASK;
    domain.t_mask = t_mask & U32_MASK;
    return domain;
}

std::uint64_t tnum_min(std::uint64_t value, std::uint64_t mask) {
    return value & ~mask;
}

std::uint64_t tnum_max(std::uint64_t value, std::uint64_t mask) {
    return value | mask;
}

struct Range64 {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
};

Range64 project_mod_u128(u128 lo, u128 hi, unsigned bits) {
    const u128 modulus = bits == 64 ? (u128)1 << 64 : (u128)1 << bits;
    const std::uint64_t max_value = static_cast<std::uint64_t>(modulus - 1);
    if (hi < lo) {
        return Range64{0, max_value};
    }
    const u128 count = hi - lo + 1;
    if (count >= modulus) {
        return Range64{0, max_value};
    }
    const u128 low_quotient = lo / modulus;
    const u128 high_quotient = hi / modulus;
    if (low_quotient != high_quotient) {
        return Range64{0, max_value};
    }
    return Range64{static_cast<std::uint64_t>(lo % modulus),
                   static_cast<std::uint64_t>(hi % modulus)};
}

Range64 project_signed_mod(i128 lo, i128 hi, unsigned bits) {
    const u128 modulus = bits == 64 ? (u128)1 << 64 : (u128)1 << bits;
    const std::uint64_t max_value = static_cast<std::uint64_t>(modulus - 1);
    if (hi < lo || static_cast<u128>(hi - lo + 1) >= modulus) {
        return Range64{0, max_value};
    }
    const i128 signed_modulus = static_cast<i128>(modulus);
    i128 floor_quotient = lo / signed_modulus;
    if (lo < 0 && lo % signed_modulus != 0) {
        --floor_quotient;
    }
    const i128 next_multiple = (floor_quotient + 1) * signed_modulus;
    if (next_multiple <= hi) {
        return Range64{0, max_value};
    }
    i128 remainder_lo = lo % signed_modulus;
    if (remainder_lo < 0) {
        remainder_lo += signed_modulus;
    }
    i128 remainder_hi = hi % signed_modulus;
    if (remainder_hi < 0) {
        remainder_hi += signed_modulus;
    }
    return Range64{static_cast<std::uint64_t>(remainder_lo),
                   static_cast<std::uint64_t>(remainder_hi)};
}

bool interval_has_bit(std::uint64_t lo, std::uint64_t hi, unsigned bit, bool one) {
    const u128 bit_mask = (u128)1 << bit;
    const u128 period = bit_mask * 2;
    const u128 left = lo;
    const u128 right = hi;
    for (unsigned block = 0; block < 2; ++block) {
        const u128 base = ((left / period) + block) * period;
        const u128 start = one ? base + bit_mask : base;
        const u128 end = one ? base + period - 1 : base + bit_mask - 1;
        if (start <= right && end >= left) {
            return true;
        }
    }
    return false;
}

std::pair<std::uint64_t, std::uint64_t> bitwise_range(
    std::uint8_t operation, std::uint64_t left_lo, std::uint64_t left_hi,
    std::uint64_t right_lo, std::uint64_t right_hi, unsigned bits) {
    std::uint64_t minimum = 0;
    std::uint64_t maximum = 0;
    for (unsigned bit = 0; bit < bits; ++bit) {
        const bool left_zero = interval_has_bit(left_lo, left_hi, bit, false);
        const bool left_one = interval_has_bit(left_lo, left_hi, bit, true);
        const bool right_zero = interval_has_bit(right_lo, right_hi, bit, false);
        const bool right_one = interval_has_bit(right_lo, right_hi, bit, true);
        bool output_zero = true;
        bool output_one = false;
        if (operation == BPF_ALU_AND) {
            output_zero = left_zero || right_zero;
            output_one = left_one && right_one;
        } else if (operation == BPF_ALU_OR) {
            output_zero = left_zero && right_zero;
            output_one = left_one || right_one;
        } else {
            output_zero = (left_zero && right_zero) || (left_one && right_one);
            output_one = (left_one && right_zero) || (left_zero && right_one);
        }
        if (!output_zero) {
            minimum |= 1ULL << bit;
        }
        if (output_one) {
            maximum |= 1ULL << bit;
        }
    }
    return std::make_pair(minimum, maximum);
}

std::pair<std::uint64_t, std::uint64_t> shift_range(
    std::uint8_t operation, std::uint64_t lo, std::uint64_t hi,
    unsigned shift, unsigned bits) {
    std::uint64_t minimum = 0;
    std::uint64_t maximum = 0;
    for (unsigned bit = 0; bit < bits; ++bit) {
        unsigned source_bit = bit;
        bool constant_zero = false;
        if (operation == BPF_ALU_LSH) {
            if (bit < shift) {
                constant_zero = true;
            } else {
                source_bit = bit - shift;
            }
        } else if (operation == BPF_ALU_RSH) {
            if (bit + shift >= bits) {
                constant_zero = true;
            } else {
                source_bit = bit + shift;
            }
        } else {
            source_bit = std::min(bits - 1, bit + shift);
        }
        bool can_zero = true;
        bool can_one = false;
        if (!constant_zero) {
            can_zero = interval_has_bit(lo, hi, source_bit, false);
            can_one = interval_has_bit(lo, hi, source_bit, true);
        }
        if (!can_zero) {
            minimum |= 1ULL << bit;
        }
        if (can_one) {
            maximum |= 1ULL << bit;
        }
    }
    return std::make_pair(minimum, maximum);
}

std::pair<std::uint64_t, std::uint64_t> tnum_and(
    std::uint64_t av, std::uint64_t am, std::uint64_t bv, std::uint64_t bm) {
    const std::uint64_t mask = (am & (bv | bm)) | (bm & (av | am));
    const std::uint64_t value = (av & bv) & ~mask;
    return std::make_pair(value, mask);
}

std::pair<std::uint64_t, std::uint64_t> tnum_or(
    std::uint64_t av, std::uint64_t am, std::uint64_t bv, std::uint64_t bm) {
    const std::uint64_t mask = (am & ~bv) | (bm & ~av);
    const std::uint64_t value = (av | bv) & ~mask;
    return std::make_pair(value, mask);
}

std::pair<std::uint64_t, std::uint64_t> tnum_xor(
    std::uint64_t av, std::uint64_t am, std::uint64_t bv, std::uint64_t bm) {
    const std::uint64_t mask = am | bm;
    const std::uint64_t value = (av ^ bv) & ~mask;
    return std::make_pair(value, mask);
}

std::pair<std::uint64_t, std::uint64_t> tnum_shift_left(
    std::uint64_t value, std::uint64_t mask, unsigned shift, unsigned bits) {
    const std::uint64_t width_mask = bits == 64 ? U64_MAX : ((1ULL << bits) - 1ULL);
    return std::make_pair((value << shift) & width_mask,
                          (mask << shift) & width_mask);
}

std::pair<std::uint64_t, std::uint64_t> tnum_shift_right(
    std::uint64_t value, std::uint64_t mask, unsigned shift) {
    return std::make_pair(value >> shift, mask >> shift);
}

std::pair<std::uint64_t, std::uint64_t> tnum_arithmetic_shift_right(
    std::uint64_t value, std::uint64_t mask, unsigned shift, unsigned bits) {
    if (shift == 0) {
        return std::make_pair(value, mask);
    }
    auto result = tnum_shift_right(value, mask, shift);
    const std::uint64_t width_mask = bits == 64 ? U64_MAX : ((1ULL << bits) - 1ULL);
    const std::uint64_t sign_bit = 1ULL << (bits - 1);
    const std::uint64_t extension_mask = (U64_MAX << (bits - shift)) & width_mask;
    result.first &= width_mask;
    result.second &= width_mask;
    if ((value & sign_bit) != 0 && (mask & sign_bit) == 0) {
        result.first |= extension_mask;
        result.second &= ~extension_mask;
    } else if ((value & sign_bit) == 0 && (mask & sign_bit) == 0) {
        result.first &= ~extension_mask;
        result.second &= ~extension_mask;
    } else {
        result.first &= ~extension_mask;
        result.second |= extension_mask;
    }
    return result;
}

struct WidthDomain {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
    std::uint64_t t_value = 0;
    std::uint64_t t_mask = 0;
};

WidthDomain project_width(const ScalarDomain& domain, unsigned bits) {
    if (bits == 64) {
        return WidthDomain{domain.u_lo, domain.u_hi, domain.t_value, domain.t_mask};
    }
    const Range64 interval = project_mod_u128(
        static_cast<u128>(domain.u_lo), static_cast<u128>(domain.u_hi), bits);
    const std::uint64_t t_low = tnum_min(domain.t_value, domain.t_mask) & U32_MASK;
    const std::uint64_t t_high = tnum_max(domain.t_value, domain.t_mask) & U32_MASK;
    std::uint64_t lo = std::max(interval.lo, t_low);
    std::uint64_t hi = std::min(interval.hi, t_high);
    if (lo > hi) {
        lo = t_low;
        hi = t_high;
    }
    return WidthDomain{lo, hi, domain.t_value & U32_MASK, domain.t_mask & U32_MASK};
}

void combine_interval_and_tnum(WidthDomain& domain, unsigned bits) {
    const std::uint64_t width_mask = bits == 64 ? U64_MAX : U32_MASK;
    const std::uint64_t t_low = tnum_min(domain.t_value, domain.t_mask) & width_mask;
    const std::uint64_t t_high = tnum_max(domain.t_value, domain.t_mask) & width_mask;
    domain.lo = std::max(domain.lo, t_low);
    domain.hi = std::min(domain.hi, t_high);
    if (domain.lo > domain.hi) {
        domain.lo = t_low;
        domain.hi = t_high;
    }
}

struct AluResult {
    ScalarDomain domain;
    bool invalid_shift = false;
    bool divide_by_zero = false;
};

AluResult compute_alu(std::uint8_t operation, const ScalarDomain& left,
                      const ScalarDomain& right, bool thirty_two_bit) {
    const unsigned bits = thirty_two_bit ? 32U : 64U;
    const std::uint64_t width_mask = bits == 64 ? U64_MAX : U32_MASK;
    WidthDomain l = project_width(left, bits);
    WidthDomain r = project_width(right, bits);
    WidthDomain out;

    switch (operation) {
        case BPF_ALU_AND:
        case BPF_ALU_OR:
        case BPF_ALU_XOR: {
            auto range = bitwise_range(operation, l.lo, l.hi, r.lo, r.hi, bits);
            out.lo = range.first;
            out.hi = range.second;
            std::pair<std::uint64_t, std::uint64_t> tnum;
            if (operation == BPF_ALU_AND) {
                tnum = tnum_and(l.t_value, l.t_mask, r.t_value, r.t_mask);
            } else if (operation == BPF_ALU_OR) {
                tnum = tnum_or(l.t_value, l.t_mask, r.t_value, r.t_mask);
            } else {
                tnum = tnum_xor(l.t_value, l.t_mask, r.t_value, r.t_mask);
            }
            out.t_value = tnum.first & width_mask;
            out.t_mask = tnum.second & width_mask;
            combine_interval_and_tnum(out, bits);
            break;
        }
        case BPF_ALU_LSH:
        case BPF_ALU_RSH:
        case BPF_ALU_ARSH: {
            if (r.t_mask == 0 && r.lo == r.hi) {
                const unsigned shift = static_cast<unsigned>(r.t_value);
                if (shift >= bits) {
                    return AluResult{ScalarDomain{}, true, false};
                }
                auto range = shift_range(operation, l.lo, l.hi, shift, bits);
                out.lo = range.first;
                out.hi = range.second;
                std::pair<std::uint64_t, std::uint64_t> tnum;
                if (operation == BPF_ALU_LSH) {
                    tnum = tnum_shift_left(l.t_value, l.t_mask, shift, bits);
                } else if (operation == BPF_ALU_RSH) {
                    tnum = tnum_shift_right(l.t_value, l.t_mask, shift);
                    out.t_value = tnum.first & width_mask;
                    out.t_mask = tnum.second & width_mask;
                } else {
                    tnum = tnum_arithmetic_shift_right(l.t_value, l.t_mask, shift, bits);
                }
                if (operation != BPF_ALU_RSH) {
                    out.t_value = tnum.first;
                    out.t_mask = tnum.second;
                }
                combine_interval_and_tnum(out, bits);
            } else {
                out.lo = 0;
                out.hi = width_mask;
                out.t_value = 0;
                out.t_mask = width_mask;
            }
            break;
        }
        case BPF_ALU_ADD: {
            Range64 range = project_mod_u128(
                static_cast<u128>(l.lo) + r.lo,
                static_cast<u128>(l.hi) + r.hi, bits);
            out.lo = range.lo;
            out.hi = range.hi;
            if (l.t_mask == 0 && r.t_mask == 0) {
                out.t_value = (l.t_value + r.t_value) & width_mask;
                out.t_mask = 0;
            } else {
                out.t_value = 0;
                out.t_mask = width_mask;
            }
            break;
        }
        case BPF_ALU_SUB:
        case BPF_ALU_NEG: {
            std::uint64_t right_lo = r.lo;
            std::uint64_t right_hi = r.hi;
            std::uint64_t right_tv = r.t_value;
            std::uint64_t right_tm = r.t_mask;
            if (operation == BPF_ALU_NEG) {
                right_lo = 0;
                right_hi = 0;
                right_tv = 0;
                right_tm = 0;
            }
            const i128 raw_lo = static_cast<i128>(l.lo) - static_cast<i128>(right_hi);
            const i128 raw_hi = static_cast<i128>(l.hi) - static_cast<i128>(right_lo);
            Range64 range = project_signed_mod(raw_lo, raw_hi, bits);
            out.lo = range.lo;
            out.hi = range.hi;
            if (l.t_mask == 0 && right_tm == 0) {
                out.t_value = (l.t_value - right_tv) & width_mask;
                out.t_mask = 0;
            } else {
                out.t_value = 0;
                out.t_mask = width_mask;
            }
            break;
        }
        case BPF_ALU_MUL: {
            Range64 range = project_mod_u128(
                static_cast<u128>(l.lo) * r.lo,
                static_cast<u128>(l.hi) * r.hi, bits);
            out.lo = range.lo;
            out.hi = range.hi;
            if (l.t_mask == 0 && r.t_mask == 0) {
                out.t_value = static_cast<std::uint64_t>(
                    static_cast<u128>(l.t_value) * r.t_value & width_mask);
                out.t_mask = 0;
            } else {
                out.t_value = 0;
                out.t_mask = width_mask;
            }
            break;
        }
        case BPF_ALU_DIV: {
            if (r.lo == r.hi && r.lo == 0) {
                return AluResult{ScalarDomain{}, false, true};
            }
            if (r.lo > 0) {
                out.lo = l.lo / r.hi;
                out.hi = l.hi / r.lo;
            } else {
                out.lo = 0;
                out.hi = width_mask;
            }
            out.t_value = 0;
            out.t_mask = width_mask;
            break;
        }
        case BPF_ALU_MOD: {
            if (r.lo == r.hi && r.lo == 0) {
                return AluResult{ScalarDomain{}, false, true};
            }
            if (r.lo > 0) {
                out.lo = 0;
                out.hi = r.hi - 1;
            } else {
                out.lo = 0;
                out.hi = width_mask;
            }
            out.t_value = 0;
            out.t_mask = width_mask;
            break;
        }
        default:
            out.lo = 0;
            out.hi = width_mask;
            out.t_value = 0;
            out.t_mask = width_mask;
            break;
    }

    combine_interval_and_tnum(out, bits);
    AluResult result;
    if (thirty_two_bit) {
        result.domain = zero_extend_u32(out.lo, out.hi, out.t_value, out.t_mask);
    } else {
        result.domain.u_lo = out.lo;
        result.domain.u_hi = out.hi;
        result.domain.t_value = out.t_value;
        result.domain.t_mask = out.t_mask;
        sync_signed_from_unsigned(result.domain);
    }
    return result;
}

enum class CondKind {
    Equal,
    NotEqual,
    UnsignedGreater,
    UnsignedGreaterEqual,
    UnsignedLess,
    UnsignedLessEqual,
    SignedGreater,
    SignedGreaterEqual,
    SignedLess,
    SignedLessEqual,
    BitSet
};

struct CondInfo {
    CondKind kind = CondKind::Equal;
    bool thirty_two_bit = false;
    bool source_x = false;
};

bool decode_conditional(const Instruction& instruction, CondInfo& info) {
    const std::uint8_t cls = static_cast<std::uint8_t>(instruction.code & BPF_CLASS_MASK);
    if (cls != BPF_JMP && cls != BPF_JMP32) {
        return false;
    }
    if (instruction.code == BPF_CALL || instruction.code == BPF_EXIT) {
        return false;
    }
    const std::uint8_t operation = static_cast<std::uint8_t>(instruction.code & 0xf0U);
    info.thirty_two_bit = (cls == BPF_JMP32);
    info.source_x = (instruction.code & BPF_SRC_X) != 0;
    switch (operation) {
        case BPF_JEQ: info.kind = CondKind::Equal; return true;
        case BPF_JNE: info.kind = CondKind::NotEqual; return true;
        case BPF_JGT: info.kind = CondKind::UnsignedGreater; return true;
        case BPF_JGE: info.kind = CondKind::UnsignedGreaterEqual; return true;
        case BPF_JLT: info.kind = CondKind::UnsignedLess; return true;
        case BPF_JLE: info.kind = CondKind::UnsignedLessEqual; return true;
        case BPF_JSGT: info.kind = CondKind::SignedGreater; return true;
        case BPF_JSGE: info.kind = CondKind::SignedGreaterEqual; return true;
        case BPF_JSLT: info.kind = CondKind::SignedLess; return true;
        case BPF_JSLE: info.kind = CondKind::SignedLessEqual; return true;
        case BPF_JSET: info.kind = CondKind::BitSet; return true;
        default: return false;
    }
}

bool intersect_u64(std::uint64_t& lo, std::uint64_t& hi,
                  std::uint64_t new_lo, std::uint64_t new_hi) {
    new_lo = std::max(new_lo, lo);
    new_hi = std::min(new_hi, hi);
    if (new_lo > new_hi) {
        return false;
    }
    lo = new_lo;
    hi = new_hi;
    return true;
}

bool refine_unsigned_constant(std::uint64_t& lo, std::uint64_t& hi,
                             CondKind kind, std::uint64_t constant,
                             bool branch_taken, unsigned bits) {
    const u128 modulus = bits == 64 ? (u128)1 << 64 : (u128)1 << bits;
    const std::uint64_t maximum = static_cast<std::uint64_t>(modulus - 1);
    switch (kind) {
        case CondKind::Equal:
            if (branch_taken) {
                return intersect_u64(lo, hi, constant, constant);
            }
            return true;
        case CondKind::NotEqual:
            if (!branch_taken) {
                return intersect_u64(lo, hi, constant, constant);
            }
            return true;
        case CondKind::UnsignedGreater:
            if (branch_taken) {
                if (constant == maximum) return false;
                return intersect_u64(lo, hi, constant + 1, maximum);
            }
            return intersect_u64(lo, hi, 0, constant);
        case CondKind::UnsignedGreaterEqual:
            if (branch_taken) {
                return intersect_u64(lo, hi, constant, maximum);
            }
            if (constant == 0) return false;
            return intersect_u64(lo, hi, 0, constant - 1);
        case CondKind::UnsignedLess:
            if (branch_taken) {
                if (constant == 0) return false;
                return intersect_u64(lo, hi, 0, constant - 1);
            }
            return intersect_u64(lo, hi, constant, maximum);
        case CondKind::UnsignedLessEqual:
            if (branch_taken) {
                return intersect_u64(lo, hi, 0, constant);
            }
            if (constant == maximum) return false;
            return intersect_u64(lo, hi, constant + 1, maximum);
        default:
            return true;
    }
}

bool intersect_i64(std::int64_t& lo, std::int64_t& hi,
                 std::int64_t new_lo, std::int64_t new_hi) {
    new_lo = std::max(new_lo, lo);
    new_hi = std::min(new_hi, hi);
    if (new_lo > new_hi) {
        return false;
    }
    lo = new_lo;
    hi = new_hi;
    return true;
}

bool refine_signed_constant(std::int64_t& lo, std::int64_t& hi,
                           CondKind kind, std::int64_t constant,
                           bool branch_taken) {
    switch (kind) {
        case CondKind::Equal:
            if (branch_taken) {
                return intersect_i64(lo, hi, constant, constant);
            }
            return true;
        case CondKind::NotEqual:
            if (!branch_taken) {
                return intersect_i64(lo, hi, constant, constant);
            }
            return true;
        case CondKind::SignedGreater:
            if (branch_taken) {
                if (constant == I64_MAX) return false;
                return intersect_i64(lo, hi, constant + 1, I64_MAX);
            }
            return intersect_i64(lo, hi, I64_MIN, constant);
        case CondKind::SignedGreaterEqual:
            if (branch_taken) {
                return intersect_i64(lo, hi, constant, I64_MAX);
            }
            if (constant == I64_MIN) return false;
            return intersect_i64(lo, hi, I64_MIN, constant - 1);
        case CondKind::SignedLess:
            if (branch_taken) {
                if (constant == I64_MIN) return false;
                return intersect_i64(lo, hi, I64_MIN, constant - 1);
            }
            return intersect_i64(lo, hi, constant, I64_MAX);
        case CondKind::SignedLessEqual:
            if (branch_taken) {
                return intersect_i64(lo, hi, I64_MIN, constant);
            }
            if (constant == I64_MAX) return false;
            return intersect_i64(lo, hi, constant + 1, I64_MAX);
        default:
            return true;
    }
}

void sync_unsigned_from_signed(ScalarDomain& domain) {
    if (domain.s_hi < 0) {
        domain.u_lo = bits_from_i64(domain.s_lo);
        domain.u_hi = bits_from_i64(domain.s_hi);
    } else if (domain.s_lo >= 0) {
        domain.u_lo = static_cast<std::uint64_t>(domain.s_lo);
        domain.u_hi = static_cast<std::uint64_t>(domain.s_hi);
    } else {
        domain.u_lo = 0;
        domain.u_hi = U64_MAX;
    }
}

bool refine_unsigned_relation(ScalarDomain& destination,
                             const ScalarDomain& source,
                             CondKind kind, bool branch_taken) {
    const std::uint64_t right_lo = source.u_lo;
    const std::uint64_t right_hi = source.u_hi;
    std::uint64_t lo = destination.u_lo;
    std::uint64_t hi = destination.u_hi;
    switch (kind) {
        case CondKind::Equal:
            if (branch_taken) {
                return intersect_u64(lo, hi, right_lo, right_hi);
            }
            return true;
        case CondKind::NotEqual:
            if (!branch_taken) {
                return intersect_u64(lo, hi, right_lo, right_hi);
            }
            return true;
        case CondKind::UnsignedGreater:
            if (branch_taken) {
                if (right_lo == U64_MAX) return false;
                return intersect_u64(lo, hi, right_lo + 1, U64_MAX);
            }
            return intersect_u64(lo, hi, 0, right_hi);
        case CondKind::UnsignedGreaterEqual:
            if (branch_taken) {
                return intersect_u64(lo, hi, right_lo, U64_MAX);
            }
            if (right_hi == 0) return false;
            return intersect_u64(lo, hi, 0, right_hi - 1);
        case CondKind::UnsignedLess:
            if (branch_taken) {
                if (right_hi == 0) return false;
                return intersect_u64(lo, hi, 0, right_hi - 1);
            }
            return intersect_u64(lo, hi, right_lo, U64_MAX);
        case CondKind::UnsignedLessEqual:
            if (branch_taken) {
                return intersect_u64(lo, hi, 0, right_hi);
            }
            if (right_lo == U64_MAX) return false;
            return intersect_u64(lo, hi, right_lo + 1, U64_MAX);
        default:
            return true;
    }
}

bool refine_signed_relation(ScalarDomain& destination,
                           const ScalarDomain& source,
                           CondKind kind, bool branch_taken) {
    const std::int64_t right_lo = source.s_lo;
    const std::int64_t right_hi = source.s_hi;
    std::int64_t lo = destination.s_lo;
    std::int64_t hi = destination.s_hi;
    switch (kind) {
        case CondKind::Equal:
            if (branch_taken) {
                return intersect_i64(lo, hi, right_lo, right_hi);
            }
            return true;
        case CondKind::NotEqual:
            if (!branch_taken) {
                return intersect_i64(lo, hi, right_lo, right_hi);
            }
            return true;
        case CondKind::SignedGreater:
            if (branch_taken) {
                if (right_lo == I64_MAX) return false;
                return intersect_i64(lo, hi, right_lo + 1, I64_MAX);
            }
            return intersect_i64(lo, hi, I64_MIN, right_hi);
        case CondKind::SignedGreaterEqual:
            if (branch_taken) {
                return intersect_i64(lo, hi, right_lo, I64_MAX);
            }
            if (right_hi == I64_MIN) return false;
            return intersect_i64(lo, hi, I64_MIN, right_hi - 1);
        case CondKind::SignedLess:
            if (branch_taken) {
                if (right_hi == I64_MIN) return false;
                return intersect_i64(lo, hi, I64_MIN, right_hi - 1);
            }
            return intersect_i64(lo, hi, right_lo, I64_MAX);
        case CondKind::SignedLessEqual:
            if (branch_taken) {
                return intersect_i64(lo, hi, I64_MIN, right_hi);
            }
            if (right_lo == I64_MAX) return false;
            return intersect_i64(lo, hi, right_lo + 1, I64_MAX);
        default:
            return true;
    }
}

bool constrain_scalar_domain(ScalarDomain& domain, const CondInfo& condition,
                            const ScalarDomain& rhs, bool branch_taken) {
    if (condition.thirty_two_bit) {
        WidthDomain left = project_width(domain, 32);
        bool feasible = true;
        if (!condition.source_x) {
            feasible = refine_unsigned_constant(left.lo, left.hi, condition.kind,
                                               rhs.u_lo, branch_taken, 32);
            if (feasible && left.lo == left.hi) {
                left.t_value = left.lo;
                left.t_mask = 0;
            }
        }
        if (!feasible) {
            return false;
        }
        const bool upper_known_zero =
            (domain.t_value & ~U32_MASK) == 0 && (domain.t_mask & ~U32_MASK) == 0;
        if (upper_known_zero) {
            domain = zero_extend_u32(left.lo, left.hi, left.t_value, left.t_mask);
        }
        return true;
    }

    const bool signed_condition =
        condition.kind == CondKind::SignedGreater ||
        condition.kind == CondKind::SignedGreaterEqual ||
        condition.kind == CondKind::SignedLess ||
        condition.kind == CondKind::SignedLessEqual;

    bool feasible;
    if (signed_condition) {
        if (condition.source_x) {
            feasible = refine_signed_relation(domain, rhs, condition.kind, branch_taken);
        } else {
            feasible = refine_signed_constant(domain.s_lo, domain.s_hi,
                                             condition.kind, rhs.s_lo, branch_taken);
        }
        if (!feasible) {
            return false;
        }
        sync_unsigned_from_signed(domain);
        if (domain.s_lo == domain.s_hi) {
            domain.t_value = bits_from_i64(domain.s_lo);
            domain.t_mask = 0;
        }
    } else {
        if (condition.source_x) {
            feasible = refine_unsigned_relation(domain, rhs, condition.kind, branch_taken);
        } else {
            feasible = refine_unsigned_constant(domain.u_lo, domain.u_hi,
                                               condition.kind, rhs.u_lo,
                                               branch_taken, 64);
        }
        if (!feasible) {
            return false;
        }
        sync_signed_from_unsigned(domain);
        if (domain.u_lo == domain.u_hi) {
            domain.t_value = domain.u_lo;
            domain.t_mask = 0;
        }
    }
    return true;
}

struct RegisterState {
    RegisterKind kind = RegisterKind::NotInitialized;
    ScalarDomain scalar;
    ScalarDomain offset;
    std::uint64_t object_size = 0;
};

struct StackByte {
    bool initialized = false;
    bool contains_pointer = false;
    RegisterState pointer_value;
    ScalarDomain scalar_value;
};

struct AnalysisState {
    std::array<RegisterState, BPF_REGISTER_COUNT> registers;
    std::vector<StackByte> stack;
    explicit AnalysisState(std::size_t stack_bytes) : stack(stack_bytes) {}
};

struct WorkItem {
    std::size_t slot = 0;
    AnalysisState state;
    WorkItem(std::size_t slot_value, AnalysisState state_value)
        : slot(slot_value), state(std::move(state_value)) {}
};

struct MemoryAccessInfo {
    ScalarDomain effective_offset;
    bool exact = false;
    std::int64_t exact_start = 0;
    std::size_t stack_begin = 0;
    std::size_t stack_end = 0;
};

unsigned memory_width_bytes(std::uint8_t code) {
    switch (static_cast<std::uint8_t>(code & BPF_SIZE_MASK)) {
        case BPF_B: return 1;
        case BPF_H: return 2;
        case BPF_W: return 4;
        case BPF_DW: return 8;
        default: return 0;
    }
}

std::size_t stack_byte_index(std::int64_t stack_offset) {
    const std::int64_t index =
        static_cast<std::int64_t>(EBPF_STACK_BYTES) + stack_offset;
    return static_cast<std::size_t>(index);
}

bool offset_is_aligned(const ScalarDomain& offset, unsigned width) {
    if (width == 1) {
        return true;
    }
    const std::uint64_t alignment_mask = static_cast<std::uint64_t>(width - 1);
    return (offset.t_mask & alignment_mask) == 0 &&
           (offset.t_value & alignment_mask) == 0;
}

class SemanticAnalyzer {
public:
    SemanticAnalyzer(const std::vector<Instruction>& program, const Options& options,
                     const ControlFlowGraph& cfg, Report& report)
        : program_(program), options_(options), cfg_(cfg), report_(report) {}

    bool run() {
        AnalysisState initial(EBPF_STACK_BYTES);
        initial.registers[1].kind = RegisterKind::ContextPointer;
        initial.registers[1].offset = scalar_exact_u64(0);
        initial.registers[1].object_size = options_.context_size;
        initial.registers[1].scalar = scalar_full_bits(64);
        initial.registers[10].kind = RegisterKind::StackPointer;
        initial.registers[10].offset = scalar_exact_u64(0);
        initial.registers[10].object_size = EBPF_STACK_BYTES;
        initial.registers[10].scalar = scalar_full_bits(64);

        queue_.emplace_back(0, std::move(initial));
        while (!queue_.empty() && report_.issues.empty()) {
            WorkItem item = std::move(queue_.front());
            queue_.pop_front();
            ++paths_explored_;
            if (paths_explored_ > options_.max_analysis_paths) {
                return fail(ErrorCode::AnalysisPathLimit, item.slot,
                            "path-sensitive analysis exceeded the configured limit");
            }
            const std::size_t node_index = cfg_.node_index_at_slot[item.slot];
            if (node_index == ControlFlowGraph::kNoNode ||
                node_index == ControlFlowGraph::kWideContinuation) {
                return fail(ErrorCode::InvalidJumpTarget, item.slot,
                            "analysis reached a non-instruction slot");
            }
            const CfgNode& node = cfg_.nodes[node_index];
            const Instruction& instruction = program_[item.slot];
            if (node.is_exit) {
                check_exit(item.slot, item.state);
                continue;
            }
            CondInfo condition;
            if (decode_conditional(instruction, condition)) {
                handle_conditional(item.slot, instruction, condition, item.state, node);
                continue;
            }
            AnalysisState next_state = item.state;
            if (!execute(instruction, item.slot, next_state)) {
                continue;
            }
            for (std::size_t edge = 0; edge < node.successors.size(); ++edge) {
                queue_.emplace_back(node.successors[edge], next_state);
            }
        }
        return report_.issues.empty();
    }

private:
    bool fail(ErrorCode code, std::size_t slot, std::string message) {
        report_.issues.push_back(Issue{code, slot, std::move(message)});
        return false;
    }

    void assign_scalar(RegisterState& register_state, ScalarDomain domain) {
        register_state = RegisterState{};
        register_state.kind = RegisterKind::Scalar;
        register_state.scalar = std::move(domain);
    }

    void check_exit(std::size_t slot, const AnalysisState& state) {
        const RegisterState& return_register = state.registers[0];
        if (return_register.kind == RegisterKind::NotInitialized) {
            fail(ErrorCode::InvalidReturnRegister, slot,
                 "BPF_EXIT requires initialized scalar R0");
            return;
        }
        if (return_register.kind == RegisterKind::Scalar) {
            return;
        }
        if (options_.unprivileged) {
            fail(ErrorCode::PointerLeak, slot,
                 std::string("unprivileged BPF_EXIT returns ") +
                     register_kind_name(return_register.kind) +
                     " in R0; kernel address disclosure is blocked");
        } else {
            fail(ErrorCode::InvalidReturnRegister, slot,
                 "BPF_EXIT R0 must be SCALAR_VALUE");
        }
    }

    void handle_conditional(std::size_t slot, const Instruction& instruction,
                            const CondInfo& condition, const AnalysisState& current,
                            const CfgNode& node) {
        AnalysisState taken_state = current;
        AnalysisState fall_state = current;
        bool taken_feasible = true;
        bool fall_feasible = true;
        if (!apply_branch_constraint(taken_state, slot, instruction, condition, true,
                                     taken_feasible)) {
            return;
        }
        if (!apply_branch_constraint(fall_state, slot, instruction, condition, false,
                                     fall_feasible)) {
            return;
        }
        for (std::size_t edge = 0; edge < node.successors.size(); ++edge) {
            const EdgeKind kind = node.edge_kinds[edge];
            const std::size_t target = node.successors[edge];
            if (kind == EdgeKind::TakenBranch && taken_feasible) {
                queue_.emplace_back(target, std::move(taken_state));
            } else if (kind == EdgeKind::NotTakenBranch && fall_feasible) {
                queue_.emplace_back(target, std::move(fall_state));
            }
        }
    }

    bool apply_branch_constraint(AnalysisState& state, std::size_t slot,
                                 const Instruction& instruction,
                                 const CondInfo& condition, bool branch_taken,
                                 bool& feasible) {
        if (instruction.dst >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot,
                        "conditional jump uses invalid destination register");
        }
        RegisterState& destination = state.registers[instruction.dst];
        if (destination.kind != RegisterKind::Scalar) {
            return fail(ErrorCode::RegisterTypeMismatch, slot,
                        std::string("conditional jump requires SCALAR_VALUE in R") +
                            std::to_string(instruction.dst) + ", got " +
                            register_kind_name(destination.kind));
        }
        ScalarDomain rhs;
        if (condition.source_x) {
            if (instruction.src >= BPF_REGISTER_COUNT) {
                return fail(ErrorCode::InvalidRegister, slot,
                            "conditional jump uses invalid source register");
            }
            const RegisterState& source = state.registers[instruction.src];
            if (source.kind != RegisterKind::Scalar) {
                return fail(ErrorCode::RegisterTypeMismatch, slot,
                            "conditional register comparison requires scalar source");
            }
            rhs = source.scalar;
        } else if (condition.thirty_two_bit) {
            rhs = scalar_exact_u32(static_cast<std::uint32_t>(instruction.immediate));
        } else {
            rhs = scalar_exact_i64(instruction.immediate);
        }
        feasible = constrain_scalar_domain(destination.scalar, condition, rhs,
                                           branch_taken);
        return true;
    }

    bool execute(const Instruction& instruction, std::size_t slot, AnalysisState& state) {
        const std::uint8_t cls = static_cast<std::uint8_t>(instruction.code & BPF_CLASS_MASK);
        if (instruction.code == BPF_LD_IMM64) {
            return execute_ld_imm64(instruction, slot, state);
        }
        if (cls == BPF_ALU || cls == BPF_ALU64) {
            return execute_alu(instruction, slot, state);
        }
        if (cls == BPF_LDX && (instruction.code & 0xe0U) == BPF_MEM) {
            return execute_load(instruction, slot, state);
        }
        if (cls == BPF_ST && (instruction.code & 0xe0U) == BPF_MEM) {
            return execute_store_immediate(instruction, slot, state);
        }
        if (cls == BPF_STX && (instruction.code & 0xe0U) == BPF_MEM) {
            return execute_store_register(instruction, slot, state);
        }
        if (instruction.code == BPF_CALL) {
            return execute_call(state);
        }
        return fail(ErrorCode::UnknownOpcode, slot,
                    "unsupported eBPF opcode 0x" + hex_byte(instruction.code));
    }

    static std::string hex_byte(std::uint8_t value) {
        static const char digits[] = "0123456789abcdef";
        return std::string{digits[value >> 4], digits[value & 0x0fU]};
    }

    bool execute_call(AnalysisState& state) {
        for (std::size_t register_index = 1; register_index <= 5; ++register_index) {
            state.registers[register_index] = RegisterState{};
        }
        state.registers[0] = RegisterState{};
        state.registers[0].kind = RegisterKind::Mixed;
        state.registers[0].scalar = scalar_full_bits(64);
        return true;
    }

    bool execute_ld_imm64(const Instruction& instruction, std::size_t slot,
                          AnalysisState& state) {
        if (instruction.dst >= BPF_REGISTER_COUNT || instruction.src >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot, "LD_IMM64 uses invalid register");
        }
        if (slot + 1 >= program_.size()) {
            return fail(ErrorCode::TruncatedWideInstruction, slot,
                        "LD_IMM64 is missing its upper immediate slot");
        }
        const std::uint64_t low = static_cast<std::uint32_t>(instruction.immediate);
        const std::uint64_t high =
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(program_[slot + 1].immediate));
        const std::uint64_t value = low | (high << 32);
        RegisterState& destination = state.registers[instruction.dst];
        if (instruction.src == 0) {
            assign_scalar(destination, scalar_exact_u64(value));
            return true;
        }
        if (instruction.src == BPF_PSEUDO_MAP_FD ||
            instruction.src == BPF_PSEUDO_MAP_VALUE) {
            const auto found = options_.map_value_sizes.find(instruction.immediate);
            if (found == options_.map_value_sizes.end()) {
                return fail(ErrorCode::MapNotFound, slot,
                            "pseudo map load references unknown map key " +
                                std::to_string(instruction.immediate));
            }
            if (found->second == 0) {
                return fail(ErrorCode::InvalidConfiguration, slot,
                            "map value size must be positive");
            }
            destination = RegisterState{};
            destination.kind = RegisterKind::MapValuePointer;
            destination.object_size = found->second;
            destination.offset = scalar_exact_u64(0);
            destination.scalar = scalar_full_bits(64);
            if (options_.unprivileged && instruction.dst == 0) {
                return fail(ErrorCode::PointerLeak, slot,
                            "map value pointer cannot be returned directly in R0");
            }
            return true;
        }
        return fail(ErrorCode::UnsupportedPseudoInstruction, slot,
                    "unsupported LD_IMM64 pseudo source " +
                        std::to_string(static_cast<unsigned>(instruction.src)));
    }

    bool execute_alu(const Instruction& instruction, std::size_t slot,
                     AnalysisState& state) {
        const bool thirty_two_bit =
            static_cast<std::uint8_t>(instruction.code & BPF_CLASS_MASK) == BPF_ALU;
        const std::uint8_t operation = static_cast<std::uint8_t>(instruction.code & 0xf0U);
        const bool source_x = (instruction.code & BPF_SRC_X) != 0;
        const std::uint8_t dst = instruction.dst;
        if (dst >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot, "ALU uses invalid destination register");
        }
        if (dst == 10) {
            return fail(ErrorCode::ReadOnlyFramePointer, slot,
                        "R10 is the read-only stack frame pointer");
        }
        RegisterState& destination = state.registers[dst];

        if (operation == BPF_ALU_MOV) {
            if (!source_x) {
                if (thirty_two_bit) {
                    assign_scalar(destination,
                                  scalar_exact_u32(static_cast<std::uint32_t>(instruction.immediate)));
                } else {
                    assign_scalar(destination, scalar_exact_i64(instruction.immediate));
                }
                return true;
            }
            if (instruction.src >= BPF_REGISTER_COUNT) {
                return fail(ErrorCode::InvalidRegister, slot, "MOV uses invalid source register");
            }
            const RegisterState& source = state.registers[instruction.src];
            if (source.kind == RegisterKind::NotInitialized) {
                return fail(ErrorCode::RegisterNotInitialized, slot,
                            "MOV reads uninitialized source register");
            }
            if (thirty_two_bit) {
                if (options_.unprivileged &&
                    (is_pointer_kind(source.kind) || source.kind == RegisterKind::Mixed)) {
                    return fail(ErrorCode::PointerLeak, slot,
                                "ALU32 MOV narrows a pointer-derived value into a scalar");
                }
                const WidthDomain projected = project_width(source.scalar, 32);
                assign_scalar(destination, zero_extend_u32(
                                                projected.lo, projected.hi,
                                                projected.t_value, projected.t_mask));
                return true;
            }
            RegisterState copied = source;
            destination = copied;
            if (options_.unprivileged && dst == 0 &&
                (is_pointer_kind(destination.kind) ||
                 destination.kind == RegisterKind::Mixed)) {
                return fail(ErrorCode::PointerLeak, slot,
                            "pointer or pointer-possible value moved into R0");
            }
            return true;
        }

        if (is_pointer_kind(destination.kind)) {
            if (thirty_two_bit) {
                return fail(ErrorCode::PointerLeak, slot,
                            "ALU32 arithmetic on a pointer register can expose address bits");
            }
            if (operation != BPF_ALU_ADD && operation != BPF_ALU_SUB) {
                return fail(ErrorCode::InvalidPointerArithmetic, slot,
                            "pointer registers support only ADD/SUB scalar arithmetic");
            }
            ScalarDomain rhs;
            if (source_x) {
                if (instruction.src >= BPF_REGISTER_COUNT) {
                    return fail(ErrorCode::InvalidRegister, slot,
                                "pointer arithmetic uses invalid source register");
                }
                const RegisterState& source = state.registers[instruction.src];
                if (source.kind != RegisterKind::Scalar) {
                    return fail(ErrorCode::RegisterTypeMismatch, slot,
                                "pointer arithmetic offset must be SCALAR_VALUE");
                }
                rhs = source.scalar;
            } else {
                rhs = scalar_exact_i64(instruction.immediate);
            }
            AluResult result = compute_alu(operation, destination.offset, rhs, false);
            destination.offset = result.domain;
            return check_pointer_offset(destination, slot);
        }

        if (destination.kind == RegisterKind::Mixed) {
            return fail(ErrorCode::RegisterTypeMismatch, slot,
                        "ALU on a mixed pointer/scalar register is not provably safe");
        }
        if (destination.kind == RegisterKind::NotInitialized) {
            return fail(ErrorCode::RegisterNotInitialized, slot,
                        "ALU reads an uninitialized destination register");
        }

        ScalarDomain rhs;
        if (source_x) {
            if (instruction.src >= BPF_REGISTER_COUNT) {
                return fail(ErrorCode::InvalidRegister, slot, "ALU uses invalid source register");
            }
            const RegisterState& source = state.registers[instruction.src];
            if (source.kind != RegisterKind::Scalar) {
                return fail(ErrorCode::RegisterTypeMismatch, slot,
                            "ALU register source must be SCALAR_VALUE");
            }
            rhs = source.scalar;
        } else if (thirty_two_bit) {
            rhs = scalar_exact_u32(static_cast<std::uint32_t>(instruction.immediate));
        } else {
            rhs = scalar_exact_i64(instruction.immediate);
        }

        AluResult result = compute_alu(operation, destination.scalar, rhs, thirty_two_bit);
        if (result.invalid_shift) {
            return fail(ErrorCode::InvalidShiftAmount, slot, "shift amount is outside the register width");
        }
        if (result.divide_by_zero) {
            return fail(ErrorCode::DivisionByZero, slot, "division or modulo by zero immediate");
        }
        assign_scalar(destination, std::move(result.domain));
        return true;
    }

    bool check_pointer_offset(const RegisterState& pointer, std::size_t slot) {
        if (pointer.kind == RegisterKind::MapValuePointer) {
            if (pointer.offset.u_lo > pointer.offset.u_hi ||
                pointer.offset.u_hi >= pointer.object_size) {
                return fail(ErrorCode::InvalidMapAccess, slot,
                            "PTR_TO_MAP_VALUE arithmetic leaves the map value object");
            }
        } else if (pointer.kind == RegisterKind::StackPointer) {
            if (pointer.offset.s_lo < -static_cast<std::int64_t>(EBPF_STACK_BYTES) ||
                pointer.offset.s_hi > 0) {
                return fail(ErrorCode::InvalidStackAccess, slot,
                            "PTR_TO_STACK arithmetic leaves the [-512, 0) frame");
            }
        } else if (pointer.kind == RegisterKind::ContextPointer &&
                   pointer.object_size != 0 &&
                   pointer.offset.u_hi > pointer.object_size) {
            return fail(ErrorCode::ContextAccessOutOfBounds, slot,
                        "PTR_TO_CTX arithmetic leaves the configured context object");
        }
        return true;
    }

    bool prepare_memory_access(const RegisterState& base,
                              const Instruction& instruction,
                              unsigned width, std::size_t slot,
                              MemoryAccessInfo& info) {
        if (base.kind == RegisterKind::NotInitialized) {
            return fail(ErrorCode::RegisterNotInitialized, slot,
                        "memory access uses an uninitialized base register");
        }
        if (!is_pointer_kind(base.kind)) {
            return fail(ErrorCode::RegisterTypeMismatch, slot,
                        std::string("memory base must be a pointer, got ") +
                            register_kind_name(base.kind));
        }
        const ScalarDomain displacement =
            scalar_exact_i64(static_cast<std::int64_t>(instruction.offset));
        info.effective_offset =
            compute_alu(BPF_ALU_ADD, base.offset, displacement, false).domain;
        if (base.kind == RegisterKind::StackPointer) {
            const std::int64_t low = info.effective_offset.s_lo;
            const std::int64_t high = info.effective_offset.s_hi;
            if (!offset_is_aligned(info.effective_offset, width)) {
                return fail(ErrorCode::InvalidAlignment, slot,
                            "stack access is not naturally aligned");
            }
            if (low < -static_cast<std::int64_t>(EBPF_STACK_BYTES) ||
                static_cast<i128>(high) + static_cast<i128>(width) > 0) {
                return fail(ErrorCode::InvalidStackAccess, slot,
                            "stack access lies outside R10 + [-512, 0)");
            }
            info.stack_begin = stack_byte_index(low);
            info.stack_end = static_cast<std::size_t>(
                static_cast<std::int64_t>(EBPF_STACK_BYTES) + high +
                static_cast<std::int64_t>(width) - 1);
            if (info.stack_end >= EBPF_STACK_BYTES) {
                return fail(ErrorCode::InvalidStackAccess, slot, "stack byte index is out of range");
            }
        } else if (base.kind == RegisterKind::MapValuePointer) {
            const std::uint64_t low = info.effective_offset.u_lo;
            const std::uint64_t high = info.effective_offset.u_hi;
            if (low > high || static_cast<u128>(high) + width > base.object_size) {
                return fail(ErrorCode::InvalidMapAccess, slot,
                            "map value access [min, max+size) is outside the map value");
            }
        } else if (base.kind == RegisterKind::ContextPointer &&
                   base.object_size != 0) {
            const std::uint64_t high = info.effective_offset.u_hi;
            if (static_cast<u128>(high) + width > base.object_size) {
                return fail(ErrorCode::ContextAccessOutOfBounds,
                            slot,
                            "context access is outside the configured context size");
            }
        }
        info.exact = info.effective_offset.t_mask == 0;
        if (info.exact) {
            info.exact_start = bits_from_u64(info.effective_offset.t_value);
        }
        return true;
    }

    void mark_stack_write(std::vector<StackByte>& stack, const MemoryAccessInfo& info,
                          unsigned width, const RegisterState* source,
                          const ScalarDomain* immediate_value) {
        if (info.exact) {
            const std::size_t begin = stack_byte_index(info.exact_start);
            for (unsigned byte = 0; byte < width; ++byte) {
                StackByte& slot = stack[begin + byte];
                slot.initialized = true;
                const bool pointer_provenance =
                    source != nullptr &&
                    (is_pointer_kind(source->kind) || source->kind == RegisterKind::Mixed);
                if (pointer_provenance && width == 8) {
                    slot.contains_pointer = true;
                    slot.pointer_value = *source;
                } else {
                    slot.contains_pointer = false;
                    if (source != nullptr) {
                        slot.scalar_value = source->scalar;
                    } else if (immediate_value != nullptr) {
                        slot.scalar_value = *immediate_value;
                    }
                }
            }
            return;
        }
        for (std::size_t index = info.stack_begin; index <= info.stack_end; ++index) {
            StackByte& slot = stack[index];
            slot.initialized = true;
            if (source != nullptr &&
                (is_pointer_kind(source->kind) || source->kind == RegisterKind::Mixed)) {
                slot.contains_pointer = true;
                slot.pointer_value = *source;
            } else {
                slot.contains_pointer = false;
            }
        }
    }

    bool execute_load(const Instruction& instruction, std::size_t slot,
                      AnalysisState& state) {
        const unsigned width = memory_width_bytes(instruction.code);
        if (width == 0) {
            return fail(ErrorCode::UnknownOpcode, slot, "invalid memory size encoding");
        }
        if (instruction.dst >= BPF_REGISTER_COUNT || instruction.src >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot, "memory access uses invalid register");
        }
        if (instruction.dst == 10) {
            return fail(ErrorCode::ReadOnlyFramePointer, slot,
                        "R10 cannot be loaded into as a destination");
        }
        const RegisterState& base = state.registers[instruction.src];
        MemoryAccessInfo info;
        if (!prepare_memory_access(base, instruction, width, slot, info)) {
            return false;
        }
        if (base.kind == RegisterKind::StackPointer) {
            for (std::size_t index = info.stack_begin; index <= info.stack_end; ++index) {
                if (!state.stack[index].initialized) {
                    return fail(ErrorCode::UninitializedStackRead, slot,
                                "read from uninitialized stack byte at frame index " +
                                    std::to_string(index));
                }
            }
            if (info.exact && width == 8) {
                const std::size_t begin = stack_byte_index(info.exact_start);
                bool all_pointer = true;
                for (unsigned byte = 0; byte < 8; ++byte) {
                    if (!state.stack[begin + byte].contains_pointer) {
                        all_pointer = false;
                        break;
                    }
                }
                if (all_pointer) {
                    RegisterState loaded_pointer = state.stack[begin].pointer_value;
                    state.registers[instruction.dst] = loaded_pointer;
                    if (options_.unprivileged && instruction.dst == 0 &&
                        (is_pointer_kind(loaded_pointer.kind) ||
                         loaded_pointer.kind == RegisterKind::Mixed)) {
                        return fail(ErrorCode::PointerLeak, slot,
                                    "spilled kernel pointer loaded into R0");
                    }
                    return true;
                }
            }
            for (std::size_t index = info.stack_begin; index <= info.stack_end; ++index) {
                if (state.stack[index].contains_pointer) {
                    return fail(ErrorCode::PointerLeak, slot,
                                "narrow read of a spilled pointer can disclose address bits");
                }
            }
        }
        assign_scalar(state.registers[instruction.dst], scalar_full_bits(width * 8U));
        return true;
    }

    bool execute_store_immediate(const Instruction& instruction, std::size_t slot,
                                AnalysisState& state) {
        const unsigned width = memory_width_bytes(instruction.code);
        if (width == 0) {
            return fail(ErrorCode::UnknownOpcode, slot, "invalid memory size encoding");
        }
        if (instruction.dst >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot, "store uses invalid base register");
        }
        const RegisterState& base = state.registers[instruction.dst];
        MemoryAccessInfo info;
        if (!prepare_memory_access(base, instruction, width, slot, info)) {
            return false;
        }
        if (base.kind == RegisterKind::StackPointer) {
            const ScalarDomain value =
                scalar_exact_u64(static_cast<std::uint64_t>(
                    static_cast<std::uint32_t>(instruction.immediate)));
            mark_stack_write(state.stack, info, width, nullptr, &value);
        }
        return true;
    }

    bool execute_store_register(const Instruction& instruction, std::size_t slot,
                                AnalysisState& state) {
        const unsigned width = memory_width_bytes(instruction.code);
        if (width == 0) {
            return fail(ErrorCode::UnknownOpcode, slot, "invalid memory size encoding");
        }
        if (instruction.dst >= BPF_REGISTER_COUNT || instruction.src >= BPF_REGISTER_COUNT) {
            return fail(ErrorCode::InvalidRegister, slot, "store uses invalid register");
        }
        const RegisterState& base = state.registers[instruction.dst];
        const RegisterState& source = state.registers[instruction.src];
        if (source.kind == RegisterKind::NotInitialized) {
            return fail(ErrorCode::RegisterNotInitialized, slot,
                        "store reads an uninitialized source register");
        }
        MemoryAccessInfo info;
        if (!prepare_memory_access(base, instruction, width, slot, info)) {
            return false;
        }
        const bool source_is_pointer_like =
            is_pointer_kind(source.kind) || source.kind == RegisterKind::Mixed;
        if (options_.unprivileged && source_is_pointer_like &&
            (base.kind == RegisterKind::MapValuePointer ||
             base.kind == RegisterKind::ContextPointer)) {
            return fail(ErrorCode::PointerLeak, slot,
                        "pointer provenance stored into a user-visible/context buffer is blocked");
        }
        if (base.kind == RegisterKind::StackPointer) {
            if (source_is_pointer_like && width != 8) {
                return fail(ErrorCode::PointerLeak, slot,
                            "pointer provenance must be spilled with an 8-byte store");
            }
            mark_stack_write(state.stack, info, width, &source, nullptr);
        }
        return true;
    }

    const std::vector<Instruction>& program_;
    const Options& options_;
    const ControlFlowGraph& cfg_;
    Report& report_;
    std::deque<WorkItem> queue_;
    std::size_t paths_explored_ = 0;
};

} // namespace

namespace {

enum class FlowClass {
    Exit,
    JumpAlways,
    Conditional,
    Call,
    Sequential,
    Invalid
};

bool is_supported_alu_operation(std::uint8_t code) {
    const std::uint8_t cls = static_cast<std::uint8_t>(code & BPF_CLASS_MASK);
    if (cls != BPF_ALU && cls != BPF_ALU64) {
        return false;
    }
    const std::uint8_t operation = static_cast<std::uint8_t>(code & 0xf0U);
    switch (operation) {
        case BPF_ALU_ADD:
        case BPF_ALU_SUB:
        case BPF_ALU_MUL:
        case BPF_ALU_DIV:
        case BPF_ALU_OR:
        case BPF_ALU_AND:
        case BPF_ALU_LSH:
        case BPF_ALU_RSH:
        case BPF_ALU_NEG:
        case BPF_ALU_MOD:
        case BPF_ALU_XOR:
        case BPF_ALU_MOV:
        case BPF_ALU_ARSH:
            return true;
        default:
            return false;
    }
}

bool is_supported_memory_code(std::uint8_t code) {
    const std::uint8_t cls = static_cast<std::uint8_t>(code & BPF_CLASS_MASK);
    if (cls != BPF_LDX && cls != BPF_ST && cls != BPF_STX) {
        return false;
    }
    if (static_cast<std::uint8_t>(code & 0xe0U) != BPF_MEM) {
        return false;
    }
    const std::uint8_t size = static_cast<std::uint8_t>(code & BPF_SIZE_MASK);
    return size == BPF_B || size == BPF_H || size == BPF_W || size == BPF_DW;
}

FlowClass classify_flow(const Instruction& instruction) {
    if (instruction.code == BPF_EXIT || instruction.code == 0x06U) {
        // 0x06 is the legacy BPF_RET class slot; modern eBPF uses 0x95.
        return FlowClass::Exit;
    }
    if (instruction.code == BPF_JA) {
        return FlowClass::JumpAlways;
    }
    if (instruction.code == BPF_CALL) {
        return FlowClass::Call;
    }
    CondInfo condition;
    if (decode_conditional(instruction, condition)) {
        return FlowClass::Conditional;
    }
    if (instruction.code == BPF_LD_IMM64 || is_supported_alu_operation(instruction.code) ||
        is_supported_memory_code(instruction.code)) {
        return FlowClass::Sequential;
    }
    return FlowClass::Invalid;
}

} // namespace

std::vector<Instruction> decode_words(const std::vector<std::uint64_t>& words) {
    std::vector<Instruction> result;
    result.reserve(words.size());
    for (std::uint64_t word : words) {
        Instruction instruction;
        instruction.code = static_cast<std::uint8_t>(word & 0xffULL);
        instruction.dst = static_cast<std::uint8_t>((word >> 8) & 0x0fULL);
        instruction.src = static_cast<std::uint8_t>((word >> 12) & 0x0fULL);
        instruction.offset = to_i16(
            static_cast<std::uint16_t>((word >> 16) & 0xffffULL));
        instruction.immediate = to_i32(
            static_cast<std::uint32_t>((word >> 32) & 0xffffffffULL));
        result.push_back(instruction);
    }
    return result;
}

std::vector<Instruction> decode_bytes(const std::uint8_t* data, std::size_t size) {
    std::vector<Instruction> result;
    if (data == nullptr || size % 8U != 0) {
        return result;
    }
    result.reserve(size / 8U);
    for (std::size_t position = 0; position < size; position += 8U) {
        std::uint64_t word = 0;
        for (unsigned byte = 0; byte < 8U; ++byte) {
            word |= static_cast<std::uint64_t>(data[position + byte]) << (byte * 8U);
        }
        const std::vector<Instruction> decoded = decode_words(std::vector<std::uint64_t>{word});
        result.push_back(decoded.front());
    }
    return result;
}

std::vector<Instruction> decode_bytes(const std::vector<std::uint8_t>& bytes) {
    return decode_bytes(bytes.data(), bytes.size());
}

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::EmptyProgram: return "EmptyProgram";
        case ErrorCode::TruncatedWideInstruction: return "TruncatedWideInstruction";
        case ErrorCode::InvalidRegister: return "InvalidRegister";
        case ErrorCode::UnknownOpcode: return "UnknownOpcode";
        case ErrorCode::UnsupportedPseudoInstruction: return "UnsupportedPseudoInstruction";
        case ErrorCode::InvalidJumpTarget: return "InvalidJumpTarget";
        case ErrorCode::JumpIntoWideInstruction: return "JumpIntoWideInstruction";
        case ErrorCode::ControlFlowLoop: return "ControlFlowLoop";
        case ErrorCode::UnreachableInstruction: return "UnreachableInstruction";
        case ErrorCode::MissingExit: return "MissingExit";
        case ErrorCode::InvalidStackAccess: return "InvalidStackAccess";
        case ErrorCode::InvalidAlignment: return "InvalidAlignment";
        case ErrorCode::UninitializedStackRead: return "UninitializedStackRead";
        case ErrorCode::MapNotFound: return "MapNotFound";
        case ErrorCode::InvalidMapAccess: return "InvalidMapAccess";
        case ErrorCode::ContextAccessOutOfBounds: return "ContextAccessOutOfBounds";
        case ErrorCode::InvalidPointerArithmetic: return "InvalidPointerArithmetic";
        case ErrorCode::PointerLeak: return "PointerLeak";
        case ErrorCode::ReadOnlyFramePointer: return "ReadOnlyFramePointer";
        case ErrorCode::RegisterNotInitialized: return "RegisterNotInitialized";
        case ErrorCode::RegisterTypeMismatch: return "RegisterTypeMismatch";
        case ErrorCode::InvalidShiftAmount: return "InvalidShiftAmount";
        case ErrorCode::InvalidReturnRegister: return "InvalidReturnRegister";
        case ErrorCode::AnalysisPathLimit: return "AnalysisPathLimit";
        case ErrorCode::InvalidConfiguration: return "InvalidConfiguration";
        case ErrorCode::DivisionByZero: return "DivisionByZero";
    }
    return "UnknownError";
}

ControlFlowGraph build_control_flow_graph(const std::vector<Instruction>& program,
                                          std::vector<Issue>& issues,
                                          bool reject_unreachable) {
    ControlFlowGraph graph;
    const std::size_t count = program.size();
    graph.node_index_at_slot.assign(count, ControlFlowGraph::kNoNode);
    if (count == 0) {
        issues.push_back(Issue{ErrorCode::EmptyProgram, 0, "empty eBPF instruction array"});
        return graph;
    }

    std::vector<char> wide_first(count, 0);
    std::vector<char> wide_continuation(count, 0);
    for (std::size_t index = 0; index < count;) {
        if (program[index].code == BPF_LD_IMM64) {
            if (index + 1 >= count) {
                issues.push_back(Issue{
                    ErrorCode::TruncatedWideInstruction, index,
                    "LD_IMM64 at end of array has no upper immediate slot"});
                index += 1;
                continue;
            }
            wide_first[index] = 1;
            wide_continuation[index + 1] = 1;
            graph.wide_continuation_slots.push_back(index + 1);
            index += 2;
        } else {
            index += 1;
        }
    }

    for (std::size_t index = 0; index < count; ++index) {
        if (wide_continuation[index]) {
            graph.node_index_at_slot[index] = ControlFlowGraph::kWideContinuation;
        } else if (program[index].dst > BPF_REGISTER_COUNT - 1 ||
                   program[index].src > BPF_REGISTER_COUNT - 1) {
            issues.push_back(Issue{
                ErrorCode::InvalidRegister, index,
                "instruction register field is outside R0-R10"});
        }
    }

    for (std::size_t index = 0; index < count; ++index) {
        if (wide_continuation[index]) {
            continue;
        }
        CfgNode node;
        node.slot = index;
        node.length = wide_first[index] ? 2U : 1U;
        graph.node_index_at_slot[index] = graph.nodes.size();
        graph.nodes.push_back(std::move(node));
    }

    auto resolve_jump_target = [&](const Instruction& instruction, std::size_t slot,
                                  std::size_t& target) -> bool {
        const std::int64_t raw_target =
            static_cast<std::int64_t>(slot) + 1 +
            static_cast<std::int64_t>(instruction.offset);
        if (raw_target < 0 || raw_target >= static_cast<std::int64_t>(count)) {
            issues.push_back(Issue{
                ErrorCode::InvalidJumpTarget, slot,
                "jump target " + std::to_string(raw_target) + " is outside instruction array"});
            return false;
        }
        target = static_cast<std::size_t>(raw_target);
        const std::size_t node_index = graph.node_index_at_slot[target];
        if (node_index == ControlFlowGraph::kWideContinuation) {
            issues.push_back(Issue{
                ErrorCode::JumpIntoWideInstruction, slot,
                "jump targets the upper half of a LD_IMM64 wide instruction"});
            return false;
        }
        if (node_index == ControlFlowGraph::kNoNode) {
            issues.push_back(Issue{
                ErrorCode::InvalidJumpTarget, slot,
                "jump target is not an instruction start"});
            return false;
        }
        return true;
    };

    for (std::size_t node_index = 0; node_index < graph.nodes.size(); ++node_index) {
        CfgNode& node = graph.nodes[node_index];
        const std::size_t slot = node.slot;
        const Instruction& instruction = program[slot];
        const FlowClass flow = classify_flow(instruction);
        auto add_edge = [&](std::size_t target, EdgeKind kind) {
            node.successors.push_back(target);
            node.edge_kinds.push_back(kind);
            graph.edges.push_back(CfgEdge{slot, target, kind});
        };

        if (flow == FlowClass::Exit) {
            node.is_exit = true;
            continue;
        }
        if (flow == FlowClass::Invalid) {
            issues.push_back(Issue{
                ErrorCode::UnknownOpcode, slot,
                "unrecognized or unsupported eBPF instruction opcode 0x" +
                    std::to_string(static_cast<unsigned>(instruction.code))});
            continue;
        }
        if (flow == FlowClass::JumpAlways) {
            std::size_t target = 0;
            if (resolve_jump_target(instruction, slot, target)) {
                add_edge(target, EdgeKind::Unconditional);
            }
            continue;
        }
        if (flow == FlowClass::Conditional) {
            std::size_t taken_target = 0;
            if (resolve_jump_target(instruction, slot, taken_target)) {
                add_edge(taken_target, EdgeKind::TakenBranch);
            }
            add_edge(slot + node.length, EdgeKind::NotTakenBranch);
            continue;
        }
        add_edge(slot + node.length, EdgeKind::Fallthrough);
    }

    std::vector<int> color(count, 0);
    std::function<void(std::size_t)> visit = [&](std::size_t slot) {
        if (slot >= count) {
            return;
        }
        color[slot] = 1;
        const std::size_t node_index = graph.node_index_at_slot[slot];
        if (node_index >= graph.nodes.size()) {
            color[slot] = 2;
            return;
        }
        const CfgNode& node = graph.nodes[node_index];
        for (std::size_t edge = 0; edge < node.successors.size(); ++edge) {
            const std::size_t target = node.successors[edge];
            if (target == count) {
                issues.push_back(Issue{
                    ErrorCode::MissingExit, slot,
                    "reachable path falls off the instruction array without BPF_EXIT"});
                continue;
            }
            if (target >= count) {
                issues.push_back(Issue{
                    ErrorCode::InvalidJumpTarget, slot,
                    "CFG edge leaves the instruction array"});
                continue;
            }
            if (color[target] == 1) {
                issues.push_back(Issue{
                    ErrorCode::ControlFlowLoop, slot,
                    "DFS gray-edge detected a back edge/loop to slot " +
                        std::to_string(target)});
            } else if (color[target] == 0) {
                visit(target);
            }
        }
        color[slot] = 2;
    };

    if (count > 0) {
        visit(0);
    }
    if (reject_unreachable) {
        for (std::size_t slot = 0; slot < count; ++slot) {
            if (graph.node_index_at_slot[slot] != ControlFlowGraph::kNoNode &&
                graph.node_index_at_slot[slot] != ControlFlowGraph::kWideContinuation &&
                color[slot] == 0) {
                issues.push_back(Issue{
                    ErrorCode::UnreachableInstruction, slot,
                    "instruction start is unreachable from slot zero"});
            }
        }
    }
    return graph;
}

Report verify_program(const std::vector<Instruction>& program, const Options& options) {
    Report report;
    report.cfg = build_control_flow_graph(program, report.issues,
                                          options.reject_unreachable);
    if (report.issues.empty()) {
        SemanticAnalyzer analyzer(program, options, report.cfg, report);
        analyzer.run();
    }
    report.valid = report.issues.empty();
    return report;
}

} // namespace ebpf_guard

