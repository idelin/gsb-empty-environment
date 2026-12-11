#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

class BigUint {
public:
  static constexpr uint32_t kBase = 1'000'000'000U;

  BigUint() : limbs_(1, 0) {}

  explicit BigUint(uint64_t value) {
    if (value == 0) {
      limbs_.push_back(0);
      return;
    }
    while (value != 0) {
      limbs_.push_back(static_cast<uint32_t>(value % kBase));
      value /= kBase;
    }
  }

  static BigUint fromDecimal(const std::string& text) {
    BigUint result;
    result.limbs_.clear();
    for (size_t i = text.size(); i > 0; i -= std::min<size_t>(9, i)) {
      size_t begin = i >= 9 ? i - 9 : 0;
      uint32_t limb = 0;
      for (size_t j = begin; j < i; ++j) {
        limb = limb * 10 + static_cast<uint32_t>(text[j] - '0');
      }
      result.limbs_.push_back(limb);
    }
    result.normalize();
    return result;
  }

  bool isZero() const { return limbs_.size() == 1 && limbs_[0] == 0; }

  std::string decimal() const {
    if (isZero()) return "0";
    std::string result;
    result.reserve(limbs_.size() * 9 + 1);
    result += std::to_string(limbs_.back());
    for (size_t i = limbs_.size() - 1; i-- > 0;) {
      std::string part = std::to_string(limbs_[i]);
      result.append(9 - part.size(), '0');
      result += part;
    }
    return result;
  }

  void multiply(uint32_t factor) {
    if (factor == 0 || isZero()) {
      limbs_.assign(1, 0);
      return;
    }
    uint64_t carry = 0;
    for (uint32_t& limb : limbs_) {
      uint64_t cur = static_cast<uint64_t>(limb) * factor + carry;
      limb = static_cast<uint32_t>(cur % kBase);
      carry = cur / kBase;
    }
    while (carry != 0) {
      limbs_.push_back(static_cast<uint32_t>(carry % kBase));
      carry /= kBase;
    }
  }

  BigUint& multiplyAssign(const BigUint& other) {
    if (isZero() || other.isZero()) {
      limbs_.assign(1, 0);
      return *this;
    }
    std::vector<uint32_t> result(limbs_.size() + other.limbs_.size(), 0);
    for (size_t i = 0; i < limbs_.size(); ++i) {
      uint64_t carry = 0;
      for (size_t j = 0; j < other.limbs_.size(); ++j) {
        uint64_t current =
            static_cast<uint64_t>(limbs_[i]) * other.limbs_[j] +
            result[i + j] + carry;
        result[i + j] = static_cast<uint32_t>(current % kBase);
        carry = current / kBase;
      }
      result[i + other.limbs_.size()] = static_cast<uint32_t>(carry);
    }
    limbs_.clear();
    for (uint32_t limb : result) limbs_.push_back(limb);
    normalize();
    return *this;
  }

  BigUint operator*(const BigUint& other) const {
    BigUint result = *this;
    result.multiplyAssign(other);
    return result;
  }

  BigUint& operator*=(const BigUint& other) { return multiplyAssign(other); }

  BigUint& operator+=(const BigUint& other) {
    if (isZero()) {
      *this = other;
      return *this;
    }
    if (other.isZero()) return *this;
    if (limbs_.size() < other.limbs_.size()) {
      limbs_.resize(other.limbs_.size(), 0);
    }
    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < limbs_.size(); ++i) {
      std::uint64_t sum = static_cast<std::uint64_t>(limbs_[i]) + carry;
      if (i < other.limbs_.size()) {
        sum += other.limbs_[i];
      }
      limbs_[i] = static_cast<std::uint32_t>(sum % kBase);
      carry = sum / kBase;
    }
    if (carry != 0) limbs_.push_back(static_cast<std::uint32_t>(carry));
    return *this;
  }

  BigUint operator+(const BigUint& other) const {
    BigUint result = *this;
    result += other;
    return result;
  }

  static BigUint factorial(uint32_t n) {
    BigUint result(1);
    for (uint32_t i = 2; i <= n; ++i) result.multiply(i);
    return result;
  }

  static BigUint power(BigUint base, uint32_t exponent) {
    BigUint result(1);
    while (exponent != 0) {
      if ((exponent & 1U) != 0) result.multiplyAssign(base);
      exponent >>= 1;
      if (exponent != 0) base.multiplyAssign(base);
    }
    return result;
  }

  bool operator==(const BigUint& other) const { return limbs_ == other.limbs_; }

private:
  std::vector<uint32_t> limbs_;

  void normalize() {
    while (limbs_.size() > 1 && limbs_.back() == 0) limbs_.pop_back();
  }
};

}  // namespace gsb
