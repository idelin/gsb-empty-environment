#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace uwb_sts {

constexpr std::size_t kAes128KeySize = 16;
constexpr std::size_t kAes128BlockSize = 16;

using Aes128Key = std::array<std::uint8_t, kAes128KeySize>;
using AesBlock = std::array<std::uint8_t, kAes128BlockSize>;

// Minimal FIPS-197 AES-128 block cipher (encryption only).
// The STS DRBG only needs the forward cipher, so no decryption path is built.
class Aes128 {
public:
    explicit Aes128(const Aes128Key& key);

    AesBlock encryptBlock(const AesBlock& block) const;
    AesBlock encryptBlock(const std::uint8_t* block) const;

private:
    std::array<std::uint8_t, 176> round_keys_{};
};

// Constant-time byte comparison. Lengths must be equal for a meaningful result;
// callers compare lengths first (length leakage is not sensitive here).
bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs, std::size_t length);
bool constantTimeEqual(const std::vector<std::uint8_t>& lhs,
                       const std::vector<std::uint8_t>& rhs);

} // namespace uwb_sts
