#include "pana_test.hpp"
#include "pana_helpers.hpp"

#include "pana/replay.hpp"
#include "pana/transcript.hpp"

using namespace pana;
using namespace panatest;

namespace {

// Build a well-formed PAR(C) for `endpoint` with the next lockstep sequence,
// optional AUTH signing key (empty key => no AUTH AVP).
Bytes buildCompletionFor(const PanaEndpoint& endpoint, std::uint32_t sid,
                         std::uint32_t sequence, const Bytes* signingKey,
                         std::uint32_t resultCode = 0, bool withLifetime = true) {
    PanaMessage par;
    par.type = MessageType::PanaAuthRequest;
    par.flags = FLAG_R | FLAG_C;
    par.sessionId = sid;
    par.sequence = sequence;
    par.avps.push_back(Avp::u32Value(AVP_CODE_RESULT_CODE, resultCode));
    if (resultCode == 0 && withLifetime) {
        par.avps.push_back(Avp::u32Value(AVP_CODE_SESSION_LIFETIME, 3600));
    }
    par.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, endpoint.config().keyId));
    if (signingKey != nullptr) {
        auth::attachAuth(par, *signingKey);
    }
    return par.encode();
}

}  // namespace

PANA_TEST(security_completion_par_without_auth_is_blocked) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    // Client high-water is 2 (PAR(S) seq); the next agent request is seq 3.
    PANA_CHECK_EQ(pair.client->highWaterSequence(), 2u);
    const Bytes unsignedComplete =
        buildCompletionFor(*pair.client, pair.client->sessionId(), 3, nullptr);
    const ReceiveResult result = pair.client->receive(unsignedComplete);
    PANA_CHECK_REJECTED(result, PanaError::AuthMissing);
    PANA_CHECK(!pair.client->established());
    PANA_CHECK_EQ(pair.client->state(), FsmState::Authenticating);
}

PANA_TEST(security_completion_pan_without_auth_is_blocked) {
    LoopbackPair pair = makeLoopbackPair();
    HandshakeArtifacts art = runHandshakeToCompletion(pair);
    // The helper already completed the exchange, so instead stage a fresh pair
    // and drive the agent up to CompletionRequestSent manually.
    LoopbackPair staged = makeLoopbackPair(0x21, 0x61);
    StagedStart start = stageKeyEstablished(staged);
    (void)start;
    const Bytes parC = staged.agent->sendCompletion(ResultCode::Success,
                                                     Bytes{0x04}, 120);
    const PanaMessage parCMsg = decodeMessage(parC);
    PANA_CHECK_EQ(staged.agent->state(), FsmState::CompletionRequestSent);

    // Craft an unsigned PAN(C) echoing the completion sequence.
    PanaMessage panC;
    panC.type = MessageType::PanaAuthAnswer;
    panC.flags = FLAG_C;
    panC.sessionId = staged.agent->sessionId();
    panC.sequence = parCMsg.sequence;
    panC.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    const Bytes unsignedPan = panC.encode();

    const ReceiveResult result = staged.agent->receive(unsignedPan);
    PANA_CHECK_REJECTED(result, PanaError::AuthMissing);
    PANA_CHECK_EQ(staged.agent->state(), FsmState::CompletionRequestSent);
    PANA_CHECK(!staged.agent->established());
    (void)art;
}

PANA_TEST(security_completion_with_bad_auth_is_blocked) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    const Bytes wrongKey(32, 0xAB);
    const Bytes forged = buildCompletionFor(*pair.client, pair.client->sessionId(),
                                           3, &wrongKey);
    const ReceiveResult result = pair.client->receive(forged);
    PANA_CHECK_REJECTED(result, PanaError::AuthInvalid);
    PANA_CHECK(!pair.client->established());
}

PANA_TEST(security_tampered_signed_message_fails_auth) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    const Bytes parRound = pair.agent->sendAuthRound(Bytes{0x01, 0x02});
    // Flip an EAP payload value byte after signing.
    Bytes tampered = parRound;
    const PanaMessage original = decodeMessage(parRound);
    const Avp* eap = original.findAvp(AVP_CODE_EAP_PAYLOAD);
    PANA_CHECK(eap != nullptr);
    // Locate the EAP AVP value by scanning AVP boundaries from offset 16.
    std::size_t offset = PANA_HEADER_SIZE;
    std::size_t valueOffset = 0;
    bool found = false;
    while (offset < tampered.size()) {
        std::size_t consumed = 0;
        const Avp avp = parseAvp(tampered.data() + offset, tampered.size() - offset,
                                  consumed);
        if (avp.code == AVP_CODE_EAP_PAYLOAD) {
            valueOffset = offset + 8 + (avp.vendor() ? 4 : 0);
            found = true;
            break;
        }
        offset += consumed;
    }
    PANA_CHECK(found);
    tampered[valueOffset] ^= 0xFF;

    const ReceiveResult result = pair.client->receive(tampered);
    PANA_CHECK_REJECTED(result, PanaError::AuthInvalid);
}

PANA_TEST(security_stale_sequence_replay_is_blocked) {
    LoopbackPair pair = makeLoopbackPair();
    HandshakeArtifacts art = runHandshakeToCompletion(pair);
    const Bytes ptr = pair.client->sendTermination(TerminationCause::Logout);
    ReceiveResult rt = pair.agent->receive(ptr);
    PANA_CHECK(rt.accepted);
    ReceiveResult rt2 = pair.client->receive(rt.reply);
    PANA_CHECK(rt2.accepted);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Terminated);

    // Replay the very first PCI (seq 1) at the agent after the session ran
    // through sequence 7.
    const ReceiveResult replayPci = pair.agent->receive(art.pci);
    PANA_CHECK(!replayPci.accepted);
    PANA_CHECK(replayPci.error == PanaError::ReplayDetected ||
               replayPci.error == PanaError::SequenceOutOfOrder);

    // Replay the initial PAR(S) (seq 2) at the client after completion.
    const ReceiveResult replayParStart = pair.client->receive(art.parStart);
    PANA_CHECK(!replayParStart.accepted);
    PANA_CHECK(replayParStart.error == PanaError::ReplayDetected ||
               replayParStart.error == PanaError::SequenceOutOfOrder);
}

PANA_TEST(security_response_sequence_mismatch_rejected) {
    LoopbackPair pair = makeLoopbackPair();
    const Bytes pci = pair.client->initiateClient();
    ReceiveResult ra = pair.agent->receive(pci);
    PANA_CHECK(ra.accepted);
    PANA_CHECK_EQ(pair.agent->outstandingSequence(), 2u);

    // A PAN(S) answering with the wrong sequence number.
    PanaMessage bogus;
    bogus.type = MessageType::PanaAuthAnswer;
    bogus.flags = FLAG_S;
    bogus.sessionId = pair.agent->sessionId();
    bogus.sequence = 999;
    bogus.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    const Bytes wire = bogus.encode();
    const ReceiveResult result = pair.agent->receive(wire);
    PANA_CHECK_REJECTED(result, PanaError::SequenceMismatch);
    PANA_CHECK_EQ(pair.agent->outstandingSequence(), 2u);  // not cleared
}

PANA_TEST(security_session_id_binding_enforced) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    // Correct lockstep sequence and a valid MAC under the session key, but a
    // Session Identifier that does not belong to this session. The header is
    // covered by the AUTH so we sign the forged header with the real key; the
    // explicit session binding check must still reject it.
    const Bytes key = pair.client->authKey();
    const Bytes wrongSidComplete =
        buildCompletionFor(*pair.client, 0x0BADF00Du, 3, &key);
    const ReceiveResult result = pair.client->receive(wrongSidComplete);
    PANA_CHECK_REJECTED(result, PanaError::SessionMismatch);
}

PANA_TEST(security_cross_session_auth_avp_replay_fails) {
    LoopbackPair sessionA = makeLoopbackPair(0x10, 0x40);
    HandshakeArtifacts artA = runHandshakeToCompletion(sessionA);
    PANA_CHECK_NE(sessionA.client->sessionId(), 0u);

    // Stage an independent session B with different nonces / Session Id.
    LoopbackPair sessionB = makeLoopbackPair(0x77, 0x88);
    stageKeyEstablished(sessionB);
    PANA_CHECK_NE(sessionB.client->sessionId(), sessionA.client->sessionId());
    PANA_CHECK(!constantTimeEqual(sessionB.client->authKey(), sessionA.client->authKey()));

    // Build a legitimate unsigned PAR(C) for B at seq 3, then append the AUTH
    // AVP captured from session A's completion PAR. This is a cross-session
    // AVP replay: the MAC neither matches B's key nor B's transcript bytes.
    PanaMessage parB;
    parB.type = MessageType::PanaAuthRequest;
    parB.flags = FLAG_R | FLAG_C;
    parB.sessionId = sessionB.client->sessionId();
    parB.sequence = 3;
    parB.avps.push_back(Avp::u32Value(AVP_CODE_RESULT_CODE, 0));
    parB.avps.push_back(Avp::u32Value(AVP_CODE_SESSION_LIFETIME, 3600));
    parB.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    const Bytes parBUnsigned = parB.encode();

    const PanaMessage parA = decodeMessage(artA.parComplete);
    const Avp* authA = parA.findAvp(AVP_CODE_AUTH);
    PANA_CHECK(authA != nullptr);
    parB.avps.push_back(Avp::octetValue(AVP_CODE_AUTH, authA->value));
    const Bytes injected = parB.encode();

    const ReceiveResult result = sessionB.client->receive(injected);
    PANA_CHECK_REJECTED(result, PanaError::AuthInvalid);

    // Feeding session A's whole authenticated datagram into B's client is also
    // rejected (sequence/session/AUTH gates whichever fires first).
    const ReceiveResult foreign = sessionB.client->receive(artA.parComplete);
    PANA_CHECK(!foreign.accepted);
}

PANA_TEST(security_reserved_and_padding_smuggling_blocked_at_engine) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    const std::uint32_t nextSeq = pair.client->highWaterSequence() + 1;

    // Nonzero fixed-header Reserved: craft a PNR(P) with the reserved word set.
    PanaMessage reservedMsg;
    reservedMsg.type = MessageType::PanaNotificationRequest;
    reservedMsg.flags = FLAG_R | FLAG_P;
    reservedMsg.sessionId = pair.client->sessionId();
    reservedMsg.sequence = nextSeq;
    reservedMsg.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    Bytes pnr = reservedMsg.encode();
    pnr[0] = 0x01;
    const ReceiveResult r1 = pair.agent->receive(pnr);
    PANA_CHECK_REJECTED(r1, PanaError::BadReserved);

    // Nonzero AVP padding inside a crafted message.
    PanaMessage message;
    message.type = MessageType::PanaNotificationRequest;
    message.flags = FLAG_R | FLAG_P;
    message.sessionId = pair.client->sessionId();
    message.sequence = nextSeq;
    message.avps.push_back(Avp::octetValue(AVP_CODE_NONCE, Bytes{0x01}));  // 3 pad
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    auth::attachAuth(message, pair.client->authKey());
    Bytes wire = message.encode();
    // The Nonce AVP is the first AVP at offset 16 with value at 24 and padding
    // bytes at 25..27; corrupt one padding byte. The AUTH covers the original
    // zero padding, so even before auth the parser must reject the padding.
    PANA_CHECK_EQ(readBe32(wire.data() + 16), AVP_CODE_NONCE);
    wire[25] = 0x01;
    const ReceiveResult r2 = pair.agent->receive(wire);
    PANA_CHECK_REJECTED(r2, PanaError::BadAvpPadding);
}

PANA_TEST(security_illegal_s_c_combo_blocked_at_engine) {
    LoopbackPair pair = makeLoopbackPair();
    stageKeyEstablished(pair);

    PanaMessage evil;
    evil.type = MessageType::PanaAuthRequest;
    evil.flags = FLAG_R | FLAG_S | FLAG_C;  // forbidden combination
    evil.sessionId = pair.client->sessionId();
    evil.sequence = pair.client->highWaterSequence() + 1;
    evil.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    const Bytes wire = evil.encode();
    const ReceiveResult result = pair.client->receive(wire);
    PANA_CHECK_REJECTED(result, PanaError::BadFlags);
}

PANA_TEST(replay_cache_detects_identical_digests) {
    ReplayCache cache;
    const Bytes wire = fromHex("deadbeef00112233");
    PANA_CHECK(cache.insertMessage(wire));
    PANA_CHECK(!cache.insertMessage(wire));
    PANA_CHECK(cache.containsMessage(wire));
    PANA_CHECK_EQ(cache.size(), 1u);

    const Bytes digest = messageDigest(wire);
    PANA_CHECK(cache.containsDigest(digest));
    cache.clear();
    PANA_CHECK_EQ(cache.size(), 0u);
    PANA_CHECK(cache.insertMessage(wire));
}

PANA_TEST(transcript_chain_detects_reorder_or_tamper) {
    Transcript a;
    a.append(true, Bytes{1, 2, 3});
    a.append(false, Bytes{4, 5, 6});
    PANA_CHECK(a.verifyChain());

    Transcript b;
    b.append(true, Bytes{1, 2, 3});
    b.append(false, Bytes{4, 5, 7});  // tampered final message
    PANA_CHECK(!constantTimeEqual(a.chainHash(), b.chainHash()));

    Transcript reordered;
    reordered.append(false, Bytes{4, 5, 6});
    reordered.append(true, Bytes{1, 2, 3});
    PANA_CHECK(!constantTimeEqual(a.chainHash(), reordered.chainHash()));
    PANA_CHECK(reordered.verifyChain());  // self-consistent chain
}

PANA_TEST(security_full_session_transcript_hashes_match_and_verify) {
    LoopbackPair pair = makeLoopbackPair();
    HandshakeArtifacts art = runHandshakeToCompletion(pair);
    const Bytes ptr = pair.client->sendTermination(TerminationCause::Logout);
    ReceiveResult rt = pair.agent->receive(ptr);
    PANA_CHECK(rt.accepted);
    ReceiveResult rt2 = pair.client->receive(rt.reply);
    PANA_CHECK(rt2.accepted);
    (void)art;

    PANA_CHECK(pair.client->transcript().verifyChain());
    PANA_CHECK(pair.agent->transcript().verifyChain());
    PANA_CHECK_EQ(pair.client->transcript().size(), pair.agent->transcript().size());
    PANA_CHECK(constantTimeEqual(pair.client->transcript().chainHash(),
                                 pair.agent->transcript().chainHash()));
}

PANA_TEST(security_mismatched_msk_causes_auth_failure) {
    PanaConfig clientConfig;
    clientConfig.role = Role::Client;
    clientConfig.msk = testMsk32();
    clientConfig.rng = std::make_shared<DeterministicRandom>(0x10);
    clientConfig.eapResponder = scriptedEapResponder();

    PanaConfig agentConfig;
    agentConfig.role = Role::Agent;
    agentConfig.msk = Bytes(32, 0x7e);  // different provisioned MSK
    agentConfig.rng = std::make_shared<DeterministicRandom>(0x40);

    PanaEndpoint client(clientConfig);
    PanaEndpoint agent(agentConfig);

    const Bytes pci = client.initiateClient();
    ReceiveResult ra = agent.receive(pci);
    PANA_CHECK(ra.accepted);
    ReceiveResult rc = client.receive(ra.reply);
    PANA_CHECK(rc.accepted);  // client signs PAN(S) with its own key

    // Agent derives a different PANA_AUTH_KEY and must reject the AUTH.
    ReceiveResult ra2 = agent.receive(rc.reply);
    PANA_CHECK_REJECTED(ra2, PanaError::AuthInvalid);
    PANA_CHECK_EQ(agent.state(), FsmState::StartRequestSent);
}

PANA_TEST(security_endpoint_rejects_non_pana_datagram_garbage) {
    LoopbackPair pair = makeLoopbackPair();
    const ReceiveResult r1 = pair.agent->receive(Bytes{0x00, 0x01, 0x02});
    PANA_CHECK(!r1.accepted);
    PANA_CHECK(r1.error == PanaError::Truncated);

    // A well-sized but structurally impossible message (bad type).
    Bytes wire(16, 0x00);
    putBe16(wire.data() + 0, 0x0000);  // Reserved
    putBe16(wire.data() + 2, 16);      // Message Length
    putBe16(wire.data() + 4, FLAG_R);  // Flags
    putBe16(wire.data() + 6, 4242);    // unknown Message Type
    putBe32(wire.data() + 8, 0);       // Session Id
    putBe32(wire.data() + 12, 1);      // Sequence
    const ReceiveResult r2 = pair.agent->receive(wire);
    PANA_CHECK_REJECTED(r2, PanaError::BadMessageType);
}
