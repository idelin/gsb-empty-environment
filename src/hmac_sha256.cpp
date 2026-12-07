#include "cbke/hmac_sha256.hpp"

#include "cbke/sha256.hpp"

#include <cstring>

namespace cbke {

void hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                 const std::uint8_t* message, std::size_t message_length,
                 std::uint8_t out[32]) {
    constexpr std::size_t block_size = 64;
    std::uint8_t key_block[block_size] = {};

    if (key_length > block_size) {
        Sha256 key_hash;
        key_hash.update(key, key_length);
        key_hash.final(key_block);
    } else {
        std::memcpy(key_block, key, key_length);
    }

    std::uint8_t ipad[block_size];
    std::uint8_t opad[block_size];
    for (std::size_t i = 0; i < block_size; ++i) {
        ipad[i] = key_block[i] ^ 0x36u;
        opad[i] = key_block[i] ^ 0x5cu;
    }

    Sha256 inner;
    inner.update(ipad, block_size);
    inner.update(message, message_length);
    std::uint8_t inner_digest[32];
    inner.final(inner_digest);

    Sha256 outer;
    outer.update(opad, block_size);
    outer.update(inner_digest, sizeof(inner_digest));
    outer.final(out);
}

Bytes hmac_sha256(const Bytes& key, const Bytes& message) {
    Bytes out(32);
    hmac_sha256(key.data(), key.size(), message.data(), message.size(), out.data());
    return out;
}

bool hmac_sha256_verify(const Bytes& key, const Bytes& message,
                        const std::uint8_t tag[32]) {
    std::uint8_t expected[32];
    hmac_sha256(key.data(), key.size(), message.data(), message.size(), expected);
    return ct_equal(expected, tag, 32);
}

bool hmac_sha256_verify(const Bytes& key, const Bytes& message, const Bytes& tag) {
    if (tag.size() != 32) {
        return false;
    }
    return hmac_sha256_verify(key, message, tag.data());
}

} // namespace cbke
