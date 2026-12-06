#pragma once

#include "ptp_security/byte_io.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ptpsec {

constexpr std::uint16_t kPtpCommonHeaderSize = 34;
constexpr std::uint16_t kPtpTlvHeaderSize = 4;
constexpr std::uint16_t kAuthenticationTlvType = 0x0008;
constexpr std::uint8_t kPtpVersionPtp2 = 2;

constexpr std::uint8_t kAuthFlagReservedPresent = 0x01U;
constexpr std::uint8_t kAuthFlagSequenceNoPresent = 0x02U;
constexpr std::uint8_t kAuthFlagDisclosedKeyPresent = 0x04U;
constexpr std::uint8_t kAuthKnownFlagMask = 0x07U;

enum class PtpMessageType : std::uint8_t {
    Sync = 0x00,
    DelayRequest = 0x01,
    PdelayRequest = 0x02,
    PdelayResponse = 0x03,
    FollowUp = 0x04,
    DelayResponse = 0x05,
    PdelayResponseFollowUp = 0x06,
    Announce = 0x07,
    Signaling = 0x08,
    Management = 0x0D
};

struct PortIdentity {
    std::array<std::uint8_t, 8> clock_identity{};
    std::uint16_t port_number = 1;

    ByteVector encode() const;
    static PortIdentity decode(const std::uint8_t* data);
    std::string toString() const;

    bool operator==(const PortIdentity& other) const;
    bool operator!=(const PortIdentity& other) const;
};

struct PtpHeader {
    std::uint8_t message_type = 0;
    std::uint8_t transport_specific = 0;
    std::uint8_t version_ptp = kPtpVersionPtp2;
    std::uint16_t message_length = kPtpCommonHeaderSize;
    std::uint8_t domain_number = 0;
    std::uint8_t reserved_byte = 0;
    std::uint16_t flag_field = 0;
    std::uint64_t correction_field_raw = 0;
    std::array<std::uint8_t, 4> reserved_after_correction{};
    PortIdentity source_port_identity;
    std::uint16_t sequence_id = 0;
    std::uint8_t control_field = 0;
    std::uint8_t log_message_interval = 0;
};

struct Tlv {
    std::uint16_t type = 0;
    std::uint16_t length = 0; // Length of value, excluding the 4-byte TLV header.
    std::size_t offset = 0;  // Offset of tlvType within the parsed message.
    ByteVector value;
};

struct AuthenticationTlv {
    std::size_t tlv_offset = 0;
    std::uint16_t tlv_length_field = 0;
    std::uint8_t spp = 0;
    std::uint8_t sec_param_indicator = 0;
    std::uint32_t key_id = 0;

    ByteVector disclosed_key;
    ByteVector sequence_no;
    ByteVector reserved_field;
    ByteVector icv;

    std::size_t icv_offset = 0;
    std::size_t covered_length = 0;
    std::size_t actual_icv_length = 0;
    bool decoded = false;
};

struct PtpMessage {
    ByteVector raw;
    PtpHeader header;
    std::size_t tlv_start = kPtpCommonHeaderSize;
    std::vector<Tlv> tlvs;
    std::vector<AuthenticationTlv> authentication_tlvs;
};

struct AuthLayout {
    std::size_t expected_icv_length = 16;
    std::size_t disclosed_key_length = 0; // 0 means infer from remaining length.
    std::size_t sequence_no_length = 0;
    std::size_t reserved_length = 0;
};

} // namespace ptpsec
