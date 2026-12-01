#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace apkguard {

// Self-contained SHA-256 (FIPS 180-4). No external dependencies.
class Sha256 {
 public:
  static constexpr size_t kDigestSize = 32;
  static constexpr size_t kBlockSize = 64;

  Sha256() { reset(); }

  void reset() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    bufferLength_ = 0;
    bitLength_ = 0;
  }

  void update(const uint8_t* data, size_t length) {
    if (length == 0 || data == nullptr) return;
    bitLength_ += static_cast<uint64_t>(length) * 8ULL;

    size_t offset = 0;
    if (bufferLength_ != 0) {
      size_t needed = kBlockSize - bufferLength_;
      size_t take = length < needed ? length : needed;
      std::memcpy(buffer_ + bufferLength_, data, take);
      bufferLength_ += take;
      offset += take;
      if (bufferLength_ == kBlockSize) {
        compress(buffer_);
        bufferLength_ = 0;
      }
    }

    while (offset + kBlockSize <= length) {
      compress(data + offset);
      offset += kBlockSize;
    }

    if (offset < length) {
      size_t remaining = length - offset;
      std::memcpy(buffer_, data + offset, remaining);
      bufferLength_ = remaining;
    }
  }

  void update(const std::vector<uint8_t>& bytes) {
    update(bytes.data(), bytes.size());
  }

  void update(const std::string& text) {
    update(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  }

  void finalize(uint8_t out[kDigestSize]) {
    uint64_t bitLength = bitLength_;

    uint8_t padding = 0x80u;
    update(&padding, 1);

    uint8_t zero = 0;
    while (bufferLength_ != kBlockSize - 8) {
      update(&zero, 1);
    }

    uint8_t lengthBytes[8];
    for (int i = 0; i < 8; ++i) {
      lengthBytes[i] = static_cast<uint8_t>(
          (bitLength >> (56 - 8 * i)) & 0xffULL);
    }
    update(lengthBytes, 8);

    for (size_t i = 0; i < kDigestSize; ++i) {
      uint32_t word = state_[i / 4];
      int shift = static_cast<int>(24 - 8 * (i % 4));
      out[i] = static_cast<uint8_t>((word >> shift) & 0xffu);
    }
    reset();
  }

  std::array<uint8_t, kDigestSize> digest() {
    std::array<uint8_t, kDigestSize> out{};
    finalize(out.data());
    return out;
  }

  static std::array<uint8_t, kDigestSize> hash(const uint8_t* data,
                                               size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.digest();
  }

  static std::array<uint8_t, kDigestSize> hash(
      const std::vector<uint8_t>& bytes) {
    return hash(bytes.data(), bytes.size());
  }

  static std::string toHex(const std::array<uint8_t, kDigestSize>& digest) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(kDigestSize * 2);
    for (size_t i = 0; i < kDigestSize; ++i) {
      result[i * 2] = kHex[(digest[i] >> 4) & 0x0fu];
      result[i * 2 + 1] = kHex[digest[i] & 0x0fu];
    }
    return result;
  }

 private:
  static uint32_t rotateRight(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
  }

  void compress(const uint8_t* block) {
    static const uint32_t kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      size_t base = static_cast<size_t>(i) * 4;
      w[i] = (static_cast<uint32_t>(block[base]) << 24) |
             (static_cast<uint32_t>(block[base + 1]) << 16) |
             (static_cast<uint32_t>(block[base + 2]) << 8) |
             static_cast<uint32_t>(block[base + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      uint32_t s0 = rotateRight(w[i - 15], 7) ^ rotateRight(w[i - 15], 18) ^
                    (w[i - 15] >> 3);
      uint32_t s1 = rotateRight(w[i - 2], 17) ^ rotateRight(w[i - 2], 19) ^
                    (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
      uint32_t s1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^
                    rotateRight(e, 25);
      uint32_t ch = (e & f) ^ ((~e) & g);
      uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
      uint32_t s0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^
                    rotateRight(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = s0 + maj;
      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  uint32_t state_[8]{};
  uint8_t buffer_[kBlockSize]{};
  size_t bufferLength_ = 0;
  uint64_t bitLength_ = 0;
};

// Constant-time-ish byte comparison for digest/signature checks.
inline bool constantTimeEquals(const uint8_t* a, const uint8_t* b,
                               size_t length) {
  uint8_t diff = 0;
  for (size_t i = 0; i < length; ++i) {
    diff = static_cast<uint8_t>(diff | (a[i] ^ b[i]));
  }
  return diff == 0;
}

inline bool constantTimeEquals(const std::vector<uint8_t>& a,
                              const std::vector<uint8_t>& b) {
  if (a.size() != b.size()) return false;
  return constantTimeEquals(a.data(), b.data(), a.size());
}

}  // namespace apkguard
