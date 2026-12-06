#pragma once

#include "cmc_verify/common.hpp"
#include "cmc_verify/sha256.hpp"

namespace cmc_verify {

// HMAC-SHA-256 (RFC 2104 / RFC 4231), implemented on top of the bundled
// SHA-256. Output is always 32 bytes.
class HmacSha256 {
 public:
  explicit HmacSha256(ByteSpan key);

  void update(ByteSpan data);
  void update(const Bytes& data) { update(ByteSpan(data.data(), data.size())); }
  Bytes finalize();

  static Bytes compute(ByteSpan key, ByteSpan message);
  static Bytes compute(const Bytes& key, const Bytes& message) {
    return compute(ByteSpan(key.data(), key.size()),
                   ByteSpan(message.data(), message.size()));
  }

 private:
  Sha256 inner_;
  Bytes outerPad_;
};

Bytes hmacSha256(ByteSpan key, ByteSpan message);

}  // namespace cmc_verify
