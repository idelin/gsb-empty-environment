#pragma once

#include <cstddef>
#include <cstdint>

namespace sscp {

// AES-128-GCM (NIST SP 800-38D), fixed 12-byte IV as used by SSCP.
class Gcm {
public:
    explicit Gcm(const std::uint8_t key[16]);
    ~Gcm();

    // Combined authenticated encryption. ct length must equal pt length.
    void encrypt(const std::uint8_t iv[12], const std::uint8_t* aad,
                 std::size_t aad_len, const std::uint8_t* pt,
                 std::size_t pt_len, std::uint8_t* ct,
                 std::uint8_t tag[16]) const;

    // Returns true iff the tag verifies; on success ct holds plaintext.
    bool decrypt(const std::uint8_t iv[12], const std::uint8_t* aad,
                 std::size_t aad_len, const std::uint8_t* ct,
                 std::size_t ct_len, const std::uint8_t tag[16],
                 std::uint8_t* pt) const;

    // AUTH_ONLY: GHASH-style tag over AAD || plaintext, no ciphertext.
    // Implemented as GCM over an all-zero keystream base with plaintext
    // treated as the "ciphertext" input to GHASH.
    void auth_tag(const std::uint8_t iv[12], const std::uint8_t* aad,
                  std::size_t aad_len, const std::uint8_t* data,
                  std::size_t data_len, std::uint8_t tag[16]) const;

    bool auth_verify(const std::uint8_t iv[12], const std::uint8_t* aad,
                     std::size_t aad_len, const std::uint8_t* data,
                     std::size_t data_len, const std::uint8_t tag[16]) const;

private:
    void ghash(const std::uint8_t* aad, std::size_t aad_len,
               const std::uint8_t* ct, std::size_t ct_len,
               std::uint8_t out[16]) const;
    void ctr_crypt(const std::uint8_t j0[12], const std::uint8_t* in,
                   std::size_t len, std::uint8_t* out) const;

    class Aes128* aes_;
    std::uint8_t h_[16]; // E_K(0^128)
};

} // namespace sscp
