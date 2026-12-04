#pragma once

#include "isa100/types.hpp"

namespace isa100 {

// Security Level is the low 3 bits of the Security Control octet, matching
// the IEEE 802.15.4 / ISA100.11a CCM* security-level encoding.
enum class SecurityLevel : std::uint8_t {
    None = 0,
    Mic32 = 1,
    Mic64 = 2,
    Mic128 = 3,
    EncOnly = 4,
    EncMic32 = 5,
    EncMic64 = 6,
    EncMic128 = 7,
};

// Key Identifier Mode is bits 3..4 of the Security Control octet.
enum class KeyIdMode : std::uint8_t {
    Implicit = 0,        // no Key Source / Key Index on the wire
    KeyIndex = 1,       // 1-byte Key Index
    KeySource4Index = 2, // 4-byte Key Source + 1-byte Key Index
    KeySource8Index = 3, // 8-byte (EUI-64) Key Source + 1-byte Key Index
};

struct SecurityLevelInfo {
    std::size_t mic_bytes;
    bool encrypts_payload;
    bool has_mic;
};

SecurityLevelInfo security_level_info(SecurityLevel level);

// Compose the Security Control octet: Security Level | (Key ID Mode << 3).
Byte make_security_control(SecurityLevel level, KeyIdMode mode);

struct AuxSecurityHeader {
    SecurityLevel level = SecurityLevel::None;
    KeyIdMode key_mode = KeyIdMode::Implicit;
    Byte control_raw = 0;
    std::uint8_t key_index = 0;
    Bytes key_source; // 0, 4 or 8 octets depending on key_mode

    std::size_t encoded_size() const;
    Bytes encode() const; // returns empty vector + sets status on invalid source length
    Status encode_into(Bytes& output) const;
};

struct DecodedSecurityHeader {
    AuxSecurityHeader header;
    std::size_t consumed = 0;
};

// Parse an auxiliary security header starting at data[0]. Returns the header
// and the number of octets consumed. On truncation / unsupported mode returns
// a MalformedSecurityHeader status.
Result<DecodedSecurityHeader> decode_aux_security_header(ByteSpan data);

} // namespace isa100
