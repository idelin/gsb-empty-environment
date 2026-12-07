#include "dmrpsync/crc16.hpp"

#include <array>

namespace dmrpsync {

namespace {

const std::array<uint16_t, 256>& crcTable() {
    static const std::array<uint16_t, 256> table = [] {
        std::array<uint16_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint16_t c = static_cast<uint16_t>(i << 8);
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 0x8000u)
                        ? static_cast<uint16_t>((c << 1) ^ 0x1021u)
                        : static_cast<uint16_t>(c << 1);
            }
            t[i] = c;
        }
        return t;
    }();
    return table;
}

} // namespace

void Crc16Ccitt::update(uint8_t byte) {
    const uint8_t index = static_cast<uint8_t>((crc_ >> 8) ^ byte);
    crc_ = static_cast<uint16_t>((crc_ << 8) ^ crcTable()[index]);
}

void Crc16Ccitt::update(const uint8_t* data, size_t length) {
    if (data == nullptr) {
        return;
    }
    for (size_t i = 0; i < length; ++i) {
        update(data[i]);
    }
}

uint16_t Crc16Ccitt::compute(const uint8_t* data, size_t length,
                             uint16_t init) {
    Crc16Ccitt crc(init);
    crc.update(data, length);
    return crc.checksum();
}

bool Crc16Ccitt::verify(const uint8_t* data, size_t length,
                        uint16_t expected, uint16_t init) {
    return compute(data, length, init) == expected;
}

uint16_t crc16CcittFalse(const uint8_t* data, size_t length) {
    return Crc16Ccitt::compute(data, length);
}

} // namespace dmrpsync
