#pragma once

#include "eapfast/types.hpp"

#include <cstddef>
#include <utility>

namespace eapfast::crypto {

Bytes sha256(ByteSpan data);
Bytes hmac_sha256(ByteSpan key, ByteSpan data);

// TLS 1.2-style P_hash with HMAC-SHA-256. The supplied label is prepended to
// the seed exactly once.
Bytes tls_prf_sha256(ByteSpan secret, ByteSpan label, ByteSpan seed,
                    std::size_t output_size);

// RFC 4851 T-PRF construction, instantiated with HMAC-SHA-256. In addition to
// the label and seed, the requested output length is bound into the PRF input.
Bytes t_prf_sha256(ByteSpan key, ByteSpan label, ByteSpan seed,
                  std::size_t output_size);

struct AeadResult {
    Bytes ciphertext;
    Bytes tag;
};

// AES-128-GCM with a 96-bit nonce and a 128-bit authentication tag.
AeadResult aes_128_gcm_encrypt(ByteSpan key, ByteSpan nonce, ByteSpan plaintext,
                               ByteSpan aad);

// On authentication failure returns false and leaves plaintext empty. On
// malformed key/nonce/tag sizes throws eapfast::Error.
bool aes_128_gcm_decrypt(ByteSpan key, ByteSpan nonce, ByteSpan ciphertext,
                         ByteSpan tag, ByteSpan aad, Bytes& plaintext);

}  // namespace eapfast::crypto
