#include "test_helpers.hpp"

using namespace gsb;
using namespace gsb_test;

namespace {
RouteString r1() { return route::makeRoute({1}); }
RouteString r2() { return route::makeRoute({2}); }
} // namespace

TEST_CASE("sl2_full_mutual_handshake_is_required_for_tunnel") {
    ScriptedRng manager_rng(11);
    ScriptedRng device_rng(22);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::SecureConnect);

    AttachedDevice dock = attachDevice(manager, r1(), 1);
    GSB_CHECK_OK(manager.approveNode(r1()));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r1()),
                    Error::ChallengeNotCompleted);

    HandshakeArtifacts artifacts =
        runSl2Handshake(manager, r1(), dock.key, device_rng);
    GSB_CHECK_EQ(artifacts.nonce.size(), static_cast<std::size_t>(16));
    GSB_CHECK(manager.node(r1())->sl2_verified);

    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK(manager.isPcieTunnelActive(r1()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
}

TEST_CASE("sl2_wrong_device_key_proof_is_rejected") {
    ScriptedRng manager_rng(1);
    ScriptedRng device_rng(2);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::SecureConnect);
    AttachedDevice dock = attachDevice(manager, r1(), 1);
    GSB_CHECK_OK(manager.approveNode(r1()));

    Result<ChallengeInitiation> initiation = manager.startSl2Challenge(r1());
    GSB_CHECK_OK(initiation);

    Challenge device_challenge{};
    device_rng.fill(device_challenge.data(), device_challenge.size());

    ChallengeTranscript transcript;
    transcript.route = r1();
    transcript.uuid = dock.uuid;
    transcript.nonce = initiation.value().nonce;
    transcript.host_challenge = initiation.value().host_challenge;
    transcript.device_challenge = device_challenge;

    DeviceKey wrong_key = deterministicKey(99);
    Mac forged_mac = deviceResponseMac(wrong_key, transcript);
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        initiation.value().session_id, device_challenge,
                        forged_mac),
                    Error::ChallengeMismatch);
    GSB_CHECK(!manager.node(r1())->sl2_verified);
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r1()),
                    Error::ChallengeNotCompleted);

    // The failed session is marked rejected and cannot be retried on it.
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        initiation.value().session_id, device_challenge,
                        forged_mac),
                    Error::ChallengeStateInvalid);
}

TEST_CASE("sl2_completed_session_rejects_response_replay") {
    ScriptedRng manager_rng(3);
    ScriptedRng device_rng(4);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::SecureConnect);
    AttachedDevice dock = attachDevice(manager, r1(), 1);
    GSB_CHECK_OK(manager.approveNode(r1()));

    HandshakeArtifacts artifacts =
        runSl2Handshake(manager, r1(), dock.key, device_rng);
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));

    // Replaying the exact captured proof on the consumed session is refused.
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        artifacts.session_id, artifacts.device_challenge,
                        artifacts.device_mac),
                    Error::ChallengeReplayed);
    GSB_CHECK_ERROR(manager.confirmSl2Mutual(artifacts.session_id),
                    Error::ChallengeReplayed);

    // The established tunnel and HopIDs remain intact.
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
}

TEST_CASE("sl2_captured_response_cannot_be_replayed_in_new_session") {
    ScriptedRng manager_rng(5);
    ScriptedRng device_rng(6);
    ConnectionManager manager(&manager_rng);
    AttachedDevice dock = attachDevice(manager, r1(), 1);

    HandshakeArtifacts first =
        runSl2Handshake(manager, r1(), dock.key, device_rng);

    // A fresh session mints a fresh nonce and host challenge.
    Result<ChallengeInitiation> second = manager.startSl2Challenge(r1());
    GSB_CHECK_OK(second);
    GSB_CHECK(!(first.nonce == second.value().nonce));
    GSB_CHECK(!(first.host_challenge == second.value().host_challenge));

    // The old transcript-bound proof no longer verifies.
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        second.value().session_id, first.device_challenge,
                        first.device_mac),
                    Error::ChallengeMismatch);

    // The old consumed session itself also rejects the replay.
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        first.session_id, first.device_challenge,
                        first.device_mac),
                    Error::ChallengeReplayed);
}

TEST_CASE("sl2_proof_cannot_cross_devices_or_routes") {
    ScriptedRng manager_rng(7);
    ScriptedRng device_rng(8);
    ConnectionManager manager(&manager_rng);

    AttachedDevice device_a = attachDevice(manager, r1(), 1, "DeviceA");
    AttachedDevice device_b = attachDevice(manager, r2(), 2, "DeviceB");

    HandshakeArtifacts artifact_a =
        runSl2Handshake(manager, r1(), device_a.key, device_rng);

    // Submit A's captured proof into B's session.
    Result<ChallengeInitiation> session_b = manager.startSl2Challenge(r2());
    GSB_CHECK_OK(session_b);
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        session_b.value().session_id,
                        artifact_a.device_challenge, artifact_a.device_mac),
                    Error::ChallengeMismatch);

    // Craft a proof with A's key over B's transcript: still rejected because
    // the broker verifies with B's registered key and the bound identity.
    Result<ChallengeInitiation> session_b2 = manager.startSl2Challenge(r2());
    GSB_CHECK_OK(session_b2);
    Challenge device_challenge_b{};
    device_rng.fill(device_challenge_b.data(), device_challenge_b.size());
    ChallengeTranscript transcript_b;
    transcript_b.route = r2();
    transcript_b.uuid = device_b.uuid;
    transcript_b.nonce = session_b2.value().nonce;
    transcript_b.host_challenge = session_b2.value().host_challenge;
    transcript_b.device_challenge = device_challenge_b;
    Mac proof_with_a_key = deviceResponseMac(device_a.key, transcript_b);
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        session_b2.value().session_id, device_challenge_b,
                        proof_with_a_key),
                    Error::ChallengeMismatch);
    GSB_CHECK(!manager.node(r2())->sl2_verified);
}

TEST_CASE("sl2_each_session_gets_unique_nonce_and_challenge") {
    ScriptedRng manager_rng(9);
    ConnectionManager manager(&manager_rng);
    AttachedDevice dock = attachDevice(manager, r1(), 1);

    Result<ChallengeInitiation> first = manager.startSl2Challenge(r1());
    Result<ChallengeInitiation> second = manager.startSl2Challenge(r1());
    GSB_CHECK_OK(first);
    GSB_CHECK_OK(second);
    GSB_CHECK_NE(first.value().session_id, second.value().session_id);
    GSB_CHECK(!(first.value().nonce == second.value().nonce));
    GSB_CHECK(!(first.value().host_challenge == second.value().host_challenge));
    (void)dock;
}

TEST_CASE("sl2_host_proof_is_independently_verifiable") {
    ScriptedRng manager_rng(13);
    ScriptedRng device_rng(14);
    ConnectionManager manager(&manager_rng);
    AttachedDevice dock = attachDevice(manager, r1(), 1);

    HandshakeArtifacts artifacts =
        runSl2Handshake(manager, r1(), dock.key, device_rng);

    ChallengeTranscript transcript;
    transcript.route = r1();
    transcript.uuid = dock.uuid;
    transcript.nonce = artifacts.nonce;
    transcript.host_challenge = artifacts.host_challenge;
    transcript.device_challenge = artifacts.device_challenge;
    Mac expected_host_mac = hostResponseMac(dock.key, transcript);
    checkMacEqual(artifacts.host_mac, expected_host_mac);
}
