#pragma once

#include "gsb/visibility.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace gsb::detail {

inline bool finite_point(const Point& p) {
  return std::isfinite(p.x) && std::isfinite(p.y);
}

inline Point operator-(const Point& a, const Point& b) {
  return {a.x - b.x, a.y - b.y};
}

inline Point operator+(const Point& a, const Point& b) {
  return {a.x + b.x, a.y + b.y};
}

inline Point operator*(const Point& a, double s) {
  return {a.x * s, a.y * s};
}

inline double cross(const Point& a, const Point& b) {
  return a.x * b.y - a.y * b.x;
}

inline double dot(const Point& a, const Point& b) {
  return a.x * b.x + a.y * b.y;
}

inline double length_squared(const Point& a) { return dot(a, a); }

inline double length(const Point& a) { return std::hypot(a.x, a.y); }

// Exact sign of cross product of two binary64 vectors.  This is the final
// arbiter for deliberately collinear and micron-scale configurations.
inline int exact_cross_sign(double ax, double ay, double bx, double by) {
  struct Canon {
    int64_t mant;
    int exp;
  };
  auto canonical = [](double value) -> Canon {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint64_t sign = bits >> 63;
    const std::uint32_t exponent = static_cast<std::uint32_t>((bits >> 52) & 0x7ffULL);
    const std::uint64_t fraction = bits & ((1ULL << 52) - 1);
    if (exponent == 0) {
      std::int64_t mant = static_cast<std::int64_t>(fraction);
      return {sign ? -mant : mant, -1074};
    }
    std::uint64_t mantissa = fraction | (1ULL << 52);
    std::int64_t mant = static_cast<std::int64_t>(mantissa);
    return {sign ? -mant : mant, static_cast<int>(exponent) - 1075};
  };

  const Canon a = canonical(ax);
  const Canon b = canonical(ay);
  const Canon c = canonical(bx);
  const Canon d = canonical(by);

  struct Term {
    std::int64_t m1;
    std::int64_t m2;
    int exp;
    int sign;
  };
  const Term terms[2] = {
      {a.mant, d.mant, a.exp + d.exp, +1},
      {b.mant, c.mant, b.exp + c.exp, -1},
  };

  int min_exp = std::numeric_limits<int>::max();
  for (const Term& term : terms) {
    if (term.m1 != 0 && term.m2 != 0) min_exp = std::min(min_exp, term.exp);
  }
  if (min_exp == std::numeric_limits<int>::max()) return 0;

  constexpr int kLimbs = 72;  // Up to ~4.6k bits for extreme exponent alignment.
  std::uint64_t magnitude[kLimbs]{};
  int accumulator_sign = 0;

  auto add_magnitudes = [](std::uint64_t* acc, const std::uint64_t* rhs) {
    std::uint64_t carry = 0;
    for (int i = 0; i < kLimbs; ++i) {
      const unsigned __int128 sum =
          static_cast<unsigned __int128>(acc[i]) + rhs[i] + carry;
      acc[i] = static_cast<std::uint64_t>(sum);
      carry = static_cast<std::uint64_t>(sum >> 64);
    }
  };
  auto subtract_magnitudes = [](std::uint64_t* acc, const std::uint64_t* rhs) {
    std::uint64_t borrow = 0;
    for (int i = 0; i < kLimbs; ++i) {
      const std::uint64_t first = acc[i] - rhs[i];
      const std::uint64_t first_borrow = acc[i] < rhs[i] ? 1ULL : 0ULL;
      const std::uint64_t diff = first - borrow;
      const std::uint64_t second_borrow = first < borrow ? 1ULL : 0ULL;
      acc[i] = diff;
      borrow = first_borrow | second_borrow;
    }
  };
  auto compare_magnitudes = [](const std::uint64_t* lhs, const std::uint64_t* rhs) {
    for (int i = kLimbs - 1; i >= 0; --i) {
      if (lhs[i] != rhs[i]) return lhs[i] < rhs[i] ? -1 : 1;
    }
    return 0;
  };

  for (const Term& term : terms) {
    if (term.m1 == 0 || term.m2 == 0) continue;
    const __int128 product = static_cast<__int128>(term.m1) * term.m2;
    const bool negative = product < 0;
    const unsigned __int128 absolute =
        negative ? static_cast<unsigned __int128>(-product)
                  : static_cast<unsigned __int128>(product);

    std::uint64_t shifted[kLimbs]{};
    const int shift = term.exp - min_exp;
    const int word_shift = shift / 64;
    const int bit_shift = shift % 64;
    const std::uint64_t low = static_cast<std::uint64_t>(absolute);
    const std::uint64_t high = static_cast<std::uint64_t>(absolute >> 64);
    if (word_shift < kLimbs) {
      shifted[word_shift] |= low << bit_shift;
      if (bit_shift != 0 && word_shift + 1 < kLimbs) {
        shifted[word_shift + 1] |= low >> (64 - bit_shift);
      }
      if (word_shift + 1 < kLimbs) {
        shifted[word_shift + 1] |= high << bit_shift;
      }
      if (bit_shift != 0 && word_shift + 2 < kLimbs) {
        shifted[word_shift + 2] |= high >> (64 - bit_shift);
      }
    }

    const int term_sign = (term.sign < 0) != negative ? -1 : 1;
    if (accumulator_sign == 0) {
      std::copy(shifted, shifted + kLimbs, magnitude);
      accumulator_sign = term_sign;
    } else if (accumulator_sign == term_sign) {
      add_magnitudes(magnitude, shifted);
    } else {
      const int comparison = compare_magnitudes(magnitude, shifted);
      if (comparison == 0) {
        std::fill(magnitude, magnitude + kLimbs, 0);
        accumulator_sign = 0;
      } else if (comparison > 0) {
        subtract_magnitudes(magnitude, shifted);
      } else {
        std::uint64_t difference[kLimbs];
        std::copy(magnitude, magnitude + kLimbs, difference);
        std::copy(shifted, shifted + kLimbs, magnitude);
        subtract_magnitudes(magnitude, difference);
        accumulator_sign = term_sign;
      }
    }
  }

  if (accumulator_sign == 0) return 0;
  for (int i = kLimbs - 1; i >= 0; --i) {
    if (magnitude[i] != 0) return accumulator_sign;
  }
  return 0;
}

// Exact orientation sign for three binary64 coordinate points.
inline int exact_orient_sign(const Point& a, const Point& b, const Point& c) {
  return exact_cross_sign(b.x - a.x, b.y - a.y, c.x - a.x, c.y - a.y);
}

// Fast orientation with an exact fallback whenever cancellation makes the
// ordinary double result untrustworthy.
inline int orient_sign(const Point& a, const Point& b, const Point& c) {
  const Point ab = b - a;
  const Point ac = c - a;
  const double product1 = ab.x * ac.y;
  const double product2 = ab.y * ac.x;
  const double value = std::fma(ab.x, ac.y, -product2);
  const double scale = std::fabs(product1) + std::fabs(product2);
  const double uncertainty =
      128.0 * std::numeric_limits<double>::epsilon() * scale + 1e-300;
  if (std::fabs(value) > uncertainty) return value > 0.0 ? 1 : -1;
  return exact_orient_sign(a, b, c);
}

inline bool point_on_segment(const Point& p, const Point& a, const Point& b) {
  if (!finite_point(p) || !finite_point(a) || !finite_point(b)) return false;
  if (orient_sign(a, b, p) != 0) return false;
  return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
         p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

enum class SegmentRelation { None, ProperCrossing, EndpointTouch, CollinearOverlap };

inline SegmentRelation segment_relation(const Point& a, const Point& b,
                                       const Point& c, const Point& d) {
  const int o1 = orient_sign(a, b, c);
  const int o2 = orient_sign(a, b, d);
  const int o3 = orient_sign(c, d, a);
  const int o4 = orient_sign(c, d, b);

  const bool ab_box =
      std::max(a.x, b.x) >= std::min(c.x, d.x) &&
      std::min(a.x, b.x) <= std::max(c.x, d.x) &&
      std::max(a.y, b.y) >= std::min(c.y, d.y) &&
      std::min(a.y, b.y) <= std::max(c.y, d.y);
  if (!ab_box) return SegmentRelation::None;

  if (o1 == 0 && point_on_segment(c, a, b)) return SegmentRelation::EndpointTouch;
  if (o2 == 0 && point_on_segment(d, a, b)) return SegmentRelation::EndpointTouch;
  if (o3 == 0 && point_on_segment(a, c, d)) return SegmentRelation::EndpointTouch;
  if (o4 == 0 && point_on_segment(b, c, d)) return SegmentRelation::EndpointTouch;

  const bool cross_ab = (o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0);
  const bool cross_cd = (o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0);
  if (cross_ab && cross_cd) return SegmentRelation::ProperCrossing;

  if (o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0) {
    return SegmentRelation::CollinearOverlap;
  }
  return SegmentRelation::None;
}

inline bool closed_segments_intersect(const Point& a, const Point& b,
                                    const Point& c, const Point& d) {
  return segment_relation(a, b, c, d) != SegmentRelation::None;
}

}  // namespace gsb::detail
