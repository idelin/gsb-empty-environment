#pragma once

#include <cstdint>

namespace zx {

// Mirrors zx_status_t: 0 on success, negative on error.
using zx_status_t = int32_t;

constexpr zx_status_t ZX_OK = 0;
constexpr zx_status_t ZX_ERR_INTERNAL = -1;
constexpr zx_status_t ZX_ERR_NOT_SUPPORTED = -2;
constexpr zx_status_t ZX_ERR_INVALID_ARGS = -10;
constexpr zx_status_t ZX_ERR_BAD_HANDLE = -11;
constexpr zx_status_t ZX_ERR_BAD_STATE = -20;
constexpr zx_status_t ZX_ERR_ACCESS_DENIED = -30;
constexpr zx_status_t ZX_ERR_ALREADY_EXISTS = -35;

} // namespace zx
