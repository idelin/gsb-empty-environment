#include "gsb/hmac_sha1.h"

#include <cstring>

namespace gsb {
namespace {

constexpr std::size_t kSha1BlockSize = 64;

void build_key_pad(const std::uint8_t* key,
                   std::size_t key_length,
                   std::uint8_t pad[kSha1BlockSize]) noexcept {
    std::memset(pad, 0, kSha1BlockSize);
    if (key_length <= kSha1BlockSize) {
        std::memcpy(pad, key, key_length);
        return;
    }

    Sha1 key_hash;
    key_hash.update(key, key_length);
    key_hash.finalize(pad);
}

void xor_pad(std::uint8_t pad[kSha1BlockSize], std::uint8_t mask) noexcept {
    for (std::size_t index = 0; index < kSha1BlockSize; ++index) {
        pad[index] = static_cast<std::uint8_t>(pad[index] ^ mask);
    }
}

}  // namespace

void hmac_sha1(const std::uint8_t* key,
                std::size_t key_length,
                const std::uint8_t* message,
                std::size_t message_length,
                std::uint8_t mac[kSha1DigestSize]) noexcept {
    if (key == nullptr || mac == nullptr || (message == nullptr && message_length != 0)) {
        return;
    }

    std::uint8_t key_pad[kSha1BlockSize];
    build_key_pad(key, key_length, key_pad);

    std::uint8_t inner_pad[kSha1BlockSize];
    std::memcpy(inner_pad, key_pad, kSha1BlockSize);
    xor_pad(inner_pad, 0x36U);

    Sha1 inner_hash;
    inner_hash.update(inner_pad, kSha1BlockSize);
    inner_hash.update(message, message_length);
    std::uint8_t inner_digest[kSha1DigestSize];
    inner_hash.finalize(inner_digest);

    std::uint8_t outer_pad[kSha1BlockSize];
    std::memcpy(outer_pad, key_pad, kSha1BlockSize);
    xor_pad(outer_pad, 0x5CU);

    Sha1 outer_hash;
    outer_hash.update(outer_pad, kSha1BlockSize);
    outer_hash.update(inner_digest, kSha1DigestSize);
    outer_hash.finalize(mac);
}

void hmac_sha1_80(const std::uint8_t* key,
                  std::size_t key_length,
                  const std::uint8_t* message,
                  std::size_t message_length,
                  std::uint8_t tag[kHmacSha180TagSize]) noexcept {
    std::uint8_t mac[kSha1DigestSize];
    hmac_sha1(key, key_length, message, message_length, mac);
    std::memcpy(tag, mac, kHmacSha180TagSize);
}

}  // namespace gsb
