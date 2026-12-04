#pragma once

#include "krb_fast/crypto.hpp"

namespace krb_fast {

// Self-contained reference implementation of the host crypto contract using
// only the C++17 standard library: SHA-1, HMAC-SHA1, AES-128/256 and the
// RFC 3961/3962 AES-CTS-HMAC-SHA1-96 framing plus RFC 6113 KRB-FX-CF2/PRF+.
//
// A production gateway is expected to inject its own ICryptoEngine backed by
// a vetted module/HSM; this class exists so the library ships with a
// dependency-free, testable reference and a concrete integration example.
class SoftwareCrypto : public ICryptoEngine {
public:
    CryptoStatus cf2(const Key& key1, ByteSpan pepper1,
                      const Key& key2, ByteSpan pepper2,
                      std::int32_t out_etype, Key& out) override;

    CryptoStatus aesEncrypt(const Key& key, KeyUsage usage,
                            ByteSpan plaintext, Bytes& cipher) override;
    CryptoStatus aesDecrypt(const Key& key, KeyUsage usage,
                            ByteSpan cipher, Bytes& plaintext) override;
    CryptoStatus checksum(std::int32_t cksum_type, const Key& key,
                         KeyUsage usage, ByteSpan data, Bytes& mac) override;

    // ---- Primitive helpers (also exercised by known-answer unit tests) ----
    static Bytes sha1(ByteSpan data);
    static Bytes hmacSha1(ByteSpan key, ByteSpan message);
    static void aes128EncryptBlock(const std::uint8_t key[16],
                                   const std::uint8_t input[16],
                                   std::uint8_t output[16]);
    static void aes128DecryptBlock(const std::uint8_t key[16],
                                   const std::uint8_t input[16],
                                   std::uint8_t output[16]);
    static void aes256EncryptBlock(const std::uint8_t key[32],
                                   const std::uint8_t input[16],
                                   std::uint8_t output[16]);
    static void aes256DecryptBlock(const std::uint8_t key[32],
                                   const std::uint8_t input[16],
                                   std::uint8_t output[16]);

    // AES-CBC-CS3 ciphertext stealing with zero IV (RFC 3962 CTS profile).
    static Bytes aesCtsEncrypt(std::int32_t etype, ByteSpan key, ByteSpan data);
    static Bytes aesCtsDecrypt(std::int32_t etype, ByteSpan key, ByteSpan data);

    // RFC 6113 PRF+(key, info) with one-octet counter, truncated to out_len.
    static Bytes prfPlus(ByteSpan key, ByteSpan info, std::size_t out_len);
};

}  // namespace krb_fast
