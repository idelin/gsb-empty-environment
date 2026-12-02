#include "s3boot_guard/Sha256.hpp"

#include <cstring>

namespace s3bs {

namespace {

constexpr std::uint32_t kK[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

inline std::uint32_t Rotr32(std::uint32_t x, unsigned n) noexcept {
  return (x >> n) | (x << (32 - n));
}

inline std::uint32_t LoadBe32(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

inline void StoreBe32(std::uint8_t* p, std::uint32_t v) noexcept {
  p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
  p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
  p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
  p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

inline int HexNibble(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

Sha256::Sha256() noexcept {
  state_[0] = 0x6a09e667U;
  state_[1] = 0xbb67ae85U;
  state_[2] = 0x3c6ef372U;
  state_[3] = 0xa54ff53aU;
  state_[4] = 0x510e527fU;
  state_[5] = 0x9b05688cU;
  state_[6] = 0x1f83d9abU;
  state_[7] = 0x5be0cd19U;
}

void Sha256::Compress(const std::uint8_t block[64]) noexcept {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = LoadBe32(block + 4 * i);
  }
  for (int i = 16; i < 64; ++i) {
    std::uint32_t s0 = Rotr32(w[i - 15], 7) ^ Rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    std::uint32_t s1 = Rotr32(w[i - 2], 17) ^ Rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = state_[0];
  std::uint32_t b = state_[1];
  std::uint32_t c = state_[2];
  std::uint32_t d = state_[3];
  std::uint32_t e = state_[4];
  std::uint32_t f = state_[5];
  std::uint32_t g = state_[6];
  std::uint32_t h = state_[7];

  for (int i = 0; i < 64; ++i) {
    std::uint32_t s1 = Rotr32(e, 6) ^ Rotr32(e, 11) ^ Rotr32(e, 25);
    std::uint32_t ch = (e & f) ^ (~e & g);
    std::uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
    std::uint32_t s0 = Rotr32(a, 2) ^ Rotr32(a, 13) ^ Rotr32(a, 22);
    std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    std::uint32_t temp2 = s0 + maj;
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

void Sha256::Update(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr || size == 0 || finalized_) {
    return;
  }
  bit_length_ += static_cast<std::uint64_t>(size) * 8U;

  while (size > 0) {
    std::size_t take = 64 - buffer_len_;
    if (take > size) {
      take = size;
    }
    std::memcpy(buffer_ + buffer_len_, data, take);
    buffer_len_ += take;
    data += take;
    size -= take;
    if (buffer_len_ == 64) {
      Compress(buffer_);
      buffer_len_ = 0;
    }
  }
}

void Sha256::Update(const std::vector<std::uint8_t>& data) noexcept {
  Update(data.data(), data.size());
}

void Sha256::Update(std::string_view data) noexcept {
  Update(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

Sha256Digest Sha256::Final() noexcept {
  Sha256Digest digest{};
  if (finalized_) {
    return digest;
  }
  finalized_ = true;

  // Append 0x80 padding bit.
  buffer_[buffer_len_++] = 0x80U;
  if (buffer_len_ > 56) {
    while (buffer_len_ < 64) {
      buffer_[buffer_len_++] = 0x00U;
    }
    Compress(buffer_);
    buffer_len_ = 0;
  }
  while (buffer_len_ < 56) {
    buffer_[buffer_len_++] = 0x00U;
  }

  // Append original length in bits, big-endian.
  for (int i = 7; i >= 0; --i) {
    buffer_[buffer_len_++] =
        static_cast<std::uint8_t>((bit_length_ >> (8 * i)) & 0xFFU);
  }
  Compress(buffer_);

  for (int i = 0; i < 8; ++i) {
    StoreBe32(digest.data() + 4 * i, state_[i]);
  }
  return digest;
}

Sha256Digest Sha256::Hash(const std::uint8_t* data, std::size_t size) noexcept {
  Sha256 hasher;
  hasher.Update(data, size);
  return hasher.Final();
}

Sha256Digest Sha256::Hash(const std::vector<std::uint8_t>& data) noexcept {
  return Hash(data.data(), data.size());
}

std::string Sha256::ToHex(const Sha256Digest& digest) {
  static const char kHex[] = "0123456789abcdef";
  std::string out(64, '\0');
  for (std::size_t i = 0; i < digest.size(); ++i) {
    out[2 * i] = kHex[digest[i] >> 4];
    out[2 * i + 1] = kHex[digest[i] & 0x0FU];
  }
  return out;
}

bool Sha256::FromHex(std::string_view hex, Sha256Digest& out) noexcept {
  if (hex.size() != 64) {
    return false;
  }
  for (std::size_t i = 0; i < out.size(); ++i) {
    int hi = HexNibble(hex[2 * i]);
    int lo = HexNibble(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return true;
}

bool Sha256::ConstantTimeEqual(const Sha256Digest& a,
                               const Sha256Digest& b) noexcept {
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

Sha256Digest ComputeSha256(const std::vector<std::uint8_t>& data) noexcept {
  return Sha256::Hash(data);
}

Sha256Digest ComputeSha256(const std::uint8_t* data, std::size_t size) noexcept {
  return Sha256::Hash(data, size);
}

std::string Sha256Hex(const std::vector<std::uint8_t>& data) {
  return Sha256::ToHex(Sha256::Hash(data));
}

}  // namespace s3bs
