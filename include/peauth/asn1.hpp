#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace peauth::asn1 {

// View of one DER TLV. All offsets are relative to the buffer passed to
// parseTlv(). The view does not own memory.
struct TlvView {
    std::uint8_t tag = 0;          // raw tag byte
    bool constructed = false;      // bit 5 of the tag byte
    std::uint32_t tag_number = 0; // low-tag number (high-tag form supported)
    std::size_t offset = 0;       // offset of the tag byte
    std::size_t header_length = 0; // tag + length octets
    std::size_t content_offset = 0;
    std::size_t content_length = 0;
    std::size_t total_length = 0; // header_length + content_length
};

// Parse the TLV header at `position` and verify the complete TLV fits inside
// `buffer_size`. Enforces minimal DER length encoding and rejects indefinite
// lengths. Returns false on any malformed encoding or out-of-bounds access.
bool parseTlv(const std::uint8_t* buffer, std::size_t buffer_size,
              std::size_t position, TlvView& out) noexcept;

// Decode an OBJECT IDENTIFIER *content* (the bytes inside the OID TLV) into
// dotted notation, e.g. "2.16.840.1.101.3.4.2.1". Returns an empty string for
// an empty or overflowing encoding.
std::string decodeOid(const std::uint8_t* content, std::size_t length);

}  // namespace peauth::asn1
