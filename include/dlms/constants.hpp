#pragma once

#include <cstdint>

namespace dlms::constants {

// ---------------------------------------------------------------------------
// DLMS/COSEM APDU tags (IEC 62056-5-3 / Green Book)
// ---------------------------------------------------------------------------

constexpr std::uint8_t kAarqTag = 0x60;  // AssociationRequest  [APPLICATION 0]
constexpr std::uint8_t kAareTag = 0x61;  // AssociationResponse [APPLICATION 1]

// Global-ciphering (glo) APDU tags.
constexpr std::uint8_t kGloInitiateRequest = 0x21;
constexpr std::uint8_t kGloInitiateResponse = 0x28;
constexpr std::uint8_t kGloReadRequest = 0x25;
constexpr std::uint8_t kGloReadResponse = 0x2C;
constexpr std::uint8_t kGloWriteRequest = 0x66;
constexpr std::uint8_t kGloWriteResponse = 0x67;
constexpr std::uint8_t kGloActionRequest = 0xCB;   // glo_actionRequest
constexpr std::uint8_t kGloActionResponse = 0xCF;  // glo_actionResponse

// Plain xDLMS APDU tags carried inside a protected frame.
constexpr std::uint8_t kActionRequestTag = 0xC3;
constexpr std::uint8_t kActionResponseTag = 0xC4;
// (GET/SET/ACCESS tags are parsed generically by tag byte; the security
// gate in this library focuses on ACTION/WRITE OBIS operations.)

// ---------------------------------------------------------------------------
// Application context names (Green Book Table 91)
// OID arc: 2.16.756.5.8.1 = COSEM application context names
// ---------------------------------------------------------------------------

constexpr const char* kOidLnNoCiphering = "2.16.756.5.8.1.1";
constexpr const char* kOidLnWithCiphering = "2.16.756.5.8.1.2";
constexpr const char* kOidSnNoCiphering = "2.16.756.5.8.1.3";
constexpr const char* kOidSnWithCiphering = "2.16.756.5.8.1.4";

// ---------------------------------------------------------------------------
// Authentication mechanism names (Green Book Table 92)
// OID arc: 2.16.756.5.8.2 = COSEM authentication mechanism names.
// Leaf 5 is "HLS with GMAC" (authentication-mechanism 5, Table 51).
// ---------------------------------------------------------------------------

constexpr const char* kOidHlsGmacMechanism5 = "2.16.756.5.8.2.5";

// Older/alias encodings seen in deployed stacks and test vectors. The parser
// accepts the canonical mechanism-5 OID and these aliases as HLS-GMAC.
constexpr const char* kOidHlsGmacLegacyAlias = "2.16.756.5.8.2.4";

// ---------------------------------------------------------------------------
// Security Control byte (Green Book Table 45)
//   bits 0..3 : security suite identifier (0 = Suite 0 AES-128-GCM,
//               1 = Suite 1, 2 = Suite 2)
//   bit 4 0x10: authentication present
//   bit 5 0x20: encryption present
//   bit 6 0x40: key set (0 unicast, 1 broadcast)
//   bit 7 0x80: compression
// ---------------------------------------------------------------------------

constexpr std::uint8_t kScSuiteMask = 0x0F;
constexpr std::uint8_t kScAuthentication = 0x10;
constexpr std::uint8_t kScEncryption = 0x20;
constexpr std::uint8_t kScKeySetBroadcast = 0x40;
constexpr std::uint8_t kScCompression = 0x80;

constexpr std::uint8_t kMaxSecuritySuite = 2;

// ---------------------------------------------------------------------------
// Well-known COSEM objects used by the four-pass HLS-GMAC exchange and by
// the remote disconnect (breaker) control.
// ---------------------------------------------------------------------------

// Association Logical Name object: class_id = 15, LN = 0.0.40.0.0.255.
constexpr std::uint16_t kClassIdAssociationLn = 15;
constexpr std::uint8_t kObisAssociationLn[6] = {0x00, 0x00, 0x28, 0x00, 0x00, 0xFF};
// reply_to_HLS_authentication is method id 1 of the Association LN object.
constexpr std::uint8_t kMethodReplyToHlsAuthentication = 1;

// Disconnect control (breaker/load switch): class_id = 70,
// LN = 0.0.96.3.10.255. Method 1 = remote disconnect (open),
// method 2 = remote reconnect (close).
constexpr std::uint16_t kClassIdDisconnectControl = 70;
constexpr std::uint8_t kObisDisconnectControl[6] = {0x00, 0x00, 0x60, 0x03, 0x0A, 0xFF};
constexpr std::uint8_t kMethodRemoteDisconnect = 1;
constexpr std::uint8_t kMethodRemoteReconnect = 2;

// A-XDR Data type tags used inside xDLMS APDUs.
constexpr std::uint8_t kAxdrOctetString = 0x09;
constexpr std::uint8_t kAxdrBoolean = 0x03;
constexpr std::uint8_t kAxdrUnsigned8 = 0x11;

}  // namespace dlms::constants
