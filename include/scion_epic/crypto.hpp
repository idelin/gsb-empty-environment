#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace scion_epic {

using Key = std::array<std::uint8_t, 16>;
using Block = std::array<std::uint8_t, 16>;
using Mac6 = std::array<std::uint8_t, 6>;
using Mac4 = std::array<std::uint8_t, 4>;

class Aes128 {
public:
    explicit Aes128(const Key& key);

    void encrypt_block(const Block& in, Block& out) const;
    Block encrypt_block(const Block& in) const;

private:
    std::array<std::uint8_t, 176> round_keys_{};
};

// RFC 4493 AES-128-CMAC.
Block aes128_cmac(const Key& key, const std::uint8_t* data, std::size_t size);

// CBC-MAC with a zero IV. The input must be block aligned.
Block aes128_cbc_mac(const Key& key, const std::uint8_t* data, std::size_t size);

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size);

}  // namespace scion_epic
