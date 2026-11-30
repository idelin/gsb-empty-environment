#pragma once

#include "wg/crypto.hpp"

namespace wg {

class ReferenceHash final : public Hash32 {
public:
    void hash(std::uint8_t out[kHashSize], const std::uint8_t* data,
              std::size_t size) const override;
    void keyed_hash(std::uint8_t* out, std::size_t out_size,
                    const std::uint8_t* key, std::size_t key_size,
                    const std::uint8_t* data,
                    std::size_t size) const override;
};

class ReferenceDh final : public Dh25519 {
public:
    bool public_key(Key& out, const Key& private_key) const override;
    bool shared_secret(Key& out, const Key& private_key,
                       const Key& public_key) const override;
};

class ReferenceAead final : public Aead {
public:
    void seal(std::uint8_t* out, const Key& key, std::uint64_t nonce,
              const std::uint8_t* ad, std::size_t ad_size,
              const std::uint8_t* plaintext,
              std::size_t plaintext_size) const override;
    bool open(std::uint8_t* out, const Key& key, std::uint64_t nonce,
              const std::uint8_t* ad, std::size_t ad_size,
              const std::uint8_t* ciphertext,
              std::size_t ciphertext_size) const override;
    void xseal(std::uint8_t* out, const Key& key,
               const std::uint8_t nonce[24], const std::uint8_t* ad,
               std::size_t ad_size, const std::uint8_t* plaintext,
               std::size_t plaintext_size) const override;
    bool xopen(std::uint8_t* out, const Key& key,
               const std::uint8_t nonce[24], const std::uint8_t* ad,
               std::size_t ad_size, const std::uint8_t* ciphertext,
               std::size_t ciphertext_size) const override;
};

class ReferenceRandom final : public RandomSource {
public:
    explicit ReferenceRandom(std::uint64_t seed) noexcept;
    ReferenceRandom() noexcept;
    void fill(std::uint8_t* out, std::size_t size) override;

private:
    std::uint64_t next() noexcept;
    std::uint64_t state_;
};

// Test-facing raw RFC 8439 entry points with a full 12-byte nonce.
void chacha20poly1305_seal_raw(std::uint8_t* out, const std::uint8_t key[32],
                               const std::uint8_t nonce[12],
                               const std::uint8_t* ad, std::size_t ad_size,
                               const std::uint8_t* plaintext,
                               std::size_t plaintext_size);
bool chacha20poly1305_open_raw(std::uint8_t* out, const std::uint8_t key[32],
                               const std::uint8_t nonce[12],
                               const std::uint8_t* ad, std::size_t ad_size,
                               const std::uint8_t* ciphertext,
                               std::size_t ciphertext_size);

void poly1305_auth_raw(std::uint8_t tag[16], const std::uint8_t key[32],
                       const std::uint8_t* message, std::size_t message_size);

struct ReferenceCrypto {
    ReferenceHash hash;
    ReferenceDh dh;
    ReferenceAead aead;
    ReferenceRandom random;

    ReferenceCrypto() noexcept = default;
    explicit ReferenceCrypto(std::uint64_t seed) noexcept : random(seed) {}

    CryptoSuite suite() noexcept {
        return CryptoSuite{&hash, &dh, &aead, &random};
    }
};

}  // namespace wg
