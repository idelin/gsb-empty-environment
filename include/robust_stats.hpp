#ifndef TELEMETRY_ROBUST_STATS_HPP
#define TELEMETRY_ROBUST_STATS_HPP

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace telemetry::robust {

namespace detail {

static_assert(sizeof(double) == sizeof(std::uint64_t) &&
                  std::numeric_limits<double>::is_iec559,
              "robust_stats requires IEEE-754 binary64 double");

struct Product64 {
  std::uint64_t low = 0;
  std::uint64_t high = 0;
};

[[nodiscard]] constexpr Product64 multiply_64x64(std::uint64_t lhs,
                                                std::uint64_t rhs) noexcept {
  constexpr std::uint64_t kMask = 0xffffffffULL;
  const std::uint64_t lhs_low = lhs & kMask;
  const std::uint64_t lhs_high = lhs >> 32;
  const std::uint64_t rhs_low = rhs & kMask;
  const std::uint64_t rhs_high = rhs >> 32;

  const std::uint64_t low_product = lhs_low * rhs_low;
  const std::uint64_t cross_one = lhs_low * rhs_high;
  const std::uint64_t cross_two = lhs_high * rhs_low;
  const std::uint64_t high_product = lhs_high * rhs_high;

  const std::uint64_t middle = (low_product >> 32) +
                               (cross_one & kMask) +
                               (cross_two & kMask);
  Product64 result;
  result.low = (middle << 32) | (low_product & kMask);
  result.high = high_product + (cross_one >> 32) + (cross_two >> 32) +
                (middle >> 32);
  return result;
}

template <std::size_t WordCount>
class BigUInt {
 public:
  static constexpr std::size_t kWordBits = 64;
  static constexpr std::size_t kBitCapacity = WordCount * kWordBits;

  constexpr BigUInt() noexcept = default;

  explicit constexpr BigUInt(std::uint64_t value) noexcept {
    if (value != 0) {
      words_[0] = value;
      used_ = 1;
    }
  }

  [[nodiscard]] constexpr bool is_zero() const noexcept {
    return used_ == 0;
  }

  [[nodiscard]] constexpr bool overflowed() const noexcept {
    return overflowed_;
  }

  [[nodiscard]] constexpr std::uint64_t word(std::size_t index) const noexcept {
    return index < WordCount ? words_[index] : 0;
  }

  [[nodiscard]] constexpr std::size_t bit_length() const noexcept {
    if (used_ == 0) {
      return 0;
    }
    return (used_ - 1) * kWordBits +
           (kWordBits - static_cast<std::size_t>(
                             std::countl_zero(words_[used_ - 1])));
  }

  [[nodiscard]] constexpr bool bit(std::size_t index) const noexcept {
    const std::size_t w = index / kWordBits;
    if (w >= used_) {
      return false;
    }
    return ((words_[w] >> (index % kWordBits)) & 1U) != 0;
  }

  constexpr void set_bit(std::size_t index) noexcept {
    const std::size_t w = index / kWordBits;
    if (w >= WordCount) {
      overflowed_ = true;
      return;
    }
    words_[w] |= std::uint64_t{1} << (index % kWordBits);
    if (w + 1 > used_) {
      used_ = w + 1;
    }
  }

  constexpr void clear() noexcept {
    words_.fill(0);
    used_ = 0;
    overflowed_ = false;
  }

  constexpr void trim() noexcept {
    while (used_ != 0 && words_[used_ - 1] == 0) {
      --used_;
    }
  }

  constexpr void add_shifted(const std::uint64_t* source,
                             std::size_t source_count,
                             std::size_t bit_shift) noexcept {
    if (source_count == 0) {
      return;
    }

    const std::size_t first_word = bit_shift / kWordBits;
    const std::size_t first_bit = bit_shift % kWordBits;

    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < source_count; ++i) {
      const std::size_t destination = first_word + i;
      if (destination >= WordCount) {
        if (source[i] != 0 || carry != 0) {
          overflowed_ = true;
        }
        return;
      }

      const std::uint64_t low_part = source[i] << first_bit;
      const std::uint64_t high_part =
          first_bit == 0 ? 0 : source[i] >> (kWordBits - first_bit);
      const std::uint64_t sum = words_[destination] + low_part;
      const std::uint64_t carry_one = sum < words_[destination] ? 1 : 0;
      const std::uint64_t sum_with_carry = sum + carry;
      const std::uint64_t carry_two = sum_with_carry < sum ? 1 : 0;
      words_[destination] = sum_with_carry;
      carry = high_part + carry_one + carry_two;
    }

    std::size_t destination = first_word + source_count;
    while (carry != 0) {
      if (destination >= WordCount) {
        overflowed_ = true;
        break;
      }
      const std::uint64_t sum = words_[destination] + carry;
      carry = sum < words_[destination] ? 1 : 0;
      words_[destination] = sum;
      ++destination;
    }

    if (destination > used_) {
      used_ = destination;
    }
    trim();
  }

  constexpr bool add(const BigUInt& other) noexcept {
    std::uint64_t carry = 0;
    const std::size_t count = other.used_ > used_ ? other.used_ : used_;
    for (std::size_t i = 0; i < count; ++i) {
      if (i >= WordCount) {
        if (other.words_[i] != 0 || carry != 0) {
          overflowed_ = true;
        }
        return !overflowed_;
      }
      const std::uint64_t sum = words_[i] + other.words_[i];
      const std::uint64_t carry_one = sum < words_[i] ? 1 : 0;
      const std::uint64_t sum_with_carry = sum + carry;
      const std::uint64_t carry_two = sum_with_carry < sum ? 1 : 0;
      words_[i] = sum_with_carry;
      carry = carry_one + carry_two;
    }
    if (carry != 0) {
      if (count >= WordCount) {
        overflowed_ = true;
        return false;
      }
      words_[count] = carry;
      used_ = count + 1;
    } else if (count > used_) {
      used_ = count;
    }
    trim();
    return !overflowed_;
  }

  constexpr bool subtract(const BigUInt& other) noexcept {
    if (*this < other) {
      return false;
    }

    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < used_; ++i) {
      const std::uint64_t lhs = words_[i];
      const std::uint64_t rhs = other.words_[i];
      words_[i] = lhs - rhs - borrow;
      borrow = (lhs < rhs || (lhs == rhs && borrow != 0)) ? 1 : 0;
    }
    trim();
    return borrow == 0;
  }

  constexpr void shift_left(std::size_t bits) noexcept {
    if (bits == 0 || used_ == 0) {
      return;
    }

    const std::size_t word_shift = bits / kWordBits;
    const std::size_t bit_shift = bits % kWordBits;
    if (word_shift >= WordCount) {
      clear();
      overflowed_ = true;
      return;
    }

    BigUInt shifted;
    shifted.overflowed_ = overflowed_;
    shifted.used_ = used_ + word_shift;
    if (bit_shift != 0) {
      ++shifted.used_;
    }
    if (shifted.used_ > WordCount) {
      shifted.used_ = WordCount;
      shifted.overflowed_ = true;
    }

    for (std::size_t i = 0; i < used_; ++i) {
      const std::size_t destination = word_shift + i;
      if (destination >= WordCount) {
        shifted.overflowed_ = true;
        break;
      }
      shifted.words_[destination] |= words_[i] << bit_shift;
      if (bit_shift != 0 && destination + 1 < WordCount) {
        shifted.words_[destination + 1] |=
            words_[i] >> (kWordBits - bit_shift);
      } else if (bit_shift != 0 && words_[i] >> (kWordBits - bit_shift) != 0) {
        shifted.overflowed_ = true;
      }
    }
    shifted.trim();
    *this = shifted;
  }

  [[nodiscard]] constexpr BigUInt shifted_left(
      std::size_t bits) const noexcept {
    BigUInt result = *this;
    result.shift_left(bits);
    return result;
  }

  [[nodiscard]] constexpr int compare(const BigUInt& other) const noexcept {
    if (used_ != other.used_) {
      return used_ < other.used_ ? -1 : 1;
    }
    for (std::size_t i = used_; i-- > 0;) {
      if (words_[i] != other.words_[i]) {
        return words_[i] < other.words_[i] ? -1 : 1;
      }
    }
    return 0;
  }

  [[nodiscard]] constexpr bool operator<(const BigUInt& other) const noexcept {
    return compare(other) < 0;
  }

  [[nodiscard]] constexpr bool operator>(const BigUInt& other) const noexcept {
    return compare(other) > 0;
  }

  [[nodiscard]] constexpr bool operator==(const BigUInt& other) const noexcept {
    return compare(other) == 0;
  }

  [[nodiscard]] constexpr bool operator<=(const BigUInt& other) const noexcept {
    return compare(other) <= 0;
  }

  [[nodiscard]] static BigUInt multiply(const BigUInt& lhs,
                                        const BigUInt& rhs,
                                        bool& overflow) noexcept {
    BigUInt product;
    if (lhs.is_zero() || rhs.is_zero()) {
      return product;
    }
    if (lhs.used_ + rhs.used_ > WordCount) {
      overflow = true;
    }

    constexpr std::size_t kDigitCount = WordCount * 2;
    constexpr std::uint64_t kDigitMask = 0xffffffffULL;
    std::array<std::uint64_t, kDigitCount> lhs_digits{};
    std::array<std::uint64_t, kDigitCount> rhs_digits{};
    std::array<std::uint64_t, kDigitCount> digits{};
    for (std::size_t i = 0; i < lhs.used_; ++i) {
      lhs_digits[2 * i] = lhs.words_[i] & kDigitMask;
      lhs_digits[2 * i + 1] = lhs.words_[i] >> 32;
    }
    for (std::size_t i = 0; i < rhs.used_; ++i) {
      rhs_digits[2 * i] = rhs.words_[i] & kDigitMask;
      rhs_digits[2 * i + 1] = rhs.words_[i] >> 32;
    }

    const std::size_t lhs_count = lhs.used_ * 2;
    const std::size_t rhs_count = rhs.used_ * 2;
    for (std::size_t i = 0; i < lhs_count; ++i) {
      std::uint64_t carry = 0;
      for (std::size_t j = 0; j < rhs_count; ++j) {
        const std::size_t destination = i + j;
        if (destination >= kDigitCount) {
          if (lhs_digits[i] != 0 && rhs_digits[j] != 0) {
            overflow = true;
          }
          break;
        }
        const std::uint64_t current =
            lhs_digits[i] * rhs_digits[j] + digits[destination] + carry;
        digits[destination] = current & kDigitMask;
        carry = current >> 32;
      }

      std::size_t destination = i + rhs_count;
      while (carry != 0) {
        if (destination >= kDigitCount) {
          overflow = true;
          break;
        }
        const std::uint64_t current = digits[destination] + carry;
        digits[destination] = current & kDigitMask;
        carry = current >> 32;
        ++destination;
      }
    }

    for (std::size_t i = 0; i < WordCount; ++i) {
      product.words_[i] = digits[2 * i] | (digits[2 * i + 1] << 32);
    }
    product.used_ = WordCount;
    product.trim();
    product.overflowed_ = overflow;
    return product;
  }

  [[nodiscard]] static int ratio_exponent(
      const BigUInt& numerator, const BigUInt& denominator) noexcept {
    int exponent = static_cast<int>(numerator.bit_length()) -
                   static_cast<int>(denominator.bit_length());
    if (exponent >= 0) {
      if (numerator <
          denominator.shifted_left(static_cast<std::size_t>(exponent))) {
        --exponent;
      }
    } else if (numerator.shifted_left(
                   static_cast<std::size_t>(-exponent)) < denominator) {
      --exponent;
    }
    return exponent;
  }

  [[nodiscard]] static double ratio_to_double(
      const BigUInt& numerator, const BigUInt& denominator,
      int binary_exponent) noexcept {
    if (numerator.is_zero()) {
      return 0.0;
    }
    if (denominator.is_zero()) {
      return std::numeric_limits<double>::infinity();
    }

    int exponent = ratio_exponent(numerator, denominator);

    const int quotient_scale = 53 - exponent;
    BigUInt scaled_numerator = numerator;
    BigUInt scaled_denominator = denominator;
    if (quotient_scale >= 0) {
      scaled_numerator.shift_left(
          static_cast<std::size_t>(quotient_scale));
    } else {
      scaled_denominator.shift_left(
          static_cast<std::size_t>(-quotient_scale));
    }

    BigUInt quotient;
    BigUInt remainder = scaled_numerator;
    const int initial_shift = static_cast<int>(remainder.bit_length()) -
                              static_cast<int>(scaled_denominator.bit_length());
    for (int shift = initial_shift; shift >= 0; --shift) {
      BigUInt trial = scaled_denominator.shifted_left(
          static_cast<std::size_t>(shift));
      if (!(remainder < trial)) {
        (void)remainder.subtract(trial);
        quotient.set_bit(static_cast<std::size_t>(shift));
      }
    }

    std::uint64_t high = quotient.word(0) >> 1;
    const bool guard = (quotient.word(0) & 1U) != 0;
    const bool sticky = !remainder.is_zero();
    if (guard && (sticky || (high & 1U) != 0)) {
      ++high;
    }
    if (high == (std::uint64_t{1} << 53)) {
      high = std::uint64_t{1} << 52;
      ++exponent;
    }

    return std::ldexp(static_cast<double>(high),
                      exponent - 52 + binary_exponent);
  }

 private:
  std::array<std::uint64_t, WordCount> words_{};
  std::size_t used_ = 0;
  bool overflowed_ = false;
};

struct DecodedDouble {
  bool negative = false;
  std::uint64_t mantissa = 0;
  int shift = 0;
};

[[nodiscard]] inline DecodedDouble decode_binary64(double value) noexcept {
  const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
  const std::uint64_t exponent_bits = (bits >> 52) & 0x7ffU;
  const std::uint64_t fraction = bits & ((std::uint64_t{1} << 52) - 1);

  DecodedDouble decoded;
  decoded.negative = (bits >> 63) != 0;
  if (exponent_bits == 0) {
    decoded.mantissa = fraction;
    decoded.shift = 0;
  } else {
    decoded.mantissa = (std::uint64_t{1} << 52) | fraction;
    decoded.shift = static_cast<int>(exponent_bits) - 1;
  }
  return decoded;
}

}  // namespace detail

struct Diagnostics {
  bool is_empty = false;
  bool zero_total_weight = false;
  bool single_sample = false;
  bool zero_dispersion = false;
  bool non_finite_input = false;
  bool negative_weight = false;
  bool negative_variance = false;
  bool accumulator_overflow = false;
  std::uint64_t rejected_samples = 0;

  [[nodiscard]] constexpr bool location_defined() const noexcept {
    return !is_empty && !zero_total_weight && !accumulator_overflow;
  }

  [[nodiscard]] constexpr bool scale_defined() const noexcept {
    return location_defined() && !negative_variance;
  }

  [[nodiscard]] constexpr bool usable() const noexcept {
    return location_defined() && !negative_variance;
  }
};

struct Result {
  double location = std::numeric_limits<double>::quiet_NaN();
  double scale = std::numeric_limits<double>::quiet_NaN();
  double variance = std::numeric_limits<double>::quiet_NaN();
  double total_weight = 0.0;
  std::uint64_t count = 0;
  std::uint64_t positive_count = 0;
  Diagnostics diagnostics;

  [[nodiscard]] double mean() const noexcept { return location; }
  [[nodiscard]] double stddev() const noexcept { return scale; }
  [[nodiscard]] bool usable() const noexcept {
    return diagnostics.usable();
  }
};

class WeightedRobustAccumulator {
 public:
  using Accumulator = WeightedRobustAccumulator;
  using Metrics = Result;

  WeightedRobustAccumulator() noexcept = default;

  bool add(double value, double weight = 1.0) noexcept {
    if (!std::isfinite(value) || !std::isfinite(weight) || weight < 0.0) {
      if (!std::isfinite(value) || !std::isfinite(weight)) {
        ++non_finite_input_count_;
        diagnostics_.non_finite_input = true;
      }
      if (std::isfinite(weight) && weight < 0.0) {
        ++negative_weight_count_;
        diagnostics_.negative_weight = true;
      }
      ++rejected_count_;
      diagnostics_.rejected_samples = rejected_count_;
      return false;
    }

    if (count_ == std::numeric_limits<std::uint64_t>::max()) {
      diagnostics_.accumulator_overflow = true;
      return false;
    }
    ++count_;

    if (weight == 0.0) {
      return true;
    }
    if (positive_count_ == std::numeric_limits<std::uint64_t>::max()) {
      diagnostics_.accumulator_overflow = true;
      return false;
    }
    ++positive_count_;

    const detail::DecodedDouble decoded_weight =
        detail::decode_binary64(weight);
    const detail::DecodedDouble decoded_value =
        detail::decode_binary64(value);

    weight_sum_.add_shifted(&decoded_weight.mantissa, 1,
                            static_cast<std::size_t>(decoded_weight.shift));

    const detail::Product64 value_weight_product =
        detail::multiply_64x64(decoded_weight.mantissa,
                               decoded_value.mantissa);
    const std::uint64_t first_moment_limbs[2] = {
        value_weight_product.low, value_weight_product.high};
    detail::BigUInt<kWords>* first_moment =
        decoded_value.negative ? &first_moment_negative_
                               : &first_moment_positive_;
    first_moment->add_shifted(
        first_moment_limbs, 2,
        static_cast<std::size_t>(decoded_weight.shift + decoded_value.shift));

    const detail::Product64 value_square =
        detail::multiply_64x64(decoded_value.mantissa,
                               decoded_value.mantissa);
    const std::uint64_t square_limbs[2] = {
        value_square.low, value_square.high};

    const detail::Product64 second_moment_low =
        detail::multiply_64x64(decoded_weight.mantissa, square_limbs[0]);
    std::uint64_t second_moment_limbs[3];
    second_moment_limbs[0] = second_moment_low.low;
    const detail::Product64 second_moment_high =
        detail::multiply_64x64(decoded_weight.mantissa, square_limbs[1]);
    const std::uint64_t second_moment_middle =
        second_moment_high.low + second_moment_low.high;
    second_moment_limbs[1] = second_moment_middle;
    second_moment_limbs[2] =
        second_moment_high.high +
        (second_moment_middle < second_moment_high.low ? 1 : 0);
    second_moment_.add_shifted(
        second_moment_limbs, 3,
        static_cast<std::size_t>(decoded_weight.shift +
                                 2 * decoded_value.shift));

    if (weight_sum_.overflowed() || first_moment_positive_.overflowed() ||
        first_moment_negative_.overflowed() || second_moment_.overflowed()) {
      diagnostics_.accumulator_overflow = true;
      return false;
    }
    return true;
  }

  bool update(double value, double weight = 1.0) noexcept {
    return add(value, weight);
  }

  bool add_sample(double value, double weight = 1.0) noexcept {
    return add(value, weight);
  }

  bool push(double value, double weight = 1.0) noexcept {
    return add(value, weight);
  }

  bool merge(const WeightedRobustAccumulator& other) noexcept {
    bool ok = true;
    ok = weight_sum_.add(other.weight_sum_) && ok;
    ok = first_moment_positive_.add(other.first_moment_positive_) && ok;
    ok = first_moment_negative_.add(other.first_moment_negative_) && ok;
    ok = second_moment_.add(other.second_moment_) && ok;

    const std::uint64_t combined_count = saturating_add(count_, other.count_);
    const std::uint64_t combined_positive =
        saturating_add(positive_count_, other.positive_count_);
    const std::uint64_t combined_rejected =
        saturating_add(rejected_count_, other.rejected_count_);
    if (combined_count != count_ + other.count_ ||
        combined_positive != positive_count_ + other.positive_count_ ||
        combined_rejected != rejected_count_ + other.rejected_count_) {
      ok = false;
      diagnostics_.accumulator_overflow = true;
    }
    count_ = combined_count;
    positive_count_ = combined_positive;
    rejected_count_ = combined_rejected;

    diagnostics_.non_finite_input =
        diagnostics_.non_finite_input || other.diagnostics_.non_finite_input;
    diagnostics_.negative_weight =
        diagnostics_.negative_weight || other.diagnostics_.negative_weight;
    diagnostics_.accumulator_overflow =
        diagnostics_.accumulator_overflow ||
        other.diagnostics_.accumulator_overflow || !ok;
    diagnostics_.rejected_samples = rejected_count_;
    return ok;
  }

  bool combine(const WeightedRobustAccumulator& other) noexcept {
    return merge(other);
  }

  bool operator+=(const WeightedRobustAccumulator& other) noexcept {
    return merge(other);
  }

  void reset() noexcept {
    weight_sum_.clear();
    first_moment_positive_.clear();
    first_moment_negative_.clear();
    second_moment_.clear();
    count_ = 0;
    positive_count_ = 0;
    rejected_count_ = 0;
    diagnostics_ = Diagnostics{};
  }

  void clear() noexcept { reset(); }

  [[nodiscard]] Result result() const noexcept {
    Result output;
    output.count = count_;
    output.positive_count = positive_count_;
    output.diagnostics = diagnostics_;
    output.diagnostics.rejected_samples = rejected_count_;
    output.diagnostics.is_empty = count_ == 0;
    output.diagnostics.single_sample = positive_count_ == 1;
    output.diagnostics.accumulator_overflow =
        output.diagnostics.accumulator_overflow ||
        weight_sum_.overflowed() || first_moment_positive_.overflowed() ||
        first_moment_negative_.overflowed() || second_moment_.overflowed();

    if (count_ == 0) {
      output.total_weight = 0.0;
      return output;
    }
    if (weight_sum_.is_zero()) {
      output.diagnostics.zero_total_weight = true;
      output.total_weight = 0.0;
      return output;
    }

    const detail::BigUInt<kWords> one{1};
    output.total_weight = detail::BigUInt<kWords>::ratio_to_double(
        weight_sum_, one, -1074);

    detail::BigUInt<kWords> first_moment = first_moment_positive_;
    bool first_moment_negative = false;
    if (first_moment_negative_ > first_moment_positive_) {
      first_moment = first_moment_negative_;
      (void)first_moment.subtract(first_moment_positive_);
      first_moment_negative = true;
    } else {
      (void)first_moment.subtract(first_moment_negative_);
    }

    double location = detail::BigUInt<kWords>::ratio_to_double(
        first_moment, weight_sum_, -1074);
    if (first_moment_negative) {
      location = -location;
    }
    output.location = location;

    bool variance_overflow = false;
    const detail::BigUInt<kWords> weight_second_moment =
        detail::BigUInt<kWords>::multiply(weight_sum_, second_moment_,
                                          variance_overflow);
    const detail::BigUInt<kWords> first_moment_square =
        detail::BigUInt<kWords>::multiply(first_moment, first_moment,
                                          variance_overflow);
    const detail::BigUInt<kWords> weight_square =
        detail::BigUInt<kWords>::multiply(weight_sum_, weight_sum_,
                                          variance_overflow);

    if (variance_overflow) {
      output.diagnostics.accumulator_overflow = true;
    }

    if (weight_second_moment < first_moment_square) {
      output.diagnostics.negative_variance = true;
      output.variance = 0.0;
      output.scale = 0.0;
      return output;
    }

    detail::BigUInt<kWords> variance_numerator = weight_second_moment;
    (void)variance_numerator.subtract(first_moment_square);
    output.variance = detail::BigUInt<kWords>::ratio_to_double(
        variance_numerator, weight_square, -2148);
    output.diagnostics.zero_dispersion = variance_numerator.is_zero();

    if (!variance_numerator.is_zero()) {
      const int variance_exponent =
          detail::BigUInt<kWords>::ratio_exponent(variance_numerator,
                                                 weight_square) -
          2148;
      const int root_scale =
          variance_exponent >= 0
              ? variance_exponent / 2
              : -(((-variance_exponent) + 1) / 2);
      const double scaled_variance =
          detail::BigUInt<kWords>::ratio_to_double(
              variance_numerator, weight_square, -2148 - 2 * root_scale);
      output.scale = std::ldexp(std::sqrt(scaled_variance), root_scale);
    } else {
      output.scale = 0.0;
    }
    return output;
  }

  [[nodiscard]] Result snapshot() const noexcept { return result(); }
  [[nodiscard]] Result stats() const noexcept { return result(); }

  [[nodiscard]] std::uint64_t count() const noexcept { return count_; }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] std::uint64_t positive_count() const noexcept {
    return positive_count_;
  }
  [[nodiscard]] std::uint64_t rejected_count() const noexcept {
    return rejected_count_;
  }
  [[nodiscard]] bool has_accumulator_overflow() const noexcept {
    return diagnostics_.accumulator_overflow;
  }

 private:
  static constexpr std::size_t kWords = 256;

  static std::uint64_t saturating_add(std::uint64_t lhs,
                                      std::uint64_t rhs) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
      return std::numeric_limits<std::uint64_t>::max();
    }
    return lhs + rhs;
  }

  detail::BigUInt<kWords> weight_sum_;
  detail::BigUInt<kWords> first_moment_positive_;
  detail::BigUInt<kWords> first_moment_negative_;
  detail::BigUInt<kWords> second_moment_;
  std::uint64_t count_ = 0;
  std::uint64_t positive_count_ = 0;
  std::uint64_t rejected_count_ = 0;
  std::uint64_t non_finite_input_count_ = 0;
  std::uint64_t negative_weight_count_ = 0;
  Diagnostics diagnostics_;
};

using WeightedStats = WeightedRobustAccumulator;
using RobustStats = WeightedRobustAccumulator;
using StreamingRobustStats = WeightedRobustAccumulator;
using RobustStreamingStats = WeightedRobustAccumulator;

[[nodiscard]] inline WeightedRobustAccumulator merge(
    const WeightedRobustAccumulator& lhs,
    const WeightedRobustAccumulator& rhs) noexcept {
  WeightedRobustAccumulator merged = lhs;
  (void)merged.merge(rhs);
  return merged;
}

}  // namespace telemetry::robust

namespace telemetry {
using robust::Diagnostics;
using robust::Result;
using robust::WeightedRobustAccumulator;
}  // namespace telemetry

namespace robust_stats = telemetry::robust;

#endif  // TELEMETRY_ROBUST_STATS_HPP
