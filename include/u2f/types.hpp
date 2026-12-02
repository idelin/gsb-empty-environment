#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace u2f {

// 65-byte uncompressed SEC1 P-256 point: 0x04 || X (32, big-endian) || Y (32).
struct P256PublicKey {
    std::array<uint8_t, 65> bytes{};

    bool is_uncompressed_p256() const noexcept {
        return bytes[0] == 0x04;
    }
};

// ECDSA P-256 signature normalized to fixed-width big-endian scalars.
struct P256Signature {
    std::array<uint8_t, 32> r{};
    std::array<uint8_t, 32> s{};
};

// The library never implements curve arithmetic: the embedding authentication
// core supplies this callback (e.g. backed by a hardware crypto module,
// OpenSSL, or a vetted P-256 implementation).
//
// The callback must return true iff `signature` is a valid ECDSA P-256
// signature over `message[0..message_size)` under `public_key`. It receives
// the exact U2F signed message reconstructed by the library and the
// DER-decoded r/s values. `user_context` is the opaque pointer supplied in
// the options. The callback must not retain the message pointers after return.
using EcdsaP256VerifyCallback = bool (*)(const P256PublicKey& public_key,
                                         const uint8_t* message,
                                         std::size_t message_size,
                                         const P256Signature& signature,
                                         void* user_context);

} // namespace u2f
