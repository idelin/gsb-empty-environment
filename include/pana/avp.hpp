// PANA AVP (Attribute-Value Pair) encoding/decoding per RFC 5191 section 10.3.
//
// Wire layout (network byte order):
//   0..3   AVP Code (uint32)
//   4      AVP Flags (bit 7 = 'V' Vendor-Specific)
//   5      Reserved (MUST be zero; enforced by this engine)
//   6..7   AVP Length (uint16): number of octets in the Value field ONLY,
//          the Code/Flags/Reserved/Length/Vendor-Id header is not counted.
//   8..11  Vendor-Id (uint32, present iff V is set)
//   ...    AVP Value
//   ...    zero padding so that the whole AVP is 4-byte aligned.
#pragma once

#include "pana/common.hpp"

namespace pana {

// Standard PANA AVP codes (RFC 5191 / IANA pana-parameters).
constexpr std::uint32_t AVP_CODE_AUTH = 1;
constexpr std::uint32_t AVP_CODE_EAP_PAYLOAD = 2;
constexpr std::uint32_t AVP_CODE_INTEGRITY_ALGORITHM = 3;
constexpr std::uint32_t AVP_CODE_KEY_ID = 4;
constexpr std::uint32_t AVP_CODE_NONCE = 5;
constexpr std::uint32_t AVP_CODE_PRF_ALGORITHM = 6;
constexpr std::uint32_t AVP_CODE_RESULT_CODE = 7;
constexpr std::uint32_t AVP_CODE_SESSION_LIFETIME = 8;
constexpr std::uint32_t AVP_CODE_TERMINATION_CAUSE = 9;

// AVP flags.
constexpr std::uint8_t AVP_FLAG_VENDOR = 0x80;
constexpr std::uint8_t AVP_FLAG_RESERVED_MASK = static_cast<std::uint8_t>(~AVP_FLAG_VENDOR);

// Base AVP header size (Code + Flags + Reserved + Length).
constexpr std::size_t AVP_BASE_HEADER_SIZE = 8;
constexpr std::size_t AVP_VENDOR_ID_SIZE = 4;
constexpr std::size_t AVP_ALIGNMENT = 4;

struct Avp {
    std::uint32_t code = 0;
    std::uint8_t flags = 0;
    std::uint32_t vendorId = 0;  // meaningful only when vendor() is true
    Bytes value;

    bool vendor() const noexcept { return (flags & AVP_FLAG_VENDOR) != 0; }
    bool hasReservedFlagBits() const noexcept {
        return (flags & AVP_FLAG_RESERVED_MASK) != 0;
    }

    // Total on-wire size including header, optional Vendor-Id and alignment padding.
    std::size_t wireSize() const;

    Bytes encode() const;

    // Typed value accessors (throw PanaException(BadAvpLength) on wrong width).
    std::uint32_t asU32() const;

    static Avp u32Value(std::uint32_t code, std::uint32_t value, bool vendor = false,
                        std::uint32_t vendorId = 0);
    static Avp octetValue(std::uint32_t code, Bytes value, bool vendor = false,
                          std::uint32_t vendorId = 0);
};

// Parse exactly one AVP whose bytes start at `data`; `regionLength` is the
// number of bytes remaining in the enclosing AVP list. Returns the AVP and
// sets `consumed` to the padded stride (multiple of 4). Throws PanaException
// on any framing violation.
Avp parseAvp(const Byte* data, std::size_t regionLength, std::size_t& consumed);

// Parse a complete, 4-byte-aligned AVP list. Every AVP boundary, length
// boundary, Vendor flag and trailing padding byte is validated.
std::vector<Avp> parseAvpList(const Byte* data, std::size_t length);
std::vector<Avp> parseAvpList(const Bytes& data);

// Find the first AVP with the given code (and optional vendor id), or nullptr.
const Avp* findAvp(const std::vector<Avp>& avps, std::uint32_t code);
Avp* findAvpMutable(std::vector<Avp>& avps, std::uint32_t code);

}  // namespace pana
