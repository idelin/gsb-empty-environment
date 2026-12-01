#pragma once

#include <cstdint>

namespace psbpf {

inline constexpr uint32_t kVersionMajor = 1;
inline constexpr uint32_t kVersionMinor = 0;
inline constexpr uint32_t kVersionPatch = 0;

// Returns a static, null-terminated version string such as "1.0.0".
const char* psbpf_version() noexcept;

}  // namespace psbpf
