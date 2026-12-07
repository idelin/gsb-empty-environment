#pragma once

#include "nfcsec/bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nfcsec {

constexpr std::size_t SHA256_DIGEST_LEN = 32;
constexpr std::size_t AES128_KEY_LEN = 16;
constexpr std::size_t GCM_IV_LEN = 12;
constexpr std::size_t GCM_TAG_LEN = 16;

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4)
// ---------------------------------------------------------------------------
class Sha256 {
public:
    Sha256() noexcept;

    void update(const std::uint8_t* data, std::size_t length) noexcept;
    void update(const Bytes& data) noexcept;

    // Finalises and returns the 32-byte digest. The context is reset so the
    // object can be reused.
    Bytes finalize();

    static Bytes hash(const std::uint8_t* data, std::size_t length);
    static Bytes hash(const Bytes& data);

private:
    std::uint32_t state_[8];
    std::uint64_t bit_length_;
    std::uint8_t buffer_[64];
    std::size_t buffer_len_;
};

Bytes sha256(const Bytes& message);
Bytes sha256(const std::uint8_t* message, std::size_t length);

// ---------------------------------------------------------------------------
// HMAC-SHA-256 (RFC 2104)
// ---------------------------------------------------------------------------
Bytes hmac_sha256(const Bytes& key, const Bytes& message);
Bytes hmac_sha256(const Bytes& key, const std::uint8_t* message,
                  std::size_t message_length);

// ---------------------------------------------------------------------------
// HKDF-SHA-256 (RFC 5869), enough for the NFC-SEC key schedule
// ---------------------------------------------------------------------------
Bytes hkdf_extract(const Bytes& salt, const Bytes& input_key_material);
Bytes hkdf_expand(const Bytes& pseudo_random_key, const Bytes& info,
                  std::size_t output_length);

// ---------------------------------------------------------------------------
// AES-128 block cipher (FIPS 197). Only encryption blocks are required by
// GCM (CTR keystream generation + GHASH tag), so no inverse cipher is built.
// ---------------------------------------------------------------------------
class Aes128 {
public:
    explicit Aes128(const Bytes& key);
    explicit Aes128(const std::uint8_t key[AES128_KEY_LEN]);

    void encrypt_block(const std::uint8_t input[16],
                      std::uint8_t output[16]) const noexcept;

private:
    std::array<std::uint8_t, 176> round_key_bytes_;  // 11 x 16 expanded key
};

// ---------------------------------------------------------------------------
// AES-128-GCM authenticated encryption (SP 800-38D), 12-byte IV and fixed
// 16-byte authentication tag.
// ---------------------------------------------------------------------------
struct GcmSealed {
    Bytes ciphertext;  // Same length as plaintext
    Bytes tag;         // Always GCM_TAG_LEN (16) bytes
};

GcmSealed aes128gcm_seal(const Bytes& key, const Bytes& iv,
                          const Bytes& plaintext, const Bytes& associated_data);

// Verifies the tag in constant time and returns the plaintext. Throws
// ErrorCode::AuthenticationFailed when the tag does not match and
// ErrorCode::CryptoError for invalid parameter lengths.
Bytes aes128gcm_open(const Bytes& key, const Bytes& iv,
                     const Bytes& ciphertext, const Bytes& tag,
                     const Bytes& associated_data);

}  // namespace nfcsec
