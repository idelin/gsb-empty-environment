#pragma once

#include <cstdint>
#include <string_view>

namespace cgv2 {

// Unsigned Q32.32 fixed-point number.  All ratios used by the library are
// represented by this type; no floating point arithmetic is used.
class FixedQ32 {
 public:
  static constexpr std::uint64_t kFractionBits = 32U;
  static constexpr std::uint64_t kOne = std::uint64_t{1} << kFractionBits;

  constexpr FixedQ32() noexcept = default;

  static constexpr FixedQ32 fromRaw(std::uint64_t raw) noexcept {
    FixedQ32 value;
    value.raw_ = raw;
    return value;
  }

  static FixedQ32 fromInteger(std::uint64_t value) noexcept;

  // Computes numerator/denominator in Q32.32 with saturating arithmetic.
  static FixedQ32 fromFraction(std::uint64_t numerator,
                               std::uint64_t denominator) noexcept;

  // "hundredths" is a percentage multiplied by 100, e.g. 1234 == 12.34%.
  static FixedQ32 fromPercentHundredths(std::uint64_t hundredths) noexcept;

  std::uint64_t raw() const noexcept { return raw_; }
  bool isZero() const noexcept { return raw_ == 0U; }

  // floor(value * ratio) without overflow.
  std::uint64_t apply(std::uint64_t value) const noexcept;

  // Ratio expressed as percentage hundredths, e.g. 1234 for 12.34%.
  std::uint64_t percentHundredths() const noexcept;

  static FixedQ32 add(FixedQ32 lhs, FixedQ32 rhs) noexcept;
  static FixedQ32 sub(FixedQ32 lhs, FixedQ32 rhs) noexcept;
  static FixedQ32 mul(FixedQ32 lhs, FixedQ32 rhs) noexcept;
  static FixedQ32 min(FixedQ32 lhs, FixedQ32 rhs) noexcept;
  static FixedQ32 max(FixedQ32 lhs, FixedQ32 rhs) noexcept;

  friend bool operator==(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return lhs.raw_ == rhs.raw_;
  }
  friend bool operator!=(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return !(lhs == rhs);
  }
  friend bool operator<(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return lhs.raw_ < rhs.raw_;
  }
  friend bool operator<=(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return lhs.raw_ <= rhs.raw_;
  }
  friend bool operator>(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return lhs.raw_ > rhs.raw_;
  }
  friend bool operator>=(FixedQ32 lhs, FixedQ32 rhs) noexcept {
    return lhs.raw_ >= rhs.raw_;
  }

 private:
  std::uint64_t raw_ = 0U;
};

// Saturating floor((a * b) / denominator).  A zero denominator yields zero.
std::uint64_t saturatingMulDiv(std::uint64_t a, std::uint64_t b,
                               std::uint64_t denominator) noexcept;

// Parses the avg10 value printed by the kernel PSI files, e.g. "12.34".
// The returned FixedQ32 is the ratio (0.1234 for the example above).
FixedQ32 parseAvg10(std::string_view text);

}  // namespace cgv2
