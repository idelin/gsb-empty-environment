#include "fixtures.hpp"

using namespace pivguard;
using namespace pivtest;

namespace {

void selectAndVerify(PivSession& session, const std::string& pin = "123456") {
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));
    CHECK_OK(session.handleVerifyResponse(statusApdu(0x90, 0x00)));
    CHECK(session.pin().verified);
    (void)pin;
}

GaRequest makeRequest(std::uint8_t p1, std::uint8_t p2, bool mutual,
                       std::uint8_t challengeSeed, std::size_t challengeLength = 24,
                       std::uint8_t witnessSeed = 0x80) {
    GaRequest request;
    request.algorithmId = p1;
    request.keyReference = p2;
    request.mutual = mutual;
    request.challenge = patternedBytes(challengeSeed, challengeLength);
    if (mutual) {
        request.witness = patternedBytes(witnessSeed, 16);
    }
    return request;
}

}  // namespace

PIV_TEST(protocol_command_constants_match_sp800_73) {
    PivSession session;
    CHECK_EQ(session.buildSelectAidCommand(),
             bytesFromHex("00A404000BA000000308000010000100"));
    CHECK_EQ(session.buildVerifyPinCommand("123456"),
             bytesFromHex("0020008006313233343536"));
    CHECK_EQ(session.buildGetChuidCommand(), bytesFromHex("00CB3FFF055C035FC102"));
    CHECK_EQ(pivDefaultAid(), bytesFromHex("A000000308000010000100"));
}

PIV_TEST(session_legal_mutual_general_authenticate) {
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);

    GaRequest request = makeRequest(0x07, 0x9A, true, 0x01, 32, 0x80);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));

    CHECK_EQ(command[0], Byte(0x00));  // CLA
    CHECK_EQ(command[1], Byte(0x87));  // INS GENERAL AUTHENTICATE
    CHECK_EQ(command[2], Byte(0x07));   // P1 RSA-2048
    CHECK_EQ(command[3], Byte(0x9A));  // P2 PIV Authentication
    const Byte lc = command[4];
    const Bytes commandData(command.begin() + 5, command.end());
    CHECK_EQ(commandData.size(), static_cast<std::size_t>(lc));

    GaTemplate commandTemplate;
    CHECK_OK(parseGaTemplate(commandData, commandTemplate));
    CHECK(commandTemplate.hasWitness);
    CHECK(commandTemplate.hasChallenge);
    CHECK_EQ(commandTemplate.witness, request.witness);
    CHECK_EQ(commandTemplate.challenge, request.challenge);
    CHECK_EQ(commandTemplate.children[0].tag, 0x80u);  // witness first
    CHECK_EQ(commandTemplate.children[1].tag, 0x81u);  // challenge second

    BerTlvNode commandRoot;
    CHECK_OK(BerTlvNode::parse(commandData, commandRoot));
    const Bytes transcript = buildGaTranscript(request);
    CHECK_EQ(commandRoot.value, transcript);

    const Bytes signature = ring.signSlot(0x9A, transcript);
    GaOutcome outcome;
    VerifyResult result = session.handleGeneralAuthenticateResponse(
        gaResponseApdu(signature), ring.verifier(), &outcome);
    CHECK_OK(result);
    CHECK_EQ(outcome.algorithmId, 0x07u);
    CHECK_EQ(outcome.keyReference, 0x9Au);
    CHECK(outcome.mutual);
    CHECK_EQ(outcome.transcript, transcript);
    CHECK_EQ(outcome.responseSignature, signature);
    CHECK_EQ(session.state(), SessionState::GaVerified);
    CHECK(!session.gaPending());
}

PIV_TEST(session_legal_unilateral_9e_without_pin) {
    PivSession session;
    SlotKeyRing ring;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));

    // 9E Card Authentication is PIN-free: SELECT -> GA(81 challenge -> 82 response).
    GaRequest request = makeRequest(0x11, 0x9E, false, 0x02, 8);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));
    const Bytes transcript = buildGaTranscript(request);
    const Bytes signature = ring.signSlot(0x9E, transcript);
    CHECK_OK(session.handleGeneralAuthenticateResponse(gaResponseApdu(signature),
                                                     ring.verifier()));
    CHECK_EQ(session.state(), SessionState::GaVerified);
}

PIV_TEST(session_skip_verify_requests_9a_rejected) {
    PivSession session;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));

    // The named attack: jump straight to the PIN-protected 9A slot.
    GaRequest request = makeRequest(0x07, 0x9A, false, 0x03);
    Bytes command;
    CHECK_CODE(session.beginGeneralAuthenticate(request, command),
              ErrorCode::SessionPinNotVerified);
    CHECK(command.empty());
    CHECK_CODE(session.ensureSlotAllowed(0x07, 0x9A),
              ErrorCode::SessionPinNotVerified);
    CHECK_CODE(session.ensureSlotAllowed(0x07, 0x9C),
              ErrorCode::SessionPinNotVerified);
    CHECK_CODE(session.ensureSlotAllowed(0x11, 0x9D),
              ErrorCode::SessionPinNotVerified);

    // The PIN-free 9E slot remains reachable after SELECT only.
    CHECK_OK(session.ensureSlotAllowed(0x07, 0x9E));

    // No SELECT at all.
    PivSession fresh;
    CHECK_CODE(fresh.ensureSlotAllowed(0x07, 0x9A), ErrorCode::SessionNotSelected);
    CHECK_CODE(fresh.beginGeneralAuthenticate(request, command),
              ErrorCode::SessionNotSelected);
}

PIV_TEST(session_9e_response_cannot_impersonate_9a) {
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);

    GaRequest request9A = makeRequest(0x07, 0x9A, false, 0x04, 24);
    Bytes command9A;
    CHECK_OK(session.beginGeneralAuthenticate(request9A, command9A));

    // Attacker has a legitimate PIN-free 9E response for a DIFFERENT challenge
    // (obtainable via a separate 9E exchange) and replays it as the 9A answer.
    GaRequest request9E = makeRequest(0x07, 0x9E, false, 0x05, 24);
    const Bytes transcript9E = buildGaTranscript(request9E);
    const Bytes forgedSignature = ring.signSlot(0x9E, transcript9E);

    VerifyResult impersonation = session.handleGeneralAuthenticateResponse(
        gaResponseApdu(forgedSignature), ring.verifier());
    CHECK_CODE(impersonation, ErrorCode::SignatureRejected);
    CHECK_EQ(session.state(), SessionState::PinVerified);

    // The genuine 9A response bound to the pending challenge verifies.
    const Bytes transcript9A = buildGaTranscript(request9A);
    const Bytes genuineSignature = ring.signSlot(0x9A, transcript9A);
    Bytes retryCommand;
    CHECK_OK(session.beginGeneralAuthenticate(request9A, retryCommand));
    CHECK_OK(session.handleGeneralAuthenticateResponse(
        gaResponseApdu(genuineSignature), ring.verifier()));
    CHECK_EQ(session.state(), SessionState::GaVerified);

    // Policy table pins down the trust boundary.
    CHECK(slotRequiresPin(0x9A));
    CHECK(slotRequiresPin(0x9C));
    CHECK(slotRequiresPin(0x9D));
    CHECK(!slotRequiresPin(0x9E));
    CHECK_OK(checkSlotAlgorithmPolicy(0x07, 0x9E));
    CHECK_OK(checkSlotAlgorithmPolicy(0x11, 0x9A));
    CHECK_OK(checkSlotAlgorithmPolicy(0x14, 0x9C));
    CHECK_CODE(checkSlotAlgorithmPolicy(0x07, 0x9B),
              ErrorCode::UnknownKeyReference);
    CHECK_CODE(checkSlotAlgorithmPolicy(0x09, 0x9A), ErrorCode::UnknownAlgorithm);
}

PIV_TEST(ga_duplicate_81_override_rejected) {
    // Template-level: two 81 challenge sub-tags in one 7C.
    Bytes body = BerTlvNode::encodeTlv(0x81, Bytes{0xAA}) +
                 BerTlvNode::encodeTlv(0x81, Bytes{0xBB, 0xCC});
    const Bytes templateTlv = BerTlvNode::encodeTlv(0x7C, body);
    GaTemplate parsed;
    CHECK_CODE(parseGaTemplate(templateTlv, parsed),
              ErrorCode::GaDuplicateSubtag);

    // Session boundary: SW=9000 but the response template carries a duplicated
    // 81 alongside an 82; the duplicate override attempt must be refused.
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);
    GaRequest request = makeRequest(0x07, 0x9A, false, 0x06, 16);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));

    Bytes maliciousBody =
        BerTlvNode::encodeTlv(0x81, Bytes{0x01}) +
        BerTlvNode::encodeTlv(0x81, Bytes{0x02}) +
        BerTlvNode::encodeTlv(0x82, Bytes{0x10, 0x20, 0x30});
    const Bytes maliciousTemplate = BerTlvNode::encodeTlv(0x7C, maliciousBody);
    const Bytes response = responseApdu(maliciousTemplate);
    CHECK_CODE(session.handleGeneralAuthenticateResponse(response, ring.verifier()),
              ErrorCode::GaDuplicateSubtag);
}

PIV_TEST(ga_non_minimal_length_in_response_rejected) {
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);
    GaRequest request = makeRequest(0x11, 0x9C, true, 0x07, 16);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));

    // Inner 82 uses the non-minimal length encoding 81 05 for 5 bytes.
    const Bytes malformedChild = bytesFromHex("8281050102030405");
    const Bytes templateTlv = BerTlvNode::encodeTlv(0x7C, malformedChild);
    CHECK_CODE(session.handleGeneralAuthenticateResponse(
                   responseApdu(templateTlv), ring.verifier()),
               ErrorCode::BerNonMinimalLength);
}

PIV_TEST(ga_response_without_82_rejected) {
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);
    GaRequest request = makeRequest(0x07, 0x9A, false, 0x08);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));
    const Bytes body = BerTlvNode::encodeTlv(0x81, request.challenge);
    const Bytes templateTlv = BerTlvNode::encodeTlv(0x7C, body);
    CHECK_CODE(session.handleGeneralAuthenticateResponse(
                   responseApdu(templateTlv), ring.verifier()),
               ErrorCode::GaMissingResponse);
}

PIV_TEST(ga_response_without_pending_request_rejected) {
    PivSession session;
    SlotKeyRing ring;
    selectAndVerify(session);
    CHECK_CODE(session.handleGeneralAuthenticateResponse(
                    gaResponseApdu(Bytes{0x01, 0x02, 0x03}), ring.verifier()),
                ErrorCode::SessionNoPendingGa);
}

PIV_TEST(pin_locked_6983_blocks_pin_slots) {
    PivSession session;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));
    CHECK_CODE(session.handleVerifyResponse(statusApdu(0x69, 0x83)),
              ErrorCode::SessionPinLocked);
    CHECK(session.pin().locked);

    GaRequest request = makeRequest(0x07, 0x9A, false, 0x09);
    Bytes command;
    CHECK_CODE(session.beginGeneralAuthenticate(request, command),
              ErrorCode::SessionPinLocked);
    // PIN-free 9E still works while the PIN is blocked.
    CHECK_OK(session.ensureSlotAllowed(0x07, 0x9E));
}

PIV_TEST(pin_retry_counter_exhausted_63c0_blocks_9a) {
    PivSession session;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));
    CHECK_CODE(session.handleVerifyResponse(statusApdu(0x63, 0xC0)),
              ErrorCode::SessionPinLocked);
    CHECK_EQ(session.pin().retriesRemaining, 0);

    GaRequest request = makeRequest(0x07, 0x9C, false, 0x0A);
    Bytes command;
    CHECK_CODE(session.beginGeneralAuthenticate(request, command),
              ErrorCode::SessionPinLocked);
}

PIV_TEST(wrong_pin_with_retries_keeps_session_unverified) {
    PivSession session;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));
    VerifyResult verify = session.handleVerifyResponse(statusApdu(0x63, 0xC2));
    CHECK_CODE(verify, ErrorCode::ApduStatusWord);
    CHECK_EQ(session.pin().retriesRemaining, 2);
    CHECK(!session.pin().verified);

    GaRequest request = makeRequest(0x07, 0x9A, false, 0x0B);
    Bytes command;
    CHECK_CODE(session.beginGeneralAuthenticate(request, command),
              ErrorCode::SessionPinNotVerified);
}

PIV_TEST(cross_card_chuid_and_ga_response_splice_rejected) {
    // Card A presents a genuine, correctly signed CHUID.
    const ValidChuid chuidA = makeValidChuid();
    PivSession session;
    SlotKeyRing ring;
    CHECK_OK(session.handleSelectResponse(responseApdu(Bytes{})));

    ChuidDocument documentA;
    CHECK_OK(session.handleChuidResponse(responseApdu(chuidA.chuidTlv),
                                        chuidVerifier(chuidA.issuerKey), &documentA,
                                        20261203));
    CHECK_EQ(documentA.agencyCode, std::string("1234"));
    CHECK_EQ(documentA.expiryYyyymmdd, 20301231u);

    // Card A completes VERIFY and starts a mutual 9A authentication.
    CHECK_OK(session.handleVerifyResponse(statusApdu(0x90, 0x00)));
    GaRequest requestA = makeRequest(0x07, 0x9A, true, 0x0C, 32, 0x0D);
    Bytes commandA;
    CHECK_OK(session.beginGeneralAuthenticate(requestA, commandA));

    // Attacker splices a valid GENERAL AUTHENTICATE response from card B:
    // different challenge/witness transcript and card B's independent 9A key.
    GaRequest requestB = makeRequest(0x07, 0x9A, true, 0x0E, 32, 0x0F);
    const Bytes transcriptB = buildGaTranscript(requestB);
    const Bytes cardBSignature = testMac(transcriptB, 0xB2);

    VerifyResult spliced = session.handleGeneralAuthenticateResponse(
        gaResponseApdu(cardBSignature), ring.verifier());
    CHECK_CODE(spliced, ErrorCode::SignatureRejected);
}

PIV_TEST(session_reset_returns_to_idle_but_keeps_aid) {
    PivSession session;
    selectAndVerify(session);
    GaRequest request = makeRequest(0x07, 0x9A, false, 0x10);
    Bytes command;
    CHECK_OK(session.beginGeneralAuthenticate(request, command));

    session.reset();
    CHECK_EQ(session.state(), SessionState::Idle);
    CHECK(!session.pin().verified);
    CHECK(!session.gaPending());
    CHECK_EQ(session.selectedAid(), pivDefaultAid());
    CHECK_CODE(session.ensureSlotAllowed(0x07, 0x9A),
              ErrorCode::SessionNotSelected);
}

PIV_TEST(ga_unknown_algorithm_and_slot_rejected_at_begin) {
    PivSession session;
    selectAndVerify(session);
    GaRequest request = makeRequest(0x06, 0x9A, false, 0x11);  // 0x06 not policy table
    Bytes command;
    VerifyResult result = session.beginGeneralAuthenticate(request, command);
    CHECK(result.code == ErrorCode::UnknownAlgorithm ||
          result.code == ErrorCode::SlotAlgorithmMismatch);
    CHECK(command.empty());

    GaRequest unknownSlot = makeRequest(0x07, 0x99, false, 0x12);
    CHECK_CODE(session.beginGeneralAuthenticate(unknownSlot, command),
              ErrorCode::UnknownKeyReference);
}
