// GPON link-security engine demonstration.
//
// Simulates one OLT and one ONU TC security engine connected by a lossless
// PLOAM/GEM channel (PLOAM redundancy copies are reproduced exactly as the
// standard requires). It walks through:
//   1. PLOAM Request_Key / Encryption_Key(two fragments x3) exchange;
//   2. Key_Switching_Time at a chosen superframe and synchronized activation;
//   3. AES-128-CTR GEM payload encryption/decryption with SFC/IFC sync;
//   4. interception of unauthorized ports, SFC replay/rollback and bad CRC;
//   5. a second key switch and verification that expired material is zeroized.
//
// Build: cmake -S . -B build && cmake --build build && ./build/gpon_security_demo
#include <cstdio>
#include <cstdint>
#include <vector>

#include "gpon/security_engine.hpp"

using namespace gponsec;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* label) {
    ++g_checks;
    if (condition) {
        std::printf("  [OK] %s\n", label);
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s\n", label);
    }
}

std::vector<uint8_t> makePayload(size_t length, uint8_t seed) {
    std::vector<uint8_t> payload(length);
    for (size_t i = 0; i < length; ++i) {
        payload[i] = static_cast<uint8_t>(seed + static_cast<int>(i) * 17 + 3);
    }
    return payload;
}

// Minimal simulated channel between two engines.
struct SimulatedLink {
    GponSecurityEngine olt;
    GponSecurityEngine onu;

    SimulatedLink()
        : olt(makeConfig(EngineRole::Olt, 7, 0x20261207ULL)),
          onu(makeConfig(EngineRole::Onu, 7, 0x424242ULL)) {
        olt.provisionPort(0x010, PortSecurity::Encrypted);
        onu.provisionPort(0x010, PortSecurity::Encrypted);
        olt.provisionPort(0x020, PortSecurity::Plain);
        onu.provisionPort(0x020, PortSecurity::Plain);
    }

    static EngineConfig makeConfig(EngineRole role, uint8_t onuId, uint64_t seed) {
        EngineConfig config;
        config.role = role;
        config.onuId = onuId;
        config.switchLeadFrames = 10;
        config.keyGenerator = deterministicKeyGenerator(seed);
        return config;
    }

    std::vector<ploam::Message> downstream(const ploam::Message& message,
                                            unsigned copies = 1) {
        std::vector<ploam::Message> replies;
        for (unsigned i = 0; i < copies; ++i) {
            const auto raw = ploam::encode(message);
            auto result = onu.handlePloamRaw(raw.data(), PloamDirection::Downstream);
            if (result.ok()) {
                for (auto& reply : result.value()) replies.push_back(reply);
            } else {
                std::printf("  [channel] ONU rejected PLOAM type 0x%02X: %s\n",
                            message.type, errorDescription(result.error()).c_str());
            }
        }
        return replies;
    }

    std::vector<ploam::Message> upstream(const ploam::Message& message,
                                           unsigned copies = 1) {
        std::vector<ploam::Message> replies;
        for (unsigned i = 0; i < copies; ++i) {
            const auto raw = ploam::encode(message);
            auto result = olt.handlePloamRaw(raw.data(), PloamDirection::Upstream);
            if (result.ok()) {
                for (auto& reply : result.value()) replies.push_back(reply);
            } else {
                std::printf("  [channel] OLT rejected PLOAM type 0x%02X: %s\n",
                            message.type, errorDescription(result.error()).c_str());
            }
        }
        return replies;
    }

    void tick(uint32_t sfc) {
        auto o = olt.beginGtcFrame(sfc);
        auto u = onu.beginGtcFrame(sfc);
        if (!o.ok() || !u.ok()) {
            std::printf("  [frame] SFC %u rejected: OLT=%s ONU=%s\n", sfc,
                        o.ok() ? "ok" : errorName(o.error()),
                        u.ok() ? "ok" : errorName(u.error()));
        }
    }
};

void printSection(const char* title) {
    std::printf("\n=== %s ===\n", title);
}

} // namespace

int main() {
    std::printf("GPON G.984.3 link-security engine demo (pure C++17)\n");
    std::printf("AES-128-CTR | PLOAM key switch | 30-bit SFC | GEM port policy\n");

    SimulatedLink link;

    // Show the protocol counter block derivation.
    {
        const auto block = gponCounterBlock(1012, 50);
        std::printf("ICB(SFC=1012, IFC=50) = %s\n", toHex(block).c_str());
    }

    printSection("1. Initial superframe synchronization");
    link.tick(1000);
    check(link.olt.superframeMonitor().initialized() &&
              link.onu.superframeMonitor().initialized(),
          "both engines initialized SFC monitor at 1000");

    printSection("2. PLOAM key exchange (Request_Key x3, key fragments x2 x3)");
    auto request = link.olt.oltStartKeyExchange(1);
    check(request.ok(), "OLT emits Request_Key PLOAM");
    if (!request.ok()) return 1;

    const auto fragments = link.downstream(request.value(), ploam::KEY_REDUNDANCY_COPIES);
    check(fragments.size() == 6, "ONU returns 2 key fragments per Request copy (6 messages)");

    for (const auto& fragment : fragments) {
        link.upstream(fragment, 1);
    }
    check(link.olt.keyManager().oltShadowReady(), "OLT reassembles K1 into shadow register");
    check(link.olt.keyManager().collector().copyCount(ploam::KEY_FRAGMENT_FIRST) == 3 &&
              link.olt.keyManager().collector().copyCount(ploam::KEY_FRAGMENT_SECOND) == 3,
          "each key fragment received three consistent copies");

    const Key128 key1 = link.onu.keyManager().shadowSlot().keyBytes();
    check(constantTimeEqual(link.olt.keyManager().shadowSlot().keyBytes(), key1),
          "OLT and ONU hold the same K1 (Key_Index 0)");
    std::printf("  K1 = %s\n", toHex(key1).c_str());

    printSection("3. Key_Switching_Time schedules activation at SFC 1010");
    auto switchTime = link.olt.oltScheduleKeySwitch(1000, 1010);
    check(switchTime.ok(), "OLT emits Key_Switching_Time targeting SFC 1010");
    if (!switchTime.ok()) return 1;

    const auto acks = link.downstream(switchTime.value(), ploam::KEY_REDUNDANCY_COPIES);
    check(acks.size() == 3, "ONU acknowledges each SwitchTime copy");
    for (const auto& ack : acks) link.upstream(ack, 1);
    check(link.olt.keyManager().acknowledgeCount() == 3, "OLT records three ACKs");
    check(link.onu.keyManager().phase() == KeyPhase::SwitchScheduled,
          "ONU arms shadow->active promotion for SFC 1010");

    for (uint32_t sfc = 1001; sfc < 1010; ++sfc) link.tick(sfc);
    check(!link.olt.keyManager().activeSlot().valid() &&
              !link.onu.keyManager().activeSlot().valid(),
          "frames before 1010 still use no active key (switch deferred)");

    link.tick(1010);
    check(link.olt.keyManager().activeSlot().valid() &&
              link.onu.keyManager().activeSlot().valid(),
          "at SFC 1010 both OLT and ONU activate K1");
    check(constantTimeEqual(link.olt.keyManager().activeSlot().keyBytes(), key1) &&
              constantTimeEqual(link.onu.keyManager().activeSlot().keyBytes(), key1),
          "active key matches exchanged K1 on both sides");

    printSection("4. Encrypted GEM frame exchange with counter synchronization");
    const GemCounterContext context = makeGemContext(1012, 200);
    const std::vector<uint8_t> plaintext = makePayload(137, 0x01);
    auto ciphertext = link.olt.encryptGemPayload(0x010, plaintext, context);
    check(ciphertext.ok(), "OLT encrypts GEM port 0x010 payload (AES-128-CTR)");
    if (!ciphertext.ok()) return 1;
    std::printf("  ciphertext[0..15] = %s\n",
                toHex(ciphertext.value().data(), 16).c_str());

    auto recovered = link.onu.decryptGemPayload(0x010, ciphertext.value(), context);
    check(recovered.ok() &&
              std::equal(recovered.value().begin(), recovered.value().end(),
                         plaintext.begin()),
          "ONU decrypts with synchronized SFC/IFC counter and recovers plaintext");

    auto desync = link.onu.decryptGemPayload(0x010, ciphertext.value(),
                                              makeGemContext(1013, 200));
    check(desync.ok() &&
              !std::equal(desync.value().begin(), desync.value().end(), plaintext.begin()),
          "wrong superframe counter produces garbage (sync enforced)");

    const std::vector<uint8_t> plainPortPayload = makePayload(64, 0x77);
    auto plainOut = link.olt.encryptGemPayload(0x020, plainPortPayload, context);
    auto plainIn = link.onu.decryptGemPayload(0x020, plainOut.value(), context);
    check(std::equal(plainIn.value().begin(), plainIn.value().end(),
                      plainPortPayload.begin()),
          "GEM port 0x020 configured Plain passes through unchanged");

    printSection("5. Attack interception");
    auto roguePort = link.onu.decryptGemPayload(0x999, ciphertext.value(), context);
    check(!roguePort.ok() && roguePort.error() == GponError::UnauthorizedPort,
          "unauthorized GEM Port-ID 0x999 injection rejected");

    auto replayFrame = link.olt.beginGtcFrame(1010);
    check(!replayFrame.ok() && replayFrame.error() == GponError::ReplayDetected,
          "replayed SFC 1010 frame rejected as replay");

    auto staleFrame = link.onu.beginGtcFrame(1009);
    check(!staleFrame.ok() && staleFrame.error() == GponError::CounterStale,
          "stale SFC 1009 (rollback/replay) rejected");

    auto badCrc = ploam::encode(request.value());
    badCrc[8] ^= 0x01;
    auto crcResult = link.onu.handlePloamRaw(badCrc.data(), PloamDirection::Downstream);
    check(!crcResult.ok() && crcResult.error() == GponError::CrcMismatch,
          "PLOAM message with corrupted CRC-8 dropped");

    GponSecurityEngine otherOnu(SimulatedLink::makeConfig(EngineRole::Onu, 8, 1));
    auto foreign = otherOnu.handlePloam(switchTime.value(), PloamDirection::Downstream);
    check(foreign.ok() && foreign.value().empty() &&
              otherOnu.keyManager().phase() == KeyPhase::NoKey,
          "PLOAM addressed to another ONU-ID is ignored");

    printSection("6. Second key switch and expired-material zeroization");
    for (uint32_t sfc = 1011; sfc <= 1020; ++sfc) link.tick(sfc);

    auto request2 = link.olt.oltStartKeyExchange(2);
    const auto fragments2 = link.downstream(request2.value(), 1);
    check(fragments2.size() == 2, "second exchange produces fresh K2 fragments");
    for (const auto& fragment : fragments2) link.upstream(fragment, 3);
    check(link.olt.keyManager().oltShadowReady(), "OLT assembles K2");

    const Key128 key2 = link.onu.keyManager().shadowSlot().keyBytes();
    check(!constantTimeEqual(key1, key2), "K2 differs from K1");

    auto switch2 = link.olt.oltScheduleKeySwitch(1020, 1030);
    link.downstream(switch2.value(), 1);
    for (uint32_t sfc = 1021; sfc <= 1030; ++sfc) link.tick(sfc);

    check(constantTimeEqual(link.olt.keyManager().activeSlot().keyBytes(), key2) &&
              constantTimeEqual(link.onu.keyManager().activeSlot().keyBytes(), key2),
          "both ends activate K2 at SFC 1030");
    check(link.onu.zeroizationCount() >= 3,
          "expired K1 active slot and shadow residuals are zeroized");
    std::printf("  zeroization events on ONU manager: %llu\n",
                static_cast<unsigned long long>(link.onu.zeroizationCount()));

    const GemCounterContext context2 = makeGemContext(1031, 12);
    const std::vector<uint8_t> traffic2 = makePayload(256, 0x55);
    auto ct2 = link.olt.encryptGemPayload(0x010, traffic2, context2);
    auto pt2 = link.onu.decryptGemPayload(0x010, ct2.value(), context2);
    check(pt2.ok() &&
              std::equal(pt2.value().begin(), pt2.value().end(), traffic2.begin()),
          "traffic after second switch decrypts with K2");

    printSection("Summary");
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("DEMO PASSED: GPON security engine behavior verified.\n");
        return 0;
    }
    std::printf("DEMO FAILED: %d check(s) failed.\n", g_failures);
    return 1;
}
