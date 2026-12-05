#include "nsh_guard/hmac.hpp"
#include "nsh_guard/sha256.hpp"

#include <cstring>

namespace nshguard {
namespace {

Bytes sha256ArrayToBytes(const std::array<std::uint8_t, 32>& digest) {
    return Bytes(digest.begin(), digest.end());
}

}  // namespace

Bytes hmacSha256(const Bytes& key, const std::uint8_t* message, std::size_t message_size) {
    Bytes normalized_key(64, 0);
    if (key.size() > 64U) {
        const Bytes hashed_key = sha256Bytes(key);
        std::memcpy(normalized_key.data(), hashed_key.data(), hashed_key.size());
    } else if (!key.empty()) {
        std::memcpy(normalized_key.data(), key.data(), key.size());
    }

    Bytes inner_pad(64);
    Bytes outer_pad(64);
    for (std::size_t i = 0; i < 64U; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5CU);
    }

    Sha256 inner_hasher;
    inner_hasher.update(inner_pad);
    inner_hasher.update(message, message_size);
    const Bytes inner_digest = sha256ArrayToBytes(inner_hasher.finalize());

    Sha256 outer_hasher;
    outer_hasher.update(outer_pad);
    outer_hasher.update(inner_digest);
    return sha256ArrayToBytes(outer_hasher.finalize());
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    return hmacSha256(key, message.data(), message.size());
}

Bytes hmacSha256Tag(const Bytes& key, const Bytes& message, MacAlgorithm algorithm) {
    Bytes full_tag = hmacSha256(key, message);
    if (algorithm == MacAlgorithm::HmacSha256_128) {
        full_tag.resize(16);
    } else if (algorithm == MacAlgorithm::HmacSha256_256) {
        return full_tag;
    }
    return full_tag;
}

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right, std::size_t size) {
    std::uint8_t mismatch = 0;
    for (std::size_t i = 0; i < size; ++i) {
        mismatch = static_cast<std::uint8_t>(mismatch ^ (left[i] ^ right[i]));
    }
    return mismatch == 0;
}

bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) return false;
    return constantTimeEqual(left.data(), right.data(), left.size());
}

}  // namespace nshguard
