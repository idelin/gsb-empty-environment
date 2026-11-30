#pragma once

#include "wg/common.hpp"

namespace wg {

class Hash32 {
public:
    virtual ~Hash32() = default;

    // BLAKE2s-256 over one contiguous input.
    virtual void hash(std::uint8_t out[kHashSize], const std::uint8_t* data,
                      std::size_t size) const = 0;

    // Keyed BLAKE2s with an arbitrary digest length of at most 32 bytes.
    virtual void keyed_hash(std::uint8_t* out, std::size_t out_size,
                            const std::uint8_t* key, std::size_t key_size,
                            const std::uint8_t* data, std::size_t size) const = 0;
};

class Dh25519 {
public:
    virtual ~Dh25519() = default;

    virtual bool public_key(Key& out, const Key& private_key) const = 0;
    virtual bool shared_secret(Key& out, const Key& private_key,
                               const Key& public_key) const = 0;
};

class Aead {
public:
    virtual ~Aead() = default;

    // RFC 8439 ChaCha20-Poly1305. WireGuard's 64-bit counter is encoded as
    // four zero bytes followed by the little-endian counter.
    virtual void seal(std::uint8_t* out, const Key& key, std::uint64_t nonce,
                      const std::uint8_t* ad, std::size_t ad_size,
                      const std::uint8_t* plaintext,
                      std::size_t plaintext_size) const = 0;
    virtual bool open(std::uint8_t* out, const Key& key, std::uint64_t nonce,
                      const std::uint8_t* ad, std::size_t ad_size,
                      const std::uint8_t* ciphertext,
                      std::size_t ciphertext_size) const = 0;

    // XChaCha20-Poly1305 with a 24-byte nonce, used by cookie replies.
    virtual void xseal(std::uint8_t* out, const Key& key,
                       const std::uint8_t nonce[24], const std::uint8_t* ad,
                       std::size_t ad_size, const std::uint8_t* plaintext,
                       std::size_t plaintext_size) const = 0;
    virtual bool xopen(std::uint8_t* out, const Key& key,
                       const std::uint8_t nonce[24], const std::uint8_t* ad,
                       std::size_t ad_size, const std::uint8_t* ciphertext,
                       std::size_t ciphertext_size) const = 0;
};

class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual void fill(std::uint8_t* out, std::size_t size) = 0;
};

struct CryptoSuite {
    const Hash32* hash = nullptr;
    const Dh25519* dh = nullptr;
    const Aead* aead = nullptr;
    RandomSource* random = nullptr;

    bool complete() const noexcept {
        return hash != nullptr && dh != nullptr && aead != nullptr &&
               random != nullptr;
    }
};

}  // namespace wg
