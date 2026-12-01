#pragma once

#include <cstdint>

namespace xfrm {

// Minimal portable unsigned 128-bit integer (no compiler extensions),
// sufficient for IPv6 prefix/interval arithmetic.
struct U128 {
  std::uint64_t hi = 0;
  std::uint64_t lo = 0;

  static constexpr U128 from_u64(std::uint64_t v) { return U128{0, v}; }
  static constexpr U128 all_ones() {
    return U128{~std::uint64_t{0}, ~std::uint64_t{0}};
  }

  constexpr bool is_zero() const { return hi == 0 && lo == 0; }

  friend constexpr bool operator==(U128 a, U128 b) {
    return a.hi == b.hi && a.lo == b.lo;
  }
  friend constexpr bool operator!=(U128 a, U128 b) { return !(a == b); }
  friend constexpr bool operator<(U128 a, U128 b) {
    return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo);
  }
  friend constexpr bool operator<=(U128 a, U128 b) { return !(b < a); }
  friend constexpr bool operator>(U128 a, U128 b) { return b < a; }
  friend constexpr bool operator>=(U128 a, U128 b) { return !(a < b); }

  friend constexpr U128 operator+(U128 a, U128 b) {
    U128 r{a.hi + b.hi, a.lo + b.lo};
    if (r.lo < a.lo) {
      r.hi += 1;
    }
    return r;
  }
  friend constexpr U128 operator-(U128 a, U128 b) {
    U128 r{a.hi - b.hi, a.lo - b.lo};
    if (a.lo < b.lo) {
      r.hi -= 1;
    }
    return r;
  }
  friend constexpr U128 operator&(U128 a, U128 b) {
    return U128{a.hi & b.hi, a.lo & b.lo};
  }
  friend constexpr U128 operator|(U128 a, U128 b) {
    return U128{a.hi | b.hi, a.lo | b.lo};
  }
  friend constexpr U128 operator~(U128 a) { return U128{~a.hi, ~a.lo}; }

  friend constexpr U128 operator<<(U128 a, unsigned n) {
    if (n >= 128) {
      return U128{0, 0};
    }
    if (n == 0) {
      return a;
    }
    if (n >= 64) {
      return U128{a.lo << (n - 64), 0};
    }
    return U128{(a.hi << n) | (a.lo >> (64 - n)), a.lo << n};
  }
  friend constexpr U128 operator>>(U128 a, unsigned n) {
    if (n >= 128) {
      return U128{0, 0};
    }
    if (n == 0) {
      return a;
    }
    if (n >= 64) {
      return U128{0, a.hi >> (n - 64)};
    }
    return U128{a.hi >> n, (a.lo >> n) | (a.hi << (64 - n))};
  }

  U128& operator+=(U128 o) {
    *this = *this + o;
    return *this;
  }
  U128& operator-=(U128 o) {
    *this = *this - o;
    return *this;
  }
};

// Count of trailing zero bits; returns 128 for zero.
inline unsigned ctz(U128 v) {
  unsigned n = 0;
  if (v.lo == 0) {
    if (v.hi == 0) {
      return 128;
    }
    n = 64;
    v.lo = v.hi;
  }
  std::uint64_t x = v.lo;
  while ((x & 1u) == 0) {
    x >>= 1;
    ++n;
  }
  return n;
}

// Number of significant bits; returns 0 for zero.
inline unsigned bitlen(U128 v) {
  unsigned n = 0;
  std::uint64_t x = v.hi;
  if (x != 0) {
    n = 64;
  } else {
    x = v.lo;
  }
  while (x != 0) {
    x >>= 1;
    ++n;
  }
  return n;
}

}  // namespace xfrm
