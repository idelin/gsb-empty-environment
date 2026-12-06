#pragma once

#include "ptp_security/ptp_types.hpp"

#include <cstdint>
#include <vector>

namespace ptpsec {

struct RawTlv {
    std::uint16_t type = 0;
    ByteVector value;
};

class PtpPacketBuilder {
public:
    PtpPacketBuilder(std::uint8_t message_type, std::uint8_t domain_number,
                     std::uint16_t sequence_id, const PortIdentity& source);

    PtpPacketBuilder& transportSpecific(std::uint8_t value);
    PtpPacketBuilder& flagField(std::uint16_t value);
    PtpPacketBuilder& correctionField(std::int64_t value);
    PtpPacketBuilder& reservedByte(std::uint8_t value);
    PtpPacketBuilder& controlField(std::uint8_t value);
    PtpPacketBuilder& logMessageInterval(std::uint8_t value);
    PtpPacketBuilder& messageBody(ByteVector body);
    PtpPacketBuilder& addTlv(std::uint16_t type, ByteVector value);

    const PtpHeader& header() const;
    const ByteVector& body() const;
    const std::vector<RawTlv>& tlvs() const;

    // Encodes the common header, fixed message body and non-authentication TLVs.
    // The header messageLength is filled with the resulting packet length.
    ByteVector build() const;

    static ByteVector encodeHeader(const PtpHeader& header);

    // Standard fixed bodies for the message types used by clock synchronization.
    static ByteVector syncBody(std::uint64_t origin_timestamp_ns = 0);
    static ByteVector followUpBody(std::uint64_t precise_origin_ns = 0);
    static ByteVector announceBody(std::uint8_t grandmaster_priority1 = 128,
                                   std::uint8_t grandmaster_priority2 = 128,
                                   std::uint8_t steps_removed = 0,
                                   std::uint8_t time_source = 0x20);

private:
    PtpHeader header_;
    ByteVector body_;
    std::vector<RawTlv> tlvs_;
};

} // namespace ptpsec
