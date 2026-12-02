#pragma once

// Decoder for DLMS/COSEM AssociationRequest (AARQ, tag 0x60) and
// AssociationResponse (AARE, tag 0x61) ACSE APDUs.
//
// The decoder walks the BER SEQUENCE content and dispatches the ACSE context
// fields by their context tag number. It tolerates both IMPLICIT wire forms
// (raw OID content / raw OCTET STRING value) and the EXPLICIT wrapping used
// by many DLMS encoders (`A1 .. 06 .. OID`, `A4 .. 04 08 <title>`).

#include "dlms/ber.hpp"
#include "dlms/common.hpp"
#include "dlms/error.hpp"

namespace dlms {

// Semantic classification of the application context OID.
enum class ApplicationContextKind {
    Unknown,
    LnNoCiphering,        // 2.16.756.5.8.1.1  (plaintext LN -> downgrade)
    LnWithCiphering,      // 2.16.756.5.8.1.2  (required)
    SnNoCiphering,        // 2.16.756.5.8.1.3
    SnWithCiphering       // 2.16.756.5.8.1.4
};

enum class MechanismKind {
    Unknown,
    HlsGmacMechanism5     // 2.16.756.5.8.2.5 (required)
};

ApplicationContextKind classify_application_context(const std::string& oid_dotted);
MechanismKind classify_mechanism(const std::string& oid_dotted);

struct AssociationData {
    std::string application_context_oid;  // dotted OID (empty if absent)
    std::string mechanism_oid;            // dotted OID (empty if absent)

    // AARQ fields
    Bytes calling_ap_title;               // [4]  sender (client) System Title, 8 bytes
    Bytes called_ap_title;                // [8]  receiver (server) System Title, 8 bytes
    Bytes calling_authentication_value;   // [3]  CtoS challenge

    // AARE fields
    Bytes responding_ap_title;            // [4]  sender (server) System Title, 8 bytes
    Bytes responding_authentication_value;// [10] StoC challenge

    bool has_result = false;
    std::uint64_t association_result = 0;  // [2] AARE result: 0 = accepted
    bool has_diagnostic = false;
    std::uint64_t source_diagnostic = 0;   // [3]
};

struct AarqMessage {
    std::uint8_t tag = 0x60;
    AssociationData data;
    std::size_t total_length = 0;
};

struct AareMessage {
    std::uint8_t tag = 0x61;
    AssociationData data;
    std::size_t total_length = 0;
};

// Strictly parse a complete AARQ APDU (first byte must be 0x60).
Result<AarqMessage> parse_aarq(ByteView apdu);

// Strictly parse a complete AARE APDU (first byte must be 0x61).
Result<AareMessage> parse_aare(ByteView apdu);

// Validate challenge length rules (8..64 octets).
Status validate_challenge(ByteView challenge, const char* direction);

// Validate an 8-byte System Title field.
Status validate_system_title(ByteView title, const char* field_name);

}  // namespace dlms
