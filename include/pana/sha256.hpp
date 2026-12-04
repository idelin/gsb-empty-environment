// SHA-256 (FIPS 180-4) plus HMAC-SHA-256 and IKEv2-style PRF+.
// Pure C++17 standard library; zero external dependencies.
#pragma once

#include "pana/common.hpp"

#include <array>

namespace pana {

constexpr std::size_t SHA256_DIGEST_SIZE = 32;
constexpr std::size_t SHA256_BLOCK_SIZE = 64;

class Sha256 {
public:
    Sha256();

    void update(const Byte* data, std::size_t length);
    void update(const Bytes& data) { update(data.data(), data.size()); }

    // Finalize and return the 32-byte digest. The stream is reset so the
    // object can be reused.
    std::array<Byte, SHA256_DIGEST_SIZE> finalize();

    static Bytes hash(const Byte* data, std::size_t length);
    static Bytes hash(const Bytes& data) { return hash(data.data(), data.size()); }

private:
    void compress(const Byte* block);

    std::array<std::uint32_t, 8> state_;
    Byte buffer_[SHA256_BLOCK_SIZE];
    std::size_t bufferLength_ = 0;
    std::uint64_t totalLength_ = 0;
};

Bytes sha256(const Bytes& data);
Bytes sha256(const Byte* data, std::size_t length);

// HMAC-SHA-256 (RFC 2104). Keys longer than the block size are hashed first.
Bytes hmacSha256(const Bytes& key, const Byte* message, std::size_t messageLength);
Bytes hmacSha256(const Bytes& key, const Bytes& message);

// PRF+ as defined for IKEv2 in RFC 4306 section 2.13, instantiated with
// HMAC-SHA-256:
//   T1 = HMAC(K, S | 0x01)
//   Ti = HMAC(K, T{i-1} | S | i)
// Concatenates Ti and truncates to outputLength.
Bytes prfPlusHmacSha256(const Bytes& key, const Bytes& seed, std::size_t outputLength);

}  // namespace pana
