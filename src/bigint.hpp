#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nvme_dhchap {

// Minimal unsigned arbitrary-precision integer used for FFDHE modular
// exponentiation.  Limbs are stored least-significant first in uint64_t.
// Only the operations required by DH (parse/serialize, compare, add,
// subtract, multiply, modulo, modular exponentiation) are implemented.
class BigInt {
public:
  BigInt() = default;
  explicit BigInt(std::uint64_t value);

  static BigInt from_bytes_be(const std::uint8_t* data, std::size_t length);
  static BigInt from_hex(const std::string& hex);

  // Big-endian serialization.  If fixed_length > 0 the output is left padded
  // (or truncated only if it does not fit, which callers avoid).
  std::vector<std::uint8_t> to_bytes_be(std::size_t fixed_length = 0) const;
  std::string to_hex() const;

  bool is_zero() const { return limbs_.empty(); }
  std::size_t bit_length() const;
  bool bit(std::size_t index) const;

  int compare_to(const BigInt& other) const; // -1, 0, 1
  bool operator==(const BigInt& other) const { return compare_to(other) == 0; }
  bool operator!=(const BigInt& other) const { return compare_to(other) != 0; }
  bool operator<(const BigInt& other) const { return compare_to(other) < 0; }
  bool operator>(const BigInt& other) const { return compare_to(other) > 0; }
  bool operator<=(const BigInt& other) const { return compare_to(other) <= 0; }
  bool operator>=(const BigInt& other) const { return compare_to(other) >= 0; }

  BigInt operator+(const BigInt& other) const;
  // Requires *this >= other.
  BigInt operator-(const BigInt& other) const;
  BigInt operator*(const BigInt& other) const;
  BigInt modulo(const BigInt& modulus) const;

  // Binary modular exponentiation: this^exponent mod modulus.
  static BigInt pow_mod(const BigInt& base, const BigInt& exponent,
                        const BigInt& modulus);

  // Miller-Rabin primality test with a fixed witness set (used by tests to
  // sanity-check embedded group parameters).
  bool is_probable_prime() const;

private:
  explicit BigInt(std::vector<std::uint64_t> limbs) : limbs_(std::move(limbs)) {}
  void trim();

  std::vector<std::uint64_t> limbs_;
};

} // namespace nvme_dhchap
