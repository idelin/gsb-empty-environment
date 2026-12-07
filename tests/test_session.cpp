#include "test_helpers.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace nfcsec;
using namespace nfctest;

namespace {

Bytes fixed_bytes(std::uint8_t value, std::size_t length) {
    return Bytes(length, value);
}

Bytes raw_enc_frame(std::uint32_t sequence, const Bytes& ciphertext,
                   const Bytes& tag,
                   std::uint8_t pid = PID_NFC_SEC_01) {
    return encode_frame(make_sep(SepService::Sch, SepMessage::Enc), pid,
                        encode_enc_payload(sequence, ciphertext, tag));
}

Bytes extract_vfy_tag(const Bytes& vfy_frame) {
    return Bytes(vfy_frame.begin() + 2, vfy_frame.end());
}

Bytes crafted_act_response(std::uint8_t selected_pid, std::uint8_t outer_pid,
                           std::uint8_t challenge_fill) {
    ActResponsePayload response;
    response.selected_pid = selected_pid;
    response.challenge = fixed_bytes(challenge_fill, CHALLENGE_LEN);
    response.ephemeral_public = fixed_bytes(0x01, 8);
    return encode_frame(SepService::Sch, SepMessage::ActRes, outer_pid,
                         encode_act_response(response));
}

Bytes crafted_act_request(const std::vector<std::uint8_t>& offered,
                          std::uint8_t outer_pid) {
    ActRequestPayload request;
    request.offered_pids = offered;
    request.challenge = fixed_bytes(0x08, CHALLENGE_LEN);
    request.ephemeral_public = fixed_bytes(0x02, 8);
    return encode_frame(SepService::Sch, SepMessage::ActReq, outer_pid,
                         encode_act_request(request));
}

}  // namespace

NFC_TEST(full_handshake_matches_transcript_and_directional_keys) {
    TestPair pair(101);
    HandshakeFrames frames = run_handshake(pair.initiator, pair.responder);

    NFC_CHECK_EQ(pair.initiator.state(), SessionState::Established);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::Established);

    NFC_CHECK_EQ(pair.initiator.initiator_challenge().size(), CHALLENGE_LEN);
    NFC_CHECK_BYTES(pair.initiator.initiator_challenge(),
                    pair.responder.initiator_challenge());
    NFC_CHECK_BYTES(pair.initiator.responder_challenge(),
                    pair.responder.responder_challenge());
    NFC_CHECK(!(pair.initiator.initiator_challenge() ==
                pair.initiator.responder_challenge()));

    // Both peers derive identical master and direction-isolated keys.
    NFC_CHECK_BYTES(pair.initiator.keys().master_prk,
                    pair.responder.keys().master_prk);
    NFC_CHECK_BYTES(pair.initiator.keys().key_initiator_to_responder,
                    pair.responder.keys().key_initiator_to_responder);
    NFC_CHECK_BYTES(pair.initiator.keys().key_responder_to_initiator,
                    pair.responder.keys().key_responder_to_initiator);
    NFC_CHECK_BYTES(pair.initiator.keys().vfy_key_initiator,
                    pair.responder.keys().vfy_key_initiator);
    NFC_CHECK_BYTES(pair.initiator.keys().vfy_key_responder,
                    pair.responder.keys().vfy_key_responder);
    NFC_CHECK(!(pair.initiator.keys().key_initiator_to_responder ==
                pair.initiator.keys().key_responder_to_initiator));
    NFC_CHECK_EQ(pair.initiator.keys().key_initiator_to_responder.size(), 16u);
    NFC_CHECK_EQ(pair.initiator.keys().vfy_key_initiator.size(), 32u);

    // The transcript is the exact concatenation of the four wire PDUs and is
    // identical on both endpoints (VFY tags bind it).
    Bytes expected_transcript;
    append_bytes(expected_transcript, frames.act_req);
    append_bytes(expected_transcript, frames.act_res);
    append_bytes(expected_transcript, frames.vfy_req);
    append_bytes(expected_transcript, frames.vfy_res);
    NFC_CHECK_BYTES(pair.initiator.transcript(), expected_transcript);
    NFC_CHECK_BYTES(pair.responder.transcript(), expected_transcript);

    // Wire header shape: SEP first, PID second.
    NFC_CHECK_EQ(frames.act_req[0], 0x10u);
    NFC_CHECK_EQ(frames.act_req[1], PID_NFC_SEC_01);
    NFC_CHECK_EQ(frames.act_res[0], 0x11u);
    NFC_CHECK_EQ(frames.vfy_req[0], 0x12u);
    NFC_CHECK_EQ(frames.vfy_res[0], 0x13u);
    NFC_CHECK_EQ(frames.vfy_req.size(), 2u + VFY_TAG_LEN);
    NFC_CHECK_EQ(frames.vfy_res.size(), 2u + VFY_TAG_LEN);
}

NFC_TEST(bidirectional_encrypted_data_with_monotonic_sequences) {
    TestPair pair(202);
    run_handshake(pair.initiator, pair.responder);

    Bytes binary_payload = {0x00, 0x01, 0x02, 0x7F, 0x80, 0xFF};
    append_bytes(binary_payload, as_bytes(" binary payload"));
    const std::vector<Bytes> messages = {
        as_bytes("hello NFC-SEC"),
        as_bytes("second authenticated message"),
        Bytes(200000, 'Z'),
        binary_payload};

    std::uint32_t expected_seq = 0;
    for (const Bytes& message : messages) {
        Bytes frame = pair.initiator.seal(message);
        Frame decoded = decode_frame(frame);
        EncPayload enc = decode_enc_payload(decoded.body);
        NFC_CHECK_EQ(frame[0], make_sep(SepService::Sch, SepMessage::Enc));
        NFC_CHECK_EQ(frame[1], PID_NFC_SEC_01);
        NFC_CHECK_EQ(enc.sequence, expected_seq);
        NFC_CHECK_EQ(enc.tag.size(), GCM_TAG_LEN);
        Bytes plaintext = pair.responder.open(frame);
        NFC_CHECK_BYTES(plaintext, message);
        ++expected_seq;
    }
    NFC_CHECK_EQ(pair.initiator.next_send_sequence(), 4u);
    NFC_CHECK_EQ(pair.responder.next_recv_sequence(), 4u);

    // Reverse direction uses the independent R->I key and sequence space.
    const std::vector<Bytes> reverse = {as_bytes("pong"),
                                        as_bytes("reverse direction"),
                                        Bytes(12345, 'Q')};
    for (const Bytes& message : reverse) {
        Bytes frame = pair.responder.seal(message);
        Bytes plaintext = pair.initiator.open(frame);
        NFC_CHECK_BYTES(plaintext, message);
    }
    NFC_CHECK_EQ(pair.responder.next_send_sequence(), 3u);
    NFC_CHECK_EQ(pair.initiator.next_recv_sequence(), 3u);
}

NFC_TEST(unified_receive_dispatch_drives_handshake_data_and_termination) {
    TestPair pair(303);

    ReceivedMessage r1 = pair.responder.receive(pair.initiator.start_activation());
    NFC_CHECK_EQ(r1.type, SepMessage::ActRes);
    NFC_CHECK(!r1.reply.empty());

    ReceivedMessage r2 = pair.initiator.receive(r1.reply);
    NFC_CHECK_EQ(r2.type, SepMessage::VfyReq);

    ReceivedMessage r3 = pair.responder.receive(r2.reply);
    NFC_CHECK_EQ(r3.type, SepMessage::VfyRes);

    ReceivedMessage r4 = pair.initiator.receive(r3.reply);
    NFC_CHECK_EQ(r4.type, SepMessage::VfyRes);
    NFC_CHECK_EQ(pair.initiator.state(), SessionState::Established);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::Established);

    Bytes enc = pair.initiator.seal(as_bytes("through receive()"));
    ReceivedMessage r5 = pair.responder.receive(enc);
    NFC_CHECK_EQ(r5.type, SepMessage::Enc);
    NFC_CHECK(r5.plaintext == as_bytes("through receive()"));

    Bytes ter = pair.initiator.terminate(TER_REASON_NORMAL);
    ReceivedMessage r6 = pair.responder.receive(ter);
    NFC_CHECK_EQ(r6.type, SepMessage::Tmn);
    NFC_CHECK_EQ(r6.term_reason, TER_REASON_NORMAL);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::Terminated);
}

NFC_TEST(skip_step_enc_and_wrong_role_transitions_blocked) {
    TestPair pair(404);
    Bytes dummy_enc = raw_enc_frame(0, as_bytes("x"), Bytes(GCM_TAG_LEN, 0));

    // ENC before ACT/VFY on either role.
    NFC_CHECK_THROWS_CODE(pair.initiator.seal(as_bytes("early")),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.responder.open(dummy_enc),
                          ErrorCode::InvalidState);

    // Role confusion.
    NFC_CHECK_THROWS_CODE(pair.responder.start_activation(),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.initiator.handle_act_request(Bytes{0x10, 0x01}),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.responder.handle_act_response(Bytes{0x11, 0x01}),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.initiator.handle_vfy_request(Bytes{0x12, 0x01}),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.responder.handle_vfy_response(Bytes{0x13, 0x01}),
                          ErrorCode::InvalidState);

    // After ACT_REQ but before VFY, ENC is still blocked on both sides.
    Bytes act_req = pair.initiator.start_activation();
    NFC_CHECK_THROWS_CODE(pair.initiator.seal(as_bytes("mid-handshake")),
                          ErrorCode::InvalidState);
    Bytes act_res = pair.responder.handle_act_request(act_req);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::ActResSent);
    NFC_CHECK_THROWS_CODE(pair.responder.seal(as_bytes("mid-handshake")),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.initiator.handle_vfy_response(act_res),
                          ErrorCode::InvalidState);

    // TER before Established is rejected by the strict machine.
    NFC_CHECK_THROWS_CODE(pair.initiator.terminate(), ErrorCode::InvalidState);
}

NFC_TEST(vfy_tag_tamper_and_transcript_divergence_blocked) {
    // Corrupt the initiator confirmation tag.
    TestPair pair(505);
    Bytes act_req = pair.initiator.start_activation();
    Bytes act_res = pair.responder.handle_act_request(act_req);
    Bytes vfy_req = pair.initiator.handle_act_response(act_res);
    Bytes corrupted = vfy_req;
    corrupted[2] ^= 0x01;  // First byte of the 32-byte tag
    NFC_CHECK_THROWS_CODE(pair.responder.handle_vfy_request(corrupted),
                          ErrorCode::KeyConfirmFailed);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::Failed);
    NFC_CHECK_THROWS_CODE(pair.responder.handle_vfy_request(vfy_req),
                          ErrorCode::SessionTerminated);

    // Corrupt the responder confirmation tag.
    TestPair second(506);
    Bytes req2 = second.initiator.start_activation();
    Bytes res2 = second.responder.handle_act_request(req2);
    Bytes vfy2 = second.initiator.handle_act_response(res2);
    Bytes vfy_res2 = second.responder.handle_vfy_request(vfy2);
    Bytes corrupted_res = vfy_res2;
    corrupted_res[3] ^= 0xFF;
    NFC_CHECK_THROWS_CODE(second.initiator.handle_vfy_response(corrupted_res),
                          ErrorCode::KeyConfirmFailed);
    NFC_CHECK_EQ(second.initiator.state(), SessionState::Failed);

    // A modified ACT_RES challenge makes the derived keys and transcript
    // diverge; the subsequent VFY_REQ cannot confirm.
    TestPair third(507);
    Bytes req3 = third.initiator.start_activation();
    Bytes res3 = third.responder.handle_act_request(req3);
    Bytes tampered_res = res3;
    tampered_res[4] ^= 0x01;  // First byte of responder challenge field
    Bytes vfy3 = third.initiator.handle_act_response(tampered_res);
    NFC_CHECK_THROWS_CODE(third.responder.handle_vfy_request(vfy3),
                          ErrorCode::KeyConfirmFailed);
}

NFC_TEST(vfy_tag_reflection_across_directions_and_sessions_blocked) {
    // (a) Reflect the initiator's VFY tag back inside a forged VFY_RES.
    TestPair pair(606);
    Bytes act_req = pair.initiator.start_activation();
    Bytes act_res = pair.responder.handle_act_request(act_req);
    Bytes vfy_req = pair.initiator.handle_act_response(act_res);
    Bytes reflected_tag = extract_vfy_tag(vfy_req);
    Bytes forged_vfy_res =
        encode_frame(SepService::Sch, SepMessage::VfyRes, PID_NFC_SEC_01,
                     encode_vfy_tag(reflected_tag));
    NFC_CHECK_THROWS_CODE(pair.initiator.handle_vfy_response(forged_vfy_res),
                          ErrorCode::KeyConfirmFailed);
    NFC_CHECK_EQ(pair.initiator.state(), SessionState::Failed);

    // (b)/(c) Replay VFY frames captured from one session into another.
    TestPair source(607);
    HandshakeFrames source_frames =
        run_handshake(source.initiator, source.responder);

    TestPair target(608);
    Bytes target_req = target.initiator.start_activation();
    Bytes target_res = target.responder.handle_act_request(target_req);
    Bytes target_vfy = target.initiator.handle_act_response(target_res);
    NFC_CHECK_EQ(target.initiator.state(), SessionState::VfyReqSent);
    NFC_CHECK_EQ(target.responder.state(), SessionState::ActResSent);

    NFC_CHECK_THROWS_CODE(target.responder.handle_vfy_request(source_frames.vfy_req),
                          ErrorCode::KeyConfirmFailed);
    NFC_CHECK_THROWS_CODE(target.initiator.handle_vfy_response(source_frames.vfy_res),
                          ErrorCode::KeyConfirmFailed);

    // (d) Direction/state confusion: wrong VFY message type at each peer.
    TestPair established(609);
    HandshakeFrames frames =
        run_handshake(established.initiator, established.responder);
    NFC_CHECK_THROWS_CODE(established.responder.handle_vfy_request(frames.vfy_res),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(established.initiator.handle_vfy_response(frames.vfy_req),
                          ErrorCode::InvalidState);
    (void)target_vfy;
}

NFC_TEST(pid_downgrade_to_plaintext_passthrough_blocked) {
    // ACT_RES selects PID 0x00 while the outer PID stays 0x01.
    {
        TestPair pair(701);
        pair.initiator.start_activation();
        Bytes evil = crafted_act_response(PID_PLAINTEXT_PASSTHROUGH,
                                          PID_NFC_SEC_01, 0x07);
        NFC_CHECK_THROWS_CODE(pair.initiator.handle_act_response(evil),
                              ErrorCode::DowngradeDetected);
        NFC_CHECK_EQ(pair.initiator.state(), SessionState::Failed);
    }

    // ACT_RES carries outer PID 0x00 (plaintext passthrough identifier).
    {
        TestPair pair(702);
        pair.initiator.start_activation();
        Bytes evil = crafted_act_response(PID_NFC_SEC_01,
                                          PID_PLAINTEXT_PASSTHROUGH, 0x07);
        NFC_CHECK_THROWS_CODE(pair.initiator.handle_act_response(evil),
                              ErrorCode::DowngradeDetected);
    }

    // ACT_REQ offers only PID 0x00.
    {
        TestPair pair(703);
        Bytes evil = crafted_act_request({PID_PLAINTEXT_PASSTHROUGH},
                                         PID_NFC_SEC_01);
        NFC_CHECK_THROWS_CODE(pair.responder.handle_act_request(evil),
                              ErrorCode::DowngradeDetected);
    }

    // ACT_REQ outer PID is 0x00.
    {
        TestPair pair(704);
        Bytes evil = crafted_act_request({PID_NFC_SEC_01},
                                         PID_PLAINTEXT_PASSTHROUGH);
        NFC_CHECK_THROWS_CODE(pair.responder.handle_act_request(evil),
                              ErrorCode::DowngradeDetected);
    }

    // Established channel: ENC with downgraded PID is rejected.
    {
        TestPair pair(705);
        run_handshake(pair.initiator, pair.responder);
        Bytes evil_enc = raw_enc_frame(0, as_bytes("x"),
                                        Bytes(GCM_TAG_LEN, 0),
                                        PID_PLAINTEXT_PASSTHROUGH);
        NFC_CHECK_THROWS_CODE(pair.responder.open(evil_enc),
                              ErrorCode::DowngradeDetected);
    }

    // Established channel: VFY with unknown PID 0x02 is rejected as BadPid.
    {
        TestPair pair(706);
        run_handshake(pair.initiator, pair.responder);
        Bytes evil_vfy =
            encode_frame(SepService::Sch, SepMessage::VfyReq,
                         PID_NFC_SEC_02_GCM, encode_vfy_tag(Bytes(VFY_TAG_LEN, 0)));
        NFC_CHECK_THROWS_CODE(pair.responder.receive(evil_vfy), ErrorCode::BadPid);
    }

    // A mixed offer [0x00, 0x01] is accepted only because 0x01 is present and
    // the responder always selects the strong suite.
    {
        TestPair pair(707);
        Bytes mixed_req = crafted_act_request(
            {PID_PLAINTEXT_PASSTHROUGH, PID_NFC_SEC_01}, PID_NFC_SEC_01);
        Bytes act_res = pair.responder.handle_act_request(mixed_req);
        Frame res_frame = decode_frame(act_res);
        ActResponsePayload res = decode_act_response(res_frame.body);
        NFC_CHECK_EQ(res.selected_pid, PID_NFC_SEC_01);
        NFC_CHECK_EQ(res_frame.pid, PID_NFC_SEC_01);
    }
}

NFC_TEST(sequence_replay_rollback_and_reorder_blocked) {
    TestPair pair(808);
    HandshakeFrames frames = run_handshake(pair.initiator, pair.responder);

    Bytes m0 = pair.initiator.seal(as_bytes("msg-0"));
    NFC_CHECK_BYTES(pair.responder.open(m0), as_bytes("msg-0"));

    // Exact replay of an already accepted ENC frame.
    NFC_CHECK_THROWS_CODE(pair.responder.open(m0), ErrorCode::SequenceReplay);

    // Counter was not advanced by the rejected replay; next legitimate frame
    // still decrypts.
    Bytes m1 = pair.initiator.seal(as_bytes("msg-1"));
    NFC_CHECK_BYTES(pair.responder.open(m1), as_bytes("msg-1"));

    Bytes m2 = pair.initiator.seal(as_bytes("msg-2"));
    Bytes m3 = pair.initiator.seal(as_bytes("msg-3"));

    // Reordering / skipping ahead is rejected.
    NFC_CHECK_THROWS_CODE(pair.responder.open(m3), ErrorCode::SequenceReplay);
    NFC_CHECK_BYTES(pair.responder.open(m2), as_bytes("msg-2"));
    NFC_CHECK_BYTES(pair.responder.open(m3), as_bytes("msg-3"));

    // Explicit rollback to sequence zero after four accepted frames.
    Bytes rolled_back = raw_enc_frame(0, as_bytes("old"), Bytes(GCM_TAG_LEN, 0));
    NFC_CHECK_THROWS_CODE(pair.responder.open(rolled_back),
                          ErrorCode::SequenceReplay);

    // Replayed old activation/verification frames are blocked by the machine.
    NFC_CHECK_THROWS_CODE(pair.responder.receive(frames.act_req),
                          ErrorCode::InvalidState);
    NFC_CHECK_THROWS_CODE(pair.responder.receive(frames.vfy_req),
                          ErrorCode::InvalidState);
}

NFC_TEST(sequence_full_value_wrap_is_blocked) {
    // Sender side: the final sequence 0xFFFFFFFF may be sent once; the next
    // send must fail instead of wrapping to zero.
    {
        FakeDhKex kex_i(0xABCDEF0123456789ULL);
        FakeDhKex kex_r(0x123456789ABCDEF0ULL);
        SessionConfig ci;
        ci.role = Role::Initiator;
        ci.kex = kex_callbacks(kex_i);
        ci.random = deterministic_rng(901);
        ci.initial_send_sequence = 0xFFFFFFFFu;
        SessionConfig cr;
        cr.role = Role::Responder;
        cr.kex = kex_callbacks(kex_r);
        cr.random = deterministic_rng(902);
        SecureChannel initiator(ci);
        SecureChannel responder(cr);
        run_handshake(initiator, responder);

        Bytes last = initiator.seal(as_bytes("last sequence"));
        EncPayload last_enc = decode_enc_payload(decode_frame(last).body);
        NFC_CHECK_EQ(last_enc.sequence, 0xFFFFFFFFu);
        NFC_CHECK_THROWS_CODE(initiator.seal(as_bytes("wrap attempt")),
                              ErrorCode::SequenceWrap);
        NFC_CHECK_EQ(initiator.state(), SessionState::Established);
    }

    // Receiver side: after accepting 0xFFFFFFFF the wrapped sequence 0 is a
    // replay/rollback and is rejected.
    {
        FakeDhKex kex_i(0x1111111111111111ULL);
        FakeDhKex kex_r(0x2222222222222222ULL);
        SessionConfig ci;
        ci.role = Role::Initiator;
        ci.kex = kex_callbacks(kex_i);
        ci.random = deterministic_rng(903);
        ci.initial_send_sequence = 0xFFFFFFFFu;
        SessionConfig cr;
        cr.role = Role::Responder;
        cr.kex = kex_callbacks(kex_r);
        cr.random = deterministic_rng(904);
        cr.initial_recv_sequence = 0xFFFFFFFFu;
        SecureChannel initiator(ci);
        SecureChannel responder(cr);
        run_handshake(initiator, responder);

        Bytes max_frame = initiator.seal(as_bytes("max"));
        NFC_CHECK_BYTES(responder.open(max_frame), as_bytes("max"));

        Bytes wrapped =
            raw_enc_frame(0, Bytes{0x01, 0x02, 0x03}, Bytes(GCM_TAG_LEN, 0));
        NFC_CHECK_THROWS_CODE(responder.open(wrapped),
                              ErrorCode::SequenceReplay);
    }
}

NFC_TEST(ter_termination_blocks_all_residual_frame_injection) {
    TestPair pair(909);
    HandshakeFrames frames = run_handshake(pair.initiator, pair.responder);
    Bytes enc_before_ter = pair.initiator.seal(as_bytes("before TER"));

    Bytes ter = pair.initiator.terminate(TER_REASON_ABORT);
    NFC_CHECK_EQ(pair.initiator.state(), SessionState::Terminated);
    Frame ter_frame = decode_frame(ter);
    NFC_CHECK_EQ(ter_frame.message(), SepMessage::Tmn);
    NFC_CHECK_EQ(ter_frame.body[0], TER_REASON_ABORT);

    ReceivedMessage rm = pair.responder.receive(ter);
    NFC_CHECK_EQ(rm.type, SepMessage::Tmn);
    NFC_CHECK_EQ(rm.term_reason, TER_REASON_ABORT);
    NFC_CHECK_EQ(pair.responder.state(), SessionState::Terminated);
    NFC_CHECK_EQ(pair.responder.termination_reason(), TER_REASON_ABORT);

    // Every residual frame class is rejected after TER.
    NFC_CHECK_THROWS_CODE(pair.responder.receive(enc_before_ter),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.responder.receive(frames.vfy_req),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.responder.receive(frames.act_req),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.responder.receive(ter),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.responder.receive(Bytes{0x14, 0x01}),
                          ErrorCode::SessionTerminated);

    // Neither side can send or terminate again.
    NFC_CHECK_THROWS_CODE(pair.initiator.seal(as_bytes("post-ter")),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.initiator.terminate(),
                          ErrorCode::SessionTerminated);
    NFC_CHECK_THROWS_CODE(pair.responder.terminate(),
                          ErrorCode::SessionTerminated);
}

NFC_TEST(enc_reflection_into_wrong_direction_fails_authentication) {
    // Reflect an Initiator->Responder ENC back into the initiator's receive
    // path: direction key and IV flag differ, so GCM verification fails.
    {
        TestPair pair(1001);
        run_handshake(pair.initiator, pair.responder);
        Bytes frame = pair.initiator.seal(as_bytes("i-to-r"));
        NFC_CHECK_BYTES(pair.responder.open(frame), as_bytes("i-to-r"));
        NFC_CHECK_THROWS_CODE(pair.initiator.open(frame),
                              ErrorCode::AuthenticationFailed);
    }

    // Symmetric reflection for the Responder->Initiator direction.
    {
        TestPair pair(1002);
        run_handshake(pair.initiator, pair.responder);
        Bytes frame = pair.responder.seal(as_bytes("r-to-i"));
        NFC_CHECK_BYTES(pair.initiator.open(frame), as_bytes("r-to-i"));
        NFC_CHECK_THROWS_CODE(pair.responder.open(frame),
                              ErrorCode::AuthenticationFailed);
    }
}

NFC_TEST(malformed_and_fuzz_frames_never_crash) {
    TestPair pair(1101);  // Responder still Created
    const Bytes samples[] = {
        Bytes{},
        Bytes{0x10},
        Bytes{0x10, 0x01},
        Bytes{0x17, 0x01},
        Bytes{0x20, 0x01},
        Bytes(64, 0xAA),
        Bytes{0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
        raw_enc_frame(0, Bytes(5, 0x11), Bytes(16, 0x22)),
    };
    for (const Bytes& sample : samples) {
        try {
            pair.responder.receive(sample);
        } catch (const NfcSecError& error) {
            NFC_CHECK(error.code() != ErrorCode::Ok);
        }
    }

    // Deterministic pseudo-random fuzz against an established responder.
    TestPair established(1102);
    run_handshake(established.initiator, established.responder);
    std::uint64_t state = 0x123456789ABCDEF0ULL;
    for (int iteration = 0; iteration < 300; ++iteration) {
        std::size_t length = static_cast<std::size_t>(iteration % 80);
        Bytes junk(length);
        for (std::size_t i = 0; i < length; ++i) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            junk[i] = static_cast<std::uint8_t>(state & 0xFF);
        }
        try {
            established.responder.receive(junk);
        } catch (const NfcSecError&) {
            // Every rejection is a typed protocol/crypto error.
        }
    }
    // Random garbage may trip header policy and move the machine to Failed;
    // the security property under test is that no input crashes the stack
    // and every rejection is a typed NfcSecError.
    NFC_CHECK(established.responder.state() == SessionState::Established ||
              established.responder.state() == SessionState::Failed);
}

NFC_TEST(kex_callback_failures_and_missing_callback_reported) {
    // Failing local-public callback.
    {
        SessionConfig config;
        config.role = Role::Initiator;
        config.random = deterministic_rng(1201);
        config.kex.generate_local_public = []() -> Bytes {
            throw std::runtime_error("secure element unavailable");
        };
        config.kex.compute_shared_secret =
            [](const Bytes&) { return Bytes(32, 0x01); };
        SecureChannel channel(config);
        NFC_CHECK_THROWS_CODE(channel.start_activation(),
                             ErrorCode::KeyExchangeFailed);
    }

    // Missing KEX callbacks entirely.
    {
        SessionConfig config;
        config.role = Role::Initiator;
        SecureChannel channel(config);
        NFC_CHECK_THROWS_CODE(channel.start_activation(),
                               ErrorCode::InvalidArgument);
    }

    // Failing shared-secret callback while processing ACT_RES.
    {
        TestPair real(1202);
        Bytes act_req = real.initiator.start_activation();
        Bytes act_res = real.responder.handle_act_request(act_req);

        SessionConfig config;
        config.role = Role::Initiator;
        config.random = deterministic_rng(1203);
        config.kex.generate_local_public = []() { return Bytes(8, 0x01); };
        config.kex.compute_shared_secret = [](const Bytes&) -> Bytes {
            throw std::runtime_error("ECDH computation failed");
        };
        SecureChannel weird(config);
        weird.start_activation();
        NFC_CHECK_THROWS_CODE(weird.handle_act_response(act_res),
                              ErrorCode::KeyExchangeFailed);
    }
}

NFC_TEST(config_rejects_unsupported_pid) {
    SessionConfig config;
    config.pid = PID_NFC_SEC_02_GCM;
    NFC_CHECK_THROWS_CODE(([&]() { SecureChannel channel(config); })(),
                         ErrorCode::InvalidArgument);
}

NFC_TEST(default_platform_random_full_handshake) {
    FakeDhKex kex_i(0x4242424242424242ULL);
    FakeDhKex kex_r(0x4343434343434343ULL);
    SessionConfig ci;
    ci.role = Role::Initiator;
    ci.kex = kex_callbacks(kex_i);  // No injected RNG: platform CSPRNG
    SessionConfig cr;
    cr.role = Role::Responder;
    cr.kex = kex_callbacks(kex_r);
    SecureChannel initiator(ci);
    SecureChannel responder(cr);
    run_handshake(initiator, responder);
    NFC_CHECK(initiator.initiator_challenge() !=
              responder.responder_challenge());
    Bytes frame = initiator.seal(as_bytes("cspRNG challenges"));
    NFC_CHECK_BYTES(responder.open(frame), as_bytes("cspRNG challenges"));
}
