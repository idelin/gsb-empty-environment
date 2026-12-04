#pragma once

#include "teap/bytes.hpp"

#include <array>
#include <functional>

namespace teap {

class Sha256 {
public:
    Sha256() noexcept;

    void reset() noexcept;
    void update(ByteView data) noexcept;
    void update(const Byte* data, std::size_t size) noexcept;
    std::array<Byte, 32> finalize() noexcept;

    static std::array<Byte, 32> hash(ByteView data) noexcept;

private:
    void compress(const Byte block[64]) noexcept;

    std::array<std::uint32_t, 8> state_{};
    std::array<Byte, 64> buffer_{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;
    bool finalized_ = false;
};

std::array<Byte, 32> hmac_sha256(ByteView key, ByteView message) noexcept;

void hmac_sha256(ByteView key, ByteView message, Byte mac[32]) noexcept;

using HmacSha256Callback =
    std::function<std::array<Byte, 32>(ByteView key, ByteView message)>;

std::array<Byte, 32> default_hmac_sha256_callback(ByteView key, ByteView message) noexcept;

} // namespace teap
