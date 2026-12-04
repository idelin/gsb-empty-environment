#include "bigint.hpp"

#include <algorithm>
#include <cstring>

namespace nvme_dhchap {

namespace {

using u64 = std::uint64_t;
using u128 = __uint128_t;

void trim_limbs(std::vector<u64>& limbs) {
  while (!limbs.empty() && limbs.back() == 0) limbs.pop_back();
}

std::vector<u64> shl_bits(const std::vector<u64>& in, unsigned bits) {
  if (bits == 0 || in.empty()) return in;
  std::vector<u64> out(in.size() + 1, 0);
  u64 carry = 0;
  for (std::size_t i = 0; i < in.size(); ++i) {
    u128 cur = (static_cast<u128>(in[i]) << bits) | carry;
    out[i] = static_cast<u64>(cur);
    carry = static_cast<u64>(cur >> 64);
  }
  out[in.size()] = carry;
  trim_limbs(out);
  return out;
}

std::vector<u64> shr_bits(const std::vector<u64>& in, unsigned bits) {
  if (bits == 0 || in.empty()) return in;
  std::vector<u64> out(in.size(), 0);
  u64 carry = 0;
  for (std::size_t i = in.size(); i-- > 0;) {
    out[i] = (in[i] >> bits) | carry;
    carry = in[i] << (64 - bits);
  }
  trim_limbs(out);
  return out;
}

int cmp_limbs(const std::vector<u64>& a, const std::vector<u64>& b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (std::size_t i = a.size(); i-- > 0;) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

// Compute product qhat * v (v has n limbs) into prod (n+1 limbs).
std::vector<u64> multiply_limb(const std::vector<u64>& v, u64 qhat) {
  std::vector<u64> prod(v.size() + 1, 0);
  u128 carry = 0;
  for (std::size_t i = 0; i < v.size(); ++i) {
    u128 cur = static_cast<u128>(v[i]) * qhat + carry;
    prod[i] = static_cast<u64>(cur);
    carry = cur >> 64;
  }
  prod[v.size()] = static_cast<u64>(carry);
  return prod;
}

// Subtract prod (p limbs) from target[offset .. offset+p-1].
// Returns the borrow (0/1) past the window.
u64 subtract_window(std::vector<u64>& target, std::size_t offset,
                    const std::vector<u64>& prod) {
  u64 borrow = 0;
  for (std::size_t i = 0; i < prod.size(); ++i) {
    const u64 minuend = target[offset + i];
    const u64 result = minuend - prod[i] - borrow;
    const u64 next_borrow =
        (minuend < prod[i]) || (minuend == prod[i] && borrow != 0) ? 1 : 0;
    target[offset + i] = result;
    borrow = next_borrow;
  }
  return borrow;
}

// Add v (n limbs) to target[offset .. offset+n-1], propagating carry into
// target[offset+n].
void add_window(std::vector<u64>& target, std::size_t offset,
                const std::vector<u64>& v) {
  u64 carry = 0;
  for (std::size_t i = 0; i < v.size(); ++i) {
    u128 cur = static_cast<u128>(target[offset + i]) + v[i] + carry;
    target[offset + i] = static_cast<u64>(cur);
    carry = static_cast<u64>(cur >> 64);
  }
  u128 cur = static_cast<u128>(target[offset + v.size()]) + carry;
  target[offset + v.size()] = static_cast<u64>(cur);
}

// Schoolbook division a / b.  Little-endian limb vectors.  Produces trimmed
// quotient and remainder.  Implements Knuth Algorithm D with normalization.
void divmod_limbs(const std::vector<u64>& a, const std::vector<u64>& b,
                  std::vector<u64>& quotient, std::vector<u64>& remainder) {
  std::vector<u64> u = a;
  std::vector<u64> v = b;
  trim_limbs(u);
  trim_limbs(v);
  if (v.empty()) {
    quotient = {0};
    remainder = u;
    return;
  }
  if (cmp_limbs(u, v) < 0) {
    quotient = {0};
    remainder = u;
    return;
  }

  // Single-limb divisor: direct 128-bit division per limb.
  if (v.size() == 1) {
    quotient.assign(u.size(), 0);
    u64 rem = 0;
    for (std::size_t i = u.size(); i-- > 0;) {
      u128 cur = (static_cast<u128>(rem) << 64) | u[i];
      quotient[i] = static_cast<u64>(cur / v[0]);
      rem = static_cast<u64>(cur % v[0]);
    }
    trim_limbs(quotient);
    remainder = {rem};
    trim_limbs(remainder);
    return;
  }

  // Normalize the divisor (and dividend) so the top divisor limb has its
  // most-significant bit set; the estimate then fits one limb.
  unsigned shift = static_cast<unsigned>(__builtin_clzll(v.back()));
  std::vector<u64> vn = shl_bits(v, shift);
  std::vector<u64> un = shl_bits(u, shift);
  const std::size_t n = vn.size();
  un.push_back(0); // sentinel so the top window limb is addressable
  const std::size_t window_count = un.size() - n; // quotient limb count
  quotient.assign(window_count, 0);

  for (std::size_t j = window_count; j-- > 0;) {
    u128 top_pair = (static_cast<u128>(un[j + n]) << 64) | un[j + n - 1];
    u64 qhat;
    if (un[j + n] > vn.back() ||
        top_pair >= (static_cast<u128>(vn.back()) << 64)) {
      qhat = UINT64_MAX;
    } else {
      qhat = static_cast<u64>(top_pair / vn.back());
    }

    std::vector<u64> prod = multiply_limb(vn, qhat);
    u64 borrow = subtract_window(un, j, prod);
    // The top-limb estimate for a normalized divisor is at most one too
    // large.  On underflow, decrement the digit and add the divisor back;
    // the add-back restores the window to the correct remainder for the
    // decremented digit (do NOT subtract the product again).
    if (borrow != 0) {
      --qhat;
      add_window(un, j, vn);
    }
    quotient[j] = qhat;
  }

  trim_limbs(quotient);
  // Remainder is the low n normalized limbs, de-normalized by the shift.
  std::vector<u64> rnorm(un.begin(), un.begin() + n);
  remainder = shr_bits(rnorm, shift);
  trim_limbs(remainder);
}

} // namespace

BigInt::BigInt(std::uint64_t value) {
  if (value != 0) limbs_.push_back(value);
}

BigInt BigInt::from_bytes_be(const std::uint8_t* data, std::size_t length) {
  BigInt result;
  if (length == 0) return result;
  // Left-pad the big-endian byte string to a multiple of 8 so every limb
  // is a full 64-bit block; block 0 is the most significant (top) limb.
  const std::size_t pad = (8 - length % 8) % 8;
  std::vector<std::uint8_t> padded(length + pad, 0);
  std::copy(data, data + length, padded.begin() + pad);
  const std::size_t limb_count = padded.size() / 8;
  result.limbs_.resize(limb_count);
  for (std::size_t i = 0; i < limb_count; ++i) {
    // LE limb i reads the block at offset (limb_count-1-i)*8.
    const std::uint8_t* p = padded.data() + (limb_count - 1 - i) * 8;
    u64 limb = 0;
    for (int k = 0; k < 8; ++k) limb = (limb << 8) | p[k];
    result.limbs_[i] = limb;
  }
  trim_limbs(result.limbs_);
  return result;
}

BigInt BigInt::from_hex(const std::string& hex) {
  std::string h = hex;
  if (h.size() >= 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) {
    h.erase(0, 2);
  }
  if (h.size() % 2 != 0) h.insert(h.begin(), '0');
  std::vector<std::uint8_t> bytes(h.size() / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    int hi = nibble(h[2 * i]);
    int lo = nibble(h[2 * i + 1]);
    if (hi < 0 || lo < 0) return BigInt();
    bytes[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return from_bytes_be(bytes.data(), bytes.size());
}

std::vector<std::uint8_t> BigInt::to_bytes_be(std::size_t fixed_length) const {
  std::vector<std::uint8_t> minimal;
  if (limbs_.empty()) {
    minimal.push_back(0);
  } else {
    for (std::size_t i = limbs_.size(); i-- > 0;) {
      for (int k = 7; k >= 0; --k) {
        std::uint8_t byte = static_cast<std::uint8_t>(limbs_[i] >> (8 * k));
        if (!minimal.empty() || byte != 0) minimal.push_back(byte);
      }
    }
    if (minimal.empty()) minimal.push_back(0);
  }
  if (fixed_length == 0 || fixed_length <= minimal.size()) return minimal;
  std::vector<std::uint8_t> padded(fixed_length, 0);
  std::copy(minimal.begin(), minimal.end(),
            padded.begin() + (fixed_length - minimal.size()));
  return padded;
}

std::string BigInt::to_hex() const {
  static const char* digits = "0123456789abcdef";
  std::vector<std::uint8_t> bytes = to_bytes_be();
  std::string out;
  out.reserve(bytes.size() * 2);
  for (std::uint8_t b : bytes) {
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 0x0f]);
  }
  return out;
}

std::size_t BigInt::bit_length() const {
  if (limbs_.empty()) return 0;
  u64 top = limbs_.back();
  return (limbs_.size() - 1) * 64 +
         static_cast<std::size_t>(64 - __builtin_clzll(top));
}

bool BigInt::bit(std::size_t index) const {
  std::size_t limb = index / 64;
  unsigned bit_index = static_cast<unsigned>(index % 64);
  if (limb >= limbs_.size()) return false;
  return (limbs_[limb] >> bit_index) & 1ULL;
}

int BigInt::compare_to(const BigInt& other) const {
  return cmp_limbs(limbs_, other.limbs_);
}

BigInt BigInt::operator+(const BigInt& other) const {
  BigInt result;
  result.limbs_.resize(std::max(limbs_.size(), other.limbs_.size()), 0);
  u64 carry = 0;
  for (std::size_t i = 0; i < result.limbs_.size(); ++i) {
    u64 a = i < limbs_.size() ? limbs_[i] : 0;
    u64 b = i < other.limbs_.size() ? other.limbs_[i] : 0;
    u128 cur = static_cast<u128>(a) + b + carry;
    result.limbs_[i] = static_cast<u64>(cur);
    carry = static_cast<u64>(cur >> 64);
  }
  if (carry != 0) result.limbs_.push_back(carry);
  trim_limbs(result.limbs_);
  return result;
}

BigInt BigInt::operator-(const BigInt& other) const {
  // Requires *this >= other.
  BigInt result;
  result.limbs_.resize(limbs_.size(), 0);
  u64 borrow = 0;
  for (std::size_t i = 0; i < limbs_.size(); ++i) {
    u64 b = i < other.limbs_.size() ? other.limbs_[i] : 0;
    u64 sub = b + borrow;
    u64 next_borrow = (limbs_[i] < sub) ? 1 : 0;
    result.limbs_[i] = limbs_[i] - sub;
    borrow = next_borrow;
  }
  trim_limbs(result.limbs_);
  return result;
}

BigInt BigInt::operator*(const BigInt& other) const {
  if (limbs_.empty() || other.limbs_.empty()) return BigInt();
  BigInt result;
  result.limbs_.assign(limbs_.size() + other.limbs_.size(), 0);
  for (std::size_t i = 0; i < limbs_.size(); ++i) {
    u128 carry = 0;
    for (std::size_t j = 0; j < other.limbs_.size(); ++j) {
      u128 cur = static_cast<u128>(result.limbs_[i + j]) +
                 static_cast<u128>(limbs_[i]) * other.limbs_[j] + carry;
      result.limbs_[i + j] = static_cast<u64>(cur);
      carry = cur >> 64;
    }
    result.limbs_[i + other.limbs_.size()] = static_cast<u64>(carry);
  }
  trim_limbs(result.limbs_);
  return result;
}

BigInt BigInt::modulo(const BigInt& modulus) const {
  BigInt q, r;
  divmod_limbs(limbs_, modulus.limbs_, q.limbs_, r.limbs_);
  return r;
}

BigInt BigInt::pow_mod(const BigInt& base, const BigInt& exponent,
                       const BigInt& modulus) {
  if (modulus == BigInt(1)) return BigInt(0);
  BigInt result(1);
  BigInt b = base.modulo(modulus);
  BigInt e = exponent;
  while (!e.is_zero()) {
    if (e.bit(0)) result = (result * b).modulo(modulus);
    b = (b * b).modulo(modulus);
    e = BigInt(shr_bits(e.limbs_, 1));
  }
  return result;
}

bool BigInt::is_probable_prime() const {
  if (limbs_.empty() || *this < BigInt(2)) return false;
  static const u64 witnesses[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
  for (u64 w : witnesses) {
    BigInt wb(w);
    if (*this == wb) return true;
    // Miller-Rabin with this witness.
    BigInt n_minus_one = *this - BigInt(1);
    unsigned s = 0;
    BigInt d = n_minus_one;
    while ((d.limbs_[0] & 1ULL) == 0) {
      d = BigInt(shr_bits(d.limbs_, 1));
      ++s;
    }
    BigInt x = pow_mod(wb, d, *this);
    if (x == BigInt(1) || x == n_minus_one) continue;
    bool passed = false;
    BigInt y = x;
    for (unsigned r = 1; r < s; ++r) {
      y = (y * y).modulo(*this);
      if (y == n_minus_one) {
        passed = true;
        break;
      }
      if (y == BigInt(1)) return false;
    }
    if (!passed) return false;
  }
  return true;
}

} // namespace nvme_dhchap
