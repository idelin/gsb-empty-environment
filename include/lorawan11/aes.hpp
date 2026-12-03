// Zero-dependency AES-128 block cipher and RFC 4493 AES-CMAC.
#pragma once

#include "lorawan11/types.hpp"

namespace lorawan11 {

// FIPS-197 AES-128 encryption. Only the forward (encryption) primitive is
// needed because LoRaWAN MICs and key derivation use AES-CMAC / AES-ECB
// encryption only.
class Aes128 {
public:
    explicit Aes128(const Key128& key);

    // Encrypt one 16-byte block. `in` and `out` may alias.
    void encryptBlock(const uint8_t in[16], uint8_t out[16]) const;

    Key128 encryptBlock(const Key128& block) const {
        Key128 out{};
        encryptBlock(block.data(), out.data());
        return out;
    }

private:
    uint8_t round_keys_[176];  // 11 round keys of 16 octets
};

// RFC 4493 AES-CMAC of an arbitrary-length message. Writes the full 16-byte
// MAC; LoRaWAN callers truncate to the first 2 or 4 octets.
void aesCmac(const Key128& key, const uint8_t* message, std::size_t length,
             uint8_t mac[16]);

void aesCmac(const Key128& key, ByteView message, uint8_t mac[16]);

// AES-128-ECB encrypt of a single 16-byte block (used by LoRaWAN key
// derivation, which is a single block encryption rather than CMAC).
Key128 aesEcbEncryptBlock(const Key128& key, const uint8_t block[16]);

}  // namespace lorawan11
