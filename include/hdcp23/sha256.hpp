#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "hdcp23/bytes.hpp"

namespace hdcp23 {

using Sha256Digest = std::array<std::uint8_t, 32>;

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t size);
    void update(const ByteVector& data) { update(data.data(), data.size()); }

    Sha256Digest finalize();

    static Sha256Digest hash(const std::uint8_t* data, std::size_t size);
    static Sha256Digest hash(const ByteVector& data) { return hash(data.data(), data.size()); }

private:
    void transform(const std::uint8_t block[64]);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;
};

Sha256Digest sha256(const std::uint8_t* data, std::size_t size);
Sha256Digest sha256(const ByteVector& data);

}  // namespace hdcp23
