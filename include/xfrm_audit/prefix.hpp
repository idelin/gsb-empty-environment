#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "xfrm_audit/u128.hpp"

namespace xfrm {

// An IPv4 or IPv6 prefix. IPv4 addresses live in the low 32 bits.
struct Prefix {
  U128 addr;
  unsigned len = 0;  // 0..32 for IPv4, 0..128 for IPv6
  bool v6 = false;

  static Prefix from_v4(std::uint32_t a, unsigned l) { return Prefix{U128::from_u64(a), l, false}; }
  static Prefix from_v6(U128 a, unsigned l) { return Prefix{a, l, true}; }

  unsigned bits() const { return v6 ? 128u : 32u; }

  U128 family_mask() const {
    return v6 ? U128::all_ones() : U128::from_u64(0xFFFFFFFFu);
  }

  U128 mask() const {
    const unsigned b = bits();
    if (len == 0) {
      return U128{0, 0};
    }
    if (len >= b) {
      return family_mask();
    }
    return (U128::all_ones() << (b - len)) & family_mask();
  }

  U128 first() const { return addr & mask(); }
  U128 last() const { return first() | (family_mask() & ~mask()); }

  bool contains(U128 a) const {
    return (a & mask()) == first() && (a & ~family_mask()).is_zero();
  }

  // True when this prefix fully covers `o`.
  bool covers(const Prefix& o) const {
    if (v6 != o.v6 || len > o.len) {
      return false;
    }
    return contains(o.first());
  }

  bool overlaps(const Prefix& o) const {
    if (v6 != o.v6) {
      return false;
    }
    const Prefix& wider = len <= o.len ? *this : o;
    const Prefix& narrower = len <= o.len ? o : *this;
    return wider.contains(narrower.first());
  }

  friend bool operator==(const Prefix& a, const Prefix& b) {
    return a.v6 == b.v6 && a.len == b.len && a.first() == b.first();
  }
  friend bool operator!=(const Prefix& a, const Prefix& b) { return !(a == b); }
};

// Split the inclusive interval [lo, hi] into a minimal list of prefixes.
inline std::vector<Prefix> interval_to_prefixes(U128 lo, U128 hi, bool v6) {
  std::vector<Prefix> out;
  const unsigned bits = v6 ? 128u : 32u;
  const U128 fmask = v6 ? U128::all_ones() : U128::from_u64(0xFFFFFFFFu);
  while (lo <= hi) {
    const U128 diff = hi - lo;
    // remaining = diff + 1; guard the full-family-range wrap-around.
    const unsigned rem_bits = (diff == fmask) ? (bits + 1) : bitlen(diff + U128::from_u64(1));
    const unsigned tz = ctz(lo);
    const unsigned fit = rem_bits - 1;  // floor(log2(remaining))
    const unsigned exp = tz < fit ? tz : fit;
    out.push_back(Prefix{lo, bits - exp, v6});
    if (exp >= bits) {
      break;  // emitted the whole family space (e.g. ::/0)
    }
    lo += (U128::from_u64(1) << exp);
  }
  return out;
}

inline std::string to_string(U128 v, bool v6) {
  char buf[48];
  if (!v6) {
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  static_cast<unsigned>((v.lo >> 24) & 0xFFu),
                  static_cast<unsigned>((v.lo >> 16) & 0xFFu),
                  static_cast<unsigned>((v.lo >> 8) & 0xFFu),
                  static_cast<unsigned>(v.lo & 0xFFu));
    return std::string(buf);
  }
  std::uint16_t w[8];
  for (int i = 0; i < 8; ++i) {
    const unsigned shift = static_cast<unsigned>(7 - i) * 16u;
    w[i] = static_cast<std::uint16_t>(((v >> shift) & U128::from_u64(0xFFFFu)).lo);
  }
  // Find longest run of zero words for "::" compression.
  int best_start = -1;
  int best_len = 0;
  for (int i = 0; i < 8;) {
    if (w[i] != 0) {
      ++i;
      continue;
    }
    int j = i;
    while (j < 8 && w[j] == 0) {
      ++j;
    }
    if (j - i > best_len) {
      best_len = j - i;
      best_start = i;
    }
    i = j;
  }
  if (best_len < 2) {
    best_start = -1;
  }
  std::string s;
  for (int i = 0; i < 8; ++i) {
    if (i == best_start) {
      s += (s.empty() || s.back() != ':') ? "::" : ":";
      i += best_len - 1;
      continue;
    }
    if (!s.empty() && s.back() != ':') {
      s += ':';
    }
    std::snprintf(buf, sizeof(buf), "%x", static_cast<unsigned>(w[i]));
    s += buf;
  }
  if (s.empty()) {
    s = "::";
  }
  return s;
}

inline std::string to_string(const Prefix& p) {
  return to_string(p.first(), p.v6) + "/" + std::to_string(p.len);
}

}  // namespace xfrm
#include <cstdint>
#include <cstdio>
