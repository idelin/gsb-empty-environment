#include "wapi/modes.hpp"
#include <cstring>

namespace wapi {

Status sm4OfbXor(const Sm4& cipher,
                 const uint8_t iv[16],
                 const uint8_t* input,
                 std::size_t len,
                 uint8_t* output) noexcept {
    if (iv == nullptr || output == nullptr || (input == nullptr && len != 0))
        return Status::kInvalidArgument;
    if (!cipher.ready()) return Status::kInvalidArgument;

    uint8_t state[16];
    std::memcpy(state, iv, 16);

    std::size_t off = 0;
    while (off < len) {
        uint8_t keystream[16];
        Status st = cipher.encryptBlock(state, keystream);
        if (st != Status::kOk) return st;
        std::memcpy(state, keystream, 16);

        const std::size_t chunk = (len - off < 16) ? (len - off) : 16;
        for (std::size_t i = 0; i < chunk; ++i)
            output[off + i] = input[off + i] ^ keystream[i];
        off += chunk;
    }
    return Status::kOk;
}

Status sm4CbcMac(const Sm4& cipher,
                 const uint8_t* message,
                 std::size_t len,
                 uint8_t mac[16]) noexcept {
    if (mac == nullptr || (message == nullptr && len != 0))
        return Status::kInvalidArgument;
    if (!cipher.ready()) return Status::kInvalidArgument;

    uint8_t chain[16] = {0};
    std::size_t off = 0;

    while (off < len) {
        uint8_t block[16] = {0};
        const std::size_t chunk = (len - off < 16) ? (len - off) : 16;
        for (std::size_t i = 0; i < chunk; ++i)
            block[i] = message[off + i] ^ chain[i];
        Status st = cipher.encryptBlock(block, chain);
        if (st != Status::kOk) return st;
        off += chunk;
    }

    // Empty message still yields E_K(0^16), which is a valid deterministic tag.
    if (len == 0) {
        Status st = cipher.encryptBlock(chain, chain);
        if (st != Status::kOk) return st;
    }
    std::memcpy(mac, chain, 16);
    return Status::kOk;
}

bool constantTimeEqual16(const uint8_t a[16], const uint8_t b[16]) noexcept {
    uint8_t diff = 0;
    for (int i = 0; i < 16; ++i) diff |= uint8_t(a[i] ^ b[i]);
    return diff == 0;
}

}  // namespace wapi
