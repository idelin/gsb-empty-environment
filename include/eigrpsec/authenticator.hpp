// eigrpsec/authenticator.hpp - HMAC-SHA256 authentication policy, verification
// and signed-packet construction for EIGRP Authentication TLV 0x0002.
#pragma once

#include "eigrpsec/address.hpp"
#include "eigrpsec/auth_tlv.hpp"
#include "eigrpsec/keychain.hpp"
#include "eigrpsec/packet.hpp"
#include "eigrpsec/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eigrpsec {

// Authentication enforcement mode. The security component always operates in
// mandatory SHA-256 mode: packets without an Authentication TLV or carrying
// the legacy MD5 Auth Type (2) are rejected before any state-machine update.
enum class AuthMode {
    RequireSha256,
};

struct AuthVerdict {
    bool authenticated = false;
    RejectReason reason = RejectReason::None;
    std::string detail;
    std::optional<AuthTlv> auth;
    uint32_t keyId = 0;
    uint32_t keySequence = 0;
};

// Verifies the Authentication TLV of an already structurally parsed packet.
// `nowMs` is the caller's monotonic wall-clock for key validity windows.
AuthVerdict verifyAuthentication(const ParsedPacket& packet,
                                 const IpAddress& sourceAddress,
                                 const KeyChain& keyChain,
                                 uint64_t nowMs,
                                 AuthMode mode = AuthMode::RequireSha256);

// Signs an EIGRP packet with HMAC-SHA256 and embeds an Authentication TLV
// (Auth Type 3) as the first TLV. The MAC input covers the checksum-zeroed
// header, all TLVs with the digest region zeroed, the source address and the
// AS binding domain. The returned packet has a valid RFC 1071 checksum.
std::vector<uint8_t> signEigrpPacket(const EigrpHeader& header,
                                      const std::vector<Tlv>& otherTlvs,
                                      const IpAddress& sourceAddress,
                                      const Key& signingKey,
                                      uint32_t keySequence);

// Builds an unsigned EIGRP packet (checksum valid) with the supplied TLVs.
std::vector<uint8_t> buildUnsignedPacket(const EigrpHeader& header,
                                         const std::vector<Tlv>& tlvs);

} // namespace eigrpsec
