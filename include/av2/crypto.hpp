#pragma once

#include "av2/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace av2 {

class Sha256 {
 public:
    Sha256() noexcept;

    void update(const std::uint8_t* data, std::size_t size) noexcept;
    void update(const Bytes& data) noexcept;
    Digest256 finish() noexcept;

 private:
    void compress(const std::uint8_t* block) noexcept;

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_;
    std::size_t buffered_;
    std::uint64_t totalBytes_;
};

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept;
Digest256 sha256(const Bytes& data) noexcept;

Digest256 hmacSha256(const std::uint8_t* key,
                     std::size_t keySize,
                     const std::uint8_t* message,
                     std::size_t messageSize) noexcept;
Digest256 hmacSha256(const Bytes& key, const Bytes& message) noexcept;

std::vector<std::uint8_t> pbkdf2HmacSha256(const std::uint8_t* password,
                                           std::size_t passwordSize,
                                           const std::uint8_t* salt,
                                           std::size_t saltSize,
                                           std::uint32_t iterations,
                                           std::size_t outputSize);

class Aes128 {
 public:
    explicit Aes128(const Key128& key) noexcept;
    ~Aes128();

    void encryptBlock(const std::uint8_t input[16],
                      std::uint8_t output[16]) const noexcept;
    void decryptBlock(const std::uint8_t input[16],
                      std::uint8_t output[16]) const noexcept;

 private:
    std::array<std::uint8_t, 176> roundKeys_{};
};

enum class CbcStatus : std::uint8_t {
    Ok,
    InvalidLength,
    InvalidPadding,
};

bool aes128CbcEncryptPkcs7(const Key128& key,
                           const Iv& iv,
                           const std::uint8_t* plaintext,
                           std::size_t plaintextSize,
                           Bytes& ciphertext);

CbcStatus aes128CbcDecryptPkcs7(const Key128& key,
                                const Iv& iv,
                                const std::uint8_t* ciphertext,
                                std::size_t ciphertextSize,
                                Bytes& plaintext);

Digest256 deriveFrameAuthKey(const Key128& nek) noexcept;

}  // namespace av2
