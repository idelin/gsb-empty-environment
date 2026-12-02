// End-to-end SecOC receive-verification walkthrough.
//
// Loads config/secoc_example.conf (path can be overridden via argv[1]),
// injects the built-in zero-dependency AES-128-CMAC callback, and replays a
// representative scenario for Data ID 0x0100:
//   1. Sync Message acceptance and stale Trip/Reset rejection;
//   2. normal authenticated frames;
//   3. Message Counter low-12-bit wrap carry reconstruction (2 attempts);
//   4. forged high-FV frame with a wrong key -> rejected, cache untouched;
//   5. exact replay -> ReplayRejected;
//   6. recovery with the next legitimate frame.
//
// Exits non-zero if any self-check fails (used by CTest).

#include "secoc/aes_cmac.hpp"
#include "secoc/config.hpp"
#include "secoc/frame_codec.hpp"
#include "secoc/receiver.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_demoFailures = 0;

#define DEMO_CHECK(condition)                                                                      \
    do {                                                                                           \
        if (condition) {                                                                          \
            std::printf("  [PASS] %s\n", #condition);                                             \
        } else {                                                                                  \
            ++g_demoFailures;                                                                     \
            std::printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        }                                                                                         \
    } while (0)

const uint8_t kDemoKey[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
                              0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
const uint8_t kAttackerKey[16] = {0xde, 0xad, 0xbe, 0xef, 0x00, 0x11, 0x22, 0x33,
                                   0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb};

std::vector<uint8_t> sendFrame(const secoc::DataIdConfig& config,
                               const std::vector<uint8_t>& payload, uint64_t fullFv,
                               const uint8_t* key) {
    const secoc::BitSequence sequence =
        secoc::makePayloadSequence(payload.data(), payload.size(), config.payloadBits);
    std::string error;
    std::vector<uint8_t> frame = secoc::buildSecuredFrame(
        config, sequence, fullFv, secoc::aes::aesCmac128Callback, nullptr, key, 16, error);
    if (frame.empty()) {
        std::printf("  sender error: %s\n", error.c_str());
    }
    return frame;
}

void printResult(const char* label, const secoc::VerifyResult& result) {
    std::printf("  -> %-28s status=%-22s attempts=%u fv=0x%016llx%s\n", label,
                secoc::verifyStatusName(result.status), result.candidatesTried,
                static_cast<unsigned long long>(result.acceptedFv),
                result.lateCandidate ? " (late)" : "");
}

} // namespace

int main(int argc, char** argv) {
    std::printf("=== SecOC C++17 library end-to-end demo ===\n");

    const std::string configPath = argc > 1 ? argv[1] : "config/secoc_example.conf";
    secoc::SecOcConfig config;
    std::string configError;
    if (!config.loadFile(configPath, configError)) {
        std::printf("Config load failed (%s): %s\nUsing built-in DataId 0x0100 layout.\n",
                    configPath.c_str(), configError.c_str());
        secoc::DataIdConfig fallback;
        fallback.dataId = 0x0100;
        fallback.bitOrder = secoc::BitOrder::BigEndian;
        fallback.payloadBits = 48;
        fallback.authInfoTxLength = 24;
        fallback.freshnessValueTxLength = 12;
        fallback.tripCounterBits = 16;
        fallback.resetCounterBits = 16;
        fallback.messageCounterBits = 32;
        fallback.verifyAttempts = 8;
        fallback.maxDelta = 8;
        std::string addError;
        DEMO_CHECK(config.add(fallback, addError));
    }

    const secoc::DataIdConfig* cfg = config.find(0x0100);
    if (cfg == nullptr) {
        std::printf("FATAL: DataId 0x0100 not found in configuration\n");
        return 2;
    }
    const secoc::FvSegments segments = secoc::FvSegments::from(*cfg);
    std::printf("DataId=0x%04x order=%s payload=%u fvTx=%u macTx=%u "
                "segments(T/R/M)=%u/%u/%u attempts<=%u maxDelta=%u\n",
                cfg->dataId, secoc::bitOrderName(cfg->bitOrder), cfg->payloadBits,
                cfg->freshnessValueTxLength, cfg->authInfoTxLength, cfg->tripCounterBits,
                cfg->resetCounterBits, cfg->messageCounterBits, cfg->verifyAttempts,
                cfg->maxDelta);

    secoc::SecOcReceiver receiver(config);
    receiver.setCmacCallback(secoc::aes::aesCmac128Callback, nullptr, kDemoKey,
                             sizeof(kDemoKey));

    const std::vector<uint8_t> payload = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};

    std::printf("\n[1] Sync Message monotonicity\n");
    const uint64_t syncBase = segments.make(1, 7, 0);
    DEMO_CHECK(receiver.ingestSync(0x0100, syncBase).verdict == secoc::SyncVerdict::Accepted);
    DEMO_CHECK(receiver.ingestSync(0x0100, segments.make(1, 6, 0)).verdict ==
               secoc::SyncVerdict::StaleReset);
    DEMO_CHECK(receiver.ingestSync(0x0100, segments.make(0, 99, 0)).verdict ==
               secoc::SyncVerdict::StaleTrip);
    DEMO_CHECK(receiver.state(0x0100)->latestSyncFv == syncBase);

    std::printf("\n[2] Normal frames (direct reconstruction, 1 attempt each)\n");
    uint64_t currentFv = 0;
    for (uint64_t message = 1; message <= 3; ++message) {
        currentFv = segments.make(1, 7, message);
        std::vector<uint8_t> frame = sendFrame(*cfg, payload, currentFv, kDemoKey);
        secoc::VerifyResult result = receiver.verifyFrame(0x0100, frame.data(), frame.size());
        printResult("normal frame", result);
        DEMO_CHECK(result.status == secoc::VerifyStatus::Accepted);
        DEMO_CHECK(result.acceptedFv == currentFv);
        DEMO_CHECK(result.candidatesTried == 1);
    }

    std::printf("\n[3] Message Counter low-12-bit wrap carry\n");
    const uint64_t fvNearWrap = segments.make(1, 7, 0x0FFFu);
    std::vector<uint8_t> nearFrame = sendFrame(*cfg, payload, fvNearWrap, kDemoKey);
    secoc::VerifyResult nearResult =
        receiver.verifyFrame(0x0100, nearFrame.data(), nearFrame.size());
    printResult("M=0xFFF frame", nearResult);
    DEMO_CHECK(nearResult.status == secoc::VerifyStatus::Accepted);

    const uint64_t fvWrapped = fvNearWrap + 1; // low 12 bits 0xFFF -> 0x000, carry
    std::vector<uint8_t> wrapFrame = sendFrame(*cfg, payload, fvWrapped, kDemoKey);
    secoc::VerifyResult wrapResult =
        receiver.verifyFrame(0x0100, wrapFrame.data(), wrapFrame.size());
    printResult("wrapped frame", wrapResult);
    DEMO_CHECK(wrapResult.status == secoc::VerifyStatus::Accepted);
    DEMO_CHECK(wrapResult.acceptedFv == fvWrapped);
    DEMO_CHECK(wrapResult.candidatesTried == 2); // direct splice fails, carry succeeds

    std::printf("\n[4] Forged high-FV frame with attacker key\n");
    const uint64_t cacheBeforeAttack = receiver.state(0x0100)->lastAuthFv;
    const uint64_t forgedFv = segments.make(0xFFFF, 0xFFFF, 0xFFFFFFFFULL);
    std::vector<uint8_t> attackFrame = sendFrame(*cfg, payload, forgedFv, kAttackerKey);
    secoc::VerifyResult attackResult =
        receiver.verifyFrame(0x0100, attackFrame.data(), attackFrame.size());
    printResult("forged high FV", attackResult);
    DEMO_CHECK(attackResult.status == secoc::VerifyStatus::MacVerificationFailed);
    DEMO_CHECK(attackResult.candidatesTried <= cfg->verifyAttempts);
    DEMO_CHECK(receiver.state(0x0100)->lastAuthFv == cacheBeforeAttack);
    std::printf("  cache before=0x%016llx after=0x%016llx (unchanged)\n",
                static_cast<unsigned long long>(cacheBeforeAttack),
                static_cast<unsigned long long>(receiver.state(0x0100)->lastAuthFv));

    std::printf("\n[5] Replay of the last authenticated frame\n");
    secoc::VerifyResult replayResult =
        receiver.verifyFrame(0x0100, wrapFrame.data(), wrapFrame.size());
    printResult("replayed frame", replayResult);
    DEMO_CHECK(replayResult.status == secoc::VerifyStatus::ReplayRejected);

    std::printf("\n[6] Legitimate next frame recovers the stream\n");
    const uint64_t nextFv = fvWrapped + 1;
    std::vector<uint8_t> nextFrame = sendFrame(*cfg, payload, nextFv, kDemoKey);
    secoc::VerifyResult nextResult =
        receiver.verifyFrame(0x0100, nextFrame.data(), nextFrame.size());
    printResult("next legitimate frame", nextResult);
    DEMO_CHECK(nextResult.status == secoc::VerifyStatus::Accepted);
    DEMO_CHECK(receiver.state(0x0100)->lastAuthFv == nextFv);

    std::printf("\n=== Demo %s (checks failed: %d) ===\n",
                g_demoFailures == 0 ? "OK" : "FAILED", g_demoFailures);
    return g_demoFailures == 0 ? 0 : 1;
}
