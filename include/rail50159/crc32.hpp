#pragma once

#include <cstddef>
#include <cstdint>
#include <array>

#include "rail50159/common.hpp"

namespace rail50159 {

// CRC-32/ISO-HDLC safety code.
// Normal polynomial: 0x04C11DB7; reflected polynomial: 0xEDB88320.
// Initial value and final XOR value are both 0xFFFFFFFF.
class Crc32 {
public:
    Crc32() = default;

    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data);
    std::uint32_t value() const noexcept;
    void reset() noexcept;

    static std::uint32_t compute(const std::uint8_t* data, std::size_t length);
    static std::uint32_t compute(const Bytes& data);

private:
    static const std::array<std::uint32_t, 256>& table() noexcept;
    std::uint32_t crc_ = 0xFFFFFFFFU;
};

}  // namespace rail50159
