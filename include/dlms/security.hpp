#pragma once

// Global-ciphering DLMS APDU handling:
//   * Security Control byte (suite / authentication / encryption / ...)
//   * 4-byte big-endian Invocation Counter
//   * protected payload and the trailing 12-byte GMAC/GCM tag
//   * canonical 12-byte GCM IV = Sender System Title (8) || IC (4 BE)
//   * AAD = Security Control (1) || Authentication Key (AK)
//   * minimal A-XDR decoding of ACTION_REQUEST / ACTION_RESPONSE inner APDUs
//     and the 17-byte HLS token `SC || IC || T`.

#include "dlms/ber.hpp"
#include "dlms/common.hpp"
#include "dlms/error.hpp"

#include <cstdint>

namespace dlms {

struct SecurityControl {
    std::uint8_t raw = 0;
    std::uint8_t suite = 0;          // low nibble: 0, 1 or 2
    bool authentication = false;     // 0x10
    bool encryption = false;          // 0x20
    bool broadcast_key_set = false; // 0x40
    bool compression = false;        // 0x80

    static Result<SecurityControl> parse(std::uint8_t byte);
    std::uint8_t encode() const;
};

struct SecurityHeader {
    SecurityControl control;
    std::uint32_t invocation_counter = 0;

    Bytes bytes() const;  // SC || IC (5 octets)
};

// Parsed global-protection APDU. All views alias the input frame.
struct GloFrame {
    std::uint8_t apdu_tag = 0;      // outer tag, e.g. 0xCB / 0xCF / 0x21
    std::size_t outer_header_length = 0;  // tag + BER length octets
    SecurityControl control;
    std::uint32_t ic = 0;
    ByteView payload;                // protected content (ciphertext for GCM)
    ByteView tag;                   // trailing 12-byte GMAC tag
    ByteView raw;                    // complete frame
};

// Parses and structurally validates a global protection frame.
// Layout after the outer `tag || BER-length` header:
//   SC(1) | IC(4, BE) | payload(N) | GMAC-Tag(12)
Result<GloFrame> parse_glo_frame(ByteView frame);

// Builds the规范 12-byte GCM/GMAC IV: sender System Title (8) || IC (4 BE).
Result<Bytes> build_gcm_iv(ByteView sender_title, std::uint32_t ic);

// Builds the AAD used for frame verification: SC (1) || AK.
Bytes build_gcm_aad(std::uint8_t security_control, ByteView authentication_key);

// The 17-byte Pass 3 / Pass 4 response token layout `SC || IC || T`.
struct HlsToken {
    std::uint8_t security_control = 0;
    std::uint32_t ic = 0;
    ByteView tag;  // 12 bytes, aliases the token
    ByteView raw;   // 17 bytes
};

Result<HlsToken> parse_hls_token(ByteView token);

// Minimal decoded ACTION_REQUEST inner APDU (tag 0xC3).
struct ActionRequestInfo {
    std::uint8_t invoke_id_and_priority = 0;
    std::uint16_t class_id = 0;
    Bytes instance_id;  // 6-byte OBIS
    std::uint8_t method_id = 0;
    ByteView parameters;  // raw A-XDR Data encoding (may be empty)
};

// Minimal decoded ACTION_RESPONSE inner APDU (tag 0xC4).
struct ActionResponseInfo {
    std::uint8_t invoke_id_and_priority = 0;
    std::uint8_t result = 0;  // 0 = success
    ByteView parameters;      // raw A-XDR Data encoding (may be empty)
};

Result<ActionRequestInfo> parse_action_request(ByteView apdu);
Result<ActionResponseInfo> parse_action_response(ByteView apdu);

// Extracts the first A-XDR OCTET STRING (type tag 0x09) value from a Data
// encoding blob such as an action parameter list.
Result<Bytes> extract_axdr_octet_string(ByteView data);

// Locates and extracts the 17-byte HLS token from action parameters. The
// parameter may be a single octet-string Data (`09 11 <17 bytes>`) or a
// structure/array containing one; this searches the A-XDR blob for an
// octet-string of exactly 17 bytes.
Result<Bytes> extract_hls_token_from_parameters(ByteView parameters);

// True for the global-ciphering tags this library understands.
bool is_known_glo_tag(std::uint8_t tag);

}  // namespace dlms
