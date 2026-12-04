#pragma once

#include "eapfast/types.hpp"

#include <cstdint>

namespace eapfast {

struct PacCredential {
    Bytes pac_key;
    Bytes authority_id;
    Bytes identity;
    std::uint32_t expires_at_unix = 0;
    Bytes authority_id_info;
};

class PacServer {
public:
    static constexpr std::size_t pac_key_size = 32;

    // The master key must contain at least 16 bytes. An AES-128 encryption
    // key is separated from it with HMAC-SHA-256.
    explicit PacServer(Bytes master_key);
    ~PacServer();

    PacServer(const PacServer&) = delete;
    PacServer& operator=(const PacServer&) = delete;

    // Creates a version 1 PAC-Opaque. A fresh 96-bit GCM nonce is generated
    // unless one is supplied.
    Bytes seal(const PacCredential& credential) const;
    // The explicit-nonce overload is intended for deterministic tests. A
    // nonce must never be reused with the same master key.
    Bytes seal(const PacCredential& credential, ByteSpan nonce) const;

    // Authenticates and decrypts a PAC-Opaque, validates its attributes,
    // rejects expiry and an A-ID mismatch, and returns the recovered PAC-Key.
    PacCredential unseal(ByteSpan pac_opaque, ByteSpan expected_authority_id,
                         std::uint32_t now_unix) const;

private:
    Bytes master_key_;
    Bytes encryption_key_;
};

}  // namespace eapfast
