#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lattice {

// Arbitrary precision signed integer.
//
// The representation is sign + little-endian base-2^32 limbs.  It has no
// dependency on Boost, GMP, or any other external library.  The operations
// used by the lattice engine are exact.
class BigInt {
 public:
  BigInt() = default;
  BigInt(int value) : BigInt(static_cast<std::int64_t>(value)) {}
  BigInt(long value) : BigInt(static_cast<std::int64_t>(value)) {}
  BigInt(long long value);
  BigInt(unsigned int value) : BigInt(static_cast<std::uint64_t>(value)) {}
  BigInt(unsigned long value)
      : BigInt(static_cast<std::uint64_t>(value)) {}
  BigInt(unsigned long long value);
  explicit BigInt(std::string_view text, int base = 0);

  static BigInt from_string(std::string_view text, int base = 0) {
    return BigInt(text, base);
  }

  bool is_zero() const noexcept { return limbs_.empty(); }
  bool is_negative() const noexcept { return negative_; }
  bool is_positive() const noexcept { return !negative_ && !limbs_.empty(); }
  int sign() const noexcept {
    return limbs_.empty() ? 0 : (negative_ ? -1 : 1);
  }
  std::size_t bit_length() const noexcept;
  std::size_t limb_count() const noexcept { return limbs_.size(); }

  std::string to_string(int base = 10) const;
  double to_double() const noexcept;
  long double to_long_double() const noexcept;
  std::uint32_t mod_u32(std::uint32_t modulus) const;

  BigInt abs() const;
  BigInt& negate() noexcept {
    if (!is_zero()) negative_ = !negative_;
    return *this;
  }
  BigInt& set_negative(bool negative) noexcept {
    negative_ = negative && !is_zero();
    return *this;
  }

  BigInt operator+() const { return *this; }
  BigInt operator-() const;
  BigInt& operator+=(const BigInt& other);
  BigInt& operator-=(const BigInt& other);
  BigInt& operator*=(const BigInt& other);
  BigInt& operator/=(const BigInt& other);
  BigInt& operator%=(const BigInt& other);
  BigInt& operator<<=(unsigned bits);
  BigInt& operator>>=(unsigned bits);
  BigInt& operator++();
  BigInt& operator--();

  friend BigInt operator+(const BigInt& lhs, const BigInt& rhs);
  friend BigInt operator-(const BigInt& lhs, const BigInt& rhs);
  friend BigInt operator*(const BigInt& lhs, const BigInt& rhs);
  friend BigInt operator/(const BigInt& lhs, const BigInt& rhs);
  friend BigInt operator%(const BigInt& lhs, const BigInt& rhs);
  friend BigInt operator<<(const BigInt& value, unsigned bits);
  friend BigInt operator>>(const BigInt& value, unsigned bits);

  friend bool operator==(const BigInt& lhs, const BigInt& rhs) noexcept;
  friend bool operator!=(const BigInt& lhs, const BigInt& rhs) noexcept {
    return !(lhs == rhs);
  }
  friend bool operator<(const BigInt& lhs, const BigInt& rhs) noexcept;
  friend bool operator>(const BigInt& lhs, const BigInt& rhs) noexcept {
    return rhs < lhs;
  }
  friend bool operator<=(const BigInt& lhs, const BigInt& rhs) noexcept {
    return !(rhs < lhs);
  }
  friend bool operator>=(const BigInt& lhs, const BigInt& rhs) noexcept {
    return !(lhs < rhs);
  }

  BigInt& operator*=(std::uint32_t value);
  BigInt& operator/=(std::uint32_t value);
  std::uint32_t divmod_small(std::uint32_t divisor);

  static std::pair<BigInt, BigInt> divmod(const BigInt& dividend,
                                          const BigInt& divisor);
  static std::pair<BigInt, BigInt> divmod_abs(const BigInt& dividend,
                                              const BigInt& divisor);
  static BigInt gcd(BigInt lhs, BigInt rhs);

  template <typename T>
  T to_integral() const;

 private:
  using Limb = std::uint32_t;
  std::vector<Limb> limbs_;
  bool negative_ = false;

  void trim();
  static int compare_abs(const BigInt& lhs, const BigInt& rhs) noexcept;
  static BigInt add_abs(const BigInt& lhs, const BigInt& rhs);
  static BigInt sub_abs(const BigInt& lhs, const BigInt& rhs);
  static BigInt mul_abs(const BigInt& lhs, const BigInt& rhs);
  static BigInt mul_abs_schoolbook(const BigInt& lhs, const BigInt& rhs);
  static BigInt mul_abs_karatsuba(const std::vector<Limb>& lhs,
                                  const std::vector<Limb>& rhs);
  static BigInt shift_left_abs(const BigInt& value, unsigned bits);
  static BigInt shift_right_abs(const BigInt& value, unsigned bits);
  static int clz(std::uint32_t value) noexcept;

  friend class BigIntAccess;
};

using Int = BigInt;

std::ostream& operator<<(std::ostream& os, const BigInt& value);
std::istream& operator>>(std::istream& is, BigInt& value);

template <>
long long BigInt::to_integral<long long>() const;
template <>
unsigned long long BigInt::to_integral<unsigned long long>() const;

}  // namespace lattice
