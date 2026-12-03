#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "detail/int256.h"

namespace musig2 {
namespace detail {

const U256& ScalarOrder();

bool ScalarFromBytesStrict(const std::uint8_t bytes[32], U256& out);
U256 ScalarFromBytesReduce(const std::uint8_t bytes[32]);
std::array<std::uint8_t, 32> ScalarToBytes(const U256& scalar);

U256 ScalarAdd(const U256& lhs, const U256& rhs);
U256 ScalarMul(const U256& lhs, const U256& rhs);
U256 ScalarNegate(const U256& scalar);

void Zeroize(void* data, std::size_t size) noexcept;

inline void Zeroize(std::array<std::uint8_t, 32>& value) noexcept {
  Zeroize(value.data(), value.size());
}

}  // namespace detail
}  // namespace musig2
