#include "dexaudit/dex_audit.h"

#include <algorithm>
#include <array>

namespace dexaudit {

std::uint32_t adler32(const std::uint8_t* data, std::size_t size) noexcept {
  constexpr std::uint32_t kModulus = 65521U;
  std::uint32_t first = 1U;
  std::uint32_t second = 0U;
  for (std::size_t i = 0U; i < size; ++i) {
    first = (first + static_cast<std::uint32_t>(data[i])) % kModulus;
    second = (second + first) % kModulus;
  }
  return (second << 16U) | first;
}

namespace {

std::uint32_t rotate_left(std::uint32_t value, std::uint32_t amount) noexcept {
  return (value << amount) | (value >> (32U - amount));
}

class Sha1Engine {
 public:
  Sha1Engine() noexcept { reset(); }

  void update(const std::uint8_t* data, std::size_t size) noexcept {
    std::size_t offset = 0U;
    if (block_used_ != 0U) {
      const std::size_t room = block_.size() - block_used_;
      const std::size_t take = std::min(room, size);
      std::copy_n(data, take, block_.begin() + static_cast<std::ptrdiff_t>(block_used_));
      block_used_ += take;
      offset += take;
      if (block_used_ == block_.size()) {
        transform(block_.data());
        block_used_ = 0U;
      }
    }

    while (size - offset >= block_.size()) {
      transform(data + offset);
      offset += block_.size();
    }

    const std::size_t remaining = size - offset;
    if (remaining != 0U) {
      std::copy_n(data + offset, remaining, block_.begin());
      block_used_ = remaining;
    }
    total_bytes_ += static_cast<std::uint64_t>(size);
  }

  Sha1Digest finish() noexcept {
    const std::uint64_t bit_count = total_bytes_ * 8U;
    block_[block_used_] = 0x80U;
    ++block_used_;

    if (block_used_ > 56U) {
      std::fill(block_.begin() + static_cast<std::ptrdiff_t>(block_used_), block_.end(), 0U);
      transform(block_.data());
      block_used_ = 0U;
    }

    std::fill(block_.begin() + static_cast<std::ptrdiff_t>(block_used_),
              block_.begin() + 56, 0U);
    for (std::uint32_t i = 0U; i < 8U; ++i) {
      block_[56U + i] = static_cast<std::uint8_t>((bit_count >> (56U - (8U * i))) & 0xffU);
    }
    transform(block_.data());

    Sha1Digest digest;
    for (std::uint32_t word = 0U; word < state_.size(); ++word) {
      const std::uint32_t value = state_[word];
      const std::size_t base = static_cast<std::size_t>(word) * 4U;
      digest.bytes[base] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
      digest.bytes[base + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
      digest.bytes[base + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
      digest.bytes[base + 3U] = static_cast<std::uint8_t>(value & 0xffU);
    }
    return digest;
  }

 private:
  void reset() noexcept {
    state_[0] = 0x67452301U;
    state_[1] = 0xefcdab89U;
    state_[2] = 0x98badcfeU;
    state_[3] = 0x10325476U;
    state_[4] = 0xc3d2e1f0U;
    block_.fill(0U);
    block_used_ = 0U;
    total_bytes_ = 0U;
  }

  void transform(const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 80U> words{};
    for (std::uint32_t i = 0U; i < 16U; ++i) {
      const std::size_t base = static_cast<std::size_t>(i) * 4U;
      words[i] = (static_cast<std::uint32_t>(block[base]) << 24U) |
                 (static_cast<std::uint32_t>(block[base + 1U]) << 16U) |
                 (static_cast<std::uint32_t>(block[base + 2U]) << 8U) |
                 static_cast<std::uint32_t>(block[base + 3U]);
    }
    for (std::uint32_t i = 16U; i < 80U; ++i) {
      words[i] = rotate_left(words[i - 3U] ^ words[i - 8U] ^ words[i - 14U] ^
                                 words[i - 16U],
                             1U);
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    for (std::uint32_t i = 0U; i < 80U; ++i) {
      std::uint32_t function = 0U;
      std::uint32_t constant = 0U;
      if (i < 20U) {
        function = (b & c) | ((~b) & d);
        constant = 0x5a827999U;
      } else if (i < 40U) {
        function = b ^ c ^ d;
        constant = 0x6ed9eba1U;
      } else if (i < 60U) {
        function = (b & c) | (b & d) | (c & d);
        constant = 0x8f1bbcdcU;
      } else {
        function = b ^ c ^ d;
        constant = 0xca62c1d6U;
      }
      const std::uint32_t temporary =
          rotate_left(a, 5U) + function + e + constant + words[i];
      e = d;
      d = c;
      c = rotate_left(b, 30U);
      b = a;
      a = temporary;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
  }

  std::array<std::uint32_t, 5U> state_{};
  std::array<std::uint8_t, 64U> block_{};
  std::size_t block_used_{0U};
  std::uint64_t total_bytes_{0U};
};

}  // namespace

Sha1Digest sha1(const std::uint8_t* data, std::size_t size) noexcept {
  Sha1Engine engine;
  engine.update(data, size);
  return engine.finish();
}

}  // namespace dexaudit
