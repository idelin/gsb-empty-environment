#ifndef LLDP_TEST_HELPERS_HPP
#define LLDP_TEST_HELPERS_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "lldp/tlv_codec.hpp"

namespace lldp_test {

using Bytes = std::vector<std::uint8_t>;

inline void put_tlv(Bytes& out, std::uint8_t type, const Bytes& value) {
    lldp::AppendTlv(out, type, value);
}

inline void put_tlv(Bytes& out, std::uint8_t type,
                    const std::uint8_t* data, std::size_t length) {
    lldp::AppendTlv(out, type, data, length);
}

inline void put_end(Bytes& out) {
    lldp::AppendTlvHeader(
        out, static_cast<std::uint8_t>(lldp::TlvType::kEndOfLldpdu), 0);
}

inline Bytes tlv(std::uint8_t type, const Bytes& value) {
    Bytes out;
    put_tlv(out, type, value);
    return out;
}

inline Bytes mandatory_tlvs(std::uint8_t chassis_subtype,
                            Bytes chassis_value,
                            std::uint8_t port_subtype,
                            Bytes port_value,
                            std::uint16_t ttl) {
    Bytes out;
    Bytes chassis = {chassis_subtype};
    chassis.insert(chassis.end(), chassis_value.begin(), chassis_value.end());
    Bytes port = {port_subtype};
    port.insert(port.end(), port_value.begin(), port_value.end());
    put_tlv(out, 1, chassis);
    put_tlv(out, 2, port);
    put_tlv(out, 3,
            Bytes{static_cast<std::uint8_t>(ttl >> 8),
                  static_cast<std::uint8_t>(ttl & 0xFF)});
    return out;
}

inline Bytes valid_frame(std::uint16_t ttl = 120) {
    Bytes out = mandatory_tlvs(
        4, Bytes{0x00, 0x11, 0x22, 0x33, 0x44, 0x55},
        7, Bytes{'p', 'o', 'r', 't', '1'}, ttl);
    put_end(out);
    return out;
}

inline lldp::LldpFrame sample_frame(std::uint16_t ttl = 120) {
    lldp::LldpFrame frame;
    frame.chassis_id.subtype = 4;
    frame.chassis_id.value = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    frame.port_id.subtype = 7;
    frame.port_id.value = {'e', 't', 'h', '0'};
    frame.ttl_seconds = ttl;
    frame.has_system_name = true;
    frame.system_name = "leaf-01";
    return frame;
}

} // namespace lldp_test

#endif // LLDP_TEST_HELPERS_HPP
