#include "lattice/bigint.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <istream>
#include <limits>
#include <ostream>
#include <stdexcept>

namespace lattice {
namespace {

using Limb = std::uint32_t;
using Wide = std::uint64_t;

constexpr unsigned kLimbBits = 32;
constexpr Wide kLimbBase = Wide{1} << kLimbBits;

void trim_vector(std::vector<Limb>& value) {
  while (!value.empty() && value.back() == 0) value.pop_back();
}

int compare_vectors(const std::vector<Limb>& lhs,
                    const std::vector<Limb>& rhs) noexcept {
  if (lhs.size() != rhs.size()) return lhs.size() < rhs.size() ? -1 : 1;
  for (std::size_t i = lhs.size(); i-- > 0;) {
    if (lhs[i] != rhs[i]) return lhs[i] < rhs[i] ? -1 : 1;
  }
  return 0;
}

std::vector<Limb> add_vectors(const std::vector<Limb>& lhs,
                              const std::vector<Limb>& rhs) {
  const std::size_t n = std::max(lhs.size(), rhs.size());
  std::vector<Limb> result(n + 1);
  Wide carry = 0;
  for (std::size_t i = 0; i < n; ++i) {
    Wide sum = carry;
    if (i < lhs.size()) sum += lhs[i];
    if (i < rhs.size()) sum += rhs[i];
    result[i] = static_cast<Limb>(sum & 0xffffffffu);
    carry = sum >> kLimbBits;
  }
  result[n] = static_cast<Limb>(carry);
  trim_vector(result);
  return result;
}

// Requires |lhs| >= |rhs|.
std::vector<Limb> sub_vectors(const std::vector<Limb>& lhs,
                              const std::vector<Limb>& rhs) {
  std::vector<Limb> result(lhs.size());
  std::int64_t borrow = 0;
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    std::int64_t diff = static_cast<std::int64_t>(lhs[i]) - borrow;
    if (i < rhs.size()) diff -= rhs[i];
    if (diff < 0) {
      diff += static_cast<std::int64_t>(kLimbBase);
      borrow = 1;
    } else {
      borrow = 0;
    }
    result[i] = static_cast<Limb>(diff);
  }
  trim_vector(result);
  return result;
}

std::vector<Limb> shift_left_limbs(const std::vector<Limb>& value,
                                   unsigned bits) {
  if (value.empty() || bits == 0) return value;
  const unsigned limb_shift = bits / kLimbBits;
  const unsigned bit_shift = bits % kLimbBits;
  std::vector<Limb> result(value.size() + limb_shift + (bit_shift != 0), 0);
  for (std::size_t i = 0; i < value.size(); ++i) {
    result[i + limb_shift] |= value[i] << bit_shift;
    if (bit_shift != 0 && i + limb_shift + 1 < result.size()) {
      result[i + limb_shift + 1] |=
          static_cast<Limb>(static_cast<Wide>(value[i]) >>
                            (kLimbBits - bit_shift));
    }
  }
  trim_vector(result);
  return result;
}

std::vector<Limb> shift_right_limbs(const std::vector<Limb>& value,
                                    unsigned bits) {
  const unsigned limb_shift = bits / kLimbBits;
  const unsigned bit_shift = bits % kLimbBits;
  if (limb_shift >= value.size()) return {};
  std::vector<Limb> result(value.size() - limb_shift);
  for (std::size_t i = 0; i < result.size(); ++i) {
    const std::size_t source = i + limb_shift;
    result[i] = value[source] >> bit_shift;
    if (bit_shift != 0 && source + 1 < value.size()) {
      result[i] |= value[source + 1] << (kLimbBits - bit_shift);
    }
  }
  trim_vector(result);
  return result;
}

std::vector<Limb> multiply_vectors(const std::vector<Limb>& lhs,
                                   const std::vector<Limb>& rhs) {
  if (lhs.empty() || rhs.empty()) return {};
  std::vector<Limb> result(lhs.size() + rhs.size(), 0);
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    Wide carry = 0;
    const Wide a = lhs[i];
    for (std::size_t j = 0; j < rhs.size(); ++j) {
      const Wide current = static_cast<Wide>(result[i + j]) + a * rhs[j] + carry;
      result[i + j] = static_cast<Limb>(current & 0xffffffffu);
      carry = current >> kLimbBits;
    }
    std::size_t at = i + rhs.size();
    while (carry != 0) {
      const Wide current = static_cast<Wide>(result[at]) + carry;
      result[at] = static_cast<Limb>(current & 0xffffffffu);
      carry = current >> kLimbBits;
      ++at;
    }
  }
  trim_vector(result);
  return result;
}

int parse_digit(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'z') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'Z') return ch - 'A' + 10;
  return -1;
}

}  // namespace

BigInt::BigInt(long long value) {
  if (value < 0) {
    negative_ = true;
    const unsigned long long magnitude =
        static_cast<unsigned long long>(-(value + 1)) + 1;
    std::uint64_t v = magnitude;
    while (v != 0) {
      limbs_.push_back(static_cast<Limb>(v & 0xffffffffu));
      v >>= 32;
    }
  } else {
    std::uint64_t v = static_cast<unsigned long long>(value);
    while (v != 0) {
      limbs_.push_back(static_cast<Limb>(v & 0xffffffffu));
      v >>= 32;
    }
  }
}

BigInt::BigInt(unsigned long long value) {
  while (value != 0) {
    limbs_.push_back(static_cast<Limb>(value & 0xffffffffu));
    value >>= 32;
  }
}

BigInt::BigInt(std::string_view text, int base) {
  if (text.empty()) return;
  std::size_t pos = 0;
  if (text[pos] == '+' || text[pos] == '-') {
    negative_ = text[pos] == '-';
    ++pos;
  }
  if (base == 0) {
    base = 10;
    if (pos + 1 < text.size() && text[pos] == '0') {
      const char prefix = static_cast<char>(
          std::tolower(static_cast<unsigned char>(text[pos + 1])));
      if (prefix == 'x') {
        base = 16;
        pos += 2;
      } else if (prefix == 'b') {
        base = 2;
        pos += 2;
      } else if (prefix == 'o') {
        base = 8;
        pos += 2;
      }
    }
  } else if (base == 16 && pos + 1 < text.size() && text[pos] == '0' &&
             (text[pos + 1] == 'x' || text[pos + 1] == 'X')) {
    pos += 2;
  }
  if (base < 2 || base > 36) {
    throw std::invalid_argument("BigInt: base must be in [2, 36]");
  }
  bool saw_digit = false;
  for (; pos < text.size(); ++pos) {
    const char ch = text[pos];
    if (ch == '_') continue;
    const int digit = parse_digit(ch);
    if (digit < 0 || digit >= base) {
      throw std::invalid_argument("BigInt: invalid digit");
    }
    saw_digit = true;
    *this *= static_cast<std::uint32_t>(base);
    *this += BigInt(static_cast<long long>(digit));
  }
  if (!saw_digit) {
    limbs_.clear();
    negative_ = false;
  }
  trim();
}

void BigInt::trim() {
  trim_vector(limbs_);
  if (limbs_.empty()) negative_ = false;
}

std::size_t BigInt::bit_length() const noexcept {
  if (limbs_.empty()) return 0;
  const Limb top = limbs_.back();
  unsigned bits = 0;
  Limb value = top;
  while (value != 0) {
    ++bits;
    value >>= 1;
  }
  return (limbs_.size() - 1) * kLimbBits + bits;
}

int BigInt::clz(std::uint32_t value) noexcept {
  if (value == 0) return 32;
  int count = 0;
  if ((value & 0xffff0000u) == 0) {
    count += 16;
    value <<= 16;
  }
  if ((value & 0xff000000u) == 0) {
    count += 8;
    value <<= 8;
  }
  if ((value & 0xf0000000u) == 0) {
    count += 4;
    value <<= 4;
  }
  if ((value & 0xc0000000u) == 0) {
    count += 2;
    value <<= 2;
  }
  if ((value & 0x80000000u) == 0) {
    count += 1;
  }
  return count;
}

int BigInt::compare_abs(const BigInt& lhs, const BigInt& rhs) noexcept {
  return compare_vectors(lhs.limbs_, rhs.limbs_);
}

BigInt BigInt::add_abs(const BigInt& lhs, const BigInt& rhs) {
  BigInt result;
  result.limbs_ = add_vectors(lhs.limbs_, rhs.limbs_);
  return result;
}

BigInt BigInt::sub_abs(const BigInt& lhs, const BigInt& rhs) {
  BigInt result;
  result.limbs_ = sub_vectors(lhs.limbs_, rhs.limbs_);
  return result;
}

BigInt BigInt::mul_abs_schoolbook(const BigInt& lhs, const BigInt& rhs) {
  BigInt result;
  result.limbs_ = multiply_vectors(lhs.limbs_, rhs.limbs_);
  return result;
}

BigInt BigInt::mul_abs_karatsuba(const std::vector<Limb>& lhs,
                                 const std::vector<Limb>& rhs) {
  BigInt result;
  result.limbs_ = multiply_vectors(lhs, rhs);
  return result;
}

BigInt BigInt::mul_abs(const BigInt& lhs, const BigInt& rhs) {
  // Karatsuba is enabled above a threshold where it is profitable for this
  // representation.  Both limbs vectors are already trimmed.
  if (lhs.limbs_.size() < 72 || rhs.limbs_.size() < 72) {
    return mul_abs_schoolbook(lhs, rhs);
  }
  return mul_abs_karatsuba(lhs.limbs_, rhs.limbs_);
}

BigInt BigInt::operator-() const {
  BigInt result = *this;
  result.negate();
  return result;
}

BigInt BigInt::abs() const {
  BigInt result = *this;
  result.negative_ = false;
  return result;
}

BigInt& BigInt::operator+=(const BigInt& other) {
  if (other.is_zero()) return *this;
  if (is_zero()) {
    *this = other;
    return *this;
  }
  if (negative_ == other.negative_) {
    limbs_ = add_vectors(limbs_, other.limbs_);
  } else {
    const int cmp = compare_vectors(limbs_, other.limbs_);
    if (cmp == 0) {
      limbs_.clear();
      negative_ = false;
    } else if (cmp > 0) {
      limbs_ = sub_vectors(limbs_, other.limbs_);
    } else {
      limbs_ = sub_vectors(other.limbs_, limbs_);
      negative_ = other.negative_;
    }
  }
  return *this;
}

BigInt& BigInt::operator-=(const BigInt& other) {
  if (other.is_zero()) return *this;
  if (is_zero()) {
    *this = -other;
    return *this;
  }
  if (negative_ != other.negative_) {
    limbs_ = add_vectors(limbs_, other.limbs_);
  } else {
    const int cmp = compare_vectors(limbs_, other.limbs_);
    if (cmp == 0) {
      limbs_.clear();
      negative_ = false;
    } else if (cmp > 0) {
      limbs_ = sub_vectors(limbs_, other.limbs_);
    } else {
      limbs_ = sub_vectors(other.limbs_, limbs_);
      negative_ = !negative_;
    }
  }
  return *this;
}

BigInt& BigInt::operator*=(const BigInt& other) {
  if (is_zero() || other.is_zero()) {
    limbs_.clear();
    negative_ = false;
    return *this;
  }
  const bool result_negative = negative_ != other.negative_;
  BigInt product = mul_abs(*this, other);
  limbs_ = std::move(product.limbs_);
  negative_ = result_negative;
  return *this;
}

BigInt& BigInt::operator*=(std::uint32_t value) {
  if (value == 0 || is_zero()) {
    limbs_.clear();
    negative_ = false;
    return *this;
  }
  Wide carry = 0;
  for (std::size_t i = 0; i < limbs_.size(); ++i) {
    const Wide current = static_cast<Wide>(limbs_[i]) * value + carry;
    limbs_[i] = static_cast<Limb>(current & 0xffffffffu);
    carry = current >> kLimbBits;
  }
  if (carry != 0) limbs_.push_back(static_cast<Limb>(carry));
  return *this;
}

BigInt& BigInt::operator/=(std::uint32_t value) {
  divmod_small(value);
  return *this;
}

std::uint32_t BigInt::divmod_small(std::uint32_t divisor) {
  if (divisor == 0) throw std::domain_error("BigInt: division by zero");
  if (limbs_.empty()) return 0;
  Wide remainder = 0;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    const Wide current = (remainder << kLimbBits) | limbs_[i];
    limbs_[i] = static_cast<Limb>(current / divisor);
    remainder = current % divisor;
  }
  trim();
  return static_cast<std::uint32_t>(remainder);
}

std::pair<BigInt, BigInt> BigInt::divmod_abs(const BigInt& dividend,
                                             const BigInt& divisor) {
  if (divisor.is_zero()) throw std::domain_error("BigInt: division by zero");
  if (compare_abs(dividend, divisor) < 0) {
    BigInt remainder = dividend;
    remainder.negative_ = false;
    return {BigInt(), remainder};
  }
  if (divisor.limbs_.size() == 1) {
    BigInt quotient = dividend;
    quotient.negative_ = false;
    const Limb remainder =
        quotient.divmod_small(divisor.limbs_.front());
    return {quotient, BigInt(static_cast<unsigned long long>(remainder))};
  }

  const unsigned shift = static_cast<unsigned>(clz(divisor.limbs_.back()));
  std::vector<Limb> u = shift_left_limbs(dividend.limbs_, shift);
  const std::vector<Limb> v = shift_left_limbs(divisor.limbs_, shift);
  const std::size_t n = v.size();
  const std::size_t m = u.size() - n;
  u.push_back(0);

  std::vector<Limb> q(m + 1, 0);
  const Wide v_high = v[n - 1];
  const Wide v_second = v[n - 2];

  for (std::size_t jj = m + 1; jj-- > 0;) {
    const std::size_t j = jj;
    const Wide numerator =
        (static_cast<Wide>(u[j + n]) << kLimbBits) | u[j + n - 1];
    Wide qhat = numerator / v_high;
    Wide rhat = numerator % v_high;
    if (qhat >= kLimbBase) {
      qhat = kLimbBase - 1;
      rhat = numerator - qhat * v_high;
    }
    while (qhat * v_second >
           ((rhat << kLimbBits) | u[j + n - 2])) {
      --qhat;
      rhat += v_high;
      if (rhat >= kLimbBase) break;
    }

    std::int64_t borrow = 0;
    Wide carry = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const Wide product = qhat * v[i] + carry;
      const Wide low = product & 0xffffffffu;
      carry = product >> kLimbBits;
      const std::int64_t difference =
          static_cast<std::int64_t>(u[i + j]) - static_cast<std::int64_t>(low) -
          borrow;
      if (difference < 0) {
        u[i + j] = static_cast<Limb>(difference + kLimbBase);
        borrow = 1;
      } else {
        u[i + j] = static_cast<Limb>(difference);
        borrow = 0;
      }
    }
    const std::int64_t difference =
        static_cast<std::int64_t>(u[j + n]) -
        static_cast<std::int64_t>(carry) - borrow;
    if (difference < 0) {
      u[j + n] = static_cast<Limb>(difference + kLimbBase);
      --qhat;
      Wide add_carry = 0;
      for (std::size_t i = 0; i < n; ++i) {
        const Wide sum = static_cast<Wide>(u[i + j]) + v[i] + add_carry;
        u[i + j] = static_cast<Limb>(sum & 0xffffffffu);
        add_carry = sum >> kLimbBits;
      }
      u[j + n] = static_cast<Limb>(
          static_cast<Wide>(u[j + n]) + add_carry);
    } else {
      u[j + n] = static_cast<Limb>(difference);
    }
    q[j] = static_cast<Limb>(qhat);
  }

  trim_vector(q);
  std::vector<Limb> remainder(u.begin(), u.begin() + n);
  if (shift != 0) remainder = shift_right_limbs(remainder, shift);
  trim_vector(remainder);

  BigInt quotient;
  quotient.limbs_ = std::move(q);
  BigInt rem;
  rem.limbs_ = std::move(remainder);
  return {quotient, rem};
}

std::pair<BigInt, BigInt> BigInt::divmod(const BigInt& dividend,
                                         const BigInt& divisor) {
  if (divisor.is_zero()) throw std::domain_error("BigInt: division by zero");
  auto [quotient, remainder] = divmod_abs(dividend, divisor);
  const bool remainder_negative = dividend.negative_;
  quotient.negative_ =
      (dividend.negative_ != divisor.negative_) && !quotient.limbs_.empty();
  remainder.negative_ =
      remainder_negative && !remainder.limbs_.empty();
  return {std::move(quotient), std::move(remainder)};
}

BigInt& BigInt::operator/=(const BigInt& other) {
  *this = divmod(*this, other).first;
  return *this;
}

BigInt& BigInt::operator%=(const BigInt& other) {
  *this = divmod(*this, other).second;
  return *this;
}

BigInt& BigInt::operator<<=(unsigned bits) {
  if (bits == 0 || is_zero()) return *this;
  limbs_ = shift_left_limbs(limbs_, bits);
  return *this;
}

BigInt& BigInt::operator>>=(unsigned bits) {
  if (bits == 0 || is_zero()) return *this;
  if (negative_) {
    // Arithmetic shift for negative values: floor division by 2^bits.
    BigInt magnitude = abs();
    const BigInt divisor = BigInt(1) << bits;
    auto [quotient, remainder] = divmod_abs(magnitude, divisor);
    if (remainder.is_zero()) {
      quotient.negate();
      *this = std::move(quotient);
      return *this;
    }
    quotient.negate();
    quotient -= BigInt(1);
    *this = std::move(quotient);
    return *this;
  }
  limbs_ = shift_right_limbs(limbs_, bits);
  if (limbs_.empty()) {
      limbs_.clear();
      negative_ = false;
  }
  return *this;
}

BigInt& BigInt::operator++() {
  *this += BigInt(1);
  return *this;
}

BigInt& BigInt::operator--() {
  *this -= BigInt(1);
  return *this;
}

BigInt operator+(const BigInt& lhs, const BigInt& rhs) {
  BigInt result = lhs;
  result += rhs;
  return result;
}

BigInt operator-(const BigInt& lhs, const BigInt& rhs) {
  BigInt result = lhs;
  result -= rhs;
  return result;
}

BigInt operator*(const BigInt& lhs, const BigInt& rhs) {
  BigInt result = lhs;
  result *= rhs;
  return result;
}

BigInt operator/(const BigInt& lhs, const BigInt& rhs) {
  return BigInt::divmod(lhs, rhs).first;
}

BigInt operator%(const BigInt& lhs, const BigInt& rhs) {
  return BigInt::divmod(lhs, rhs).second;
}

BigInt operator<<(const BigInt& value, unsigned bits) {
  BigInt result = value;
  result <<= bits;
  return result;
}

BigInt operator>>(const BigInt& value, unsigned bits) {
  BigInt result = value;
  result >>= bits;
  return result;
}

bool operator==(const BigInt& lhs, const BigInt& rhs) noexcept {
  return lhs.negative_ == rhs.negative_ && lhs.limbs_ == rhs.limbs_;
}

bool operator<(const BigInt& lhs, const BigInt& rhs) noexcept {
  if (lhs.negative_ != rhs.negative_) return lhs.negative_;
  const int cmp = BigInt::compare_abs(lhs, rhs);
  return lhs.negative_ ? cmp > 0 : cmp < 0;
}

BigInt BigInt::gcd(BigInt lhs, BigInt rhs) {
  lhs.negative_ = false;
  rhs.negative_ = false;
  while (!rhs.is_zero()) {
    BigInt remainder = divmod_abs(lhs, rhs).second;
    lhs = std::move(rhs);
    rhs = std::move(remainder);
  }
  return lhs;
}

std::string BigInt::to_string(int base) const {
  if (base < 2 || base > 36) {
    throw std::invalid_argument("BigInt: base must be in [2, 36]");
  }
  if (is_zero()) return "0";
  BigInt magnitude = abs();
  std::string result;
  if (base == 10) {
    constexpr std::uint32_t kChunk = 1000000000u;
    std::vector<std::uint32_t> chunks;
    while (!magnitude.is_zero()) {
      chunks.push_back(magnitude.divmod_small(kChunk));
    }
    result = std::to_string(chunks.back());
    for (std::size_t i = chunks.size() - 1; i-- > 0;) {
      std::string part = std::to_string(chunks[i]);
      result.append(9 - part.size(), '0');
      result += part;
    }
  } else {
    std::string digits;
    constexpr char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    while (!magnitude.is_zero()) {
      const std::uint32_t digit = magnitude.divmod_small(
          static_cast<std::uint32_t>(base));
      digits.push_back(kDigits[digit]);
    }
    result.assign(digits.rbegin(), digits.rend());
  }
  if (negative_) result.insert(result.begin(), '-');
  return result;
}

double BigInt::to_double() const noexcept {
  long double value = 0.0L;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    value = std::ldexp(value, 32) + limbs_[i];
  }
  if (negative_) value = -value;
  return static_cast<double>(value);
}

long double BigInt::to_long_double() const noexcept {
  long double value = 0.0L;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    value = std::ldexp(value, 32) + limbs_[i];
  }
  return negative_ ? -value : value;
}

std::uint32_t BigInt::mod_u32(std::uint32_t modulus) const {
  if (modulus == 0) throw std::domain_error("BigInt: modulus is zero");
  std::uint64_t result = 0;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    result = (result << 32) | limbs_[i];
    result %= modulus;
  }
  return static_cast<std::uint32_t>(result);
}

template <>
long long BigInt::to_integral<long long>() const {
  unsigned long long magnitude = 0;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    magnitude = (magnitude << 32) | limbs_[i];
  }
  if (negative_) {
    if (magnitude > (1ull << 63)) {
      throw std::out_of_range("BigInt does not fit in long long");
    }
    return static_cast<long long>(-static_cast<long long>(magnitude - 1) - 1);
  }
  if (magnitude > static_cast<unsigned long long>(
                      std::numeric_limits<long long>::max())) {
    throw std::out_of_range("BigInt does not fit in long long");
  }
  return static_cast<long long>(magnitude);
}

template <>
unsigned long long BigInt::to_integral<unsigned long long>() const {
  if (negative_) throw std::out_of_range("negative BigInt to unsigned");
  unsigned long long magnitude = 0;
  for (std::size_t i = limbs_.size(); i-- > 0;) {
    magnitude = (magnitude << 32) | limbs_[i];
  }
  return magnitude;
}

std::ostream& operator<<(std::ostream& os, const BigInt& value) {
  return os << value.to_string();
}

std::istream& operator>>(std::istream& is, BigInt& value) {
  std::string text;
  is >> text;
  if (is) value = BigInt(text);
  return is;
}

}  // namespace lattice
