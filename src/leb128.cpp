#include "dexaudit/dex_audit.h"

#include <cstdint>
#include <limits>

namespace dexaudit {

namespace {

std::int32_t sign_extend_32(std::uint32_t value) noexcept {
  std::int64_t extended = static_cast<std::int64_t>(value);
  if ((value & 0x80000000U) != 0U) {
    extended -= 0x100000000LL;
  }
  return static_cast<std::int32_t>(extended);
}

}  // namespace

Uleb128Result decode_uleb128(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr && size != 0U) {
    return Uleb128Result{0U, 0U, Leb128Status::Truncated};
  }

  std::uint32_t value = 0U;
  for (std::size_t index = 0U; index < 5U; ++index) {
    if (index >= size) {
      return Uleb128Result{0U, index, Leb128Status::Truncated};
    }
    const std::uint8_t byte = data[index];
    const std::uint32_t payload = static_cast<std::uint32_t>(byte & 0x7fU);

    if (index == 4U) {
      if ((byte & 0x80U) != 0U) {
        return Uleb128Result{0U, 5U, Leb128Status::TooLong};
      }
      if ((byte & 0x70U) != 0U) {
        return Uleb128Result{0U, 5U, Leb128Status::Overflow};
      }
      value |= payload << 28U;
      return Uleb128Result{value, 5U, Leb128Status::Ok};
    }

    value |= payload << (7U * static_cast<std::uint32_t>(index));
    if ((byte & 0x80U) == 0U) {
      return Uleb128Result{value, index + 1U, Leb128Status::Ok};
    }
  }

  return Uleb128Result{0U, 5U, Leb128Status::TooLong};
}

Sleb128Result decode_sleb128(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr && size != 0U) {
    return Sleb128Result{0, 0U, Leb128Status::Truncated};
  }

  std::uint32_t value = 0U;
  for (std::size_t index = 0U; index < 5U; ++index) {
    if (index >= size) {
      return Sleb128Result{0, index, Leb128Status::Truncated};
    }
    const std::uint8_t byte = data[index];
    const std::uint32_t payload = static_cast<std::uint32_t>(byte & 0x7fU);

    if (index == 4U) {
      if ((byte & 0x80U) != 0U) {
        return Sleb128Result{0, 5U, Leb128Status::TooLong};
      }
      if ((byte & 0x78U) != 0U && (byte & 0x78U) != 0x78U) {
        return Sleb128Result{0, 5U, Leb128Status::Overflow};
      }
      value |= payload << 28U;
      return Sleb128Result{sign_extend_32(value), 5U, Leb128Status::Ok};
    }

    value |= payload << (7U * static_cast<std::uint32_t>(index));
    if ((byte & 0x80U) == 0U) {
      const std::uint32_t shift = 7U * (static_cast<std::uint32_t>(index) + 1U);
      if ((byte & 0x40U) != 0U) {
        value |= (~0U << shift);
      }
      return Sleb128Result{sign_extend_32(value), index + 1U, Leb128Status::Ok};
    }
  }

  return Sleb128Result{0, 5U, Leb128Status::TooLong};
}

const char* leb128_status_name(Leb128Status status) noexcept {
  switch (status) {
    case Leb128Status::Ok:
      return "ok";
    case Leb128Status::Truncated:
      return "truncated";
    case Leb128Status::TooLong:
      return "too long";
    case Leb128Status::Overflow:
      return "overflow";
  }
  return "unknown";
}

}  // namespace dexaudit
