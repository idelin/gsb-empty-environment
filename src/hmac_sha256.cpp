#include "ripv2_auth/hmac_sha256.hpp"

#include <array>
#include <cstring>

namespace ripauth {
namespace {

constexpr uint8_t kIpad = 0x36U;
constexpr uint8_t kOpad = 0x5CU;
constexpr uint32_t kApadWord = 0x878FE1F3U;

}  // namespace

Sha256Digest hmac_sha256(const uint8_t* key,
                         size_t key_length,
                         const uint8_t* message,
                         size_t message_length) {
    std::array<uint8_t, kSha256BlockSize> key_block{};

    if (key_length > kSha256BlockSize) {
        const Sha256Digest hashed_key = Sha256::hash(key, key_length);
        std::memcpy(key_block.data(), hashed_key.data(), kSha256DigestSize);
    } else if (key_length != 0 && key != nullptr) {
        std::memcpy(key_block.data(), key, key_length);
    }

    std::array<uint8_t, kSha256BlockSize> inner_pad{};
    std::array<uint8_t, kSha256BlockSize> outer_pad{};
    for (size_t index = 0; index < kSha256BlockSize; ++index) {
        inner_pad[index] = key_block[index] ^ kIpad;
        outer_pad[index] = key_block[index] ^ kOpad;
    }

    Sha256 inner_hasher;
    inner_hasher.update(inner_pad.data(), inner_pad.size());
    inner_hasher.update(message, message_length);
    const Sha256Digest inner_digest = inner_hasher.finalize();

    Sha256 outer_hasher;
    outer_hasher.update(outer_pad.data(), outer_pad.size());
    outer_hasher.update(inner_digest.data(), inner_digest.size());
    return outer_hasher.finalize();
}

Sha256Digest hmac_sha256(const std::vector<uint8_t>& key,
                         const std::vector<uint8_t>& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

std::vector<uint8_t> rfc4822_apad_sha256() {
    std::vector<uint8_t> apad(kSha256DigestSize);
    for (size_t word_index = 0; word_index < kSha256DigestSize / 4; ++word_index) {
        const size_t offset = word_index * 4;
        apad[offset + 0] = static_cast<uint8_t>((kApadWord >> 24) & 0xFFU);
        apad[offset + 1] = static_cast<uint8_t>((kApadWord >> 16) & 0xFFU);
        apad[offset + 2] = static_cast<uint8_t>((kApadWord >> 8) & 0xFFU);
        apad[offset + 3] = static_cast<uint8_t>(kApadWord & 0xFFU);
    }
    return apad;
}

}  // namespace ripauth
