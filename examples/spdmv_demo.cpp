// spdmv_demo -- end-to-end smoke demonstration of the SPDM v1.2 verification
// library.  It drives a complete legal handshake (VCA -> MEASUREMENTS with
// signature verification -> KEY_EXCHANGE with TH1 signature -> FINISH with
// TH2 HMAC) against a deterministic scripted responder, then shows the
// library rejecting an illegal capability mask and a multi-bit algorithm mask.
//
// Build: cmake -S . -B build && cmake --build build && ./build/examples/spdmv_demo

#include <cstdio>
#include <string>

#include "mock_device.hpp"
#include "spdmv/spdmv.hpp"

using namespace spdmv;
using namespace spdmv_test;

static void printHash(const char* label, const Bytes& digest) {
    std::printf("  %-10s (%2zu bytes) %s\n", label, digest.size(),
                toHex(digest).c_str());
}

int main() {
    std::printf("=== spdmv SPDM v1.2 verification demo ===\n\n");

    // --- Full legal handshake, SHA-384 / ECDSA-P384 suite ---------------
    Suite suite = sha384Suite();
    HandshakeFlow flow(suite);

    auto report = [](const char* step, const Status& st) {
        std::printf("[%-22s] %s%s\n", step, st.ok() ? "OK" : "REJECTED",
                    st.ok() ? "" : (" -- " + st.message).c_str());
    };

    report("VCA exchange", flow.stepVca());
    std::printf("  negotiated SPDM version: 0x%02X (%s)\n",
                flow.verifier_.negotiatedVersion(),
                flow.verifier_.negotiatedVersion() == SPDM_VER_1_2 ? "v1.2" :
                                                                     "other");
    report("MEASUREMENTS + sig", flow.stepMeasurements());
    std::printf("  measurement blocks parsed: %zu\n",
                flow.verifier_.measurements().blocks.size());
    report("KEY_EXCHANGE + TH1 sig", flow.stepKeyExchange());
    report("FINISH + TH2 HMAC", flow.stepFinish());

    std::printf("\nTranscript digests (SHA-384):\n");
    printHash("VCA", flow.verifier_.vcaHash());
    printHash("L1", flow.verifier_.l1Hash());
    printHash("L2", flow.verifier_.l2Hash());
    Bytes th1, th2;
    if (flow.verifier_.th1Hash(th1).ok()) printHash("TH1", th1);
    if (flow.verifier_.th2Hash(th2).ok()) printHash("TH2", th2);
    std::printf("  session established: %s\n\n",
                flow.verifier_.established() ? "yes" : "no");

    // --- Negative case 1: illegal capability mask ----------------------
    std::printf("Negative: KEY_EX_CAP without ENCRYPT_CAP/MAC_CAP\n");
    uint32_t badCaps = CAP_KEY_EX | CAP_CERT | CAP_CHAL | CAP_MEAS;
    CapabilityReport capReport;
    Status capSt = validateCapabilityMatrix(badCaps, &capReport);
    std::printf("  result: %s (%s)\n", errorName(capSt.code),
                capReport.violations.empty() ? "" :
                                                  capReport.violations[0].c_str());

    // --- Negative case 2: multi-bit algorithm selection -----------------
    std::printf("\nNegative: BaseHashAlgo mask with SHA-256|SHA-384 both set\n");
    AlgorithmsMessage badAlgo;
    badAlgo.header.requestResponseCode = CODE_ALGORITHMS;
    badAlgo.baseHashAlgo = HASH_SHA256 | HASH_SHA384;
    badAlgo.baseAsymAlgo = ASYM_ECDSA_P384;
    badAlgo.dheMask = DHE_SECP384R1;
    badAlgo.aeadMask = AEAD_AES_256_GCM;
    badAlgo.keyScheduleMask = KEY_SCHEDULE_HMAC_HASH;
    AlgorithmReport algoReport;
    Status algoSt = validateAlgorithmSelection(badAlgo, defaultAlgorithmOffer(),
                                               &algoReport);
    std::printf("  result: %s\n", errorName(algoSt.code));
    for (const auto& violation : algoReport.violations)
        std::printf("    - %s\n", violation.c_str());

    // --- Negative case 3: phase skip directly to FINISH ---------------
    std::printf("\nNegative: FINISH_RSP delivered at Idle\n");
    SpdmVerifier late(VerifierConfig{});
    Bytes finishRsp = buildFinishRsp(SPDM_VER_1_2, Bytes(32, 0x01));
    Status skipSt = late.handleFinishRsp(finishRsp);
    std::printf("  result: %s -- %s\n", errorName(skipSt.code),
                skipSt.message.c_str());

    std::printf("\nDemo complete.\n");
    return flow.verifier_.established() && !capSt.ok() && !algoSt.ok() &&
                   skipSt.code == Error::PhaseSkip
               ? 0
               : 1;
}
