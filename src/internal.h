// SPDX-License-Identifier: MIT
// Internal helpers shared by the audit translation units.
#ifndef HVGATE_INTERNAL_H
#define HVGATE_INTERNAL_H

#include <algorithm>
#include <cstdint>
#include <string>

#include "hvgate/hvgate.h"

namespace hvgate {
namespace detail {

constexpr std::uint64_t PAGE_SIZE = 4096ull;

inline void add(Report& r, ViolationCode code, std::string msg) {
  r.violations.emplace_back(code, std::move(msg));
}

inline void add(Report& r, ViolationCode code, std::string msg,
                std::uint64_t gpa, std::uint64_t hpa) {
  r.violations.emplace_back(code, std::move(msg), gpa, hpa);
}

// True when bit `bit` is set in a 32-bit control word.
inline bool bit32(std::uint32_t value, std::uint32_t bit) noexcept {
  return (value & bit) != 0;
}

inline bool bit64(std::uint64_t value, std::uint64_t bit) noexcept {
  return (value & bit) != 0;
}

// SDM rule: bits listed in must_be_zero must be clear, and bits listed in
// must_be_one must be set.
inline bool control_consistent(std::uint32_t actual,
                               const VmxControlCapability& cap) noexcept {
  return (actual & cap.must_be_zero) == 0 &&
         (actual & cap.must_be_one) == cap.must_be_one;
}

inline bool is_4k_aligned(std::uint64_t pa) noexcept {
  return (pa & (PAGE_SIZE - 1)) == 0;
}

// Inclusive physical range overlap test.
inline bool ranges_overlap(std::uint64_t a_first, std::uint64_t a_last,
                           std::uint64_t b_first,
                           std::uint64_t b_last) noexcept {
  return a_first <= b_last && b_first <= a_last;
}

// Mask covering bits [0, bits-1].
inline std::uint64_t low_mask(unsigned bits) noexcept {
  if (bits >= 64u) {
    return ~0ull;
  }
  return (1ull << bits) - 1ull;
}

// Physical address portion (bits 12..maxphyaddr-1) of an EPT entry/EPTP.
inline std::uint64_t phys_mask(unsigned max_phyaddr_bits) noexcept {
  if (max_phyaddr_bits <= 12u) {
    return 0;
  }
  return low_mask(max_phyaddr_bits) ^ low_mask(12u);
}

// Reserved high bits at and above max_phyaddr_bits.
inline std::uint64_t high_reserved_mask(unsigned max_phyaddr_bits) noexcept {
  if (max_phyaddr_bits >= 64u) {
    return 0;
  }
  return ~low_mask(max_phyaddr_bits);
}

inline std::uint8_t ept_memory_type(std::uint64_t entry) noexcept {
  return static_cast<std::uint8_t>((entry & EPT_MEM_TYPE_MASK) >> 3);
}

// SDM table 26-13: MTRR/EPT memory types 2, 3 and 7 are illegal.
inline bool legal_ept_memory_type(std::uint8_t type) noexcept {
  return type != 2u && type != 3u && type != 7u;
}

inline const char* protected_kind_name(ProtectedKind kind) noexcept {
  switch (kind) {
  case ProtectedKind::HypervisorMemory:
    return "hypervisor memory";
  case ProtectedKind::VmcsRegion:
    return "VMCS region";
  case ProtectedKind::MsrBitmapPage:
    return "MSR bitmap page";
  case ProtectedKind::IoBitmapPage:
    return "I/O bitmap page";
  }
  return "protected range";
}

} // namespace detail
} // namespace hvgate

#endif // HVGATE_INTERNAL_H
