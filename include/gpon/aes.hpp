#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gpon/secure.hpp"

namespace gponsec {

// FIPS-197 AES forward cipher (encryption only; GPON uses AES-CTR, which
// invokes the AES forward cipher to generate the keystream for both
// encryption and decryption). Supports 128/192/256-bit keys.
class Aes {
public:
    Aes() = default;
    explicit Aes(const Key128& key) { setKey128(key); }
    Aes(const uint8_t* key, size_t keyLength) { setKey(key, keyLength); }

    Aes(const Aes&) = default;
    Aes& operator=(const Aes&) = default;

    ~Aes() { zeroize(); }

    // keyLength must be 16, 24 or 32 bytes.
    void setKey(const uint8_t* key, size_t keyLength);
    void setKey128(const Key128& key) { setKey(key.data(), key.size()); }

    // Encrypts exactly one 16-byte block. Input and output may alias.
    void encryptBlock(const uint8_t input[16], uint8_t output[16]) const;

    // Zeroizes the expanded round-key schedule.
    void zeroize();
    bool isZeroized() const;

    // Exposed for zeroization tests / diagnostics.
    const std::array<uint8_t, 240>& roundKeySchedule() const { return roundKeys_; }
    int rounds() const { return rounds_; }

private:
    // Maximum expanded schedule: AES-256 needs 15 round keys * 16 bytes.
    std::array<uint8_t, 240> roundKeys_{};
    int keyWords_ = 4;
    int rounds_ = 10;
};

// NIST SP 800-38A CTR mode XOR stream. The 128-bit counter block is treated
// as a big-endian integer and incremented by one after every 16-byte
// keystream block. Works for arbitrary (including partial) lengths.
void aesCtrXor(const Aes& cipher,
                const uint8_t initialCounter[16],
                const uint8_t* input,
                size_t length,
                uint8_t* output);

void aesCtrXorWithKey(const Key128& key,
                      const uint8_t initialCounter[16],
                      const uint8_t* input,
                      size_t length,
                      uint8_t* output);

std::vector<uint8_t> aesCtrCrypt(const Key128& key,
                                 const std::array<uint8_t, 16>& initialCounter,
                                 const std::vector<uint8_t>& input);

// Increments a 16-byte big-endian counter block by one (SP 800-38A).
void incrementCounterBlock(std::array<uint8_t, 16>& counter);

} // namespace gponsec
