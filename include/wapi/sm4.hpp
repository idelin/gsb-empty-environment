#pragma once

#include <array>
#include <cstdint>
#include "wapi/types.hpp"

namespace wapi {

// Standard SM4 (GB/T 32907-2016) block cipher. 128-bit key, 128-bit block.
// The implementation only depends on the C++ standard library.
class Sm4 {
public:
    static constexpr std::size_t kBlockLen = kSm4BlockSize;
    static constexpr std::size_t kKeyLen = kSm4KeySize;

    Sm4() noexcept = default;

    // key must point to exactly 16 bytes.
    Status setKey(const uint8_t* key, std::size_t len) noexcept;

    // Encrypt/decrypt one 16-byte block in place-safe manner (in != out allowed).
    Status encryptBlock(const uint8_t in[16], uint8_t out[16]) const noexcept;
    Status decryptBlock(const uint8_t in[16], uint8_t out[16]) const noexcept;

    bool ready() const noexcept { return keyed_; }

private:
    std::array<uint32_t, 32> rk_{};
    bool keyed_ = false;
};

}  // namespace wapi
