#include "ebpf_verify/verifier.hpp"

namespace ebpf_verify {

bool mul_overflow_u64(std::uint64_t lhs, std::uint64_t rhs,
                      std::uint64_t& product) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(lhs, rhs, &product) != 0;
#else
    if (lhs != 0 && rhs > UINT64_MAX / lhs) {
        product = 0;
        return true;
    }
    product = lhs * rhs;
    return false;
#endif
}

bool add_overflow_u64(std::uint64_t lhs, std::uint64_t rhs,
                      std::uint64_t& sum) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(lhs, rhs, &sum) != 0;
#else
    if (rhs > UINT64_MAX - lhs) {
        sum = 0;
        return true;
    }
    sum = lhs + rhs;
    return false;
#endif
}

bool is_power_of_two_u64(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1U)) == 0U;
}

bool ranges_overlap(std::uint64_t begin_a, std::uint64_t end_a,
                    std::uint64_t begin_b, std::uint64_t end_b) noexcept {
    return begin_a < end_b && begin_b < end_a;
}

}  // namespace ebpf_verify
