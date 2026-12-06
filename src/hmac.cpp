#include "cmc_verify/hmac.hpp"

namespace cmc_verify {

namespace {

constexpr size_t kBlockSize = kSha256BlockSize;

Bytes paddedKey(ByteSpan key) {
  Bytes normalized;
  if (key.size() > kBlockSize) {
    normalized = Sha256::hash(key);
  } else {
    normalized.assign(key.begin(), key.end());
  }
  normalized.resize(kBlockSize, 0);
  return normalized;
}

}  // namespace

HmacSha256::HmacSha256(ByteSpan key) {
  const Bytes padded = paddedKey(key);
  Bytes ipad(kBlockSize);
  outerPad_.resize(kBlockSize);
  for (size_t i = 0; i < kBlockSize; ++i) {
    ipad[i] = static_cast<Byte>(padded[i] ^ 0x36);
    outerPad_[i] = static_cast<Byte>(padded[i] ^ 0x5C);
  }
  inner_.update(ByteSpan(ipad.data(), ipad.size()));
}

void HmacSha256::update(ByteSpan data) { inner_.update(data); }

Bytes HmacSha256::finalize() {
  const Bytes innerDigest = inner_.finalize();
  Sha256 outer;
  outer.update(ByteSpan(outerPad_.data(), outerPad_.size()));
  outer.update(ByteSpan(innerDigest.data(), innerDigest.size()));
  return outer.finalize();
}

Bytes HmacSha256::compute(ByteSpan key, ByteSpan message) {
  HmacSha256 hmac(key);
  hmac.update(message);
  return hmac.finalize();
}

Bytes hmacSha256(ByteSpan key, ByteSpan message) {
  return HmacSha256::compute(key, message);
}

}  // namespace cmc_verify
