#pragma once

#include <cstddef>
#include <cstdint>

namespace dmrpsync {

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no xorout.
// Used for both the Privacy Indicator header and every EMB/LC fragment.
class Crc16Ccitt {
public:
    explicit Crc16Ccitt(uint16_t init = 0xFFFFu) : crc_(init) {}

    void update(uint8_t byte);
    void update(const uint8_t* data, size_t length);

    uint16_t checksum() const { return crc_; }
    void reset(uint16_t init = 0xFFFFu) { crc_ = init; }

    static uint16_t compute(const uint8_t* data, size_t length,
                           uint16_t init = 0xFFFFu);
    static bool verify(const uint8_t* data, size_t length,
                       uint16_t expected, uint16_t init = 0xFFFFu);

private:
    uint16_t crc_;
};

uint16_t crc16CcittFalse(const uint8_t* data, size_t length);

} // namespace dmrpsync
