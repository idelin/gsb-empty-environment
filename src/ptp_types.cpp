#include "ptp_security/ptp_types.hpp"

#include <cstdio>

namespace ptpsec {

ByteVector PortIdentity::encode() const {
    ByteVector result(10);
    for (int i = 0; i < 8; ++i) {
        result[i] = clock_identity[i];
    }
    writeBe16(result.data() + 8, port_number);
    return result;
}

PortIdentity PortIdentity::decode(const std::uint8_t* data) {
    PortIdentity identity;
    for (int i = 0; i < 8; ++i) {
        identity.clock_identity[i] = data[i];
    }
    identity.port_number = readBe16(data + 8);
    return identity;
}

std::string PortIdentity::toString() const {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%02x%02x%02x%02x%02x%02x%02x%02x:%u",
                  clock_identity[0], clock_identity[1], clock_identity[2],
                  clock_identity[3], clock_identity[4], clock_identity[5],
                  clock_identity[6], clock_identity[7], port_number);
    return buffer;
}

bool PortIdentity::operator==(const PortIdentity& other) const {
    return clock_identity == other.clock_identity && port_number == other.port_number;
}

bool PortIdentity::operator!=(const PortIdentity& other) const {
    return !(*this == other);
}

} // namespace ptpsec
