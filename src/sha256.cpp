#include "erp6696/erp6696.hpp"

#include <array>
#include <cstring>

namespace erp6696 {

namespace {

constexpr std::uint32_t kSha256K[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

std::uint32_t rotr32(std::uint32_t value, unsigned shift) noexcept {
  return (value >> shift) | (value << (32U - shift));
}

void store_be32(std::uint8_t *out, std::uint32_t value) noexcept {
  out[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
  out[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
  out[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
  out[3] = static_cast<std::uint8_t>(value & 0xffU);
}

std::uint32_t load_be32(const std::uint8_t *in) noexcept {
  return (static_cast<std::uint32_t>(in[0]) << 24) |
         (static_cast<std::uint32_t>(in[1]) << 16) |
         (static_cast<std::uint32_t>(in[2]) << 8) |
         static_cast<std::uint32_t>(in[3]);
}

// One SHA-256 compression step over a full 64-byte block.
void compress_block(std::array<std::uint32_t, 8> &state,
                   const std::uint8_t *block) noexcept {
  std::uint32_t w[64];
  for (unsigned i = 0; i < 16; ++i) {
    w[i] = load_be32(block + i * 4);
  }
  for (unsigned i = 16; i < 64; ++i) {
    const std::uint32_t s0 =
        rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const std::uint32_t s1 =
        rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  std::uint32_t f = state[5];
  std::uint32_t g = state[6];
  std::uint32_t h = state[7];

  for (unsigned i = 0; i < 64; ++i) {
    const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    const std::uint32_t ch = (e & f) ^ ((~e) & g);
    const std::uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
    const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t temp2 = s0 + maj;

    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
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

Bytes sha256_impl(const std::uint8_t *data, std::size_t length) {
  std::array<std::uint32_t, 8> state = {
      0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
      0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

  std::size_t offset = 0;
  while (length - offset >= 64) {
    compress_block(state, data + offset);
    offset += 64;
  }

  // Padding: 0x80 followed by zero bytes and the 64-bit big-endian bit length.
  const std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8U;
  std::uint8_t tail[128] = {};
  std::size_t tail_length = length - offset;
  std::memcpy(tail, data + offset, tail_length);
  tail[tail_length] = 0x80U;

  std::size_t padded_length = tail_length + 1;
  if (padded_length > 56) {
    while (padded_length < 128) {
      tail[padded_length++] = 0x00U;
    }
    compress_block(state, tail);
    padded_length = 0;
  }
  while (padded_length < 56) {
    tail[padded_length++] = 0x00U;
  }
  for (int i = 7; i >= 0; --i) {
    tail[padded_length++] =
        static_cast<std::uint8_t>((bit_length >> (i * 8)) & 0xffU);
  }
  compress_block(state, tail);

  Bytes digest(32);
  for (unsigned i = 0; i < 8; ++i) {
    store_be32(digest.data() + i * 4, state[i]);
  }
  return digest;
}

} // namespace

Bytes sha256(const std::uint8_t *data, std::size_t length) {
  if (data == nullptr && length != 0) {
    return {};
  }
  return sha256_impl(data, length);
}

Bytes sha256(const Bytes &data) {
  return sha256(data.empty() ? nullptr : data.data(), data.size());
}

Bytes hmac_sha256(const std::uint8_t *key, std::size_t key_length,
                  const std::uint8_t *message, std::size_t message_length) {
  constexpr std::size_t kBlockSize = 64;
  std::uint8_t key_block[kBlockSize] = {};

  if (key_length > kBlockSize) {
    const Bytes hashed = sha256(key, key_length);
    std::memcpy(key_block, hashed.data(), hashed.size());
  } else if (key_length != 0) {
    std::memcpy(key_block, key, key_length);
  }

  std::uint8_t ipad[kBlockSize];
  std::uint8_t opad[kBlockSize];
  for (std::size_t i = 0; i < kBlockSize; ++i) {
    ipad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36U);
    opad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5cU);
  }

  Bytes inner;
  inner.reserve(kBlockSize + message_length);
  inner.insert(inner.end(), ipad, ipad + kBlockSize);
  if (message_length != 0) {
    inner.insert(inner.end(), message, message + message_length);
  }
  const Bytes inner_digest = sha256(inner);

  Bytes outer;
  outer.reserve(kBlockSize + inner_digest.size());
  outer.insert(outer.end(), opad, opad + kBlockSize);
  outer.insert(outer.end(), inner_digest.begin(), inner_digest.end());
  return sha256(outer);
}

Bytes hmac_sha256(const Bytes &key, const Bytes &message) {
  return hmac_sha256(key.empty() ? nullptr : key.data(), key.size(),
                     message.empty() ? nullptr : message.data(), message.size());
}

bool constant_time_equal(const Bytes &a, const Bytes &b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    difference = static_cast<std::uint8_t>(difference ^ (a[i] ^ b[i]));
  }
  return difference == 0;
}

std::string to_hex(const Bytes &data) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string result;
  result.resize(data.size() * 2);
  for (std::size_t i = 0; i < data.size(); ++i) {
    result[i * 2] = kDigits[(data[i] >> 4) & 0x0fU];
    result[i * 2 + 1] = kDigits[data[i] & 0x0fU];
  }
  return result;
}

Bytes from_hex(std::string_view hex) {
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  Bytes result;
  if (hex.size() % 2 != 0) {
    return result;
  }
  result.resize(hex.size() / 2);
  for (std::size_t i = 0; i < result.size(); ++i) {
    const int high = nibble(hex[i * 2]);
    const int low = nibble(hex[i * 2 + 1]);
    if (high < 0 || low < 0) {
      return {};
    }
    result[i] = static_cast<std::uint8_t>((high << 4) | low);
  }
  return result;
}

} // namespace erp6696
