#pragma once

#include "nfcsec/bytes.hpp"
#include "nfcsec/crypto.hpp"
#include "nfcsec/error.hpp"

#include <cstdint>

namespace nfcsec {

// ---------------------------------------------------------------------------
// NFC-SEC wire constants (ECMA-385 / ISO/IEC 13157-1, clause 11).
//
// Every NFC-SEC PDU has the structure:
//
//   +--------+-----+------------------+
//   | SEP(1) | PID | NFC-SEC Payload  |
//   +--------+-----+------------------+
//
// SEP (Secure Exchange Protocol) is one octet carrying the service class SVC
// and the 4-bit message code MSG (Table 3):
//
//   bits 7..6 : RFU (zero)
//   bits 5..4 : SVC service code (00 = SSE, 01 = SCH)
//   bits 3..0 : MSG message code
//
// PID is the one-octet protocol identifier; PID 0x01 identifies the
// NFC-SEC-01 cryptography standard (ECMA-386 / ISO/IEC 13157-2).
// ---------------------------------------------------------------------------

constexpr std::uint8_t SEP_SVC_MASK = 0x30;
constexpr std::uint8_t SEP_MSG_MASK = 0x0F;
constexpr std::uint8_t SEP_RFU_MASK = 0xC0;
constexpr unsigned SEP_SVC_SHIFT = 4;

enum class SepService : std::uint8_t {
    Sse = 0x00,  // Secure Shared Secret service (key agreement only)
    Sch = 0x01   // Secure Channel service (encrypted data exchange)
};

enum class SepMessage : std::uint8_t {
    ActReq = 0x00,
    ActRes = 0x01,
    VfyReq = 0x02,
    VfyRes = 0x03,
    Enc = 0x04,
    Tmn = 0x05,  // Termination (named TER in the task specification)
    Error = 0x06
};

// Protocol identifiers (ECMA-385 clause 11.2 / cryptography standards).
constexpr std::uint8_t PID_PLAINTEXT_PASSTHROUGH = 0x00;  // No security (rejected)
constexpr std::uint8_t PID_NFC_SEC_01 = 0x01;             // ECMA-386 ECDH + AES profile
constexpr std::uint8_t PID_NFC_SEC_02_GCM = 0x02;         // ECMA-409 ECDH-256 + AES-GCM (not built)
constexpr std::uint8_t PID_NFC_SEC_03 = 0x03;             // ECMA-410 asymmetric auth (not built)
constexpr std::uint8_t PID_NFC_SEC_04 = 0x04;             // ECMA-411 symmetric auth (not built)

constexpr std::uint8_t ACT_PROTOCOL_VERSION = 0x01;
constexpr std::size_t CHALLENGE_LEN = 16;
constexpr std::size_t VFY_TAG_LEN = 32;  // HMAC-SHA-256 confirmation tag
constexpr std::uint8_t TER_REASON_NORMAL = 0x00;
constexpr std::uint8_t TER_REASON_ABORT = 0x01;

std::uint8_t make_sep(SepService service, SepMessage message) noexcept;
SepService sep_service(std::uint8_t sep);
SepMessage sep_message(std::uint8_t sep);  // Throws BadSep for unknown codes
const char* sep_message_name(SepMessage message) noexcept;

// A decoded NFC-SEC frame. `raw` retains the exact wire bytes (used for the
// handshake transcript and AAD binding).
struct Frame {
    std::uint8_t sep = 0;
    std::uint8_t pid = 0;
    Bytes body;

    SepService service() const { return sep_service(sep); }
    SepMessage message() const { return sep_message(sep); }
};

// Low-level frame codec. encode_frame never validates policy (it is used by
// the session and by test harnesses that simulate a malicious peer).
Bytes encode_frame(std::uint8_t sep, std::uint8_t pid, const Bytes& body);
Bytes encode_frame(SepService service, SepMessage message, std::uint8_t pid,
                   const Bytes& body);

// Decodes and performs structural validation only (SEP encoding, minimum
// length). Policy checks (PID/service/state) are the session's job.
Frame decode_frame(const Bytes& wire);

// ---------------------------------------------------------------------------
// ACT_REQ / ACT_RES payloads (activation negotiation)
//
// ACT_REQ body:
//   u8   version            (ACT_PROTOCOL_VERSION)
//   u8   offered_count
//   u8   offered_pid[count]
//   u8[16] challenge_i      (initiator random challenge)
//   u16be ephemeral_public_len
//   ...   ephemeral_public  (opaque ECDH public-key blob from the callback)
//
// ACT_RES body:
//   u8   version
//   u8   selected_pid
//   u8[16] challenge_r      (responder random challenge)
//   u16be ephemeral_public_len
//   ...   ephemeral_public
// ---------------------------------------------------------------------------
struct ActRequestPayload {
    std::uint8_t version = ACT_PROTOCOL_VERSION;
    std::vector<std::uint8_t> offered_pids;
    Bytes challenge;
    Bytes ephemeral_public;
};

struct ActResponsePayload {
    std::uint8_t version = ACT_PROTOCOL_VERSION;
    std::uint8_t selected_pid = PID_NFC_SEC_01;
    Bytes challenge;
    Bytes ephemeral_public;
};

Bytes encode_act_request(const ActRequestPayload& payload);
ActRequestPayload decode_act_request(const Bytes& body);

Bytes encode_act_response(const ActResponsePayload& payload);
ActResponsePayload decode_act_response(const Bytes& body);

// VFY_REQ / VFY_RES body is exactly the 32-byte HMAC-SHA-256 tag.
Bytes encode_vfy_tag(const Bytes& tag);
Bytes decode_vfy_tag(const Bytes& body);  // Requires exactly VFY_TAG_LEN

// TER (TMN) body carries a single reason octet; an empty body is accepted and
// interpreted as TER_REASON_NORMAL by the decoder.
Bytes encode_ter(std::uint8_t reason);
std::uint8_t decode_ter_reason(const Bytes& body);

// ---------------------------------------------------------------------------
// ENC payload layout
//
//   u32be sequence          (sender's monotonic 32-bit sequence number)
//   ...   ciphertext         (AES-128-GCM output, same length as plaintext)
//   u8[16] authentication_tag
// ---------------------------------------------------------------------------
constexpr std::size_t ENC_TAG_LEN = GCM_TAG_LEN;  // 16
constexpr std::size_t ENC_HEADER_LEN = 4;          // sequence field

struct EncPayload {
    std::uint32_t sequence = 0;
    Bytes ciphertext;
    Bytes tag;  // 16 bytes
};

Bytes encode_enc_payload(std::uint32_t sequence, const Bytes& ciphertext,
                         const Bytes& tag);
EncPayload decode_enc_payload(const Bytes& body);

// Builds the 12-byte GCM IV from the 32-bit sequence number and the direction
// flag:
//   bytes 0..3  : suite tag "NFS1"
//   byte 4       : direction flag (0 = Initiator->Responder, 1 = Responder->
//                  Initiator)
//   bytes 5..7   : reserved zero
//   bytes 8..11  : sequence number, big-endian
enum class Direction : std::uint8_t {
    InitiatorToResponder = 0,
    ResponderToInitiator = 1
};

Bytes build_iv(std::uint32_t sequence, Direction direction);

}  // namespace nfcsec
