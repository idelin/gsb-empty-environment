#pragma once

#include "rplsec/crypto.hpp"
#include "rplsec/protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rplsec {

class SecureRplCodec {
public:
    static bool parseSecuritySection(const std::uint8_t* data,
                                     std::size_t length,
                                     SecuritySection& security,
                                     std::size_t& securityLength,
                                     ErrorCode& error);

    static bool encodeSecuritySection(const SecuritySection& security,
                                      std::vector<std::uint8_t>& output,
                                      ErrorCode& error);

    // Seals a complete ICMPv6 RPL control frame. The caller supplies the
    // link-layer source identifier and the AES-128 key; security.counter,
    // security.kim, and security.level select the wire representation.
    static bool seal(const RplControlMessage& message, const Aes128Key& key,
                     const SourceId& sourceId,
                     std::vector<std::uint8_t>& packet, ErrorCode& error);

    static bool open(const std::uint8_t* data, std::size_t length,
                     const Aes128Key& key, const SourceId& sourceId,
                     RplControlMessage& message, ErrorCode& error);

    static bool open(const std::vector<std::uint8_t>& packet,
                     const Aes128Key& key, const SourceId& sourceId,
                     RplControlMessage& message, ErrorCode& error) {
        return open(packet.data(), packet.size(), key, sourceId, message,
                    error);
    }
};

} // namespace rplsec
