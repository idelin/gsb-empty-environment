#pragma once

#include "ptp_security/byte_io.hpp"

namespace ptpsec {

class Aes128 {
public:
    explicit Aes128(const ByteVector& key);

    void encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const;

private:
    std::uint8_t round_keys_[176];
};

// Computes AES-128-GMAC. The standard 96-bit IV is recommended; other IV
// lengths are accepted using the GCM IV construction.
ByteVector aes128Gmac(const ByteVector& key, const ByteVector& iv,
                      const ByteVector& message, std::size_t tag_length = 16);

bool verifyAes128Gmac(const ByteVector& key, const ByteVector& iv,
                      const ByteVector& message, const ByteVector& tag);

} // namespace ptpsec
