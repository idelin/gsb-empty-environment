#include "cgv2/fixed_point.hpp"

#include "cgv2/types.hpp"

#include <cstdint>
#include <stdexcept>

namespace cgv2 {
namespace {

bool isSpace(char value) noexcept {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && isSpace(text.front())) {
    text.remove_prefix(1U);
  }
  while (!text.empty() && isSpace(text.back())) {
    text.remove_suffix(1U);
  }
  return text;
}

std::uint64_t roundingMulDiv(std::uint64_t a, std::uint64_t b,
                             std::uint64_t denominator) noexcept {
  if (denominator == 0U) {
    return 0U;
  }
#if defined(__SIZEOF_INT128__)
  const unsigned __int128 product =
      static_cast<unsigned __int128>(a) * static_cast<unsigned __int128>(b);
  const unsigned __int128 rounded =
      product + static_cast<unsigned __int128>(denominator / 2U);
  const unsigned __int128 quotient = rounded / denominator;
  if (quotient > static_cast<unsigned __int128>(kU64Max)) {
    return kU64Max;
  }
  return static_cast<std::uint64_t>(quotient);
#else
  const std::uint64_t half = denominator / 2U;
  if (a != 0U && b > (kU64Max - half) / a) {
    return kU64Max;
  }
  return (a * b + half) / denominator;
#endif
}

}  // namespace

std::uint64_t saturatingMulDiv(std::uint64_t a, std::uint64_t b,
                               std::uint64_t denominator) noexcept {
  if (denominator == 0U) {
    return 0U;
  }
#if defined(__SIZEOF_INT128__)
  const unsigned __int128 product =
      static_cast<unsigned __int128>(a) * static_cast<unsigned __int128>(b);
  const unsigned __int128 quotient = product / denominator;
  if (quotient > static_cast<unsigned __int128>(kU64Max)) {
    return kU64Max;
  }
  return static_cast<std::uint64_t>(quotient);
#else
  // Portable fallback: when the product cannot be represented in 64 bits we
  // conservatively saturate instead of invoking undefined behaviour.
  if (a != 0U && b > kU64Max / a) {
    return kU64Max;
  }
  return (a * b) / denominator;
#endif
}

FixedQ32 FixedQ32::fromInteger(std::uint64_t value) noexcept {
  if (value > (kU64Max >> kFractionBits)) {
    return fromRaw(kU64Max);
  }
  return fromRaw(value << kFractionBits);
}

FixedQ32 FixedQ32::fromFraction(std::uint64_t numerator,
                                std::uint64_t denominator) noexcept {
  if (denominator == 0U) {
    return fromRaw(0U);
  }
  return fromRaw(saturatingMulDiv(numerator, kOne, denominator));
}

FixedQ32 FixedQ32::fromPercentHundredths(std::uint64_t hundredths) noexcept {
  return fromFraction(hundredths, 10000U);
}

std::uint64_t FixedQ32::apply(std::uint64_t value) const noexcept {
  return saturatingMulDiv(value, raw_, kOne);
}

std::uint64_t FixedQ32::percentHundredths() const noexcept {
  return roundingMulDiv(raw_, 10000U, kOne);
}

FixedQ32 FixedQ32::add(FixedQ32 lhs, FixedQ32 rhs) noexcept {
  const std::uint64_t sum = lhs.raw_ + rhs.raw_;
  if (sum < lhs.raw_) {
    return fromRaw(kU64Max);
  }
  return fromRaw(sum);
}

FixedQ32 FixedQ32::sub(FixedQ32 lhs, FixedQ32 rhs) noexcept {
  if (lhs.raw_ < rhs.raw_) {
    return fromRaw(0U);
  }
  return fromRaw(lhs.raw_ - rhs.raw_);
}

FixedQ32 FixedQ32::mul(FixedQ32 lhs, FixedQ32 rhs) noexcept {
  return fromRaw(saturatingMulDiv(lhs.raw_, rhs.raw_, kOne));
}

FixedQ32 FixedQ32::min(FixedQ32 lhs, FixedQ32 rhs) noexcept {
  return lhs.raw_ < rhs.raw_ ? lhs : rhs;
}

FixedQ32 FixedQ32::max(FixedQ32 lhs, FixedQ32 rhs) noexcept {
  return lhs.raw_ > rhs.raw_ ? lhs : rhs;
}

FixedQ32 parseAvg10(std::string_view text) {
  text = trim(text);
  if (text.empty()) {
    throw std::invalid_argument("parseAvg10: empty input");
  }
  constexpr std::string_view kPrefix = "avg10=";
  if (text.size() > kPrefix.size() &&
      text.substr(0U, kPrefix.size()) == kPrefix) {
    text.remove_prefix(kPrefix.size());
  }

  std::uint64_t whole = 0U;
  std::uint64_t fraction = 0U;
  unsigned fractionDigits = 0U;
  bool seenDot = false;
  bool seenDigit = false;
  bool tooLarge = false;

  for (const char character : text) {
    if (character >= '0' && character <= '9') {
      seenDigit = true;
      const std::uint64_t digit =
          static_cast<std::uint64_t>(character - '0');
      if (seenDot) {
        if (fractionDigits < 2U) {
          fraction = fraction * 10U + digit;
          ++fractionDigits;
        }
      } else {
        if (whole > 100U) {
          tooLarge = true;
        } else {
          whole = whole * 10U + digit;
          if (whole > 100U) {
            tooLarge = true;
          }
        }
      }
    } else if (character == '.' && !seenDot) {
      seenDot = true;
    } else {
      throw std::invalid_argument("parseAvg10: invalid character");
    }
  }

  if (!seenDigit) {
    throw std::invalid_argument("parseAvg10: no digits");
  }
  if (tooLarge) {
    throw std::invalid_argument("parseAvg10: value exceeds 100 percent");
  }
  if (fractionDigits == 1U) {
    fraction *= 10U;
  } else if (fractionDigits == 0U) {
    fraction = 0U;
  }

  const std::uint64_t hundredths = whole * 100U + fraction;
  if (hundredths > 10000U) {
    throw std::invalid_argument("parseAvg10: value exceeds 100 percent");
  }
  return FixedQ32::fromPercentHundredths(hundredths);
}

}  // namespace cgv2
