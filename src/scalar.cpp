#include "detail/scalar.h"

#include <cstring>

namespace musig2 {
namespace detail {

const U256& ScalarOrder() {
  // secp256k1 group order:
  // FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFE BAAEDCE6 AF48A03B BFD25E8C D0364141
  static const U256 order{{
      0xBFD25E8CD0364141ULL,
      0xBAAEDCE6AF48A03BULL,
      0xFFFFFFFFFFFFFFFEULL,
      0xFFFFFFFFFFFFFFFFULL,
  }};
  return order;
}

bool ScalarFromBytesStrict(const std::uint8_t bytes[32], U256& out) {
  out = FromBytes(bytes);
  return Compare(out, ScalarOrder()) < 0;
}

U256 ScalarFromBytesReduce(const std::uint8_t bytes[32]) {
  U256 value = FromBytes(bytes);
  if (Compare(value, ScalarOrder()) >= 0) {
    U256 reduced{};
    Sub256(value, ScalarOrder(), reduced);
    return reduced;
  }
  return value;
}

std::array<std::uint8_t, 32> ScalarToBytes(const U256& scalar) {
  std::array<std::uint8_t, 32> bytes{};
  ToBytes(scalar, bytes.data());
  return bytes;
}

U256 ScalarAdd(const U256& lhs, const U256& rhs) {
  return AddMod(lhs, rhs, ScalarOrder());
}

U256 ScalarMul(const U256& lhs, const U256& rhs) {
  return MulMod(lhs, rhs, ScalarOrder());
}

U256 ScalarNegate(const U256& scalar) {
  return NegateMod(scalar, ScalarOrder());
}

void Zeroize(void* data, std::size_t size) noexcept {
  volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(data);
  while (size-- != 0) {
    *bytes++ = 0;
  }
}

}  // namespace detail
}  // namespace musig2
