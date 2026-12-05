// eigrpsec/auth_tlv.hpp - EIGRP Authentication TLV (Type 0x0002) codec and
// the canonical HMAC-SHA256 signing-input construction.
#pragma once

#include "eigrpsec/address.hpp"
#include "eigrpsec/packet.hpp"
#include "eigrpsec/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <array>
#include <vector>

namespace eigrpsec {

constexpr uint16_t kAuthTlvType = 0x0002;

// Authentication Type values carried inside the TLV (RFC 7868 6.7.2).
constexpr uint16_t kAuthTypeMd5Legacy = 0x0002; // Legacy MD5, rejected in SHA-256 mode.
constexpr uint16_t kAuthTypeSha256 = 0x0003;    // HMAC-SHA-256.

constexpr uint16_t kMd5DigestLength = 16;
constexpr uint16_t kSha256DigestLength = 32;

// Fixed portion of the Authentication TLV *Value*:
//   AuthType u16 | KeySize u16 | KeyID u32 | KeySequence u32 | Reserved[8]
// The 8 reserved octets are the zero Nullpad observed in Cisco SHA-256
// captures (the complete SHA-256 TLV is 56 octets on the wire).
constexpr std::size_t kAuthValueFixedLength = 20;
// Digest offset relative to the start of the TLV (4-byte TLV header + 20).
constexpr std::size_t kAuthDigestOffsetInTlv = 4 + kAuthValueFixedLength; // 24

struct AuthTlv {
    uint16_t authType = kAuthTypeSha256;
    uint16_t keySize = kSha256DigestLength;
    uint32_t keyId = 0;
    uint32_t keySequence = 0;
    std::array<uint8_t, 8> reserved{};
    std::vector<uint8_t> digest;

    std::vector<uint8_t> encodeValue() const;
    std::vector<uint8_t> encode() const; // Full TLV: Type + Length + Value.
};

// Decodes and strictly validates an Authentication TLV value.
bool decodeAuthTlv(const ParsedTlv& tlv, AuthTlv& output, std::string& error);

// Absolute offset of the digest field inside a parsed packet.
std::size_t authDigestAbsoluteOffset(const ParsedTlv& authTlv);

// Builds the exact byte string authenticated by HMAC:
//   packet with header checksum field zeroed and the Authentication TLV
//   digest region zeroed, followed by the source address octets
//   (4 for IPv4, 16 for IPv6) and the AS number as big-endian u16.
std::vector<uint8_t> buildSigningInput(const std::vector<uint8_t>& packet,
                                       const ParsedTlv& authTlv,
                                       const IpAddress& sourceAddress,
                                       uint16_t autonomousSystem);

// Convenience: HMAC-SHA256 over the canonical signing input.
Sha256Digest computeEigrpHmac(const std::vector<uint8_t>& packet,
                              const ParsedTlv& authTlv,
                              const IpAddress& sourceAddress,
                              uint16_t autonomousSystem,
                              const std::vector<uint8_t>& keySecret);

} // namespace eigrpsec
