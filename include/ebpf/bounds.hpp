#ifndef EBPF_BOUNDS_HPP
#define EBPF_BOUNDS_HPP

#include <cstdint>
#include <cstring>
#include <limits>

namespace ebpf {

constexpr std::uint64_t U64_MAX_VALUE = ~std::uint64_t{0};
constexpr std::uint64_t S64_SIGN_BIT = std::uint64_t{1} << 63;
constexpr std::uint64_t S64_MAX_VALUE =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::uint32_t U32_MAX_VALUE = ~std::uint32_t{0};
constexpr std::uint32_t S32_SIGN_BIT = std::uint32_t{1} << 31;
constexpr std::uint32_t S32_MAX_VALUE =
    static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());

inline std::int64_t u64_as_s64(std::uint64_t v) noexcept
{
    std::int64_t result;
    std::memcpy(&result, &v, sizeof(result));
    return result;
}

inline std::uint64_t s64_as_u64(std::int64_t v) noexcept
{
    std::uint64_t result;
    std::memcpy(&result, &v, sizeof(result));
    return result;
}

inline std::int32_t u32_as_s32(std::uint32_t v) noexcept
{
    std::int32_t result;
    std::memcpy(&result, &v, sizeof(result));
    return result;
}

inline std::uint32_t s32_as_u32(std::int32_t v) noexcept
{
    std::uint32_t result;
    std::memcpy(&result, &v, sizeof(result));
    return result;
}

inline std::uint32_t low32(std::uint64_t v) noexcept
{
    return static_cast<std::uint32_t>(v);
}

inline std::uint64_t low32_as_u64(std::uint64_t v) noexcept
{
    return static_cast<std::uint64_t>(low32(v));
}

// The four interval views maintained by the verifier.  All four describe the
// same 64-bit scalar: umin/umax and smin/smax constrain the full value, while
// u32_* and s32_* constrain only its low 32-bit subregister.
struct ScalarBounds {
    std::uint64_t umin_value{0};
    std::uint64_t umax_value{U64_MAX_VALUE};
    std::int64_t smin_value{std::numeric_limits<std::int64_t>::min()};
    std::int64_t smax_value{std::numeric_limits<std::int64_t>::max()};
    std::uint32_t u32_min_value{0};
    std::uint32_t u32_max_value{U32_MAX_VALUE};
    std::int32_t s32_min_value{std::numeric_limits<std::int32_t>::min()};
    std::int32_t s32_max_value{std::numeric_limits<std::int32_t>::max()};

    constexpr bool intervals_valid() const noexcept
    {
        return umin_value <= umax_value && smin_value <= smax_value &&
               u32_min_value <= u32_max_value &&
               s32_min_value <= s32_max_value;
    }
};

} // namespace ebpf

#endif
