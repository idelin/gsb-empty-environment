#pragma once

#include "musig2/musig2.h"

namespace musig2_test {

std::array<std::uint8_t, 32> Sha256(const std::uint8_t* data,
                                    std::size_t size);

class Secp256k1Backend final : public musig2::CryptoProvider {
 public:
  bool IsValidPoint(const musig2::PubKey& point) const override;
  musig2::PubKey PointAdd(const musig2::PubKey& lhs,
                          const musig2::PubKey& rhs) const override;
  musig2::PubKey PointMul(const musig2::PubKey& point,
                          const musig2::ScalarBytes& scalar) const override;
  musig2::PubKey Generator() const override;
  std::vector<std::uint8_t> TaggedSha256(
      std::string_view tag, const std::uint8_t* data,
      std::size_t size) const override;
};

}  // namespace musig2_test
