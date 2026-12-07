#include "nfcsec/pdu.hpp"

#include <cstring>

namespace nfcsec {

namespace {

void require_size(std::size_t actual, std::size_t minimum, const char* what) {
    if (actual < minimum) {
        fail(ErrorCode::MalformedPdu, std::string("truncated ") + what +
                                          ": need at least " +
                                          std::to_string(minimum) + " bytes, got " +
                                          std::to_string(actual));
    }
}

}  // namespace

std::uint8_t make_sep(SepService service, SepMessage message) noexcept {
    return static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(service) << SEP_SVC_SHIFT) |
        (static_cast<std::uint8_t>(message) & SEP_MSG_MASK));
}

SepService sep_service(std::uint8_t sep) {
    auto code = static_cast<std::uint8_t>((sep & SEP_SVC_MASK) >> SEP_SVC_SHIFT);
    if (code == static_cast<std::uint8_t>(SepService::Sse)) {
        return SepService::Sse;
    }
    if (code == static_cast<std::uint8_t>(SepService::Sch)) {
        return SepService::Sch;
    }
    fail(ErrorCode::BadSep, "SEP SVC code is RFU");
}

SepMessage sep_message(std::uint8_t sep) {
    auto code = static_cast<std::uint8_t>(sep & SEP_MSG_MASK);
    switch (static_cast<SepMessage>(code)) {
        case SepMessage::ActReq:
        case SepMessage::ActRes:
        case SepMessage::VfyReq:
        case SepMessage::VfyRes:
        case SepMessage::Enc:
        case SepMessage::Tmn:
        case SepMessage::Error:
            return static_cast<SepMessage>(code);
    }
    fail(ErrorCode::BadSep, "SEP MSG code is RFU");
}

const char* sep_message_name(SepMessage message) noexcept {
    switch (message) {
        case SepMessage::ActReq: return "ACT_REQ";
        case SepMessage::ActRes: return "ACT_RES";
        case SepMessage::VfyReq: return "VFY_REQ";
        case SepMessage::VfyRes: return "VFY_RES";
        case SepMessage::Enc: return "ENC";
        case SepMessage::Tmn: return "TER";
        case SepMessage::Error: return "ERROR";
    }
    return "UNKNOWN";
}

Bytes encode_frame(std::uint8_t sep, std::uint8_t pid, const Bytes& body) {
    Bytes frame;
    frame.reserve(2 + body.size());
    append_u8(frame, sep);
    append_u8(frame, pid);
    append_bytes(frame, body);
    return frame;
}

Bytes encode_frame(SepService service, SepMessage message, std::uint8_t pid,
                   const Bytes& body) {
    return encode_frame(make_sep(service, message), pid, body);
}

Frame decode_frame(const Bytes& wire) {
    if (wire.size() < 2) {
        fail(ErrorCode::MalformedPdu, "NFC-SEC PDU must contain SEP and PID");
    }
    Frame frame;
    frame.sep = wire[0];
    frame.pid = wire[1];

    // Validate the SEP encoding (unknown MSG/SVC reject here).
    (void)sep_message(frame.sep);
    (void)sep_service(frame.sep);

    frame.body.assign(wire.begin() + 2, wire.end());
    return frame;
}

Bytes encode_act_request(const ActRequestPayload& payload) {
    if (payload.version != ACT_PROTOCOL_VERSION) {
        fail(ErrorCode::InvalidArgument, "unsupported ACT protocol version");
    }
    if (payload.offered_pids.empty()) {
        fail(ErrorCode::InvalidArgument, "ACT_REQ must offer at least one PID");
    }
    if (payload.offered_pids.size() > 255) {
        fail(ErrorCode::InvalidArgument, "too many offered PIDs");
    }
    if (payload.challenge.size() != CHALLENGE_LEN) {
        fail(ErrorCode::InvalidArgument, "ACT challenge must be exactly 16 bytes");
    }
    if (payload.ephemeral_public.size() > 0xFFFF) {
        fail(ErrorCode::InvalidArgument, "ephemeral public key blob too large");
    }

    Bytes body;
    body.reserve(1 + 1 + payload.offered_pids.size() + CHALLENGE_LEN + 2 +
                 payload.ephemeral_public.size());
    append_u8(body, payload.version);
    append_u8(body, static_cast<std::uint8_t>(payload.offered_pids.size()));
    append_bytes(body, payload.offered_pids);
    append_bytes(body, payload.challenge);
    append_be16(body, static_cast<std::uint16_t>(payload.ephemeral_public.size()));
    append_bytes(body, payload.ephemeral_public);
    return body;
}

ActRequestPayload decode_act_request(const Bytes& body) {
    ActRequestPayload payload;
    std::size_t offset = 0;
    require_size(body.size(), 2, "ACT_REQ fixed header");
    payload.version = body[offset++];
    if (payload.version != ACT_PROTOCOL_VERSION) {
        fail(ErrorCode::MalformedPdu, "ACT_REQ version mismatch");
    }
    std::uint8_t count = body[offset++];
    require_size(body.size(), offset + count, "ACT_REQ PID list");
    payload.offered_pids.assign(body.begin() + offset,
                                body.begin() + offset + count);
    offset += count;

    require_size(body.size(), offset + CHALLENGE_LEN + 2, "ACT_REQ challenge");
    payload.challenge.assign(body.begin() + offset,
                              body.begin() + offset + CHALLENGE_LEN);
    offset += CHALLENGE_LEN;

    std::uint16_t public_len = read_be16(body.data() + offset);
    offset += 2;
    require_size(body.size(), offset + public_len, "ACT_REQ public key");
    payload.ephemeral_public.assign(body.begin() + offset,
                                   body.begin() + offset + public_len);
    offset += public_len;

    if (offset != body.size()) {
        fail(ErrorCode::MalformedPdu, "ACT_REQ has trailing bytes");
    }
    return payload;
}

Bytes encode_act_response(const ActResponsePayload& payload) {
    if (payload.version != ACT_PROTOCOL_VERSION) {
        fail(ErrorCode::InvalidArgument, "unsupported ACT protocol version");
    }
    if (payload.challenge.size() != CHALLENGE_LEN) {
        fail(ErrorCode::InvalidArgument, "ACT challenge must be exactly 16 bytes");
    }
    if (payload.ephemeral_public.size() > 0xFFFF) {
        fail(ErrorCode::InvalidArgument, "ephemeral public key blob too large");
    }

    Bytes body;
    body.reserve(1 + 1 + CHALLENGE_LEN + 2 + payload.ephemeral_public.size());
    append_u8(body, payload.version);
    append_u8(body, payload.selected_pid);
    append_bytes(body, payload.challenge);
    append_be16(body, static_cast<std::uint16_t>(payload.ephemeral_public.size()));
    append_bytes(body, payload.ephemeral_public);
    return body;
}

ActResponsePayload decode_act_response(const Bytes& body) {
    ActResponsePayload payload;
    std::size_t offset = 0;
    require_size(body.size(), 2 + CHALLENGE_LEN + 2, "ACT_RES fixed fields");
    payload.version = body[offset++];
    if (payload.version != ACT_PROTOCOL_VERSION) {
        fail(ErrorCode::MalformedPdu, "ACT_RES version mismatch");
    }
    payload.selected_pid = body[offset++];

    payload.challenge.assign(body.begin() + offset,
                              body.begin() + offset + CHALLENGE_LEN);
    offset += CHALLENGE_LEN;

    std::uint16_t public_len = read_be16(body.data() + offset);
    offset += 2;
    require_size(body.size(), offset + public_len, "ACT_RES public key");
    payload.ephemeral_public.assign(body.begin() + offset,
                                    body.begin() + offset + public_len);
    offset += public_len;

    if (offset != body.size()) {
        fail(ErrorCode::MalformedPdu, "ACT_RES has trailing bytes");
    }
    return payload;
}

Bytes encode_vfy_tag(const Bytes& tag) {
    if (tag.size() != VFY_TAG_LEN) {
        fail(ErrorCode::InvalidArgument, "VFY tag must be exactly 32 bytes");
    }
    return tag;
}

Bytes decode_vfy_tag(const Bytes& body) {
    if (body.size() != VFY_TAG_LEN) {
        fail(ErrorCode::MalformedPdu,
             "VFY body must be exactly 32-byte confirmation tag");
    }
    return body;
}

Bytes encode_ter(std::uint8_t reason) {
    return Bytes{reason};
}

std::uint8_t decode_ter_reason(const Bytes& body) {
    if (body.empty()) return TER_REASON_NORMAL;
    if (body.size() != 1) {
        fail(ErrorCode::MalformedPdu, "TER body must be 0 or 1 reason octet");
    }
    return body[0];
}

Bytes encode_enc_payload(std::uint32_t sequence, const Bytes& ciphertext,
                         const Bytes& tag) {
    if (tag.size() != ENC_TAG_LEN) {
        fail(ErrorCode::InvalidArgument, "ENC tag must be exactly 16 bytes");
    }
    Bytes body;
    body.reserve(ENC_HEADER_LEN + ciphertext.size() + ENC_TAG_LEN);
    append_be32(body, sequence);
    append_bytes(body, ciphertext);
    append_bytes(body, tag);
    return body;
}

EncPayload decode_enc_payload(const Bytes& body) {
    if (body.size() < ENC_HEADER_LEN + ENC_TAG_LEN) {
        fail(ErrorCode::MalformedPdu, "ENC payload shorter than sequence+tag");
    }
    EncPayload payload;
    payload.sequence = read_be32(body.data());
    std::size_t ciphertext_length = body.size() - ENC_HEADER_LEN - ENC_TAG_LEN;
    payload.ciphertext.assign(body.begin() + ENC_HEADER_LEN,
                              body.begin() + ENC_HEADER_LEN + ciphertext_length);
    payload.tag.assign(body.begin() + body.size() - ENC_TAG_LEN, body.end());
    return payload;
}

Bytes build_iv(std::uint32_t sequence, Direction direction) {
    Bytes iv(GCM_IV_LEN, 0);
    iv[0] = static_cast<std::uint8_t>('N');
    iv[1] = static_cast<std::uint8_t>('F');
    iv[2] = static_cast<std::uint8_t>('S');
    iv[3] = static_cast<std::uint8_t>('1');
    iv[4] = static_cast<std::uint8_t>(direction);
    iv[5] = 0;
    iv[6] = 0;
    iv[7] = 0;
    iv[8] = static_cast<std::uint8_t>((sequence >> 24) & 0xFF);
    iv[9] = static_cast<std::uint8_t>((sequence >> 16) & 0xFF);
    iv[10] = static_cast<std::uint8_t>((sequence >> 8) & 0xFF);
    iv[11] = static_cast<std::uint8_t>(sequence & 0xFF);
    return iv;
}

}  // namespace nfcsec
