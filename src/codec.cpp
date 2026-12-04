#include "acme/codec.hpp"

#include <array>
#include <chrono>
#include <mutex>
#include <random>
#include <cstring>

namespace acme {

namespace {

constexpr char kUrlAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int decodeValue(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '-' || c == '+') return 62;
  if (c == '_' || c == '/') return 63;
  return -1;
}

uint64_t splitmix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

}  // namespace

std::string encodeBase64Url(const uint8_t* data, size_t length) {
  std::string out;
  out.reserve((length * 4 + 2) / 3);
  size_t i = 0;
  while (i + 3 <= length) {
    uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                      (static_cast<uint32_t>(data[i + 1]) << 8) |
                      static_cast<uint32_t>(data[i + 2]);
    out.push_back(kUrlAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kUrlAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(kUrlAlphabet[(triple >> 6) & 0x3F]);
    out.push_back(kUrlAlphabet[triple & 0x3F]);
    i += 3;
  }
  size_t remaining = length - i;
  if (remaining == 1) {
    uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
    out.push_back(kUrlAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kUrlAlphabet[(triple >> 12) & 0x3F]);
  } else if (remaining == 2) {
    uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                      (static_cast<uint32_t>(data[i + 1]) << 8);
    out.push_back(kUrlAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kUrlAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(kUrlAlphabet[(triple >> 6) & 0x3F]);
  }
  return out;
}

std::string encodeBase64Url(const Bytes& data) {
  return encodeBase64Url(data.data(), data.size());
}

std::string encodeBase64Url(const std::string& bytes) {
  return encodeBase64Url(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

Result<Bytes> decodeBase64Url(const std::string& text) {
  Bytes out;
  out.reserve(text.size() * 3 / 4 + 1);

  int accumulator = 0;
  int bits = 0;
  for (char raw : text) {
    if (raw == '=') break;  // padding (only expected at the end)
    if (raw == '\n' || raw == '\r' || raw == ' ' || raw == '\t') continue;
    int value = decodeValue(raw);
    if (value < 0) {
      return Result<Bytes>::failure(
          fail(Err::BadBase64, std::string("illegal base64url character '") + raw + "'"));
    }
    accumulator = (accumulator << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((accumulator >> bits) & 0xFF));
      accumulator &= (1 << bits) - 1;
    }
  }
  return Result<Bytes>::success(std::move(out));
}

bool constantTimeEqual(const uint8_t* a, size_t na, const uint8_t* b, size_t nb) {
  if (na != nb) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < na; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  return diff == 0;
}

bool constantTimeEqual(const Bytes& a, const Bytes& b) {
  return constantTimeEqual(a.data(), a.size(), b.data(), b.size());
}

bool constantTimeEqual(const std::string& a, const std::string& b) {
  return constantTimeEqual(reinterpret_cast<const uint8_t*>(a.data()), a.size(),
                           reinterpret_cast<const uint8_t*>(b.data()), b.size());
}

void systemRandomBytes(uint8_t* out, size_t length) {
  static std::mutex mutex;
  static uint64_t state = [] {
    uint64_t seed = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    try {
      std::random_device rd;
      seed ^= static_cast<uint64_t>(rd()) << 32;
      seed ^= static_cast<uint64_t>(rd());
    } catch (...) {
      // random_device may be unavailable in restricted environments; the
      // time/address seeded splitmix stream still gives per-process variety.
    }
    seed ^= reinterpret_cast<uintptr_t>(&seed);
    return seed ? seed : 0x123456789abcdef0ULL;
  }();

  std::lock_guard<std::mutex> lock(mutex);
  size_t i = 0;
  while (i < length) {
    uint64_t word = splitmix64(state);
    size_t take = std::min(sizeof(word), length - i);
    std::memcpy(out + i, &word, take);
    i += take;
  }
}

RandomBytes defaultRandomBytes() { return RandomBytes(systemRandomBytes); }

std::string randomBase64UrlToken(size_t byteCount, const RandomBytes& rng) {
  Bytes raw(byteCount);
  if (rng) {
    rng(raw.data(), raw.size());
  } else {
    systemRandomBytes(raw.data(), raw.size());
  }
  return encodeBase64Url(raw);
}

}  // namespace acme
