#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace eap_pax {

using Bytes = std::vector<std::uint8_t>;

namespace crypto {

std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t size);
std::array<std::uint8_t, 32> sha256(const Bytes& data);
Bytes hmac_sha256(const Bytes& key, const Bytes& data);
Bytes hmac_sha256(const Bytes& key, const std::uint8_t* data, std::size_t size);

class Aes128 {
public:
    explicit Aes128(const Bytes& key);

    void encrypt_block(const std::uint8_t input[16], std::uint8_t output[16]) const;
    void decrypt_block(const std::uint8_t input[16], std::uint8_t output[16]) const;

private:
    std::array<std::uint8_t, 176> round_keys_{};
};

Bytes aes128_cbc_encrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext);
Bytes aes128_cbc_decrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext);

bool constant_time_equal(const Bytes& left, const Bytes& right);
bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right, std::size_t size);

} // namespace crypto
} // namespace eap_pax
