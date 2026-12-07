#include "bissca/bigint.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace bissca {

namespace {

using u128 = __uint128_t;

void trimLimbs(std::vector<uint64_t>& v) {
    while (!v.empty() && v.back() == 0) v.pop_back();
}

// Shift a limb vector left by `bits` (0..63), returning a canonical vector.
std::vector<uint64_t> shiftLeftLimbs(const std::vector<uint64_t>& in, unsigned bits) {
    if (bits == 0 || in.empty()) return in;
    std::vector<uint64_t> out(in.size() + 1, 0);
    uint64_t carry = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        u128 cur = (static_cast<u128>(in[i]) << bits) | carry;
        out[i] = static_cast<uint64_t>(cur);
        carry = static_cast<uint64_t>(cur >> 64);
    }
    out[in.size()] = carry;
    trimLimbs(out);
    return out;
}

uint64_t hexNibble(char c) {
    if (c >= '0' && c <= '9') return static_cast<uint64_t>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<uint64_t>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<uint64_t>(c - 'A' + 10);
    throwError(ErrorCode::InvalidArgument, "bad hex digit in BigInt");
    return 0;
}

std::string limbToHex(uint64_t v) {
    static const char d[] = "0123456789abcdef";
    char buf[16];
    for (int i = 15; i >= 0; --i) {
        buf[i] = d[v & 0xF];
        v >>= 4;
    }
    return std::string(buf, 16);
}

// Schoolbook long division (Knuth Algorithm D style) over base 2^64 limbs.
// The quotient digit is estimated from the top two divisor limbs and then
// verified/corrected against the full m+1-limb window, which keeps the
// correction path simple and obviously bounded. Returns quotient; remainder
// is written to *rem.
BigInt divideMod(const BigInt& a, const BigInt& b, BigInt* rem) {
    if (b.isZero()) throwError(ErrorCode::InvalidArgument, "BigInt division by zero");
    if (a.compareTo(b) < 0) {
        if (rem) *rem = a;
        return BigInt();
    }

    unsigned shift = static_cast<unsigned>(__builtin_clzll(b.limbs().back()));
    std::vector<uint64_t> u = shiftLeftLimbs(a.limbs(), shift);
    std::vector<uint64_t> v = shiftLeftLimbs(b.limbs(), shift);
    size_t m = v.size();
    size_t n = u.size() - 1;
    std::vector<uint64_t> q(n - m + 1, 0);

    auto productWindow = [&](uint64_t qhat) {
        std::vector<uint64_t> prod(m + 1, 0);
        u128 carry = 0;
        for (size_t k = 0; k < m; ++k) {
            u128 cur = static_cast<u128>(qhat) * v[k] + carry;
            prod[k] = static_cast<uint64_t>(cur);
            carry = cur >> 64;
        }
        prod[m] = static_cast<uint64_t>(carry);
        return prod;
    };

    auto windowLessThan = [&](size_t j, const std::vector<uint64_t>& prod) {
        for (size_t k = m + 1; k-- > 0;) {
            uint64_t w = u[j + k];
            if (w != prod[k]) return w < prod[k];
        }
        return false;
    };

    for (size_t j = n - m;; --j) {
        uint64_t qhat;
        if (u[j + m] == v[m - 1]) {
            qhat = UINT64_MAX;
        } else {
            u128 numerator = (static_cast<u128>(u[j + m]) << 64) | u[j + m - 1];
            u128 estimate = numerator / v[m - 1];
            qhat = (estimate >= static_cast<u128>(UINT64_MAX)) ? UINT64_MAX
                                                                : static_cast<uint64_t>(estimate);
        }

        std::vector<uint64_t> prod = productWindow(qhat);
        while (qhat > 0 && windowLessThan(j, prod)) {
            --qhat;
            prod = productWindow(qhat);
        }

        // Subtract prod (m+1 limbs) from window u[j..j+m]; it is guaranteed <=.
        int borrow = 0;
        for (size_t k = 0; k <= m; ++k) {
            uint64_t t1 = u[j + k] - prod[k];
            int b1 = (u[j + k] < prod[k]) ? 1 : 0;
            uint64_t t2 = t1 - static_cast<uint64_t>(borrow);
            int b2 = (t1 < static_cast<uint64_t>(borrow)) ? 1 : 0;
            u[j + k] = t2;
            borrow = b1 | b2;
        }
        q[j] = qhat;

        if (j == 0) break;
    }

    // Denormalize remainder: low m limbs of u, shifted right by `shift`.
    std::vector<uint64_t> remLimbs(m, 0);
    for (size_t i = 0; i < m; ++i) remLimbs[i] = u[i];
    if (shift != 0) {
        uint64_t highBits = 0;
        uint64_t mask = (shift == 64) ? UINT64_MAX : ((1ULL << shift) - 1);
        for (size_t i = m; i-- > 0;) {
            uint64_t cur = remLimbs[i];
            remLimbs[i] = (cur >> shift) | (highBits << (64 - shift));
            highBits = cur & mask;
        }
    }
    trimLimbs(remLimbs);

    trimLimbs(q);
    if (rem) *rem = BigInt::fromLimbs(std::move(remLimbs));
    return BigInt::fromLimbs(std::move(q));
}

} // namespace

void BigInt::trim() {
    trimLimbs(limbs_);
}

BigInt BigInt::fromLimbs(std::vector<uint64_t> limbs) {
    BigInt result;
    result.limbs_ = std::move(limbs);
    result.trim();
    return result;
}

BigInt BigInt::fromBytesBe(const uint8_t* p, size_t n) {
    BigInt result;
    result.limbs_.reserve((n + 7) / 8);
    size_t end = n;
    while (end > 0) {
        size_t start = (end >= 8) ? end - 8 : 0;
        uint64_t value = 0;
        for (size_t i = start; i < end; ++i) {
            value = (value << 8) | p[i];
        }
        result.limbs_.push_back(value);
        end = start;
    }
    result.trim();
    return result;
}

BigInt BigInt::fromHex(const std::string& hex) {
    if (hex.empty()) return BigInt();
    BigInt result;
    // Parse in 16-hex-digit (64-bit) chunks from the right.
    size_t end = hex.size();
    while (end > 0) {
        size_t start = (end >= 16) ? end - 16 : 0;
        uint64_t value = 0;
        for (size_t i = start; i < end; ++i) {
            value = (value << 4) | hexNibble(hex[i]);
        }
        result.limbs_.push_back(value);
        end = start;
    }
    result.trim();
    return result;
}

Bytes BigInt::toBytesBe(size_t fixedLength) const {
    if (limbs_.empty()) {
        return Bytes(fixedLength, 0);
    }

    // Minimal big-endian representation: full lower limbs plus only the
    // significant bytes of the top limb.
    Bytes minimal;
    minimal.reserve(limbs_.size() * 8);
    uint64_t top = limbs_.back();
    unsigned topBytes = static_cast<unsigned>((bitLength() + 7) / 8 -
                                             (limbs_.size() - 1) * 8);
    for (unsigned b = topBytes; b > 0; --b) {
        minimal.push_back(static_cast<uint8_t>((top >> (8 * (b - 1))) & 0xFF));
    }
    for (size_t i = limbs_.size() - 1; i-- > 0;) {
        uint64_t limb = limbs_[i];
        for (int b = 7; b >= 0; --b) {
            minimal.push_back(static_cast<uint8_t>((limb >> (8 * b)) & 0xFF));
        }
    }

    if (fixedLength == 0) return minimal;
    if (fixedLength < minimal.size()) {
        throwError(ErrorCode::InvalidArgument, "BigInt does not fit fixed byte width");
    }
    Bytes out(fixedLength, 0);
    std::memcpy(out.data() + (fixedLength - minimal.size()), minimal.data(),
                minimal.size());
    return out;
}

std::string BigInt::toHex() const {
    if (limbs_.empty()) return "0";
    std::string out = limbToHex(limbs_.back());
    // Strip leading zeros from the top limb's 16-char rendering.
    size_t firstNonZero = out.find_first_not_of('0');
    if (firstNonZero != std::string::npos) out.erase(0, firstNonZero);
    for (size_t i = limbs_.size() - 1; i-- > 0;) {
        out += limbToHex(limbs_[i]);
    }
    return out;
}

size_t BigInt::bitLength() const {
    if (limbs_.empty()) return 0;
    uint64_t top = limbs_.back();
    unsigned bits = 64 - static_cast<unsigned>(__builtin_clzll(top));
    return (limbs_.size() - 1) * 64 + bits;
}

bool BigInt::bit(size_t index) const {
    size_t limb = index / 64;
    unsigned bit = static_cast<unsigned>(index % 64);
    if (limb >= limbs_.size()) return false;
    return ((limbs_[limb] >> bit) & 1ULL) != 0;
}

int BigInt::compareTo(const BigInt& other) const {
    if (limbs_.size() != other.limbs_.size()) {
        return limbs_.size() < other.limbs_.size() ? -1 : 1;
    }
    for (size_t i = limbs_.size(); i-- > 0;) {
        if (limbs_[i] != other.limbs_[i]) {
            return limbs_[i] < other.limbs_[i] ? -1 : 1;
        }
    }
    return 0;
}

BigInt BigInt::operator+(const BigInt& other) const {
    BigInt result;
    result.limbs_.resize(std::max(limbs_.size(), other.limbs_.size()) + 1, 0);
    u128 carry = 0;
    for (size_t i = 0; i < result.limbs_.size(); ++i) {
        u128 sum = carry;
        if (i < limbs_.size()) sum += limbs_[i];
        if (i < other.limbs_.size()) sum += other.limbs_[i];
        result.limbs_[i] = static_cast<uint64_t>(sum);
        carry = sum >> 64;
    }
    result.trim();
    return result;
}

BigInt BigInt::operator-(const BigInt& other) const {
    if (compareTo(other) < 0) {
        throwError(ErrorCode::InvalidArgument, "BigInt subtraction underflow");
    }
    BigInt result;
    result.limbs_.resize(limbs_.size(), 0);
    int borrow = 0;
    for (size_t i = 0; i < limbs_.size(); ++i) {
        uint64_t sub = (i < other.limbs_.size()) ? other.limbs_[i] : 0;
        uint64_t t1 = limbs_[i] - sub;
        int b1 = (limbs_[i] < sub) ? 1 : 0;
        uint64_t t2 = t1 - static_cast<uint64_t>(borrow);
        int b2 = (t1 < static_cast<uint64_t>(borrow)) ? 1 : 0;
        result.limbs_[i] = t2;
        borrow = b1 | b2;
    }
    result.trim();
    return result;
}

BigInt BigInt::operator*(const BigInt& other) const {
    if (isZero() || other.isZero()) return BigInt();
    BigInt result;
    result.limbs_.assign(limbs_.size() + other.limbs_.size(), 0);
    for (size_t i = 0; i < limbs_.size(); ++i) {
        u128 carry = 0;
        for (size_t j = 0; j < other.limbs_.size(); ++j) {
            u128 cur = static_cast<u128>(result.limbs_[i + j]) +
                       static_cast<u128>(limbs_[i]) * other.limbs_[j] + carry;
            result.limbs_[i + j] = static_cast<uint64_t>(cur);
            carry = cur >> 64;
        }
        result.limbs_[i + other.limbs_.size()] = static_cast<uint64_t>(carry);
    }
    result.trim();
    return result;
}

BigInt BigInt::mod(const BigInt& modulus) const {
    BigInt remainder;
    divideMod(*this, modulus, &remainder);
    return remainder;
}

BigInt BigInt::modPow(BigInt base, const BigInt& exponent, const BigInt& modulus) {
    if (modulus.isZero()) throwError(ErrorCode::InvalidArgument, "modPow modulus zero");
    base = base.mod(modulus);
    BigInt result = BigInt::fromBytesBe(reinterpret_cast<const uint8_t*>("\x01"), 1);
    size_t bits = exponent.bitLength();
    for (size_t i = bits; i-- > 0;) {
        result = (result * result).mod(modulus);
        if (exponent.bit(i)) {
            result = (result * base).mod(modulus);
        }
    }
    return result;
}

RsaPublicKey rsaPublicKeyFromHex(const std::string& nHex, uint64_t e) {
    RsaPublicKey key;
    key.n = BigInt::fromHex(nHex);
    key.e = e;
    if (key.n.bitLength() != 2048) {
        throwError(ErrorCode::InvalidArgument, "RSA modulus must be 2048 bits");
    }
    return key;
}

RsaPrivateKey rsaPrivateKeyFromHex(const std::string& nHex, const std::string& dHex,
                                   uint64_t e) {
    RsaPrivateKey key;
    key.n = BigInt::fromHex(nHex);
    key.d = BigInt::fromHex(dHex);
    key.e = e;
    if (key.n.bitLength() != 2048) {
        throwError(ErrorCode::InvalidArgument, "RSA modulus must be 2048 bits");
    }
    return key;
}

} // namespace bissca
