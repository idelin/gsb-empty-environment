#pragma once

#include "eap_ikev2/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace eap_ikev2 {

constexpr std::size_t SHA256_DIGEST_LENGTH = 32;
constexpr std::size_t HMAC_SHA256_TAG_LENGTH = 32;
constexpr std::size_t IKE_INTEGRITY_TAG_LENGTH = 16;
constexpr std::size_t AES_BLOCK_SIZE = 16;
constexpr std::size_t AES_256_KEY_LENGTH = 32;
constexpr std::size_t X25519_KEY_LENGTH = 32;

using Sha256Digest = std::array<std::uint8_t, SHA256_DIGEST_LENGTH>;

Sha256Digest sha256Digest(const std::uint8_t* data, std::size_t length);
Bytes sha256(const Bytes& data);

void hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                 const std::uint8_t* message, std::size_t messageLength,
                 std::uint8_t output[SHA256_DIGEST_LENGTH]);
Bytes hmacSha256(const Bytes& key, const Bytes& message);
Bytes hmacSha256Many(const Bytes& key, std::initializer_list<Bytes> parts);

Bytes prfPlus(const Bytes& key, const Bytes& seed, std::size_t outputLength);

class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual void fill(std::uint8_t* output, std::size_t length) = 0;

    Bytes randomBytes(std::size_t length);
};

class SystemRandom : public RandomSource {
public:
    void fill(std::uint8_t* output, std::size_t length) override;
};

class DeterministicRandom : public RandomSource {
public:
    explicit DeterministicRandom(std::uint64_t seed = 0x243f6a8885a308d3ULL);
    void fill(std::uint8_t* output, std::size_t length) override;

private:
    std::uint64_t nextU64();
    std::uint64_t state_;
};

std::unique_ptr<RandomSource> makeSystemRandom();

class Aes256Cbc {
public:
    explicit Aes256Cbc(const Bytes& key);

    Bytes encrypt(const Bytes& iv, const Bytes& plaintext) const;
    Bytes decrypt(const Bytes& iv, const Bytes& ciphertext) const;

private:
    void encryptBlock(const std::uint8_t input[AES_BLOCK_SIZE], std::uint8_t output[AES_BLOCK_SIZE]) const;
    void decryptBlock(const std::uint8_t input[AES_BLOCK_SIZE], std::uint8_t output[AES_BLOCK_SIZE]) const;

    std::array<std::uint32_t, 60> roundKeys_{};
    std::array<std::uint8_t, 256> inverseSbox_{};
};

struct X25519KeyPair {
    Bytes privateKey;
    Bytes publicKey;
};

X25519KeyPair generateX25519KeyPair(RandomSource& random);
Bytes x25519PublicKey(const Bytes& privateKey);
Bytes x25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey);
bool isAllZero(const Bytes& data);

} // namespace eap_ikev2
