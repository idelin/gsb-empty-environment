#include "crypto_sha.hpp"

#include <cstring>

namespace nvme_dhchap {

namespace {

inline std::uint32_t rotr32(std::uint32_t x, unsigned n) {
  return (x >> n) | (x << (32 - n));
}

inline std::uint64_t rotr64(std::uint64_t x, unsigned n) {
  return (x >> n) | (x << (64 - n));
}

void put_be32(std::uint8_t* out, std::uint32_t v) {
  out[0] = static_cast<std::uint8_t>(v >> 24);
  out[1] = static_cast<std::uint8_t>(v >> 16);
  out[2] = static_cast<std::uint8_t>(v >> 8);
  out[3] = static_cast<std::uint8_t>(v);
}

void put_be64(std::uint8_t* out, std::uint64_t v) {
  for (int i = 7; i >= 0; --i) {
    out[i] = static_cast<std::uint8_t>(v & 0xff);
    v >>= 8;
  }
}

std::uint32_t load_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

std::uint64_t load_be64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

constexpr std::uint32_t kSha256K[64] = {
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

void sha256_compress(std::uint32_t state[8], const std::uint8_t block[64]) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) w[i] = load_be32(block + 4 * i);
  for (int i = 16; i < 64; ++i) {
    std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                       (w[i - 15] >> 3);
    std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                       (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

  for (int i = 0; i < 64; ++i) {
    std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    std::uint32_t ch = (e & f) ^ (~e & g);
    std::uint32_t t1 = h + s1 + ch + kSha256K[i] + w[i];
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

Bytes sha256_generic(const std::uint8_t* data, std::size_t length,
                     const std::uint32_t iv[8]) {
  std::uint32_t state[8];
  std::memcpy(state, iv, sizeof(state));

  std::uint64_t bit_length = static_cast<std::uint64_t>(length) * 8;
  std::size_t offset = 0;

  while (length - offset >= 64) {
    sha256_compress(state, data + offset);
    offset += 64;
  }

  std::uint8_t tail[128];
  std::size_t remaining = length - offset;
  std::memcpy(tail, data + offset, remaining);
  tail[remaining] = 0x80;

  std::size_t pad_start = remaining + 1;
  if (remaining + 1 <= 56) {
    std::memset(tail + pad_start, 0, 56 - pad_start);
    put_be64(tail + 56, bit_length);
    sha256_compress(state, tail);
  } else {
    std::memset(tail + pad_start, 0, 64 - pad_start);
    sha256_compress(state, tail);
    std::memset(tail, 0, 56);
    put_be64(tail + 56, bit_length);
    sha256_compress(state, tail);
  }

  Bytes out(32);
  for (int i = 0; i < 8; ++i) put_be32(out.data() + 4 * i, state[i]);
  return out;
}

// ---------------------------------------------------------------------------
// SHA-512 family (SHA-512 and SHA-384 share the compression function)
// ---------------------------------------------------------------------------

constexpr std::uint64_t kSha512K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL,
    0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL,
    0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL,
    0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL,
    0x5cb0a9dcbD41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL,
    0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL,
    0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL,
    0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL,
    0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL,
    0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL,
    0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL,
    0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL,
    0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL,
    0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

void sha512_compress(std::uint64_t state[8],
                     const std::uint8_t block[128]) {
  std::uint64_t w[80];
  for (int i = 0; i < 16; ++i) w[i] = load_be64(block + 8 * i);
  for (int i = 16; i < 80; ++i) {
    std::uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^
                       (w[i - 15] >> 7);
    std::uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^
                       (w[i - 2] >> 6);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
  std::uint64_t e = state[4], f = state[5], g = state[6], h = state[7];

  for (int i = 0; i < 80; ++i) {
    std::uint64_t s1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
    std::uint64_t ch = (e & f) ^ (~e & g);
    std::uint64_t t1 = h + s1 + ch + kSha512K[i] + w[i];
    std::uint64_t s0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
    std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
    std::uint64_t t2 = s0 + maj;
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

Bytes sha512_family(const std::uint8_t* data, std::size_t length,
                   const std::uint64_t iv[8], std::size_t output_bytes) {
  std::uint64_t state[8];
  std::memcpy(state, iv, sizeof(state));

  std::uint64_t bit_length_low = static_cast<std::uint64_t>(length) * 8;
  std::uint64_t bit_length_high = 0;
  std::size_t offset = 0;

  while (length - offset >= 128) {
    sha512_compress(state, data + offset);
    offset += 128;
  }

  std::uint8_t tail[256];
  std::size_t remaining = length - offset;
  std::memcpy(tail, data + offset, remaining);
  tail[remaining] = 0x80;

  std::size_t pad_start = remaining + 1;
  if (remaining + 1 <= 112) {
    std::memset(tail + pad_start, 0, 112 - pad_start);
    put_be64(tail + 112, bit_length_high);
    put_be64(tail + 120, bit_length_low);
    sha512_compress(state, tail);
  } else {
    std::memset(tail + pad_start, 0, 128 - pad_start);
    sha512_compress(state, tail);
    std::memset(tail, 0, 112);
    put_be64(tail + 112, bit_length_high);
    put_be64(tail + 120, bit_length_low);
    sha512_compress(state, tail);
  }

  Bytes out(output_bytes);
  for (std::size_t i = 0; i < output_bytes / 8; ++i) {
    put_be64(out.data() + 8 * i, state[i]);
  }
  if (output_bytes % 8 != 0) {
    // SHA-384 outputs exactly 48 bytes = 6 words, so this is unused.
    for (std::size_t i = output_bytes / 8 * 8; i < output_bytes; ++i) {
      out[i] = static_cast<std::uint8_t>(
          state[output_bytes / 8] >> (56 - 8 * (i % 8)));
    }
  }
  return out;
}

constexpr std::uint32_t kSha256Iv[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

constexpr std::uint64_t kSha512Iv[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
    0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};

constexpr std::uint64_t kSha384Iv[8] = {
    0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL,
    0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
    0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
    0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL};

} // namespace

Bytes sha256_digest(const std::uint8_t* data, std::size_t length) {
  return sha256_generic(data, length, kSha256Iv);
}

Bytes sha384_digest(const std::uint8_t* data, std::size_t length) {
  return sha512_family(data, length, kSha384Iv, 48);
}

Bytes sha512_digest(const std::uint8_t* data, std::size_t length) {
  return sha512_family(data, length, kSha512Iv, 64);
}

Bytes hmac_sha(std::uint8_t alg, const std::uint8_t* key,
               std::size_t key_length, const std::uint8_t* message,
               std::size_t message_length) {
  std::size_t block_size;
  Bytes (*hash_fn)(const std::uint8_t*, std::size_t) = nullptr;
  switch (alg) {
    case 0x01:
      block_size = 64;
      hash_fn = sha256_digest;
      break;
    case 0x02:
      block_size = 128;
      hash_fn = sha384_digest;
      break;
    case 0x03:
      block_size = 128;
      hash_fn = sha512_digest;
      break;
    default:
      return {};
  }

  Bytes normalized_key;
  const std::uint8_t* key_bytes = key;
  std::size_t normalized_length = key_length;
  if (key_length > block_size) {
    normalized_key = hash_fn(key, key_length);
    key_bytes = normalized_key.data();
    normalized_length = normalized_key.size();
  }

  Bytes ipad(block_size, 0x36);
  Bytes opad(block_size, 0x5c);
  for (std::size_t i = 0; i < normalized_length; ++i) {
    ipad[i] ^= key_bytes[i];
    opad[i] ^= key_bytes[i];
  }

  Bytes inner_input;
  inner_input.reserve(block_size + message_length);
  inner_input.insert(inner_input.end(), ipad.begin(), ipad.end());
  inner_input.insert(inner_input.end(), message, message + message_length);
  Bytes inner = hash_fn(inner_input.data(), inner_input.size());

  Bytes outer_input;
  outer_input.reserve(block_size + inner.size());
  outer_input.insert(outer_input.end(), opad.begin(), opad.end());
  outer_input.insert(outer_input.end(), inner.begin(), inner.end());
  return hash_fn(outer_input.data(), outer_input.size());
}

} // namespace nvme_dhchap
