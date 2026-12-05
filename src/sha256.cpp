#include "gnap/sha256.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>

#if defined(__APPLE__)
#include <stdlib.h>  // arc4random_buf
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace gnap {
namespace {

constexpr std::uint32_t kSha256K[64] = {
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

inline std::uint32_t rotr32(std::uint32_t x, unsigned n) {
  return (x >> n) | (x << (32 - n));
}

inline std::uint32_t loadBe32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

inline void storeBe32(std::uint8_t* p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
  p[1] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
  p[2] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
  p[3] = static_cast<std::uint8_t>(v & 0xffu);
}

inline void storeBe64(std::uint8_t* p, std::uint64_t v) {
  for (int i = 7; i >= 0; --i) {
    p[i] = static_cast<std::uint8_t>(v & 0xffu);
    v >>= 8;
  }
}

const char* const kBase64Standard =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const char* const kBase64Url =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string encodeBase64(const std::uint8_t* data, std::size_t len,
                         const char* alphabet, bool padding) {
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  std::size_t i = 0;
  while (i + 3 <= len) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(data[i]) << 16) |
        (static_cast<std::uint32_t>(data[i + 1]) << 8) |
        static_cast<std::uint32_t>(data[i + 2]);
    out.push_back(alphabet[(triple >> 18) & 0x3fu]);
    out.push_back(alphabet[(triple >> 12) & 0x3fu]);
    out.push_back(alphabet[(triple >> 6) & 0x3fu]);
    out.push_back(alphabet[triple & 0x3fu]);
    i += 3;
  }
  const std::size_t rem = len - i;
  if (rem == 1) {
    const std::uint32_t triple = static_cast<std::uint32_t>(data[i]) << 16;
    out.push_back(alphabet[(triple >> 18) & 0x3fu]);
    out.push_back(alphabet[(triple >> 12) & 0x3fu]);
    if (padding) {
      out.push_back('=');
      out.push_back('=');
    }
  } else if (rem == 2) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(data[i]) << 16) |
        (static_cast<std::uint32_t>(data[i + 1]) << 8);
    out.push_back(alphabet[(triple >> 18) & 0x3fu]);
    out.push_back(alphabet[(triple >> 12) & 0x3fu]);
    out.push_back(alphabet[(triple >> 6) & 0x3fu]);
    if (padding) {
      out.push_back('=');
    }
  }
  return out;
}

int base64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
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
}

void Sha256::compress(const std::uint8_t block[64]) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = loadBe32(block + i * 4);
  }
  for (int i = 16; i < 64; ++i) {
    const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                             (w[i - 15] >> 3);
    const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                             (w[i - 2] >> 10);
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
    const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    const std::uint32_t ch = (e & f) ^ ((~e) & g);
    const std::uint32_t t1 = h + S1 + ch + kSha256K[i] + w[i];
    const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t t2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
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

void Sha256::update(const std::uint8_t* data, std::size_t len) {
  if (finalized_) {
    throw std::logic_error("Sha256::update after finalize");
  }
  bit_length_ += static_cast<std::uint64_t>(len) * 8u;

  std::size_t offset = 0;
  if (buffer_len_ > 0) {
    const std::size_t take = std::min(len, 64 - buffer_len_);
    std::memcpy(buffer_ + buffer_len_, data, take);
    buffer_len_ += take;
    offset += take;
    if (buffer_len_ == 64) {
      compress(buffer_);
      buffer_len_ = 0;
    }
  }
  while (offset + 64 <= len) {
    compress(data + offset);
    offset += 64;
  }
  if (offset < len) {
    std::memcpy(buffer_, data + offset, len - offset);
    buffer_len_ = len - offset;
  }
}

void Sha256::update(const std::string& bytes) {
  update(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

std::array<std::uint8_t, 32> Sha256::finalize() {
  if (!finalized_) {
    // Merkle–Damgård padding. bit_length_ counts only the original message
    // bytes (the public update() path); padding and the length suffix are
    // written directly into the block buffer so they are never counted.
    const std::uint64_t message_bits = bit_length_;
    buffer_[buffer_len_++] = 0x80;
    if (buffer_len_ <= 56) {
      while (buffer_len_ < 56) buffer_[buffer_len_++] = 0x00;
    } else {
      while (buffer_len_ < 64) buffer_[buffer_len_++] = 0x00;
      compress(buffer_);
      buffer_len_ = 0;
      while (buffer_len_ < 56) buffer_[buffer_len_++] = 0x00;
    }
    storeBe64(buffer_ + 56, message_bits);
    compress(buffer_);
    buffer_len_ = 0;
    for (int i = 0; i < 8; ++i) {
      storeBe32(digest_.data() + i * 4, state_[i]);
    }
    finalized_ = true;
  }
  return digest_;
}

std::string Sha256::hexDigest() {
  return toHex(finalize());
}

std::string Sha256::base64UrlDigest() {
  return base64UrlEncode(finalize().data(), 32, false);
}

std::array<std::uint8_t, 32> sha256(const std::uint8_t* data,
                                     std::size_t len) {
  Sha256 h;
  h.update(data, len);
  return h.finalize();
}

std::array<std::uint8_t, 32> sha256(const std::string& bytes) {
  return sha256(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                 bytes.size());
}

std::string sha256Hex(const std::string& bytes) {
  return toHex(sha256(bytes));
}

std::string toHex(const std::uint8_t* data, std::size_t len) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.resize(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out[i * 2] = digits[(data[i] >> 4) & 0x0f];
    out[i * 2 + 1] = digits[data[i] & 0x0f];
  }
  return out;
}

std::string toHex(const std::array<std::uint8_t, 32>& digest) {
  return toHex(digest.data(), digest.size());
}

std::vector<std::uint8_t> fromHex(const std::string& hex) {
  if (hex.size() % 2 != 0) return {};
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = nibble(hex[i]);
    const int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) return {};
    out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return out;
}

std::string base64Encode(const std::uint8_t* data, std::size_t len,
                         bool padding) {
  return encodeBase64(data, len, kBase64Standard, padding);
}

std::string base64Encode(const std::string& bytes, bool padding) {
  return base64Encode(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                      bytes.size(), padding);
}

std::string base64UrlEncode(const std::uint8_t* data, std::size_t len,
                            bool padding) {
  return encodeBase64(data, len, kBase64Url, padding);
}

std::string base64UrlEncode(const std::string& bytes, bool padding) {
  return base64UrlEncode(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                         bytes.size(), padding);
}

std::string base64UrlDigest(const std::array<std::uint8_t, 32>& digest) {
  return base64UrlEncode(digest.data(), digest.size(), false);
}

std::vector<std::uint8_t> base64Decode(const std::string& encoded) {
  std::vector<std::uint8_t> out;
  std::uint32_t accum = 0;
  int bits = 0;
  for (char c : encoded) {
    if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') {
      continue;
    }
    const int v = base64Value(c);
    if (v < 0) return {};
    accum = (accum << 6) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::uint8_t>((accum >> bits) & 0xffu));
      accum &= (1u << bits) - 1u;
    }
  }
  return out;
}

bool constantTimeEquals(const std::uint8_t* a, std::size_t a_len,
                        const std::uint8_t* b, std::size_t b_len) {
  if (a_len != b_len) return false;
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a_len; ++i) {
    diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
  return constantTimeEquals(
      reinterpret_cast<const std::uint8_t*>(a.data()), a.size(),
      reinterpret_cast<const std::uint8_t*>(b.data()), b.size());
}

std::array<std::uint8_t, 32> hmacSha256(const std::uint8_t* key,
                                         std::size_t key_len,
                                         const std::uint8_t* message,
                                         std::size_t message_len) {
  std::uint8_t block[64]{};
  if (key_len > 64) {
    const auto hashed = sha256(key, key_len);
    std::memcpy(block, hashed.data(), 32);
  } else {
    std::memcpy(block, key, key_len);
  }
  std::uint8_t ipad[64];
  std::uint8_t opad[64];
  for (int i = 0; i < 64; ++i) {
    ipad[i] = block[i] ^ 0x36;
    opad[i] = block[i] ^ 0x5c;
  }
  Sha256 inner;
  inner.update(ipad, 64);
  inner.update(message, message_len);
  const auto inner_digest = inner.finalize();
  Sha256 outer;
  outer.update(opad, 64);
  outer.update(inner_digest.data(), inner_digest.size());
  return outer.finalize();
}

std::array<std::uint8_t, 32> hmacSha256(const std::string& key,
                                         const std::string& message) {
  return hmacSha256(reinterpret_cast<const std::uint8_t*>(key.data()),
                    key.size(),
                    reinterpret_cast<const std::uint8_t*>(message.data()),
                    message.size());
}

void secureRandomBytes(std::uint8_t* out, std::size_t len) {
  if (len == 0) return;
#if defined(__APPLE__)
  arc4random_buf(out, len);
#elif defined(__linux__)
  std::size_t done = 0;
  while (done < len) {
    const long rc = ::syscall(SYS_getrandom, out + done, len - done, 0);
    if (rc > 0) {
      done += static_cast<std::size_t>(rc);
    } else if (rc < 0 && errno == EINTR) {
      continue;
    } else {
      // Fall back to /dev/urandom.
      FILE* f = std::fopen("/dev/urandom", "rb");
      if (!f) throw std::runtime_error("gnap: no CSPRNG source available");
      const std::size_t read = std::fread(out + done, 1, len - done, f);
      std::fclose(f);
      if (read == 0) throw std::runtime_error("gnap: /dev/urandom failure");
      done += read;
    }
  }
#else
  FILE* f = std::fopen("/dev/urandom", "rb");
  if (f) {
    const std::size_t read = std::fread(out, 1, len, f);
    std::fclose(f);
    if (read == len) return;
  }
  std::random_device rd;
  for (std::size_t i = 0; i < len; ++i) {
    out[i] = static_cast<std::uint8_t>(rd() & 0xffu);
  }
#endif
}

std::string randomToken(std::size_t nbytes) {
  std::vector<std::uint8_t> bytes(nbytes);
  secureRandomBytes(bytes.data(), bytes.size());
  return base64UrlEncode(bytes.data(), bytes.size(), false);
}

}  // namespace gnap
