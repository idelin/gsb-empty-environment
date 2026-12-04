#pragma once

#include <cstdint>

namespace zx {

// Mirrors zx_rights_t: a 32-bit mask of rights carried by a handle.
using zx_rights_t = uint32_t;

constexpr zx_rights_t ZX_RIGHT_NONE = 0u;
constexpr zx_rights_t ZX_RIGHT_DUPLICATE = 1u << 0;
constexpr zx_rights_t ZX_RIGHT_TRANSFER = 1u << 1;
constexpr zx_rights_t ZX_RIGHT_READ = 1u << 2;
constexpr zx_rights_t ZX_RIGHT_WRITE = 1u << 3;
constexpr zx_rights_t ZX_RIGHT_EXECUTE = 1u << 4;
constexpr zx_rights_t ZX_RIGHT_MAP = 1u << 5;
constexpr zx_rights_t ZX_RIGHT_GET_PROPERTY = 1u << 6;
constexpr zx_rights_t ZX_RIGHT_SET_PROPERTY = 1u << 7;
constexpr zx_rights_t ZX_RIGHT_ENUMERATE = 1u << 8;
constexpr zx_rights_t ZX_RIGHT_DESTROY = 1u << 9;
constexpr zx_rights_t ZX_RIGHT_SET_POLICY = 1u << 10;
constexpr zx_rights_t ZX_RIGHT_GET_POLICY = 1u << 11;
constexpr zx_rights_t ZX_RIGHT_SIGNAL = 1u << 12;
constexpr zx_rights_t ZX_RIGHT_SIGNAL_PEER = 1u << 13;
constexpr zx_rights_t ZX_RIGHT_WAIT = 1u << 14;
constexpr zx_rights_t ZX_RIGHT_INSPECT = 1u << 15;
constexpr zx_rights_t ZX_RIGHT_MANAGE_JOB = 1u << 16;
constexpr zx_rights_t ZX_RIGHT_MANAGE_PROCESS = 1u << 17;
constexpr zx_rights_t ZX_RIGHT_MANAGE_THREAD = 1u << 18;
constexpr zx_rights_t ZX_RIGHT_APPLY_PROFILE = 1u << 19;
constexpr zx_rights_t ZX_RIGHT_MANAGE_SOCKET = 1u << 20;
constexpr zx_rights_t ZX_RIGHT_SAME_RIGHTS = 1u << 31;

constexpr zx_rights_t ZX_RIGHTS_BASIC =
    ZX_RIGHT_TRANSFER | ZX_RIGHT_DUPLICATE | ZX_RIGHT_WAIT | ZX_RIGHT_INSPECT;

constexpr zx_rights_t ZX_RIGHTS_IO = ZX_RIGHT_READ | ZX_RIGHT_WRITE;

// Returns true if `subset` contains no right absent from `superset`.
inline constexpr bool rights_is_subset(zx_rights_t subset, zx_rights_t superset) {
    return (subset & ~superset) == 0u;
}

} // namespace zx
