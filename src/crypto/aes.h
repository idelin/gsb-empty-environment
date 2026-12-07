#pragma once

#include <cstddef>
#include <cstdint>

namespace sscp {

// AES-128 block cipher. GCM only requires the forward (encrypt) transform.
class Aes128 {
public:
    static constexpr std::size_t KEY_LEN = 16;
    static constexpr std::size_t BLOCK = 16;
    static constexpr int ROUNDS = 10;

    Aes128();
    explicit Aes128(const std::uint8_t key[16]);
    void set_key(const std::uint8_t key[16]);

    // Encrypt one 16-byte block in place semantics (in may equal out).
    void encrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const;

private:
    // 11 round keys, each 16 bytes.
    std::uint8_t rk_[11][16];
};

} // namespace sscp
