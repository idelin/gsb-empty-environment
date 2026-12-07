#pragma once

#include <cstdint>

#include "sscp/sscp.h"
#include "sscp_internal.h"

namespace sscp {

// Parsed view over a 30-byte SSCP header.
struct RawFrame {
    std::uint16_t sync;
    std::uint8_t version;
    std::uint8_t flags;
    std::uint16_t session_id;
    std::uint16_t key_id;
    std::uint32_t sequence;
    std::uint16_t payload_len;
    const std::uint8_t* tag;     // 16 bytes inside the wire frame
    const std::uint8_t* payload; // payload_len bytes
};

// Strict header validation shared by every ingress path.
Status validate_header(const std::uint8_t* frame, std::size_t n,
                       std::uint16_t max_payload_length, RawFrame* out);

// Build a complete wire frame in out. tag is written into the header by the
// caller's GCM operation; build_header first lays down a zero tag so the
// whole-header AAD can be authenticated.
Bytes build_header(std::uint8_t flags, std::uint16_t session_id,
                   std::uint16_t key_id, std::uint32_t sequence,
                   std::uint16_t payload_len);

// IV = session id(2) | key id(2) | direction(1) | seq(4) | zero(3).
void make_iv(std::uint16_t session_id, std::uint16_t key_id,
             std::uint8_t direction, std::uint32_t sequence,
             std::uint8_t iv[12]);

// AAD is the complete 30-byte header with its tag field zeroized.
void aad_from_header(const std::uint8_t header[30], std::uint8_t aad[30]);

inline bool flag_encrypt(std::uint8_t f) {
    return (f & FLAG_ENCRYPT) != 0;
}
inline bool flag_auth_only(std::uint8_t f) {
    return (f & FLAG_AUTH_ONLY) != 0;
}
inline bool flag_key_update(std::uint8_t f) {
    return (f & FLAG_KEY_UPDATE) != 0;
}
inline bool flag_fragment(std::uint8_t f) {
    return (f & FLAG_FRAGMENT) != 0;
}

} // namespace sscp
