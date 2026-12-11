#include "digest.hpp"

#include <cstring>
#include <limits>

namespace warc::detail {
namespace {

std::uint32_t load_be32(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

void store_be32(std::uint8_t* p, std::uint32_t value) noexcept {
  p[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
  p[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
  p[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
  p[3] = static_cast<std::uint8_t>(value & 0xffU);
}

void store_be64(std::uint8_t* p, std::uint64_t value) noexcept {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xffULL);
  }
}

constexpr std::uint32_t rotl32(std::uint32_t value, int shift) noexcept {
  return (value << shift) | (value >> (32 - shift));
}

constexpr std::uint32_t rotr32(std::uint32_t value, int shift) noexcept {
  return (value >> shift) | (value << (32 - shift));
}

bool is_hex_char(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int hex_value(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return c - 'A' + 10;
}

std::vector<std::uint8_t> decode_hex(std::string_view text) {
  std::vector<std::uint8_t> result;
  result.reserve(text.size() / 2);
  for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
    if (!is_hex_char(text[i]) || !is_hex_char(text[i + 1])) return {};
    result.push_back(static_cast<std::uint8_t>((hex_value(text[i]) << 4) +
                                               hex_value(text[i + 1])));
  }
  return result;
}

int base32_value(char c) noexcept {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a';
  if (c >= '2' && c <= '7') return c - '2' + 26;
  return -1;
}

int base64_value(char c) noexcept {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

std::vector<std::uint8_t> decode_base32(std::string_view text) {
  std::vector<std::uint8_t> result;
  result.reserve(text.size() * 5 / 8);
  std::uint32_t accumulator = 0;
  int bits = 0;
  for (char c : text) {
    if (c == '=') break;
    const int value = base32_value(c);
    if (value < 0) return {};
    accumulator = (accumulator << 5) | static_cast<std::uint32_t>(value);
    bits += 5;
    if (bits >= 8) {
      bits -= 8;
      result.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xffU));
      accumulator &= (bits != 0) ? ((1U << bits) - 1U) : 0U;
    }
  }
  return result;
}

std::vector<std::uint8_t> decode_base64(std::string_view text) {
  std::vector<std::uint8_t> result;
  result.reserve(text.size() * 3 / 4);
  std::uint32_t accumulator = 0;
  int bits = 0;
  for (char c : text) {
    if (c == '=') break;
    const int value = base64_value(c);
    if (value < 0) return {};
    accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      result.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xffU));
      accumulator &= (bits != 0) ? ((1U << bits) - 1U) : 0U;
    }
  }
  return result;
}

bool bytes_equal(const std::uint8_t* left, const std::uint8_t* right,
                 std::size_t size) noexcept {
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < size; ++i) {
    difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
  }
  return difference == 0;
}

}  // namespace

Sha1::Sha1() { reset(); }

void Sha1::reset() {
  state_ = {0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U,
            0xc3d2e1f0U};
  buffer_.fill(0);
  buffer_length_ = 0;
  bit_length_ = 0;
}

void Sha1::transform(const std::uint8_t* block) {
  std::array<std::uint32_t, 80> words{};
  for (int i = 0; i < 16; ++i) words[i] = load_be32(block + 4 * i);
  for (int i = 16; i < 80; ++i) {
    words[i] = rotl32(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^
                          words[i - 16],
                      1);
  }

  std::uint32_t a = state_[0];
  std::uint32_t b = state_[1];
  std::uint32_t c = state_[2];
  std::uint32_t d = state_[3];
  std::uint32_t e = state_[4];

  for (int i = 0; i < 80; ++i) {
    std::uint32_t function;
    std::uint32_t constant;
    if (i < 20) {
      function = (b & c) | ((~b) & d);
      constant = 0x5a827999U;
    } else if (i < 40) {
      function = b ^ c ^ d;
      constant = 0x6ed9eba1U;
    } else if (i < 60) {
      function = (b & c) | (b & d) | (c & d);
      constant = 0x8f1bbcdcU;
    } else {
      function = b ^ c ^ d;
      constant = 0xca62c1d6U;
    }
    const std::uint32_t temp =
        rotl32(a, 5) + function + e + constant + words[i];
    e = d;
    d = c;
    c = rotl32(b, 30);
    b = a;
    a = temp;
  }

  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
}

void Sha1::update(const std::uint8_t* data, std::size_t size) {
  bit_length_ += static_cast<std::uint64_t>(size) * 8ULL;
  while (size > 0) {
    const std::size_t take =
        std::min(size, buffer_.size() - buffer_length_);
    std::memcpy(buffer_.data() + buffer_length_, data, take);
    buffer_length_ += take;
    data += take;
    size -= take;
    if (buffer_length_ == buffer_.size()) {
      transform(buffer_.data());
      buffer_length_ = 0;
    }
  }
}

std::array<std::uint8_t, 20> Sha1::finalize() {
  const std::uint64_t bit_length = bit_length_;
  buffer_[buffer_length_++] = 0x80U;
  if (buffer_length_ > 56) {
    while (buffer_length_ < 64) buffer_[buffer_length_++] = 0;
    transform(buffer_.data());
    buffer_length_ = 0;
  }
  while (buffer_length_ < 56) buffer_[buffer_length_++] = 0;
  store_be64(buffer_.data() + 56, bit_length);
  transform(buffer_.data());

  std::array<std::uint8_t, 20> digest{};
  for (int i = 0; i < 5; ++i) store_be32(digest.data() + 4 * i, state_[i]);
  reset();
  return digest;
}

Sha256::Sha256() { reset(); }

void Sha256::reset() {
  state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
            0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
  buffer_.fill(0);
  buffer_length_ = 0;
  bit_length_ = 0;
}

void Sha256::transform(const std::uint8_t* block) {
  static constexpr std::array<std::uint32_t, 64> kConstants = {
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
      0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

  std::array<std::uint32_t, 64> words{};
  for (int i = 0; i < 16; ++i) words[i] = load_be32(block + 4 * i);
  for (int i = 16; i < 64; ++i) {
    const std::uint32_t x = words[i - 15];
    const std::uint32_t y = words[i - 2];
    const std::uint32_t s0 = rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3);
    const std::uint32_t s1 = rotr32(y, 17) ^ rotr32(y, 19) ^ (y >> 10);
    words[i] = words[i - 16] + s0 + words[i - 7] + s1;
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
    const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    const std::uint32_t choose = (e & f) ^ ((~e) & g);
    const std::uint32_t temp1 = h + s1 + choose + kConstants[i] + words[i];
    const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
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

void Sha256::update(const std::uint8_t* data, std::size_t size) {
  bit_length_ += static_cast<std::uint64_t>(size) * 8ULL;
  while (size > 0) {
    const std::size_t take =
        std::min(size, buffer_.size() - buffer_length_);
    std::memcpy(buffer_.data() + buffer_length_, data, take);
    buffer_length_ += take;
    data += take;
    size -= take;
    if (buffer_length_ == buffer_.size()) {
      transform(buffer_.data());
      buffer_length_ = 0;
    }
  }
}

std::array<std::uint8_t, 32> Sha256::finalize() {
  const std::uint64_t bit_length = bit_length_;
  buffer_[buffer_length_++] = 0x80U;
  if (buffer_length_ > 56) {
    while (buffer_length_ < 64) buffer_[buffer_length_++] = 0;
    transform(buffer_.data());
    buffer_length_ = 0;
  }
  while (buffer_length_ < 56) buffer_[buffer_length_++] = 0;
  store_be64(buffer_.data() + 56, bit_length);
  transform(buffer_.data());

  std::array<std::uint8_t, 32> digest{};
  for (int i = 0; i < 8; ++i) store_be32(digest.data() + 4 * i, state_[i]);
  reset();
  return digest;
}

std::string base32_encode(const std::uint8_t* data, std::size_t size) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
  std::string result;
  result.reserve(((size + 4) / 5) * 8);
  std::uint32_t accumulator = 0;
  int bits = 0;
  for (std::size_t i = 0; i < size; ++i) {
    accumulator = (accumulator << 8) | data[i];
    bits += 8;
    while (bits >= 5) {
      bits -= 5;
      result.push_back(kAlphabet[(accumulator >> bits) & 0x1fU]);
      accumulator &= (bits != 0) ? ((1U << bits) - 1U) : 0U;
    }
  }
  if (bits > 0) {
    result.push_back(kAlphabet[(accumulator << (5 - bits)) & 0x1fU]);
  }
  while (result.size() % 8 != 0) result.push_back('=');
  return result;
}

std::vector<std::uint8_t> decode_digest_value(std::string_view algorithm,
                                               std::string_view value) {
  std::size_t expected_size = 0;
  if (algorithm == "sha1" || algorithm == "sha-1") {
    expected_size = 20;
  } else if (algorithm == "sha256" || algorithm == "sha-256") {
    expected_size = 32;
  } else {
    return {};
  }

  std::string text;
  text.reserve(value.size());
  for (char c : value) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') text.push_back(c);
  }

  if (text.size() == expected_size * 2 &&
      std::all_of(text.begin(), text.end(), is_hex_char)) {
    std::vector<std::uint8_t> decoded = decode_hex(text);
    if (decoded.size() == expected_size) return decoded;
  }

  std::vector<std::uint8_t> base32 = decode_base32(text);
  if (base32.size() == expected_size) return base32;

  std::vector<std::uint8_t> base64 = decode_base64(text);
  if (base64.size() == expected_size) return base64;

  return {};
}

void DigestVerifier::reset() {
  want_sha1_ = false;
  want_sha256_ = false;
  specs_.clear();
  sha1_.reset();
  sha256_.reset();
}

void DigestVerifier::add_header(std::string_view name,
                                std::string_view value,
                                std::uint64_t offset) {
  if (!enabled_) return;
  const std::size_t colon = value.find(':');
  if (colon == std::string_view::npos) {
    specs_.push_back(Spec{std::string(name), std::string{},
                          std::string(value), offset});
    return;
  }
  std::string algorithm = to_lower_ascii(value.substr(0, colon));
  std::string digest_value(value.substr(colon + 1));
  if (algorithm == "sha1" || algorithm == "sha-1") want_sha1_ = true;
  if (algorithm == "sha256" || algorithm == "sha-256") want_sha256_ = true;
  specs_.push_back(Spec{std::string(name), std::move(algorithm),
                        std::move(digest_value), offset});
}

void DigestVerifier::update(ByteSpan payload) {
  if (!enabled_) return;
  if (want_sha1_) sha1_.update(payload.data(), payload.size());
  if (want_sha256_) sha256_.update(payload.data(), payload.size());
}

std::vector<ParseError> DigestVerifier::verify(
    std::uint64_t payload_end_offset) {
  std::vector<ParseError> errors;
  if (!enabled_ || specs_.empty()) return errors;

  std::array<std::uint8_t, 20> sha1_digest{};
  std::array<std::uint8_t, 32> sha256_digest{};
  if (want_sha1_) sha1_digest = sha1_.finalize();
  if (want_sha256_) sha256_digest = sha256_.finalize();

  for (const Spec& spec : specs_) {
    ParseError error;
    error.offset = spec.offset;
    error.detail_offset = payload_end_offset;
    error.message = spec.name + " digest verification failed";

    std::size_t expected_size = 0;
    const std::uint8_t* actual = nullptr;
    if (spec.algorithm == "sha1" || spec.algorithm == "sha-1") {
      expected_size = 20;
      actual = sha1_digest.data();
    } else if (spec.algorithm == "sha256" || spec.algorithm == "sha-256") {
      expected_size = 32;
      actual = sha256_digest.data();
    } else {
      error.code = ErrorCode::InvalidDigest;
      error.message = spec.name + ": unsupported digest algorithm '" +
                      spec.algorithm + "'";
      errors.push_back(std::move(error));
      continue;
    }

    const std::vector<std::uint8_t> expected =
        decode_digest_value(spec.algorithm, spec.value);
    if (expected.size() != expected_size) {
      error.code = ErrorCode::InvalidDigest;
      error.message = spec.name + ": malformed " + spec.algorithm +
                      " digest value";
      errors.push_back(std::move(error));
      continue;
    }

    if (!bytes_equal(actual, expected.data(), expected_size)) {
      error.code = ErrorCode::DigestMismatch;
      error.message = spec.name + ": calculated digest does not match header";
      errors.push_back(std::move(error));
    }
  }
  return errors;
}

}  // namespace warc::detail
