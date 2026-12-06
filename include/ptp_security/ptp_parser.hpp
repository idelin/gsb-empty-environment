#pragma once

#include "ptp_security/status.hpp"
#include "ptp_security/ptp_types.hpp"

#include <string>

namespace ptpsec {

struct ParseResult {
    bool ok = false;
    Status status = Status::MalformedPacket;
    std::string error;
    PtpMessage message;
};

struct AuthDecodeResult {
    bool ok = false;
    Status status = Status::InvalidIcvLength;
    std::string error;
    AuthenticationTlv auth;
};

// Parses the declared PTP message length and walks the complete TLV chain.
// Message-specific fixed bodies are skipped for the common PTP message types;
// a header-direct TLV chain is also accepted for management/simplified frames.
ParseResult parsePtpMessage(const ByteVector& packet);

// Splits an Authentication TLV value according to the selected security
// profile. The ICV is the final field, as required by IEEE 1588-2019 16.14.
AuthDecodeResult decodeAuthenticationTlv(const Tlv& tlv, const AuthLayout& layout);

// Convenience decoder used when the default 128-bit ICV profile is sufficient.
AuthDecodeResult decodeAuthenticationTlv(const Tlv& tlv);

// Parses only the fixed Authentication TLV prefix before optional field splitting.
AuthenticationTlv parseAuthenticationBase(const Tlv& tlv);

std::string replayKeyString(std::uint8_t domain, const PortIdentity& source,
                           std::uint8_t message_type, std::uint8_t spp);

} // namespace ptpsec
