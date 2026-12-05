#pragma once

#include "nsh_guard/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nshguard {

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t size);
    void update(const Bytes& data);
    std::array<std::uint8_t, 32> finalize();

private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::uint64_t bit_length_ = 0;
    std::size_t buffer_length_ = 0;
};

std::array<std::uint8_t, 32> sha256Digest(const std::uint8_t* data, std::size_t size);
Bytes sha256Bytes(const std::uint8_t* data, std::size_t size);
Bytes sha256Bytes(const Bytes& data);

}  // namespace nshguard
