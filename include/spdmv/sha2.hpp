#pragma once

#include <cstddef>
#include <cstdint>

#include "spdmv/hash.hpp"

namespace spdmv {

// Self-contained FIPS 180-4 SHA-256 / SHA-384 implementation with no
// third-party dependency.  It is provided as the default HashApi for the
// test suite and for embedders that want a drop-in software hash.  Production
// hosts may instead inject a hardware/accelerator-backed HashApi.

struct Sha2Context {
    uint32_t state32[8];   // SHA-256 working state
    uint64_t state64[8];   // SHA-384 / SHA-512 working state
    uint64_t bitLength;    // total message bit length
    uint8_t buffer[128];   // partial block (max SHA-512 block size)
    size_t bufferLength;
    int variantBits;       // 256 or 384
};

void sha2Init(Sha2Context* ctx, int variantBits);
void sha2Update(Sha2Context* ctx, const uint8_t* data, size_t length);
void sha2Final(Sha2Context* ctx, uint8_t* output);

// Convenience one-shot helpers.
Bytes sha256(const uint8_t* data, size_t length);
Bytes sha256(const Bytes& data);
Bytes sha384(const uint8_t* data, size_t length);
Bytes sha384(const Bytes& data);

// HashApi adapter backed by the built-in SHA-2 implementation.
const HashApi& builtinHashApi();

}  // namespace spdmv
