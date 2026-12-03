#include "test_backend.h"

#include <cstdint>
#include <cstring>

#include "detail/int256.h"

namespace musig2_test {
namespace {

using musig2::detail::Add256;
using musig2::detail::Compare;
using musig2::detail::FromBytes;
using musig2::detail::MulMod;
using musig2::detail::ShiftRight;
using musig2::detail::ToBytes;
using musig2::detail::U256;

const U256& FieldPrime() {
  // FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFE FFFFFC2F
  static const U256 prime{{
      0xFFFFFFFEFFFFFC2FULL,
      0xFFFFFFFFFFFFFFFFULL,
      0xFFFFFFFFFFFFFFFFULL,
      0xFFFFFFFFFFFFFFFFULL,
  }};
  return prime;
}

U256 FieldAdd(const U256& lhs, const U256& rhs) {
  return musig2::detail::AddMod(lhs, rhs, FieldPrime());
}

U256 FieldSub(const U256& lhs, const U256& rhs) {
  return musig2::detail::SubMod(lhs, rhs, FieldPrime());
}

U256 FieldNeg(const U256& value) {
  return musig2::detail::NegateMod(value, FieldPrime());
}

U256 FieldMul(const U256& lhs, const U256& rhs) {
  return MulMod(lhs, rhs, FieldPrime());
}

U256 FieldPow(const U256& base, const U256& exponent) {
  U256 result{};
  result.limb[0] = 1;
  for (int bit = 255; bit >= 0; --bit) {
    result = FieldMul(result, result);
    if (musig2::detail::Bit(exponent, static_cast<unsigned>(bit))) {
      result = FieldMul(result, base);
    }
  }
  return result;
}

U256 FieldInverse(const U256& value) {
  U256 exponent = FieldPrime();
  U256 two{};
  two.limb[0] = 2;
  U256 reduced{};
  musig2::detail::Sub256(exponent, two, reduced);
  return FieldPow(value, reduced);
}

U256 SquareRootExponent() {
  static const U256 exponent = [] {
    U256 p_plus_one{};
    U256 one{};
    one.limb[0] = 1;
    Add256(FieldPrime(), one, p_plus_one);
    return ShiftRight(p_plus_one, 2);
  }();
  return exponent;
}

bool IsOdd(const U256& value) { return (value.limb[0] & 1U) != 0; }

struct Affine {
  U256 x{};
  U256 y{};
  bool infinity = false;
};

Affine InfinityPoint() {
  Affine point;
  point.infinity = true;
  return point;
}

Affine Decompress(const musig2::PubKey& encoded, bool* ok) {
  *ok = false;
  if (encoded[0] != 0x02 && encoded[0] != 0x03) {
    return InfinityPoint();
  }
  const U256 x = FromBytes(encoded.data() + 1);
  if (Compare(x, FieldPrime()) >= 0) {
    return InfinityPoint();
  }

  U256 seven{};
  seven.limb[0] = 7;
  const U256 squared = FieldMul(x, x);
  const U256 cubed = FieldMul(squared, x);
  const U256 rhs = FieldAdd(cubed, seven);

  U256 y = FieldPow(rhs, SquareRootExponent());
  if (Compare(FieldMul(y, y), rhs) != 0) {
    return InfinityPoint();
  }
  const bool want_odd = encoded[0] == 0x03;
  if (IsOdd(y) != want_odd) {
    y = FieldNeg(y);
  }

  Affine point;
  point.x = x;
  point.y = y;
  *ok = true;
  return point;
}

musig2::PubKey Compress(const Affine& point) {
  musig2::PubKey encoded{};
  if (point.infinity) {
    return encoded;
  }
  encoded[0] = IsOdd(point.y) ? 0x03 : 0x02;
  ToBytes(point.x, encoded.data() + 1);
  return encoded;
}

Affine Double(const Affine& point) {
  if (point.infinity || musig2::detail::IsZero(point.y)) {
    return InfinityPoint();
  }
  U256 three_value{};
  three_value.limb[0] = 3;
  U256 two_value{};
  two_value.limb[0] = 2;

  const U256 numerator =
      FieldMul(three_value, FieldMul(point.x, point.x));
  const U256 denominator = FieldMul(two_value, point.y);
  const U256 lambda = FieldMul(numerator, FieldInverse(denominator));

  Affine result;
  result.infinity = false;
  result.x = FieldSub(FieldMul(lambda, lambda),
                      FieldMul(two_value, point.x));
  result.y = FieldSub(FieldMul(lambda, FieldSub(point.x, result.x)),
                      point.y);
  return result;
}

Affine AddAffine(const Affine& lhs, const Affine& rhs) {
  if (lhs.infinity) {
    return rhs;
  }
  if (rhs.infinity) {
    return lhs;
  }
  if (Compare(lhs.x, rhs.x) == 0) {
    if (Compare(lhs.y, rhs.y) == 0) {
      return Double(lhs);
    }
    return InfinityPoint();
  }
  const U256 lambda =
      FieldMul(FieldSub(rhs.y, lhs.y),
               FieldInverse(FieldSub(rhs.x, lhs.x)));
  Affine result;
  result.infinity = false;
  result.x = FieldSub(FieldSub(FieldMul(lambda, lambda), lhs.x), rhs.x);
  result.y = FieldSub(FieldMul(lambda, FieldSub(lhs.x, result.x)), lhs.y);
  return result;
}

struct Jacobian {
  U256 x{};
  U256 y{};
  U256 z{};
  bool infinity = false;
};

Jacobian InfinityJacobian() {
  Jacobian point;
  point.infinity = true;
  return point;
}

Jacobian ToJacobian(const Affine& point) {
  if (point.infinity) {
    return InfinityJacobian();
  }
  Jacobian result;
  result.x = point.x;
  result.y = point.y;
  result.z.limb[0] = 1;
  return result;
}

Jacobian JacobianDouble(const Jacobian& point) {
  if (point.infinity || musig2::detail::IsZero(point.y)) {
    return InfinityJacobian();
  }
  U256 two{};
  two.limb[0] = 2;
  U256 three{};
  three.limb[0] = 3;
  U256 four{};
  four.limb[0] = 4;
  U256 eight{};
  eight.limb[0] = 8;

  const U256 yy = FieldMul(point.y, point.y);
  const U256 s = FieldMul(four, FieldMul(point.x, yy));
  const U256 m = FieldMul(three, FieldMul(point.x, point.x));
  Jacobian result;
  result.x = FieldSub(FieldMul(m, m), FieldMul(two, s));
  const U256 yyyy = FieldMul(yy, yy);
  result.y = FieldSub(FieldMul(m, FieldSub(s, result.x)),
                      FieldMul(eight, yyyy));
  result.z = FieldMul(two, FieldMul(point.y, point.z));
  return result;
}

Jacobian JacobianAdd(const Jacobian& lhs, const Jacobian& rhs) {
  if (lhs.infinity) {
    return rhs;
  }
  if (rhs.infinity) {
    return lhs;
  }
  U256 two{};
  two.limb[0] = 2;
  U256 three{};
  three.limb[0] = 3;

  const U256 z1z1 = FieldMul(lhs.z, lhs.z);
  const U256 z2z2 = FieldMul(rhs.z, rhs.z);
  const U256 u1 = FieldMul(lhs.x, z2z2);
  const U256 u2 = FieldMul(rhs.x, z1z1);
  const U256 s1 =
      FieldMul(lhs.y, FieldMul(rhs.z, z2z2));
  const U256 s2 =
      FieldMul(rhs.y, FieldMul(lhs.z, z1z1));

  if (Compare(u1, u2) == 0) {
    if (Compare(s1, s2) == 0) {
      return JacobianDouble(lhs);
    }
    return InfinityJacobian();
  }

  const U256 h = FieldSub(u2, u1);
  const U256 r = FieldSub(s2, s1);
  const U256 h2 = FieldMul(h, h);
  const U256 h3 = FieldMul(h, h2);
  const U256 u1h2 = FieldMul(u1, h2);

  Jacobian result;
  result.x =
      FieldSub(FieldSub(FieldMul(r, r), h3), FieldMul(two, u1h2));
  result.y =
      FieldSub(FieldMul(r, FieldSub(u1h2, result.x)),
               FieldMul(s1, h3));
  result.z = FieldMul(FieldMul(lhs.z, rhs.z), h);
  return result;
}

Affine ToAffine(const Jacobian& point) {
  if (point.infinity || musig2::detail::IsZero(point.z)) {
    return InfinityPoint();
  }
  const U256 z_inv = FieldInverse(point.z);
  const U256 z_inv2 = FieldMul(z_inv, z_inv);
  Affine result;
  result.x = FieldMul(point.x, z_inv2);
  result.y = FieldMul(point.y, FieldMul(z_inv2, z_inv));
  return result;
}

Affine ScalarMultiply(const Affine& point, const musig2::ScalarBytes& scalar) {
  Jacobian result = InfinityJacobian();
  const Jacobian base = ToJacobian(point);
  for (int bit = 255; bit >= 0; --bit) {
    result = JacobianDouble(result);
    if ((scalar[31 - (bit / 8)] >> (bit % 8)) & 1U) {
      result = JacobianAdd(result, base);
    }
  }
  return ToAffine(result);
}

std::uint32_t RotateRight(std::uint32_t value, unsigned bits) {
  return (value >> bits) | (value << (32 - bits));
}

}  // namespace

std::array<std::uint8_t, 32> Sha256(const std::uint8_t* data,
                                    std::size_t size) {
  static const std::uint32_t constants[64] = {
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

  std::uint32_t h[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

  std::vector<std::uint8_t> padded;
  padded.reserve(size + 72);
  if (size > 0 && data != nullptr) {
    padded.insert(padded.end(), data, data + size);
  }
  padded.push_back(0x80);
  while (padded.size() % 64 != 56) {
    padded.push_back(0);
  }
  const std::uint64_t bit_length =
      static_cast<std::uint64_t>(size) * 8;
  for (int shift = 56; shift >= 0; shift -= 8) {
    padded.push_back(static_cast<std::uint8_t>(
        (bit_length >> static_cast<unsigned>(shift)) & 0xFF));
  }

  for (std::size_t chunk = 0; chunk < padded.size(); chunk += 64) {
    std::uint32_t w[64]{};
    for (std::size_t i = 0; i < 16; ++i) {
      const std::size_t offset = chunk + i * 4;
      w[i] = (static_cast<std::uint32_t>(padded[offset]) << 24) |
             (static_cast<std::uint32_t>(padded[offset + 1]) << 16) |
             (static_cast<std::uint32_t>(padded[offset + 2]) << 8) |
             static_cast<std::uint32_t>(padded[offset + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
      const std::uint32_t s0 =
          RotateRight(w[i - 15], 7) ^ RotateRight(w[i - 15], 18) ^
          (w[i - 15] >> 3);
      const std::uint32_t s1 =
          RotateRight(w[i - 2], 17) ^ RotateRight(w[i - 2], 19) ^
          (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = h[0];
    std::uint32_t b = h[1];
    std::uint32_t c = h[2];
    std::uint32_t d = h[3];
    std::uint32_t e = h[4];
    std::uint32_t f = h[5];
    std::uint32_t g = h[6];
    std::uint32_t hh = h[7];

    for (std::size_t i = 0; i < 64; ++i) {
      const std::uint32_t s1 =
          RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
      const std::uint32_t ch = (e & f) ^ (~e & g);
      const std::uint32_t temp1 = hh + s1 + ch + constants[i] + w[i];
      const std::uint32_t s0 =
          RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;

      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  std::array<std::uint8_t, 32> digest{};
  for (std::size_t i = 0; i < 8; ++i) {
    digest[i * 4] = static_cast<std::uint8_t>(h[i] >> 24);
    digest[i * 4 + 1] = static_cast<std::uint8_t>(h[i] >> 16);
    digest[i * 4 + 2] = static_cast<std::uint8_t>(h[i] >> 8);
    digest[i * 4 + 3] = static_cast<std::uint8_t>(h[i]);
  }
  return digest;
}

bool Secp256k1Backend::IsValidPoint(const musig2::PubKey& point) const {
  if (point[0] != 0x02 && point[0] != 0x03) {
    return false;
  }
  bool ok = false;
  (void)Decompress(point, &ok);
  return ok;
}

musig2::PubKey Secp256k1Backend::PointAdd(
    const musig2::PubKey& lhs, const musig2::PubKey& rhs) const {
  bool lhs_ok = false;
  bool rhs_ok = false;
  const Affine lhs_point =
      musig2::IsInfinityPoint(lhs) ? InfinityPoint() : Decompress(lhs, &lhs_ok);
  const Affine rhs_point =
      musig2::IsInfinityPoint(rhs) ? InfinityPoint() : Decompress(rhs, &rhs_ok);
  if ((!musig2::IsInfinityPoint(lhs) && !lhs_ok) ||
      (!musig2::IsInfinityPoint(rhs) && !rhs_ok)) {
    return musig2::PubKey{};
  }
  return Compress(AddAffine(lhs_point, rhs_point));
}

musig2::PubKey Secp256k1Backend::PointMul(
    const musig2::PubKey& point,
    const musig2::ScalarBytes& scalar) const {
  if (musig2::IsInfinityPoint(point)) {
    return musig2::PubKey{};
  }
  bool ok = false;
  const Affine affine = Decompress(point, &ok);
  if (!ok) {
    return musig2::PubKey{};
  }
  return Compress(ScalarMultiply(affine, scalar));
}

musig2::PubKey Secp256k1Backend::Generator() const {
  musig2::PubKey generator{};
  generator[0] = 0x02;
  static const std::uint8_t gx[32] = {
      0x79, 0xBE, 0x66, 0x7E, 0xF9, 0xDC, 0xBB, 0xAC,
      0x55, 0xA0, 0x62, 0x95, 0xCE, 0x87, 0x0B, 0x07,
      0x02, 0x9B, 0xFC, 0xDB, 0x2D, 0xCE, 0x28, 0xD9,
      0x59, 0xF2, 0x81, 0x5B, 0x16, 0xF8, 0x17, 0x98,
  };
  std::memcpy(generator.data() + 1, gx, sizeof(gx));
  return generator;
}

std::vector<std::uint8_t> Secp256k1Backend::TaggedSha256(
    std::string_view tag, const std::uint8_t* data, std::size_t size) const {
  const auto tag_hash =
      Sha256(reinterpret_cast<const std::uint8_t*>(tag.data()), tag.size());
  std::vector<std::uint8_t> input;
  input.reserve(tag_hash.size() * 2 + size);
  input.insert(input.end(), tag_hash.begin(), tag_hash.end());
  input.insert(input.end(), tag_hash.begin(), tag_hash.end());
  if (size > 0 && data != nullptr) {
    input.insert(input.end(), data, data + size);
  }
  const auto digest = Sha256(input.data(), input.size());
  return std::vector<std::uint8_t>(digest.begin(), digest.end());
}

}  // namespace musig2_test
