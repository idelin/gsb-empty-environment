#pragma once

#include <cstdint>
#include <limits>

namespace mvcc {

using Xid = std::uint32_t;
using MultiXactId = std::uint32_t;

inline constexpr Xid kInvalidXid = 0U;
inline constexpr Xid kBootstrapXid = 1U;
inline constexpr Xid kFrozenXid = 2U;
inline constexpr Xid kFirstNormalXid = 3U;
inline constexpr Xid kMaxXid = 0xFFFFFFFFU;
inline constexpr MultiXactId kInvalidMultiXactId = 0U;
inline constexpr MultiXactId kFirstMultiXactId = 1U;

// PostgreSQL uses a signed 32-bit difference to establish order within a
// half-circle of the 32-bit transaction ID space. Values exactly 2^31 apart
// are inherently ambiguous and are documented as such.
inline constexpr std::int32_t XidDifference(Xid lhs, Xid rhs) noexcept
{
    constexpr std::uint32_t kSignBit = 0x80000000U;
    const std::uint32_t difference = static_cast<std::uint32_t>(lhs - rhs);
    if (difference < kSignBit) {
        return static_cast<std::int32_t>(difference);
    }
    if (difference == kSignBit) {
        return std::numeric_limits<std::int32_t>::min();
    }
    return -static_cast<std::int32_t>(0U - difference);
}

inline constexpr bool XidPrecedes(Xid lhs, Xid rhs) noexcept
{
    if (lhs < kFirstNormalXid || rhs < kFirstNormalXid) {
        return lhs < rhs;
    }
    return XidDifference(lhs, rhs) < 0;
}

inline constexpr bool XidFollows(Xid lhs, Xid rhs) noexcept
{
    if (lhs < kFirstNormalXid || rhs < kFirstNormalXid) {
        return lhs > rhs;
    }
    return XidDifference(lhs, rhs) > 0;
}

inline constexpr bool XidFollowsOrEquals(Xid lhs, Xid rhs) noexcept
{
    if (lhs < kFirstNormalXid || rhs < kFirstNormalXid) {
        return lhs >= rhs;
    }
    return XidDifference(lhs, rhs) >= 0;
}

inline constexpr bool XidPrecedesOrEquals(Xid lhs, Xid rhs) noexcept
{
    if (lhs < kFirstNormalXid || rhs < kFirstNormalXid) {
        return lhs <= rhs;
    }
    return XidDifference(lhs, rhs) <= 0;
}

inline constexpr bool IsReservedXid(Xid xid) noexcept
{
    return xid <= kFrozenXid;
}

inline constexpr bool IsNormalXid(Xid xid) noexcept
{
    return xid >= kFirstNormalXid;
}

inline constexpr bool IsValidXid(Xid xid) noexcept
{
    return xid != kInvalidXid;
}

inline constexpr Xid NextNormalXid(Xid current) noexcept
{
    if (current >= kMaxXid) {
        return kFirstNormalXid;
    }

    const Xid next = static_cast<Xid>(current + 1U);
    return IsReservedXid(next) ? kFirstNormalXid : next;
}

inline constexpr Xid PreviousNormalXid(Xid current) noexcept
{
    if (current <= kFirstNormalXid) {
        return kMaxXid;
    }
    return static_cast<Xid>(current - 1U);
}

inline constexpr Xid NormalizeNormalXid(Xid xid) noexcept
{
    return IsReservedXid(xid) ? kFirstNormalXid : xid;
}

inline constexpr std::uint32_t XidAge(Xid oldest, Xid newest) noexcept
{
    return static_cast<std::uint32_t>(newest - oldest);
}

inline constexpr std::uint32_t kMaxXidAge = 0x7FFFFFFFU;

inline constexpr bool XidAgeReachedLimit(
    Xid oldest,
    Xid newest,
    std::uint32_t limit = kMaxXidAge) noexcept
{
    return XidAge(oldest, newest) >= limit;
}

inline constexpr bool XidInHalfOpenRange(Xid xid, Xid begin, Xid end) noexcept
{
    if (begin == end) {
        return false;
    }
    return !XidPrecedes(xid, begin) && XidPrecedes(xid, end);
}

}  // namespace mvcc
