#include "test_helpers.hpp"

using namespace nfcsec;
using namespace nfctest;

namespace {

Bytes hex(const char* s) { return bytes_from_hex(s); }

Bytes fixed_bytes(std::uint8_t value, std::size_t length) {
    return Bytes(length, value);
}

}  // namespace

NFC_TEST(sep_control_header_encoding_matches_ecma385_table3) {
    // SCH service code 01b in bits 5..4, MSG code in low nibble.
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::ActReq), 0x10u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::ActRes), 0x11u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::VfyReq), 0x12u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::VfyRes), 0x13u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::Enc), 0x14u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::Tmn), 0x15u);
    NFC_CHECK_EQ(make_sep(SepService::Sch, SepMessage::Error), 0x16u);
    NFC_CHECK_EQ(make_sep(SepService::Sse, SepMessage::ActReq), 0x00u);

    NFC_CHECK_EQ(sep_service(0x14), SepService::Sch);
    NFC_CHECK_EQ(sep_message(0x14), SepMessage::Enc);
    NFC_CHECK_EQ(sep_message(0x15), SepMessage::Tmn);
    NFC_CHECK(std::string(sep_message_name(SepMessage::VfyRes)) == "VFY_RES");

    // Unknown MSG code (0x7) and unknown SVC code (0x02) are rejected.
    NFC_CHECK_THROWS_CODE(sep_message(0x17), ErrorCode::BadSep);
    NFC_CHECK_THROWS_CODE(sep_service(0x20), ErrorCode::BadSep);
    NFC_CHECK_THROWS_CODE(decode_frame(Bytes{0x17, PID_NFC_SEC_01}),
                          ErrorCode::BadSep);
}

NFC_TEST(frame_codec_roundtrip_and_structure) {
    Bytes body = {0x01, 0x02, 0x03, 0xFF};
    Bytes frame = encode_frame(SepService::Sch, SepMessage::Enc,
                               PID_NFC_SEC_01, body);
    NFC_CHECK_EQ(frame.size(), 6u);
    NFC_CHECK_EQ(frame[0], 0x14u);  // SEP first byte
    NFC_CHECK_EQ(frame[1], PID_NFC_SEC_01);  // PID second byte

    Frame decoded = decode_frame(frame);
    NFC_CHECK_EQ(decoded.sep, 0x14u);
    NFC_CHECK_EQ(decoded.pid, 0x01u);
    NFC_CHECK_EQ(decoded.service(), SepService::Sch);
    NFC_CHECK_EQ(decoded.message(), SepMessage::Enc);
    NFC_CHECK_BYTES(decoded.body, body);

    NFC_CHECK_THROWS_CODE(decode_frame(Bytes{}), ErrorCode::MalformedPdu);
    NFC_CHECK_THROWS_CODE(decode_frame(Bytes{0x14}), ErrorCode::MalformedPdu);
}

NFC_TEST(act_request_payload_codec) {
    ActRequestPayload payload;
    payload.offered_pids = {PID_NFC_SEC_01};
    payload.challenge = fixed_bytes(0xAA, CHALLENGE_LEN);
    payload.ephemeral_public = hex("0102030405060708");

    Bytes body = encode_act_request(payload);
    ActRequestPayload decoded = decode_act_request(body);
    NFC_CHECK_EQ(decoded.version, ACT_PROTOCOL_VERSION);
    NFC_CHECK(decoded.offered_pids.size() == 1 &&
              decoded.offered_pids[0] == PID_NFC_SEC_01);
    NFC_CHECK_BYTES(decoded.challenge, payload.challenge);
    NFC_CHECK_BYTES(decoded.ephemeral_public, payload.ephemeral_public);

    // Multi-PID offer (negotiation list) round-trips.
    payload.offered_pids = {PID_PLAINTEXT_PASSTHROUGH, PID_NFC_SEC_01};
    Bytes multi = encode_act_request(payload);
    ActRequestPayload multi_decoded = decode_act_request(multi);
    NFC_CHECK_EQ(multi_decoded.offered_pids.size(), 2u);
    NFC_CHECK_EQ(multi_decoded.offered_pids[0], PID_PLAINTEXT_PASSTHROUGH);
    NFC_CHECK_EQ(multi_decoded.offered_pids[1], PID_NFC_SEC_01);

    // Challenge must be exactly 16 bytes.
    ActRequestPayload bad = payload;
    bad.offered_pids = {PID_NFC_SEC_01};
    bad.challenge = Bytes(15, 0);
    NFC_CHECK_THROWS_CODE(encode_act_request(bad), ErrorCode::InvalidArgument);

    // Truncated and trailing garbage are structural errors.
    NFC_CHECK_THROWS_CODE(decode_act_request(Bytes{0x01}),
                          ErrorCode::MalformedPdu);
    Bytes trailing = body;
    trailing.push_back(0x00);
    NFC_CHECK_THROWS_CODE(decode_act_request(trailing),
                          ErrorCode::MalformedPdu);
}

NFC_TEST(act_response_payload_codec) {
    ActResponsePayload payload;
    payload.selected_pid = PID_NFC_SEC_01;
    payload.challenge = fixed_bytes(0xBB, CHALLENGE_LEN);
    payload.ephemeral_public = hex("aabbccddeeff0011");

    Bytes body = encode_act_response(payload);
    ActResponsePayload decoded = decode_act_response(body);
    NFC_CHECK_EQ(decoded.selected_pid, PID_NFC_SEC_01);
    NFC_CHECK_BYTES(decoded.challenge, payload.challenge);
    NFC_CHECK_BYTES(decoded.ephemeral_public, payload.ephemeral_public);

    NFC_CHECK_THROWS_CODE(decode_act_response(Bytes{0x01, 0x01}),
                          ErrorCode::MalformedPdu);
    Bytes trailing = body;
    trailing.push_back(0x01);
    NFC_CHECK_THROWS_CODE(decode_act_response(trailing),
                          ErrorCode::MalformedPdu);
}

NFC_TEST(vfy_and_ter_payload_codec) {
    Bytes tag(32, 0x77);
    NFC_CHECK_BYTES(decode_vfy_tag(encode_vfy_tag(tag)), tag);
    NFC_CHECK_THROWS_CODE(encode_vfy_tag(Bytes(31, 0)),
                          ErrorCode::InvalidArgument);
    NFC_CHECK_THROWS_CODE(decode_vfy_tag(Bytes(31, 0)),
                          ErrorCode::MalformedPdu);

    NFC_CHECK_EQ(decode_ter_reason(encode_ter(TER_REASON_ABORT)),
                 TER_REASON_ABORT);
    NFC_CHECK_EQ(decode_ter_reason(Bytes{}), TER_REASON_NORMAL);
    NFC_CHECK_THROWS_CODE(decode_ter_reason(Bytes{0x00, 0x01}),
                          ErrorCode::MalformedPdu);
}

NFC_TEST(enc_payload_codec) {
    Bytes ciphertext = as_bytes("ciphertext-bytes");
    Bytes tag(16, 0x99);
    Bytes body = encode_enc_payload(0x01020304u, ciphertext, tag);
    EncPayload decoded = decode_enc_payload(body);
    NFC_CHECK_EQ(decoded.sequence, 0x01020304u);
    NFC_CHECK_BYTES(decoded.ciphertext, ciphertext);
    NFC_CHECK_BYTES(decoded.tag, tag);

    // Empty plaintext still yields a valid 20-byte body (4 seq + 16 tag).
    Bytes empty_body = encode_enc_payload(0, Bytes{}, Bytes(16, 0x01));
    NFC_CHECK_EQ(empty_body.size(), 20u);
    EncPayload empty_decoded = decode_enc_payload(empty_body);
    NFC_CHECK_EQ(empty_decoded.ciphertext.size(), 0u);

    NFC_CHECK_THROWS_CODE(encode_enc_payload(0, ciphertext, Bytes(15, 0)),
                          ErrorCode::InvalidArgument);
    NFC_CHECK_THROWS_CODE(decode_enc_payload(Bytes(19, 0)),
                          ErrorCode::MalformedPdu);
}

NFC_TEST(iv_construction_binds_sequence_and_direction) {
    NFC_CHECK_BYTES(build_iv(0, Direction::InitiatorToResponder),
                    hex("4e4653310000000000000000"));
    NFC_CHECK_BYTES(build_iv(0x01020304u, Direction::ResponderToInitiator),
                    hex("4e4653310100000001020304"));
    // Same sequence, opposite direction changes exactly the flag byte.
    Bytes iv_i2r = build_iv(42, Direction::InitiatorToResponder);
    Bytes iv_r2i = build_iv(42, Direction::ResponderToInitiator);
    NFC_CHECK(iv_i2r.size() == 12 && iv_r2i.size() == 12);
    NFC_CHECK(iv_i2r[4] == 0x00 && iv_r2i[4] == 0x01);
    NFC_CHECK(iv_i2r[8] == 0 && iv_i2r[9] == 0 && iv_i2r[10] == 0 &&
              iv_i2r[11] == 42);
}
