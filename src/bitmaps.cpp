// SPDX-License-Identifier: MIT
#include "internal.h"

#include <cstdint>
#include <string>

namespace hvgate {
namespace {

using detail::add;

// MSR bitmap region base offsets (SDM 24.6.2).
constexpr std::size_t MSR_READ_LOW = 0;    // 0x00000000-0x00001FFF
constexpr std::size_t MSR_READ_HIGH = 1024;  // 0xC0000000-0xC0001FFF
constexpr std::size_t MSR_WRITE_LOW = 2048;
constexpr std::size_t MSR_WRITE_HIGH = 3072;

bool msr_covered(std::uint32_t msr) noexcept {
  return msr <= 0x1FFFu || (msr >= 0xC0000000u && msr <= 0xC0001FFFu);
}

std::size_t msr_region_base(std::uint32_t msr, bool write) noexcept {
  const bool high = msr >= 0xC0000000u;
  if (write) {
    return high ? MSR_WRITE_HIGH : MSR_WRITE_LOW;
  }
  return high ? MSR_READ_HIGH : MSR_READ_LOW;
}

bool bitmap_bit(const std::uint8_t* bitmap, std::size_t bit_index) noexcept {
  const std::size_t byte_index = bit_index / 8u;
  const unsigned bit = static_cast<unsigned>(bit_index % 8u);
  return (bitmap[byte_index] &
          static_cast<std::uint8_t>(1u << bit)) != 0;
}

bool msr_intercepted(const std::uint8_t* bitmap, std::uint32_t msr,
                     bool write) noexcept {
  const std::uint32_t local =
      msr >= 0xC0000000u ? msr - 0xC0000000u : msr;
  const std::size_t bit_index =
      msr_region_base(msr, write) * 8u + static_cast<std::size_t>(local);
  return bitmap_bit(bitmap, bit_index);
}

// I/O bitmap: ports 0x0000-0x7FFF live in bitmap A, 0x8000-0xFFFF in B.
bool io_intercepted(const std::uint8_t* bitmap,
                    std::uint16_t port) noexcept {
  const std::size_t bit_index = static_cast<std::size_t>(port);
  return bitmap_bit(bitmap, bit_index);
}

} // namespace

Report audit_msr_bitmap(const std::uint8_t* bitmap, std::size_t size,
                        const GatePolicy& policy) {
  Report report;
  if (bitmap == nullptr || size != MSR_BITMAP_SIZE) {
    add(report, ViolationCode::MsrBitmapSizeInvalid,
        "MSR bitmap must be exactly 4096 bytes");
    return report;
  }

  for (const MsrRequirement& requirement : policy.sensitive_msrs) {
    if (!msr_covered(requirement.msr)) {
      add(report, ViolationCode::MsrNotCoveredByBitmap,
          "sensitive MSR 0x" + std::to_string(requirement.msr) +
              " is architecturally outside the MSR bitmap ranges");
      continue;
    }
    if (requirement.intercept_write &&
        !msr_intercepted(bitmap, requirement.msr, true)) {
      add(report, ViolationCode::MsrWriteNotIntercepted,
          "write to sensitive MSR 0x" +
              std::to_string(requirement.msr) + " is not intercepted");
    }
    if (requirement.intercept_read &&
        !msr_intercepted(bitmap, requirement.msr, false)) {
      add(report, ViolationCode::MsrReadNotIntercepted,
          "read of sensitive MSR 0x" +
              std::to_string(requirement.msr) + " is not intercepted");
    }
  }
  return report;
}

Report audit_io_bitmap(const std::uint8_t* bitmap, std::size_t size,
                       const GatePolicy& policy) {
  Report report;
  if (bitmap == nullptr || size != IO_BITMAP_SIZE) {
    add(report, ViolationCode::IoBitmapSizeInvalid,
        "I/O bitmap must be exactly 8192 bytes");
    return report;
  }

  for (const PortRange& range : policy.restricted_ports) {
    // Check every port, so multi-byte and 4 KiB boundary-crossing accesses
    // cannot slip through a single cleared bit.
    for (std::uint32_t port = range.first; port <= range.last; ++port) {
      if (!io_intercepted(bitmap, static_cast<std::uint16_t>(port))) {
        add(report, ViolationCode::IoPortNotIntercepted,
            "restricted I/O port 0x" +
                std::to_string(port) + " is not intercepted");
      }
    }
  }
  return report;
}

} // namespace hvgate
