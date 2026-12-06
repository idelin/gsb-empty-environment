#include "ptp_security/ptp_builder.hpp"

#include <cstring>
#include <utility>

namespace ptpsec {

PtpPacketBuilder::PtpPacketBuilder(std::uint8_t message_type, std::uint8_t domain_number,
                                   std::uint16_t sequence_id, const PortIdentity& source) {
    header_.message_type = message_type & 0x0F;
    header_.domain_number = domain_number;
    header_.sequence_id = sequence_id;
    header_.source_port_identity = source;
}

PtpPacketBuilder& PtpPacketBuilder::transportSpecific(std::uint8_t value) {
    header_.transport_specific = value;
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::flagField(std::uint16_t value) {
    header_.flag_field = value;
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::correctionField(std::int64_t value) {
    header_.correction_field_raw = static_cast<std::uint64_t>(value);
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::reservedByte(std::uint8_t value) {
    header_.reserved_byte = value;
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::controlField(std::uint8_t value) {
    header_.control_field = value;
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::logMessageInterval(std::uint8_t value) {
    header_.log_message_interval = value;
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::messageBody(ByteVector body) {
    body_ = std::move(body);
    return *this;
}

PtpPacketBuilder& PtpPacketBuilder::addTlv(std::uint16_t type, ByteVector value) {
    tlvs_.push_back(RawTlv{type, std::move(value)});
    return *this;
}

const PtpHeader& PtpPacketBuilder::header() const {
    return header_;
}

const ByteVector& PtpPacketBuilder::body() const {
    return body_;
}

const std::vector<RawTlv>& PtpPacketBuilder::tlvs() const {
    return tlvs_;
}

ByteVector PtpPacketBuilder::encodeHeader(const PtpHeader& header) {
    ByteVector packet(kPtpCommonHeaderSize, 0);
    packet[0] = static_cast<std::uint8_t>(((header.transport_specific & 0x0F) << 4) |
                                          (header.message_type & 0x0F));
    packet[1] = kPtpVersionPtp2;
    writeBe16(packet.data() + 2, header.message_length);
    packet[4] = header.domain_number;
    packet[5] = header.reserved_byte;
    writeBe16(packet.data() + 6, header.flag_field);
    writeBe64(packet.data() + 8, header.correction_field_raw);
    std::memcpy(packet.data() + 16, header.reserved_after_correction.data(), 4);
    const ByteVector source = header.source_port_identity.encode();
    std::memcpy(packet.data() + 20, source.data(), source.size());
    writeBe16(packet.data() + 30, header.sequence_id);
    packet[32] = header.control_field;
    packet[33] = header.log_message_interval;
    return packet;
}

ByteVector PtpPacketBuilder::build() const {
    std::size_t tlv_bytes = 0;
    for (const RawTlv& tlv : tlvs_) {
        tlv_bytes += kPtpTlvHeaderSize + tlv.value.size();
    }

    PtpHeader encoded_header = header_;
    encoded_header.message_length = static_cast<std::uint16_t>(
        kPtpCommonHeaderSize + body_.size() + tlv_bytes);

    ByteVector packet = encodeHeader(encoded_header);
    packet.insert(packet.end(), body_.begin(), body_.end());
    for (const RawTlv& tlv : tlvs_) {
        ByteVector header(kPtpTlvHeaderSize);
        writeBe16(header.data(), tlv.type);
        writeBe16(header.data() + 2, static_cast<std::uint16_t>(tlv.value.size()));
        packet.insert(packet.end(), header.begin(), header.end());
        packet.insert(packet.end(), tlv.value.begin(), tlv.value.end());
    }
    return packet;
}

ByteVector PtpPacketBuilder::syncBody(std::uint64_t origin_timestamp_ns) {
    ByteVector body(10);
    const std::uint64_t seconds = origin_timestamp_ns / 1'000'000'000ULL;
    const std::uint32_t nanoseconds =
        static_cast<std::uint32_t>(origin_timestamp_ns % 1'000'000'000ULL);
    std::uint8_t seconds_bytes[8];
    writeBe64(seconds_bytes, seconds);
    std::memcpy(body.data(), seconds_bytes + 2, 6); // UInteger48 seconds.
    writeBe32(body.data() + 6, nanoseconds);
    return body;
}

ByteVector PtpPacketBuilder::followUpBody(std::uint64_t precise_origin_ns) {
    return syncBody(precise_origin_ns);
}

ByteVector PtpPacketBuilder::announceBody(std::uint8_t grandmaster_priority1,
                                         std::uint8_t grandmaster_priority2,
                                         std::uint8_t steps_removed,
                                         std::uint8_t time_source) {
    ByteVector body(29, 0);
    // originTimestamp: 10 bytes
    writeBe64(body.data(), 0);
    writeBe32(body.data() + 6, 0);
    // currentUtcOffset at 10..11
    writeBe16(body.data() + 10, 37);
    body[12] = 0; // reserved
    body[13] = grandmaster_priority1;
    body[14] = 0x00; // clockClass
    body[15] = 0x33; // clockAccuracy
    writeBe16(body.data() + 16, 0x0400); // offsetScaledLogVariance
    for (int i = 0; i < 8; ++i) {
        body[18 + i] = static_cast<std::uint8_t>(0x01 + i); // grandmasterIdentity
    }
    body[26] = grandmaster_priority2;
    body[27] = steps_removed;
    body[28] = time_source;
    return body;
}

} // namespace ptpsec
