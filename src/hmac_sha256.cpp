#include "rail50159/hmac_sha256.hpp"

#include <cstring>

#include "rail50159/byte_codec.hpp"

namespace rail50159 {

HmacSha256::HmacSha256(const std::uint8_t* key, std::size_t key_length) {
    std::array<std::uint8_t, 64> normalized_key{};
    if (key_length > 64U) {
        const auto digest = Sha256::hash(key, key_length);
        std::memcpy(normalized_key.data(), digest.data(), digest.size());
    } else if (key_length > 0U) {
        std::memcpy(normalized_key.data(), key, key_length);
    }

    std::array<std::uint8_t, 64> inner_pad{};
    for (std::size_t index = 0; index < 64U; ++index) {
        inner_pad[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x36U);
        outer_pad_[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x5CU);
    }
    inner_.update(inner_pad.data(), inner_pad.size());
}

HmacSha256::HmacSha256(const Bytes& key)
    : HmacSha256(key.data(), key.size()) {}

void HmacSha256::update(const std::uint8_t* data, std::size_t length) {
    inner_.update(data, length);
}

void HmacSha256::update(const Bytes& data) {
    inner_.update(data.data(), data.size());
}

std::array<std::uint8_t, 32> HmacSha256::finalize() {
    const auto inner_digest = inner_.finalize();
    Sha256 outer;
    outer.update(outer_pad_.data(), outer_pad_.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

std::array<std::uint8_t, 32> HmacSha256::authenticate(const Bytes& key,
                                                     const std::uint8_t* message,
                                                     std::size_t length) {
    HmacSha256 hmac(key);
    hmac.update(message, length);
    return hmac.finalize();
}

Bytes HmacSha256::authenticateBytes(const Bytes& key, const Bytes& message) {
    const auto tag = authenticate(key, message.data(), message.size());
    return Bytes(tag.begin(), tag.end());
}

bool HmacSha256::verify(const Bytes& key, const std::uint8_t* message, std::size_t length,
                        const std::uint8_t* tag, std::size_t tag_length) {
    if (tag_length != 32U) {
        return false;
    }
    const auto expected = authenticate(key, message, length);
    return constantTimeEqual(expected.data(), tag, 32U);
}

}  // namespace rail50159
