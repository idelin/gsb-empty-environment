#include "spdmv_test.hpp"

#include "mock_device.hpp"

using namespace spdmv;
using namespace spdmv_test;

SPDMV_TEST(challenge_auth_m1_m2_transcript_and_verify) {
    const HashAlgo algo = HashAlgo::Sha256;
    const size_t H = 32;
    const Bytes secret = MockResponder::ascii("challenge-device-key");
    Bytes nonce = fixedNonce(0x07);

    // Build a complete VCA prefix with the standard builders.
    Bytes getVersionReq = buildGetVersionRequest(SPDM_HEADER_VERSION_NEGOTIATION);
    Bytes versionRsp = buildVersionResponse(
        SPDM_HEADER_VERSION_NEGOTIATION,
        {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2});
    Bytes getCapReq = buildGetCapabilitiesRequest(SPDM_VER_1_2);
    uint32_t caps = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT |
                    CAP_MAC | CAP_KEY_EX;
    Bytes capRsp = buildCapabilitiesResponse(SPDM_VER_1_2, 20, caps);
    AlgorithmOffer offer = defaultAlgorithmOffer();
    Bytes negAlgReq = buildNegotiateAlgorithmsRequest(SPDM_VER_1_2, offer);
    Bytes algRsp = buildAlgorithmsResponse(SPDM_VER_1_2, ASYM_ECDSA_P256,
                                           HASH_SHA256, DHE_SECP256R1,
                                           AEAD_AES_128_GCM,
                                           KEY_SCHEDULE_HMAC_HASH);

    Bytes challengeReq =
        buildChallengeRequest(SPDM_VER_1_2, 0, nonce.data(), 0);

    Bytes certHash(H, 0x11);
    Bytes measSummary(H, 0x22);
    Bytes authBody;
    appendByte(authBody, SPDM_VER_1_2);
    appendByte(authBody, CODE_CHALLENGE_AUTH);
    appendByte(authBody, 0);
    appendByte(authBody, 0);
    appendBytes(authBody, certHash);
    appendBytes(authBody, nonce);
    appendBytes(authBody, measSummary);

    Transcript tr(builtinHashApi(), algo);
    for (const Bytes* msg : {&getVersionReq, &versionRsp, &getCapReq, &capRsp,
                             &negAlgReq, &algRsp}) {
        tr.append(TranscriptStream::M1, *msg);
    }
    tr.append(TranscriptStream::M1, challengeReq);
    tr.append(TranscriptStream::M1, authBody);
    tr.append(TranscriptStream::M2, challengeReq);
    tr.append(TranscriptStream::M2, authBody);

    Bytes m1 = tr.digest(TranscriptStream::M1);
    Bytes m2 = tr.digest(TranscriptStream::M2);
    CHECK_EQ(m1.size(), 32u);
    CHECK_EQ(m2.size(), 32u);
    CHECK_FALSE(constantTimeEqual(m1.data(), m2.data(), 32));

    Bytes signature = expandTestSignature(algo, secret, m1, H);
    Bytes authRsp = concatBytes(authBody, signature);

    ChallengeAuthResponse parsed;
    CHECK_STATUS_OK(parseChallengeAuthResponse(authRsp.data(), authRsp.size(),
                                               H, H, true, parsed));
    CHECK_EQ(parsed.certChainHash, certHash);
    CHECK_EQ(std::memcmp(parsed.nonce, nonce.data(), NONCE_SIZE), 0);
    CHECK_EQ(parsed.measurementSummaryHash, measSummary);
    CHECK_EQ(parsed.signature, signature);
    CHECK_TRUE(verifyTestSignature(algo, secret, m1, parsed.signature));

    // Tampered certificate hash changes M1 and invalidates the proof.
    Bytes tampered = authRsp;
    tampered[SPDM_HEADER_SIZE] ^= 0x01;  // first cert-chain-hash byte
    ChallengeAuthResponse tamperedParsed;
    CHECK_STATUS_OK(
        parseChallengeAuthResponse(tampered.data(), tampered.size(), H, H,
                                   true, tamperedParsed));
    Transcript tr2(builtinHashApi(), algo);
    for (const Bytes* msg : {&getVersionReq, &versionRsp, &getCapReq, &capRsp,
                             &negAlgReq, &algRsp}) {
        tr2.append(TranscriptStream::M1, *msg);
    }
    tr2.append(TranscriptStream::M1, challengeReq);
    Bytes tamperedBody = Bytes(tampered.begin(), tampered.end() - H);
    tr2.append(TranscriptStream::M1, tamperedBody);
    Bytes m1Tampered = tr2.digest(TranscriptStream::M1);
    CHECK_FALSE(verifyTestSignature(algo, secret, m1Tampered,
                                    tamperedParsed.signature));

    // Layout without the optional measurement summary hash.
    Bytes bodyNoSummary;
    appendByte(bodyNoSummary, SPDM_VER_1_2);
    appendByte(bodyNoSummary, CODE_CHALLENGE_AUTH);
    appendLe16(bodyNoSummary, 0);  // Param fields zero
    appendBytes(bodyNoSummary, certHash);
    appendBytes(bodyNoSummary, nonce);
    Bytes sig32(H, 0x77);
    ChallengeAuthResponse noSummary;
    Bytes noSummaryMsg = concatBytes(bodyNoSummary, sig32);
    CHECK_STATUS_OK(parseChallengeAuthResponse(
        noSummaryMsg.data(), noSummaryMsg.size(), H, H, false, noSummary));
    CHECK_TRUE(noSummary.measurementSummaryHash.empty());
}
