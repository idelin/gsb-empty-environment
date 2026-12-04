#include "pana_test.hpp"
#include "pana_helpers.hpp"

using namespace pana;
using namespace panatest;

PANA_TEST(fsm_full_handshake_states_and_lockstep_sequences) {
    LoopbackPair pair = makeLoopbackPair();
    pair.client->setEapResponder(scriptedEapResponder());

    const Bytes pci = pair.client->initiateClient();
    PANA_CHECK_EQ(pair.client->state(), FsmState::ClientInitSent);
    PANA_CHECK_EQ(pci.size(), PANA_HEADER_SIZE);  // PCI carries no AVPs
    const PanaMessage pciMsg = decodeMessage(pci);
    PANA_CHECK_EQ(pciMsg.type, MessageType::PanaClientInitiation);
    PANA_CHECK(pciMsg.flagView().request);
    PANA_CHECK_EQ(pciMsg.sessionId, 0u);
    PANA_CHECK_EQ(pciMsg.sequence, 1u);

    ReceiveResult ra = pair.agent->receive(pci);
    PANA_CHECK(ra.accepted);
    PANA_CHECK_EQ(ra.error, PanaError::Ok);
    PANA_CHECK(!ra.reply.empty());
    PANA_CHECK_EQ(pair.agent->state(), FsmState::StartRequestSent);

    const PanaMessage parS = decodeMessage(ra.reply);
    PANA_CHECK_EQ(parS.type, MessageType::PanaAuthRequest);
    PANA_CHECK(parS.flagView().start);
    PANA_CHECK_EQ(parS.sequence, 2u);  // strict lockstep after PCI seq 1
    const std::uint32_t sid = parS.sessionId;
    PANA_CHECK(sid != 0);
    PANA_CHECK(parS.hasAvp(AVP_CODE_NONCE));
    PANA_CHECK(parS.hasAvp(AVP_CODE_KEY_ID));
    PANA_CHECK(parS.hasAvp(AVP_CODE_INTEGRITY_ALGORITHM));
    PANA_CHECK(parS.hasAvp(AVP_CODE_PRF_ALGORITHM));
    PANA_CHECK(!parS.hasAuth());  // start request precedes key confirmation
    PANA_CHECK_EQ(parS.findAvp(AVP_CODE_INTEGRITY_ALGORITHM)->asU32(),
                  INTEGRITY_ALG_HMAC_SHA256_256);

    ReceiveResult rc = pair.client->receive(ra.reply);
    PANA_CHECK(rc.accepted);
    PANA_CHECK(!rc.reply.empty());
    PANA_CHECK_EQ(pair.client->state(), FsmState::Authenticating);
    PANA_CHECK(pair.client->keyEstablished());
    PANA_CHECK_EQ(pair.client->sessionId(), sid);

    const PanaMessage panS = decodeMessage(rc.reply);
    PANA_CHECK_EQ(panS.type, MessageType::PanaAuthAnswer);
    PANA_CHECK(panS.flagView().start);
    PANA_CHECK(!panS.flagView().request);
    PANA_CHECK_EQ(panS.sequence, 2u);  // answer echoes request sequence
    PANA_CHECK(panS.hasAuth());
    PANA_CHECK(panS.hasAvp(AVP_CODE_NONCE));

    ReceiveResult ra2 = pair.agent->receive(rc.reply);
    PANA_CHECK(ra2.accepted);
    PANA_CHECK(ra2.reply.empty());  // answers do not trigger replies
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Authenticating);
    PANA_CHECK(pair.agent->keyEstablished());
    PANA_CHECK_EQ(pair.agent->sessionId(), sid);
    PANA_CHECK(constantTimeEqual(pair.client->authKey(), pair.agent->authKey()));

    // One authenticated EAP round.
    const Bytes parRound = pair.agent->sendAuthRound(Bytes{0x01, 0x02});
    PANA_CHECK_EQ(decodeMessage(parRound).sequence, 3u);
    ReceiveResult rc2 = pair.client->receive(parRound);
    PANA_CHECK(rc2.accepted);
    const PanaMessage panRound = decodeMessage(rc2.reply);
    PANA_CHECK_EQ(panRound.sequence, 3u);
    PANA_CHECK(panRound.hasAuth());
    PANA_CHECK(panRound.hasAvp(AVP_CODE_EAP_PAYLOAD));  // responder output
    ReceiveResult ra3 = pair.agent->receive(rc2.reply);
    PANA_CHECK(ra3.accepted);

    // Completion pair with C bit, Result-Code=success, lifetime and AUTH.
    const Bytes parC = pair.agent->sendCompletion(ResultCode::Success,
                                                  Bytes{0x04, 0x02}, 600);
    const PanaMessage parCMsg = decodeMessage(parC);
    PANA_CHECK(parCMsg.flagView().complete);
    PANA_CHECK(!parCMsg.flagView().start);  // S and C never coexist
    PANA_CHECK_EQ(parCMsg.sequence, 4u);
    PANA_CHECK(parCMsg.hasAuth());
    PANA_CHECK_EQ(parCMsg.findAvp(AVP_CODE_RESULT_CODE)->asU32(), 0u);
    PANA_CHECK_EQ(parCMsg.findAvp(AVP_CODE_SESSION_LIFETIME)->asU32(), 600u);

    ReceiveResult rc3 = pair.client->receive(parC);
    PANA_CHECK(rc3.accepted);
    PANA_CHECK(!rc3.reply.empty());
    PANA_CHECK_EQ(pair.client->state(), FsmState::Established);
    const PanaMessage panC = decodeMessage(rc3.reply);
    PANA_CHECK(panC.flagView().complete);
    PANA_CHECK(panC.hasAuth());
    PANA_CHECK_EQ(panC.sequence, 4u);
    ReceiveResult ra4 = pair.agent->receive(rc3.reply);
    PANA_CHECK(ra4.accepted);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Established);

    // Ping (P bit) PNR/PNA.
    const Bytes pnrPing = pair.client->sendPing();
    PANA_CHECK_EQ(decodeMessage(pnrPing).sequence, 5u);
    ReceiveResult rp = pair.agent->receive(pnrPing);
    PANA_CHECK(rp.accepted);
    const PanaMessage pnaPing = decodeMessage(rp.reply);
    PANA_CHECK_EQ(pnaPing.type, MessageType::PanaNotificationAnswer);
    PANA_CHECK(pnaPing.flagView().ping);
    PANA_CHECK(!pnaPing.flagView().request);
    PANA_CHECK(pnaPing.hasAuth());
    PANA_CHECK_EQ(pnaPing.sequence, 5u);
    ReceiveResult rp2 = pair.client->receive(rp.reply);
    PANA_CHECK(rp2.accepted);
    PANA_CHECK_EQ(pair.client->state(), FsmState::Established);

    // Re-authentication trigger (A bit) PNR/PNA.
    const Bytes pnrReauth = pair.client->sendReauthNotify();
    PANA_CHECK_EQ(decodeMessage(pnrReauth).sequence, 6u);
    ReceiveResult rr = pair.agent->receive(pnrReauth);
    PANA_CHECK(rr.accepted);
    const PanaMessage pnaReauth = decodeMessage(rr.reply);
    PANA_CHECK(pnaReauth.flagView().reauth);
    PANA_CHECK(pnaReauth.hasAuth());
    ReceiveResult rr2 = pair.client->receive(rr.reply);
    PANA_CHECK(rr2.accepted);
    PANA_CHECK_EQ(pair.client->state(), FsmState::Established);
    PANA_CHECK(pair.agent->reauthRequested());

    // Termination PTR/PTN.
    const Bytes ptr = pair.client->sendTermination(TerminationCause::Logout);
    PANA_CHECK_EQ(decodeMessage(ptr).sequence, 7u);
    const PanaMessage ptrMsg = decodeMessage(ptr);
    PANA_CHECK(ptrMsg.hasAvp(AVP_CODE_TERMINATION_CAUSE));
    PANA_CHECK_EQ(ptrMsg.findAvp(AVP_CODE_TERMINATION_CAUSE)->asU32(), 1u);
    ReceiveResult rt = pair.agent->receive(ptr);
    PANA_CHECK(rt.accepted);
    PANA_CHECK(!rt.reply.empty());
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Terminated);
    const PanaMessage ptn = decodeMessage(rt.reply);
    PANA_CHECK_EQ(ptn.type, MessageType::PanaTerminationAnswer);
    PANA_CHECK(ptn.hasAuth());
    PANA_CHECK_EQ(ptn.sequence, 7u);
    ReceiveResult rt2 = pair.client->receive(rt.reply);
    PANA_CHECK(rt2.accepted);
    PANA_CHECK_EQ(pair.client->state(), FsmState::Terminated);

    // Complete negotiation transcript is identical on both ends and chains.
    PANA_CHECK(pair.client->transcript().verifyChain());
    PANA_CHECK(pair.agent->transcript().verifyChain());
    PANA_CHECK_EQ(pair.client->transcript().size(), pair.agent->transcript().size());
    PANA_CHECK(constantTimeEqual(pair.client->transcript().chainHash(),
                                 pair.agent->transcript().chainHash()));
}

PANA_TEST(fsm_agent_initiated_completion_then_agent_terminates) {
    LoopbackPair pair = makeLoopbackPair();
    HandshakeArtifacts art = runHandshakeToCompletion(pair);
    PANA_CHECK_EQ(pair.client->state(), FsmState::Established);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Established);
    PANA_CHECK(!art.panComplete.empty());

    // The PAA may also initiate termination.
    const Bytes ptr = pair.agent->sendTermination(TerminationCause::Administrative);
    PANA_CHECK_EQ(decodeMessage(ptr).findAvp(AVP_CODE_TERMINATION_CAUSE)->asU32(), 8u);
    ReceiveResult rt = pair.client->receive(ptr);
    PANA_CHECK(rt.accepted);
    PANA_CHECK_EQ(pair.client->state(), FsmState::Terminated);
    ReceiveResult rt2 = pair.agent->receive(rt.reply);
    PANA_CHECK(rt2.accepted);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Terminated);
}

PANA_TEST(fsm_rejected_result_code_does_not_establish) {
    LoopbackPair pair = makeLoopbackPair();
    pair.client->setEapResponder(scriptedEapResponder());
    const Bytes pci = pair.client->initiateClient();
    ReceiveResult ra = pair.agent->receive(pci);
    PANA_CHECK(ra.accepted);
    ReceiveResult rc = pair.client->receive(ra.reply);
    PANA_CHECK(rc.accepted);
    ReceiveResult ra2 = pair.agent->receive(rc.reply);
    PANA_CHECK(ra2.accepted);

    // PAA signals authentication rejected (Result-Code=1) in PAR(C).
    const Bytes parC = pair.agent->sendCompletion(ResultCode::AuthenticationRejected);
    ReceiveResult rc3 = pair.client->receive(parC);
    PANA_CHECK(rc3.accepted);  // message itself is valid and authenticated
    PANA_CHECK_EQ(pair.client->state(), FsmState::Failed);
    PANA_CHECK(!pair.client->established());
    ReceiveResult ra3 = pair.agent->receive(rc3.reply);
    PANA_CHECK(ra3.accepted);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Failed);
}

PANA_TEST(fsm_retransmit_of_outstanding_request_is_idempotent) {
    LoopbackPair pair = makeLoopbackPair();
    pair.client->setEapResponder(scriptedEapResponder());
    const Bytes pci = pair.client->initiateClient();
    ReceiveResult ra = pair.agent->receive(pci);
    PANA_CHECK(ra.accepted);
    const Bytes parStart = ra.reply;

    // The PAR(S) datagram is retransmitted by the PAA timer (same bytes).
    const Bytes retransmitted = pair.agent->retransmitLast();
    PANA_CHECK(constantTimeEqual(retransmitted, parStart));

    // Client processes PAR(S) once; feeding the same PAR again as a duplicate
    // request is handled via the retransmit cache path at the CLIENT? Here we
    // instead re-feed PCI to the agent: identical PCI retransmit returns the
    // cached PAR(S) without advancing state.
    ReceiveResult dup = pair.agent->receive(pci);
    PANA_CHECK(dup.accepted);
    PANA_CHECK(!dup.reply.empty());
    PANA_CHECK(constantTimeEqual(dup.reply, parStart));
    PANA_CHECK_EQ(pair.agent->state(), FsmState::StartRequestSent);

    // The normal exchange still completes.
    ReceiveResult rc = pair.client->receive(parStart);
    PANA_CHECK(rc.accepted);
    ReceiveResult ra2 = pair.agent->receive(rc.reply);
    PANA_CHECK(ra2.accepted);
    PANA_CHECK_EQ(pair.agent->state(), FsmState::Authenticating);
}

PANA_TEST(fsm_eap_responder_not_required) {
    // No EAP responder configured: PAR(S) with initial EAP still gets a PAN(S)
    // without an EAP-Payload AVP; the engine state machine is unaffected.
    LoopbackPair pair = makeLoopbackPair();
    const Bytes pci = pair.client->initiateClient();
    ReceiveResult ra = pair.agent->receive(pci);
    PANA_CHECK(ra.accepted);
    ReceiveResult rc = pair.client->receive(ra.reply);
    PANA_CHECK(rc.accepted);
    const PanaMessage panS = decodeMessage(rc.reply);
    PANA_CHECK(!panS.hasAvp(AVP_CODE_EAP_PAYLOAD));
    ReceiveResult ra2 = pair.agent->receive(rc.reply);
    PANA_CHECK(ra2.accepted);
    PANA_CHECK(pair.agent->keyEstablished());
}
