#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "rail50159/common.hpp"
#include "rail50159/sha256.hpp"

namespace rail50159 {

class HmacSha256 {
public:
    HmacSha256(const std::uint8_t* key, std::size_t key_length);
    explicit HmacSha256(const Bytes& key);

    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data);
    std::array<std::uint8_t, 32> finalize();

    static std::array<std::uint8_t, 32> authenticate(const Bytes& key,
                                                     const std::uint8_t* message,
                                                     std::size_t length);
    static Bytes authenticateBytes(const Bytes& key, const Bytes& message);
    static bool verify(const Bytes& key, const std::uint8_t* message, std::size_t length,
                       const std::uint8_t* tag, std::size_t tag_length);

private:
    Sha256 inner_;
    std::array<std::uint8_t, 64> outer_pad_{};
};

}  // namespace rail50159
