#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace musig2 {
namespace detail {

struct U256 {
  std::uint64_t limb[4]{};
};

struct U512 {
  std::uint64_t limb[8]{};
};

inline U256 Zero256() { return U256{}; }

inline bool IsZero(const U256& value) {
  return value.limb[0] == 0 && value.limb[1] == 0 && value.limb[2] == 0 &&
         value.limb[3] == 0;
}

inline int Compare(const U256& lhs, const U256& rhs) {
  for (int i = 3; i >= 0; --i) {
    if (lhs.limb[i] < rhs.limb[i]) {
      return -1;
    }
    if (lhs.limb[i] > rhs.limb[i]) {
      return 1;
    }
  }
  return 0;
}

// Returns the carry out of the most significant limb.
inline bool Add256(const U256& lhs, const U256& rhs, U256& out) {
  std::uint64_t carry = 0;
  for (int i = 0; i < 4; ++i) {
    const std::uint64_t sum = lhs.limb[i] + rhs.limb[i] + carry;
    carry = (sum < lhs.limb[i]) ||
                    (carry != 0 && sum == lhs.limb[i])
                ? 1
                : 0;
    out.limb[i] = sum;
  }
  return carry != 0;
}

// Requires lhs >= rhs.  Returns the borrow (0 unless the precondition was
// violated).
inline bool Sub256(const U256& lhs, const U256& rhs, U256& out) {
  std::uint64_t borrow = 0;
  for (int i = 0; i < 4; ++i) {
    const std::uint64_t lhs_limb = lhs.limb[i];
    const std::uint64_t rhs_limb = rhs.limb[i];
    const std::uint64_t sub = rhs_limb + borrow;
    const bool overflow = sub < rhs_limb || (borrow != 0 && sub == 0);
    out.limb[i] = lhs_limb - sub;
    borrow = overflow || lhs_limb < sub ? 1 : 0;
  }
  return borrow != 0;
}

inline U256 AddMod(const U256& lhs, const U256& rhs, const U256& modulus) {
  U256 sum{};
  const bool carry = Add256(lhs, rhs, sum);
  if (carry || Compare(sum, modulus) >= 0) {
    U256 reduced{};
    Sub256(sum, modulus, reduced);
    return reduced;
  }
  return sum;
}

inline U256 SubMod(const U256& lhs, const U256& rhs, const U256& modulus) {
  if (Compare(lhs, rhs) >= 0) {
    U256 difference{};
    Sub256(lhs, rhs, difference);
    return difference;
  }
  U256 difference{};
  Sub256(rhs, lhs, difference);
  U256 result{};
  Sub256(modulus, difference, result);
  return result;
}

inline U256 NegateMod(const U256& value, const U256& modulus) {
  if (IsZero(value)) {
    return Zero256();
  }
  U256 result{};
  Sub256(modulus, value, result);
  return result;
}

inline U512 MultiplyWide(const U256& lhs, const U256& rhs) {
  U512 out{};
  for (int i = 0; i < 4; ++i) {
    std::uint64_t carry = 0;
    for (int j = 0; j < 4; ++j) {
      const unsigned __int128 product =
          static_cast<unsigned __int128>(lhs.limb[i]) * rhs.limb[j] +
          out.limb[i + j] + carry;
      out.limb[i + j] = static_cast<std::uint64_t>(product);
      carry = static_cast<std::uint64_t>(product >> 64);
    }
    std::size_t index = static_cast<std::size_t>(i + 4);
    while (carry != 0 && index < 8) {
      const unsigned __int128 sum =
          static_cast<unsigned __int128>(out.limb[index]) + carry;
      out.limb[index] = static_cast<std::uint64_t>(sum);
      carry = static_cast<std::uint64_t>(sum >> 64);
      ++index;
    }
  }
  return out;
}

// Constant-time-ish binary long division.  The modulus must be less than
// 2^256.  This is used for scalar and field arithmetic in small HMAC.
inline U256 ReduceWide(const U512& value, const U256& modulus) {
  U256 remainder{};
  for (int bit = 511; bit >= 0; --bit) {
    const std::uint64_t carry = remainder.limb[3] >> 63;
    remainder.limb[3] =
        (remainder.limb[3] << 1) | (remainder.limb[2] >> 63);
    remainder.limb[2] =
        (remainder.limb[2] << 1) | (remainder.limb[1] >> 63);
    remainder.limb[1] =
        (remainder.limb[1] << 1) | (remainder.limb[0] >> 63);
    remainder.limb[0] = (remainder.limb[0] << 1) |
                        ((value.limb[static_cast<std::size_t>(bit / 64)] >>
                          (bit % 64)) &
                         1U);
    if (carry != 0 || Compare(remainder, modulus) >= 0) {
      U256 reduced{};
      Sub256(remainder, modulus, reduced);
      remainder = reduced;
    }
  }
  return remainder;
}

inline U256 MulMod(const U256& lhs, const U256& rhs, const U256& modulus) {
  return ReduceWide(MultiplyWide(lhs, rhs), modulus);
}

inline U256 FromBytes(const std::uint8_t bytes[32]) {
  U256 value{};
  for (int limb = 0; limb < 4; ++limb) {
    std::uint64_t word = 0;
    const int offset = 24 - limb * 8;
    for (int i = 0; i < 8; ++i) {
      word = (word << 8) | bytes[offset + i];
    }
    value.limb[limb] = word;
  }
  return value;
}

inline void ToBytes(const U256& value, std::uint8_t out[32]) {
  for (int limb = 0; limb < 4; ++limb) {
    std::uint64_t word = value.limb[limb];
    const int offset = 24 - limb * 8;
    for (int i = 7; i >= 0; --i) {
      out[offset + i] = static_cast<std::uint8_t>(word & 0xFF);
      word >>= 8;
    }
  }
}

inline U256 ShiftRight(const U256& value, unsigned bits) {
  U256 result = value;
  if (bits == 0) {
    return result;
  }
  if (bits >= 256) {
    return Zero256();
  }
  const unsigned limb_shift = bits / 64;
  const unsigned bit_shift = bits % 64;
  for (int i = 0; i < 4; ++i) {
    const unsigned source = static_cast<unsigned>(i) + limb_shift;
    std::uint64_t word = 0;
    if (source < 4) {
      word = value.limb[source] >> bit_shift;
      if (bit_shift != 0 && source + 1 < 4) {
        word |= value.limb[source + 1] << (64 - bit_shift);
      }
    }
    result.limb[i] = word;
  }
  return result;
}

inline bool Bit(const U256& value, unsigned bit) {
  return ((value.limb[bit / 64] >> (bit % 64)) & 1U) != 0;
}

}  // namespace detail
}  // namespace musig2
