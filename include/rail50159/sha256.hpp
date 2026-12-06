#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "rail50159/common.hpp"

namespace rail50159 {

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data);
    std::array<std::uint8_t, 32> finalize();

    static std::array<std::uint8_t, 32> hash(const std::uint8_t* data, std::size_t length);
    static Bytes hashBytes(const Bytes& data);

private:
    void compressBlock(const std::uint8_t block[64]);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;
};

}  // namespace rail50159
