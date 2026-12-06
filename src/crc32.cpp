#include "rail50159/crc32.hpp"

namespace rail50159 {

const std::array<std::uint32_t, 256>& Crc32::table() noexcept {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> generated{};
        for (std::uint32_t index = 0; index < 256U; ++index) {
            std::uint32_t value = index;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value & 1U) ? (0xEDB88320U ^ (value >> 1)) : (value >> 1);
            }
            generated[index] = value;
        }
        return generated;
    }();
    return table;
}

void Crc32::update(const std::uint8_t* data, std::size_t length) {
    const auto& lookup = table();
    for (std::size_t index = 0; index < length; ++index) {
        crc_ = lookup[(crc_ ^ data[index]) & 0xFFU] ^ (crc_ >> 8);
    }
}

void Crc32::update(const Bytes& data) {
    update(data.data(), data.size());
}

std::uint32_t Crc32::value() const noexcept {
    return crc_ ^ 0xFFFFFFFFU;
}

void Crc32::reset() noexcept {
    crc_ = 0xFFFFFFFFU;
}

std::uint32_t Crc32::compute(const std::uint8_t* data, std::size_t length) {
    Crc32 crc;
    crc.update(data, length);
    return crc.value();
}

std::uint32_t Crc32::compute(const Bytes& data) {
    return compute(data.data(), data.size());
}

}  // namespace rail50159
