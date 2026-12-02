#pragma once

#include "u2f/bytes.hpp"
#include "u2f/error.hpp"
#include "u2f/types.hpp"

#include <cstddef>
#include <cstdint>

namespace u2f::der {

// DER universal tag bytes used by U2F structures.
inline constexpr uint8_t kTagSequence = 0x30;
inline constexpr uint8_t kTagInteger = 0x02;
inline constexpr uint8_t kTagBitString = 0x03;
inline constexpr uint8_t kTagOid = 0x06;

// Result of decoding one DER TLV (tag-length-value) header.
struct Tlv {
    uint8_t tag = 0;
    std::size_t start_offset = 0;     // absolute offset of the tag byte
    std::size_t header_size = 0;     // bytes occupied by tag + length
    std::size_t content_offset = 0; // absolute offset of the value bytes
    std::size_t content_size = 0;   // declared value length
    std::size_t total_size = 0;      // header_size + content_size
};

// Decode the DER TLV at `offset` inside `input`. The delimiter is deliberately
// minimal: single-byte tags only, DER-canonical length octets (no indefinite
// form, no leading zero in long form), and the complete TLV must be in bounds.
bool read_tlv(Bytes input, std::size_t offset, Tlv& out, Error& error);

// Decode the TLV at offset zero.
bool read_tlv(Bytes input, Tlv& out, Error& error);

// Parse a DER ECDSA-Sig-Value (`SEQUENCE { INTEGER r, INTEGER s }`) given the
// exact signature TLV bytes. Enforces strict minimal INTEGER encoding and
// normalizes r/s to 32-byte big-endian scalars.
bool parse_ecdsa_signature(Bytes signature_tlv, P256Signature& out, Error& error);

// Walk a DER X.509 Certificate and extract the P-256 uncompressed public key
// from `tbsCertificate.subjectPublicKeyInfo`. The certificate bytes must be
// the exact outer Certificate TLV.
bool extract_p256_public_key(Bytes certificate_der, P256PublicKey& out, Error& error);

// Big-endian decode/encode helpers used by the frame parser.
uint32_t read_be32(const uint8_t* pointer) noexcept;
void write_be32(uint8_t* pointer, uint32_t value) noexcept;

} // namespace u2f::der
