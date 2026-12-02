#pragma once

#include <cstddef>
#include <cstdint>

#include "spdmv/endian.hpp"

namespace spdmv {

// Hash algorithms used by the SPDM BaseHashAlgo negotiation.
enum class HashAlgo : uint8_t {
    Sha256 = 0,
    Sha384 = 1,
};

size_t hashDigestSize(HashAlgo algo);  // 32 for SHA-256, 48 for SHA-384
size_t hashBlockSize(HashAlgo algo);    // 64 for SHA-256, 128 for SHA-384

// Caller-injected incremental hash callbacks.  The verification library never
// links a specific crypto provider: an embedder may wire these to mbedTLS,
// OpenSSL, a hardware accelerator or the built-in SHA-2 implementation
// (see builtinHashApi()).
//
// The lifecycle is: create(algo) -> init(ctx, algo) -> update(...) * N ->
// final(ctx, out) -> destroy(ctx).  `final` writes hashDigestSize(algo) bytes.
struct HashApi {
    void* (*create)(HashAlgo algo) = nullptr;
    void (*destroy)(void* ctx) = nullptr;
    void (*init)(void* ctx, HashAlgo algo) = nullptr;
    void (*update)(void* ctx, const uint8_t* data, size_t len) = nullptr;
    void (*finalize)(void* ctx, uint8_t* out) = nullptr;
};

// RAII wrapper driving an injected HashApi.
class IncrementalHash {
public:
    IncrementalHash(const HashApi& api, HashAlgo algo);
    ~IncrementalHash();

    IncrementalHash(const IncrementalHash&) = delete;
    IncrementalHash& operator=(const IncrementalHash&) = delete;
    IncrementalHash(IncrementalHash&& other) noexcept;
    IncrementalHash& operator=(IncrementalHash&& other) noexcept;

    void update(const uint8_t* data, size_t len);
    void update(const Bytes& data);
    void finalize(uint8_t* out) const;  // out must hold hashDigestSize() bytes
    Bytes finalize();

    HashAlgo algo() const { return algo_; }
    size_t digestSize() const { return hashDigestSize(algo_); }

private:
    const HashApi* api_;
    HashAlgo algo_;
    void* ctx_ = nullptr;
};

// One-shot digest over a single buffer using an injected HashApi.
Bytes hashOnce(const HashApi& api, HashAlgo algo, const uint8_t* data, size_t len);
Bytes hashOnce(const HashApi& api, HashAlgo algo, const Bytes& data);

// HMAC-SHA2 over a message (used by the test double / verification-data path).
Bytes hmacSha2(const HashApi& api, HashAlgo algo,
               const uint8_t* key, size_t keyLen,
               const uint8_t* message, size_t messageLen);
Bytes hmacSha2(const HashApi& api, HashAlgo algo,
               const Bytes& key, const Bytes& message);

}  // namespace spdmv
