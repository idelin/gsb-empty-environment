#include "bpsec/sha256.h"

#include <cstring>

namespace bpsec {
namespace {

constexpr std::uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

std::uint32_t rotr32(std::uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

void compress(std::uint32_t state[8], const std::uint8_t block[64]) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
           static_cast<std::uint32_t>(block[i * 4 + 3]);
  }
  for (int i = 16; i < 64; ++i) {
    std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

  for (int i = 0; i < 64; ++i) {
    std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    std::uint32_t ch = (e & f) ^ ((~e) & g);
    std::uint32_t t1 = h + s1 + ch + kK[i] + w[i];
    std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    std::uint32_t t2 = s0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

}  // namespace

Sha256::Sha256() {
  state_[0] = 0x6a09e667u;
  state_[1] = 0xbb67ae85u;
  state_[2] = 0x3c6ef372u;
  state_[3] = 0xa54ff53au;
  state_[4] = 0x510e527fu;
  state_[5] = 0x9b05688cu;
  state_[6] = 0x1f83d9abu;
  state_[7] = 0x5be0cd19u;
  bufferLength_ = 0;
  totalLength_ = 0;
}

void Sha256::update(const std::uint8_t* data, std::size_t length) {
  totalLength_ += length;
  while (length > 0) {
    std::size_t take = 64 - bufferLength_;
    if (take > length) take = length;
    std::memcpy(buffer_ + bufferLength_, data, take);
    bufferLength_ += take;
    data += take;
    length -= take;
    if (bufferLength_ == 64) {
      compress(state_, buffer_);
      bufferLength_ = 0;
    }
  }
}

Bytes Sha256::finalize() {
  std::uint64_t bitLength = totalLength_ * 8;
  buffer_[bufferLength_++] = 0x80;
  if (bufferLength_ > 56) {
    while (bufferLength_ < 64) buffer_[bufferLength_++] = 0x00;
    compress(state_, buffer_);
    bufferLength_ = 0;
  }
  while (bufferLength_ < 56) buffer_[bufferLength_++] = 0x00;
  for (int i = 7; i >= 0; --i)
    buffer_[bufferLength_++] = static_cast<std::uint8_t>((bitLength >> (i * 8)) & 0xFF);
  compress(state_, buffer_);

  Bytes digest(32);
  for (int i = 0; i < 8; ++i) {
    digest[i * 4] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFF);
    digest[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFF);
    digest[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFF);
    digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFF);
  }
  return digest;
}

Bytes Sha256::hash(ByteView data) {
  Sha256 hasher;
  hasher.update(data);
  return hasher.finalize();
}

Bytes sha256(ByteView data) { return Sha256::hash(data); }

Bytes hmacSha256(ByteView keyView, ByteView message) {
  constexpr std::size_t kBlockSize = 64;
  Bytes key(keyView.ptr, keyView.ptr + keyView.len);
  if (key.size() > kBlockSize) key = sha256(ByteView(key));
  key.resize(kBlockSize, 0);

  Bytes ipad(kBlockSize);
  Bytes opad(kBlockSize);
  for (std::size_t i = 0; i < kBlockSize; ++i) {
    ipad[i] = key[i] ^ 0x36;
    opad[i] = key[i] ^ 0x5C;
  }

  Sha256 inner;
  inner.update(ByteView(ipad));
  inner.update(message);
  Bytes innerDigest = inner.finalize();

  Sha256 outer;
  outer.update(ByteView(opad));
  outer.update(ByteView(innerDigest));
  return outer.finalize();
}

}  // namespace bpsec
