#pragma once

#include "bissca/common.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace bissca {

// Minimal unsigned arbitrary-precision integer used for RSA-2048.
// Limbs are uint64_t in little-endian order (limb 0 = least significant);
// arithmetic uses __uint128_t for products. Only the operations required by
// RSA-OAEP are implemented: BE byte/hex conversion, compare, add, subtract
// (assuming ordered operands), multiply, remainder/division and modPow.
class BigInt {
public:
    BigInt() = default;

    static BigInt fromBytesBe(const uint8_t* p, size_t n);
    static BigInt fromBytesBe(const Bytes& b) { return fromBytesBe(b.data(), b.size()); }
    static BigInt fromHex(const std::string& hex);
    static BigInt fromLimbs(std::vector<uint64_t> limbs);

    // Fixed-width big-endian encoding. fixedLength==0 emits limb-aligned bytes.
    Bytes toBytesBe(size_t fixedLength = 0) const;
    std::string toHex() const;

    bool isZero() const { return limbs_.empty(); }
    size_t bitLength() const;
    bool bit(size_t index) const;
    int compareTo(const BigInt& other) const;

    BigInt operator+(const BigInt& other) const;
    BigInt operator-(const BigInt& other) const; // requires *this >= other
    BigInt operator*(const BigInt& other) const;
    BigInt mod(const BigInt& modulus) const;

    static BigInt modPow(BigInt base, const BigInt& exponent, const BigInt& modulus);

    const std::vector<uint64_t>& limbs() const { return limbs_; }

private:
    explicit BigInt(std::vector<uint64_t> limbs);
    void trim();

    std::vector<uint64_t> limbs_;
};

// RSA key material. e is conventionally 65537.
struct RsaPublicKey {
    BigInt n;
    uint64_t e = 65537;

    size_t byteSize() const { return (n.bitLength() + 7) / 8; }
};

struct RsaPrivateKey {
    BigInt n;
    BigInt d;
    uint64_t e = 65537;

    size_t byteSize() const { return (n.bitLength() + 7) / 8; }
};

RsaPublicKey rsaPublicKeyFromHex(const std::string& nHex, uint64_t e = 65537);
RsaPrivateKey rsaPrivateKeyFromHex(const std::string& nHex, const std::string& dHex,
                                   uint64_t e = 65537);

} // namespace bissca
