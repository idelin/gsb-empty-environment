#ifndef TPM2NV_SHA256_HPP
#define TPM2NV_SHA256_HPP

#include <cstddef>
#include <cstdint>

#include "tpm2nv/tpm2nv_types.hpp"

namespace tpm2nv {

// Self-contained, deterministic SHA-256 implementation (FIPS 180-4).
// No dynamic allocation: the state object is fixed-size and usable in
// bare-metal / embedded hosts.
class Sha256 {
public:
    Sha256();

    void reset();
    void update(const std::uint8_t* data, std::size_t length);
    Digest finish();

    // One-shot helper.
    static Digest hash(const std::uint8_t* data, std::size_t length);

    // Canonical big-endian encoders used to build TPM parameter digests.
    void putU16(std::uint16_t value);
    void putU32(std::uint32_t value);
    void putU64(std::uint64_t value);
    void putBytes(const std::uint8_t* data, std::size_t length);

private:
    void compress(const std::uint8_t block[64]);

    std::uint32_t state_[8];
    std::uint8_t buffer_[64];
    std::uint64_t totalLength_;
    std::size_t buffered_;
};

// HMAC-SHA256 (RFC 2104), built entirely on the embedded Sha256 primitive.
Digest hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                  const std::uint8_t* message, std::size_t messageLength);

// Constant-time equality check for MAC/digest material.
bool constantTimeEquals(const std::uint8_t* a, const std::uint8_t* b,
                        std::size_t length);

} // namespace tpm2nv

#endif
