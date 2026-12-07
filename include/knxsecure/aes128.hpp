#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "knxsecure/types.hpp"

namespace knxsecure {

/// Self-contained AES-128 implementation (FIPS-197).
///
/// The class is deliberately small and allocation-free so it can be used on
/// embedded KNX hosts.  CCM only needs block encryption, but decryption is
/// implemented as well so the primitive can be validated and reused.
class Aes128 {
public:
    Aes128() = default;
    explicit Aes128(const Key& key);

    void setKey(const Key& key);
    const Key& key() const { return key_; }

    void encryptBlock(const std::uint8_t in[kAesBlockSize],
                      std::uint8_t out[kAesBlockSize]) const;
    void decryptBlock(const std::uint8_t in[kAesBlockSize],
                      std::uint8_t out[kAesBlockSize]) const;

    void encryptBlock(const std::array<std::uint8_t, 16>& in,
                      std::array<std::uint8_t, 16>& out) const;
    void decryptBlock(const std::array<std::uint8_t, 16>& in,
                      std::array<std::uint8_t, 16>& out) const;

private:
    void expandKey();
    void addRoundKey(std::uint8_t state[16], std::uint8_t round) const;

    Key key_{};
    std::array<std::uint8_t, 176> roundKeys_{};
};

}  // namespace knxsecure
