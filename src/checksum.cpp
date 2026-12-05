#include "eigrpsec/checksum.hpp"

#include <cstring>

namespace eigrpsec {

uint16_t ipOnesComplementChecksum(const uint8_t* data, std::size_t length) {
    uint32_t sum = 0;
    std::size_t index = 0;

    for (; index + 1 < length; index += 2) {
        sum += (uint32_t(data[index]) << 8) | uint32_t(data[index + 1]);
    }
    if (index < length) {
        // Odd trailing octet is the high byte of a 16-bit word.
        sum += uint32_t(data[index]) << 8;
    }

    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum & 0xffffu);
}

uint16_t ipOnesComplementChecksum(const std::vector<uint8_t>& data) {
    return ipOnesComplementChecksum(data.data(), data.size());
}

void patchEigrpChecksum(std::vector<uint8_t>& packet) {
    if (packet.size() < 4) {
        return;
    }
    packet[2] = 0;
    packet[3] = 0;
    const uint16_t checksum = ipOnesComplementChecksum(packet.data(), packet.size());
    packet[2] = static_cast<uint8_t>(checksum >> 8);
    packet[3] = static_cast<uint8_t>(checksum & 0xff);
}

uint16_t eigrpChecksumWithFieldZeroed(const uint8_t* packet, std::size_t length) {
    if (length < 4) {
        return 0;
    }
    std::vector<uint8_t> zeroed(packet, packet + length);
    zeroed[2] = 0;
    zeroed[3] = 0;
    return ipOnesComplementChecksum(zeroed);
}

} // namespace eigrpsec
