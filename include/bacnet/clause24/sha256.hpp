#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "bacnet/clause24/bytes.hpp"

namespace bacnet::clause24 {

// Streaming FIPS 180-4 SHA-256.  Pure C++17, no platform crypto dependency.
class Sha256 {
public:
    Sha256();

    void reset();
    void update(const Byte* data, std::size_t length);
    void update(const Bytes& data) { update(data.data(), data.size()); }
    std::array<Byte, 32> finalize();

private:
    void compress(const Byte block[64]);

    std::uint32_t state_[8];
    std::uint64_t bitLength_;
    Byte buffer_[64];
    std::size_t bufferLength_;
};

std::array<Byte, 32> sha256(const Byte* data, std::size_t length);
std::array<Byte, 32> sha256(const Bytes& data);

} // namespace bacnet::clause24
