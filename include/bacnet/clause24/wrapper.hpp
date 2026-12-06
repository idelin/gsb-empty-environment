#pragma once

#include <array>
#include <cstdint>

#include "bacnet/clause24/aes128.hpp"
#include "bacnet/clause24/bytes.hpp"
#include "bacnet/clause24/result.hpp"

namespace bacnet::clause24 {

constexpr std::size_t kSignatureLength = 16;
constexpr std::size_t kFixedHeaderLength = 16; // Control..Timestamp

// Control octet bit layout (ASHRAE 135 Clause 24 convention, high bit first).
enum ControlBit : std::uint8_t {
    kControlPayloadEncrypted = 0x80u,
    kControlAuthenticationIncluded = 0x40u,
    kControlDoNotUnwrap = 0x20u,
    kControlDoNotDecrypt = 0x10u,
    kControlDestinationSpecified = 0x08u,
    kControlSourceSpecified = 0x04u,
    kControlReservedMask = 0x03u
};

struct Control {
    std::uint8_t raw = 0;
    bool payloadEncrypted = false;
    bool authenticationIncluded = false;
    bool doNotUnwrap = false;
    bool doNotDecrypt = false;
    bool destinationSpecified = false;
    bool sourceSpecified = false;

    static Control fromByte(std::uint8_t value);
    static Control make(bool payloadEncrypted, bool authenticationIncluded,
                        bool doNotUnwrap, bool doNotDecrypt,
                        bool destinationSpecified, bool sourceSpecified);
    std::uint8_t toByte() const;
};

// BACnet network address carried by the optional address fields:
//   DNET/SNET (2 octets, big-endian) + DLEN/SLEN (1 octet) + MAC bytes.
struct BACnetAddress {
    std::uint16_t network = 0;
    Bytes mac;

    bool present() const { return !mac.empty(); }
};

struct WrapperHeader {
    Control control;
    std::uint8_t keyRevision = 1;
    std::uint16_t keyIdentifier = 0;
    std::uint32_t sourceDeviceInstance = 0;
    std::uint32_t messageId = 0;
    std::uint32_t timestamp = 0;
    BACnetAddress destination;
    BACnetAddress source;
};

struct ParsedWrapper {
    WrapperHeader header;
    Bytes body;                 // plaintext payload or ciphertext
    Bytes signature;             // exactly kSignatureLength when authenticated
    std::size_t macCoveredLength = 0; // prefix length covered by HMAC
};

// Serialize a Security Wrapper.  When `header.control.authenticationIncluded`
// is set, `hmacKey` must point at the 32-byte HMAC key and the trailing
// 16-byte truncated tag is appended.  `body` is the already-processed payload
// (plaintext for E=0, CBC ciphertext for E=1).
Result<Bytes> encodeWrapper(const WrapperHeader& header, ByteView body,
                            const std::array<Byte, 32>* hmacKey);

// Structural decode only: bounds checks, address lengths and signature
// placement.  Crypto, policy and replay checks live in SecurityEngine.
Result<ParsedWrapper> parseWrapper(ByteView frame);

// Semantic validation of Control combinations (invariant 1 and 3).
Status validateControl(const Control& control);

std::array<Byte, kSignatureLength> computeWrapperSignature(
    ByteView coveredPrefix, const std::array<Byte, 32>& hmacKey);

bool verifyWrapperSignature(ByteView coveredPrefix,
                           ByteView signature,
                           const std::array<Byte, 32>& hmacKey);

} // namespace bacnet::clause24
