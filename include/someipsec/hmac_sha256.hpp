#ifndef SOMEIPSEC_HMAC_SHA256_HPP
#define SOMEIPSEC_HMAC_SHA256_HPP

#include <vector>

#include "someipsec/sha256.hpp"
#include "someipsec/types.hpp"

namespace someipsec {

using HmacKey = std::vector<Byte>;

// HMAC-SHA-256 (RFC 2104) built on the in-tree SHA-256 implementation.
class HmacSha256 {
public:
    HmacSha256(const Byte* key, std::size_t keySize);

    void update(const Byte* data, std::size_t size);
    void update(const std::vector<Byte>& data) {
        update(data.data(), data.size());
    }

    Sha256Digest finish();

    static Sha256Digest compute(const Byte* key, std::size_t keySize,
                                const Byte* data, std::size_t dataSize);
    static Sha256Digest compute(const HmacKey& key,
                                const std::vector<Byte>& data) {
        return compute(key.data(), key.size(), data.data(), data.size());
    }

private:
    std::array<Byte, 64> innerPad_;
    Sha256 innerHash_;
    std::array<Byte, 64> normalizedKey_;
};

// Constant time comparison to avoid leaking tag bytes through timing.
bool constantTimeEquals(const Byte* left, const Byte* right,
                        std::size_t size) noexcept;

}  // namespace someipsec

#endif
