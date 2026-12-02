#include "spdmv_test.hpp"

#include "mock_device.hpp"

using namespace spdmv;
using namespace spdmv_test;

SPDMV_TEST(state_skip_finish_before_handshake_rejected) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes finishRsp = buildFinishRsp(SPDM_VER_1_2, Bytes(32, 0x01));
    Status st = verifier.handleFinishRsp(finishRsp);
    CHECK_ERROR_CODE(st, PhaseSkip);
    CHECK_EQ(verifier.phase(), Phase::Idle);
}

SPDMV_TEST(state_skip_key_exchange_before_vca_rejected) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes nonce(32, 0x01);
    Bytes summary(32, 0x02);
    Bytes kexRsp = buildKeyExchangeRsp(SPDM_VER_1_2, nonce.data(),
                                       summary.data(), summary.size(),
                                       nullptr, 0, Bytes{});
    Status st = verifier.handleKeyExchangeRsp(kexRsp);
    CHECK_ERROR_CODE(st, PhaseSkip);
}

SPDMV_TEST(state_skip_measurements_before_algorithms_rejected) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes record = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 0,
                                         Bytes(8, 0x01).data(), 8);
    Bytes measRsp = buildMeasurementsResponse(SPDM_VER_1_2, 1, record, {});
    Status st = verifier.handleMeasurements(measRsp);
    CHECK_ERROR_CODE(st, PhaseSkip);
}

SPDMV_TEST(state_out_of_order_response_code_rejected) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes capsRsp = buildCapabilitiesResponse(
        SPDM_VER_1_2, 20, CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT |
                              CAP_MAC | CAP_KEY_EX);
    Status st = verifier.handleResponse(capsRsp);
    CHECK_ERROR_CODE(st, PhaseSkip);

    Bytes unknown = {SPDM_VER_1_2, 0x7E, 0x00, 0x00};
    CHECK_ERROR_CODE(verifier.handleResponse(unknown), UnknownCode);

    Bytes truncated = {SPDM_VER_1_2, CODE_VERSION};
    CHECK_ERROR_CODE(verifier.handleResponse(truncated), Truncated);
}

SPDMV_TEST(state_duplicate_version_response_is_replay) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes request;
    CHECK_STATUS_OK(verifier.buildGetVersion(request));
    CHECK_EQ(verifier.phase(), Phase::AwaitingVersion);

    Bytes versionRsp = buildVersionResponse(
        SPDM_HEADER_VERSION_NEGOTIATION,
        {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2});
    CHECK_STATUS_OK(verifier.handleVersion(versionRsp));
    CHECK_EQ(verifier.phase(), Phase::VersionReceived);

    // Re-delivering the same old-phase response is a replay.
    Status replay = verifier.handleVersion(versionRsp);
    CHECK_ERROR_CODE(replay, ReplayDetected);
    CHECK_TRUE(verifier.responseCodeSeen(CODE_VERSION));
}

SPDMV_TEST(state_replay_old_phase_responses_after_full_handshake) {
    HandshakeFlow flow(sha256Suite());
    CHECK_STATUS_OK(flow.stepVca());

    Bytes measRsp;
    CHECK_STATUS_OK(flow.stepMeasurements(&measRsp));
    CHECK_STATUS_OK(flow.stepKeyExchange());
    Bytes finishRsp;
    CHECK_STATUS_OK(flow.stepFinish(&finishRsp));
    CHECK_TRUE(flow.verifier_.established());

    // Replay the MEASUREMENTS response through the generic dispatcher.
    CHECK_ERROR_CODE(flow.verifier_.handleResponse(measRsp), ReplayDetected);
    // Replay the FINISH_RSP.
    CHECK_ERROR_CODE(flow.verifier_.handleResponse(finishRsp), ReplayDetected);
    // Replay the VERSION response (reconstructed identically).
    Bytes versionRsp = buildVersionResponse(
        SPDM_HEADER_VERSION_NEGOTIATION,
        {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2});
    CHECK_ERROR_CODE(flow.verifier_.handleResponse(versionRsp), ReplayDetected);
    // A second GET_VERSION build is illegal once the handshake advanced.
    Bytes req;
    CHECK_ERROR_CODE(flow.verifier_.buildGetVersion(req), NotAllowedInPhase);
}

SPDMV_TEST(state_build_actions_respect_phase_order) {
    SpdmVerifier verifier(VerifierConfig{});
    Bytes out;
    Bytes nonce(32, 0x01);
    Bytes share(65, 0x02);

    CHECK_ERROR_CODE(verifier.buildGetCapabilities(out), NotAllowedInPhase);
    CHECK_ERROR_CODE(verifier.buildNegotiateAlgorithms(out), NotAllowedInPhase);
    CHECK_ERROR_CODE(verifier.buildGetMeasurements(0, 0xFF, nonce.data(), out),
                     NotAllowedInPhase);
    CHECK_ERROR_CODE(
        verifier.buildKeyExchange(nonce.data(), share.data(), share.size(), out),
        NotAllowedInPhase);
    CHECK_ERROR_CODE(verifier.buildFinish(Bytes(64, 0), out),
                     NotAllowedInPhase);

    CHECK_STATUS_OK(verifier.buildGetVersion(out));
    CHECK_ERROR_CODE(verifier.buildGetVersion(out), NotAllowedInPhase);
}

SPDMV_TEST(state_linear_phase_progression) {
    HandshakeFlow flow(sha256Suite());
    CHECK_EQ(flow.verifier_.phase(), Phase::Idle);

    CHECK_STATUS_OK(flow.verifier_.buildGetVersion(flow.request_));
    CHECK_EQ(flow.verifier_.phase(), Phase::AwaitingVersion);
    Bytes rsp = flow.mock_.versionResponse(flow.request_);
    CHECK_STATUS_OK(flow.verifier_.handleVersion(rsp));
    CHECK_EQ(flow.verifier_.phase(), Phase::VersionReceived);

    CHECK_STATUS_OK(flow.verifier_.buildGetCapabilities(flow.request_));
    CHECK_EQ(flow.verifier_.phase(), Phase::AwaitingCapabilities);
    rsp = flow.mock_.capabilitiesResponse(flow.request_);
    CHECK_STATUS_OK(flow.verifier_.handleCapabilities(rsp));
    CHECK_EQ(flow.verifier_.phase(), Phase::CapabilitiesReceived);

    CHECK_STATUS_OK(flow.verifier_.buildNegotiateAlgorithms(flow.request_));
    CHECK_EQ(flow.verifier_.phase(), Phase::AwaitingAlgorithms);
    rsp = flow.mock_.algorithmsResponse(flow.request_);
    CHECK_STATUS_OK(flow.verifier_.handleAlgorithms(rsp));
    CHECK_EQ(flow.verifier_.phase(), Phase::AlgorithmsReceived);
}

SPDMV_TEST(state_corrupt_capability_mask_blocks_vca) {
    // A responder that returns an illegal capability mask is rejected at the
    // CAPABILITIES phase and the machine must not advance to algorithms.
    SpdmVerifier verifier(VerifierConfig{});
    Bytes req;
    CHECK_STATUS_OK(verifier.buildGetVersion(req));
    Bytes versionRsp = buildVersionResponse(
        SPDM_HEADER_VERSION_NEGOTIATION,
        {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2});
    CHECK_STATUS_OK(verifier.handleVersion(versionRsp));
    CHECK_STATUS_OK(verifier.buildGetCapabilities(req));

    // KEY_EX_CAP without ENCRYPT/MAC.
    Bytes badCaps = buildCapabilitiesResponse(
        SPDM_VER_1_2, 20, CAP_KEY_EX | CAP_CERT | CAP_CHAL | CAP_MEAS);
    Status st = verifier.handleCapabilities(badCaps);
    CHECK_ERROR_CODE(st, CapabilityViolation);
    CHECK_EQ(verifier.phase(), Phase::AwaitingCapabilities);
    CHECK_FALSE(verifier.responseCodeSeen(CODE_CAPABILITIES));

    // The legal replacement is accepted and advances.
    Bytes goodCaps = buildCapabilitiesResponse(
        SPDM_VER_1_2, 20,
        CAP_KEY_EX | CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT | CAP_MAC);
    CHECK_STATUS_OK(verifier.handleCapabilities(goodCaps));
    CHECK_EQ(verifier.phase(), Phase::CapabilitiesReceived);
}
