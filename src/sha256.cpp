#include "ghn/security.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>

namespace ghn::security {
namespace {

constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr std::uint32_t kInitialHash[8] = {
    0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
};

std::uint32_t rotateRight(std::uint32_t value, unsigned amount) {
  return (value >> amount) | (value << (32U - amount));
}

class Sha256 {
 public:
  Sha256() : state_{kInitialHash[0], kInitialHash[1], kInitialHash[2],
                    kInitialHash[3], kInitialHash[4], kInitialHash[5],
                    kInitialHash[6], kInitialHash[7]} {}

  void update(const Byte* data, std::size_t size) {
    if (data == nullptr && size != 0) {
      return;
    }
    total_length_ += static_cast<std::uint64_t>(size);
    std::size_t offset = 0;
    while (offset < size) {
      const std::size_t take =
          std::min(size - offset, kAesBlockSize * 4U - block_length_);
      std::memcpy(block_.data() + block_length_, data + offset, take);
      block_length_ += take;
      offset += take;
      if (block_length_ == kAesBlockSize * 4U) {
        transform();
        block_length_ = 0;
      }
    }
  }

  Digest256 finalize() {
    if (finalized_) {
      return digest_;
    }

    const std::uint64_t bit_length = total_length_ * 8U;
    block_[block_length_++] = 0x80;
    if (block_length_ >= 56) {
      std::fill(block_.begin() + static_cast<std::ptrdiff_t>(block_length_),
                block_.end(), 0);
      transform();
      block_length_ = 0;
    }
    std::fill(block_.begin() + static_cast<std::ptrdiff_t>(block_length_),
              block_.begin() + 56, 0);
    for (std::size_t i = 0; i < 8; ++i) {
      block_[63 - i] = static_cast<Byte>(bit_length >> (8U * i));
    }
    transform();

    for (std::size_t i = 0; i < state_.size(); ++i) {
      digest_[4 * i] = static_cast<Byte>(state_[i] >> 24U);
      digest_[4 * i + 1] = static_cast<Byte>(state_[i] >> 16U);
      digest_[4 * i + 2] = static_cast<Byte>(state_[i] >> 8U);
      digest_[4 * i + 3] = static_cast<Byte>(state_[i]);
    }
    finalized_ = true;
    return digest_;
  }

 private:
  void transform() {
    std::array<std::uint32_t, 64> schedule{};
    for (std::size_t i = 0; i < 16; ++i) {
      schedule[i] = (static_cast<std::uint32_t>(block_[4 * i]) << 24U) |
                    (static_cast<std::uint32_t>(block_[4 * i + 1]) << 16U) |
                    (static_cast<std::uint32_t>(block_[4 * i + 2]) << 8U) |
                    static_cast<std::uint32_t>(block_[4 * i + 3]);
    }
    for (std::size_t i = 16; i < schedule.size(); ++i) {
      const std::uint32_t s0 =
          rotateRight(schedule[i - 15], 7U) ^
          rotateRight(schedule[i - 15], 18U) ^ (schedule[i - 15] >> 3U);
      const std::uint32_t s1 =
          rotateRight(schedule[i - 2], 17U) ^
          rotateRight(schedule[i - 2], 19U) ^ (schedule[i - 2] >> 10U);
      schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < schedule.size(); ++i) {
      const std::uint32_t s1 =
          rotateRight(e, 6U) ^ rotateRight(e, 11U) ^ rotateRight(e, 25U);
      const std::uint32_t choose = (e & f) ^ ((~e) & g);
      const std::uint32_t temp1 =
          h + s1 + choose + kRoundConstants[i] + schedule[i];
      const std::uint32_t s0 =
          rotateRight(a, 2U) ^ rotateRight(a, 13U) ^ rotateRight(a, 22U);
      const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + majority;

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

  std::array<std::uint32_t, 8> state_{};
  std::array<Byte, 64> block_{};
  std::size_t block_length_{0};
  std::uint64_t total_length_{0};
  bool finalized_{false};
  Digest256 digest_{};
};

}  // namespace

Digest256 sha256(const Byte* data, std::size_t size) {
  Sha256 hasher;
  hasher.update(data, size);
  return hasher.finalize();
}

Digest256 sha256(const std::vector<Byte>& data) {
  return sha256(data.empty() ? nullptr : data.data(), data.size());
}

Digest256 hmacSha256(const Byte* key, std::size_t key_size, const Byte* data,
                     std::size_t data_size) {
  std::array<Byte, 64> key_block{};
  if (key_size > key_block.size()) {
    const Digest256 hashed_key = sha256(key, key_size);
    std::copy(hashed_key.begin(), hashed_key.end(), key_block.begin());
  } else if (key_size != 0) {
    std::memcpy(key_block.data(), key, key_size);
  }

  std::array<Byte, 64> inner_pad{};
  std::array<Byte, 64> outer_pad{};
  for (std::size_t i = 0; i < key_block.size(); ++i) {
    inner_pad[i] = static_cast<Byte>(key_block[i] ^ 0x36U);
    outer_pad[i] = static_cast<Byte>(key_block[i] ^ 0x5cU);
  }

  Sha256 inner;
  inner.update(inner_pad.data(), inner_pad.size());
  inner.update(data, data_size);
  const Digest256 inner_digest = inner.finalize();

  Sha256 outer;
  outer.update(outer_pad.data(), outer_pad.size());
  outer.update(inner_digest.data(), inner_digest.size());
  return outer.finalize();
}

Digest256 hmacSha256(const std::vector<Byte>& key,
                     const std::vector<Byte>& data) {
  return hmacSha256(key.empty() ? nullptr : key.data(), key.size(),
                    data.empty() ? nullptr : data.data(), data.size());
}

Key128 deriveTek(const std::vector<Byte>& master_key, std::uint32_t dod,
                 Byte source_did, Byte destination_did, Byte kid,
                 std::uint64_t generation) {
  static const std::string kLabel = "G.hn-TEK-v1";
  std::vector<Byte> context(kLabel.begin(), kLabel.end());
  context.reserve(context.size() + 16);
  context.push_back(static_cast<Byte>(dod >> 24U));
  context.push_back(static_cast<Byte>(dod >> 16U));
  context.push_back(static_cast<Byte>(dod >> 8U));
  context.push_back(static_cast<Byte>(dod));
  context.push_back(source_did);
  context.push_back(destination_did);
  context.push_back(static_cast<Byte>(kid & 0x0fU));
  for (std::size_t i = 0; i < 8; ++i) {
    context.push_back(static_cast<Byte>(generation >> (8U * (7U - i))));
  }

  const Digest256 digest = hmacSha256(master_key, context);
  Key128 result{};
  std::copy_n(digest.begin(), result.size(), result.begin());
  return result;
}

}  // namespace ghn::security
