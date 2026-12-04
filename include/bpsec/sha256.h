#pragma once

#include "bpsec/bytes.h"

#include <cstddef>
#include <cstdint>

namespace bpsec {

class Sha256 {
 public:
  Sha256();

  void update(const std::uint8_t* data, std::size_t length);
  void update(ByteView data) { update(data.ptr, data.len); }
  void update(const Bytes& data) { update(data.data(), data.size()); }

  Bytes finalize();

  static Bytes hash(ByteView data);

 private:
  std::uint32_t state_[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  std::uint8_t buffer_[64] = {0};
  std::size_t bufferLength_ = 0;
  std::uint64_t totalLength_ = 0;
};

Bytes sha256(ByteView data);

// RFC 2104 HMAC backed by SHA-256; always produces a 32-byte MAC.
Bytes hmacSha256(ByteView key, ByteView message);

}  // namespace bpsec
