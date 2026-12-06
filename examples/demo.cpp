// Link 16 security engine end-to-end demonstration.
//
// Simulates a sending terminal (A) and a receiving terminal (B) on a hostile
// Link 16 RF segment, then replays the exact attack classes the engine must
// drop: slot replay, tampered MIC, plaintext downgrade, cross-period CVLL
// injection and foreign-key forgery. Every rejected frame is asserted to leave
// the replay window / key lifecycle unpolluted.

#include "link16/engine.hpp"
#include "link16/scheduler.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_demoFailures = 0;

#define DEMO_CHECK(condition)                                                                 \
    do {                                                                                     \
        if (!(condition)) {                                                                  \
            ++g_demoFailures;                                                                 \
            std::printf("  [ASSERT FAILED] %s:%d: %s\n", __FILE__, __LINE__, #condition);   \
        }                                                                                    \
    } while (0)

link16::RootKeyMaterial demoRoots(uint8_t tag) {
    link16::RootKeyMaterial roots{};
    for (uint32_t i = 0; i < link16::kKeySize; ++i) {
        roots.transportRoot[i] = static_cast<uint8_t>(tag + i * 3u);
        roots.messageRoot[i] = static_cast<uint8_t>(tag * 7u + i * 5u + 1u);
    }
    return roots;
}

link16::EngineConfig demoConfig() {
    link16::EngineConfig config;
    config.replayWindowSlots = 256;
    // Compact intervals so rotation is visible inside the demo; production
    // defaults rotate transport CVLL per Frame and message CVLL per Epoch.
    config.transportRotationSlots = 128;
    config.messageRotationSlots = 256;
    return config;
}

link16::JSeriesHeader makeDemoHeader(uint8_t family, uint8_t number,
                                     uint16_t source, uint32_t serial) {
    link16::JSeriesHeader header;
    header.family = family;
    header.number = number;
    header.sourceTrack = source;
    header.destinationTrack = 0; // network broadcast
    header.flags = link16::JSeriesHeader::kFlagAckRequested;
    header.serial = serial;
    return header;
}

std::string hexPreview(const std::vector<uint8_t>& bytes, std::size_t max = 24) {
    static const char digits[] = "0123456789abcdef";
    std::string output;
    const std::size_t shown = std::min(bytes.size(), max);
    for (std::size_t i = 0; i < shown; ++i) {
        output.push_back(digits[bytes[i] >> 4]);
        output.push_back(digits[bytes[i] & 0x0F]);
    }
    if (bytes.size() > max) {
        output += "...";
    }
    return output;
}

std::vector<uint8_t> tacticalReport(uint8_t sequence) {
    // Opaque J-series tactical payload (e.g. packed position/identity words).
    return std::vector<uint8_t>{
        0x4A, 0x31, sequence, 0x00, 0x10, 0x20, 0x30, 0x40,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x5A, 0xA5, 0x0F, 0xF0,
    };
}

void printResult(const char* label, const link16::OpenResult& result) {
    if (result.accepted) {
        std::printf("  -> ACCEPTED %s slot=(e%llu f%u s%u) %s payload=%zu bytes [%s]\n",
                    result.jHeader.label().c_str(),
                    static_cast<unsigned long long>(result.coordinate.epoch),
                    result.coordinate.frame, result.coordinate.slot,
                    result.jHeader.label().c_str(), result.payload.size(),
                    hexPreview(result.payload).c_str());
    } else {
        std::printf("  -> DROPPED  %-28s reason=%s\n", label,
                    link16::rejectReasonName(result.reason));
    }
}

} // namespace

int main() {
    std::printf("============================================================\n");
    std::printf(" Link 16 security engine demo (C++17, pure standard library)\n");
    std::printf("============================================================\n");

    const link16::RootKeyMaterial sharedRoots = demoRoots(0x16);
    link16::Link16SecurityEngine terminalA(demoConfig(), sharedRoots);
    link16::Link16SecurityEngine terminalB(demoConfig(), sharedRoots);
    link16::PayloadScheduler schedulerB(terminalB);

    int deliveredReports = 0;
    schedulerB.registerHandler(3, 2, [&](const link16::DeliveredPayload& delivery) {
        ++deliveredReports;
        std::printf("  [scheduler] delivered %s report to J3.2 consumer (serial=%u)\n",
                    delivery.jHeader.label().c_str(), delivery.jHeader.serial);
    });
    schedulerB.setDefaultHandler([&](const link16::DeliveredPayload&) { ++deliveredReports; });

    const link16::TimeGeometry geometry;

    // ---- Scenario 1: legitimate J3.2 reports across three slots --------------
    std::printf("\n[1] Legitimate J-series exchange\n");
    std::vector<std::vector<uint8_t>> legitimateFrames;
    const uint64_t legitimateSlots[] = {0, 40, 80};
    for (uint8_t sequence = 0; sequence < 3; ++sequence) {
        const uint64_t linear = legitimateSlots[sequence];
        const link16::SlotCoordinate coordinate =
            link16::SlotCoordinate::fromLinear(linear, geometry);
        const link16::JSeriesHeader header = makeDemoHeader(3, 2, 101, sequence + 1);
        const std::vector<uint8_t> payload = tacticalReport(sequence + 1);
        const std::vector<uint8_t> wire = terminalA.seal(header, payload, coordinate);
        legitimateFrames.push_back(wire);
        const link16::OpenResult result = schedulerB.dispatch(wire);
        printResult("J3.2 report", result);
        DEMO_CHECK(result.accepted);
        DEMO_CHECK(result.payload == payload);
    }
    DEMO_CHECK(deliveredReports == 3);
    DEMO_CHECK(terminalB.replayWindow().highWater() == 80ULL);

    // ---- Scenario 2: exact replay of slot L=40 ------------------------------
    std::printf("\n[2] Replay of captured slot frame (L=40)\n");
    const link16::OpenResult replayResult = terminalB.open(legitimateFrames[1]);
    printResult("replayed frame", replayResult);
    DEMO_CHECK(!replayResult.accepted);
    DEMO_CHECK(replayResult.reason == link16::RejectReason::Replay);
    DEMO_CHECK(terminalB.replayWindow().committedSlots() == 3ULL);

    // ---- Scenario 3: tampered frame, then genuine same slot -----------------
    std::printf("\n[3] Tampered frame with valid-looking structure (L=120)\n");
    const link16::SlotCoordinate tamperCoordinate =
        link16::SlotCoordinate::fromLinear(120, geometry);
    const link16::JSeriesHeader tamperHeader = makeDemoHeader(3, 2, 101, 10);
    const std::vector<uint8_t> tamperPayload = tacticalReport(9);
    const std::vector<uint8_t> genuineAt120 =
        terminalA.seal(tamperHeader, tamperPayload, tamperCoordinate);

    std::vector<uint8_t> tampered = genuineAt120;
    tampered[tampered.size() - 40] =
        static_cast<uint8_t>(tampered[tampered.size() - 40] ^ 0xFFu);
    const link16::OpenResult tamperResult = terminalB.open(tampered);
    printResult("tampered byte", tamperResult);
    DEMO_CHECK(!tamperResult.accepted);
    DEMO_CHECK(tamperResult.reason == link16::RejectReason::TransportAuthFailed ||
               tamperResult.reason == link16::RejectReason::MessageAuthFailed);
    DEMO_CHECK(terminalB.replayWindow().highWater() == 80ULL);

    const link16::OpenResult recoveryResult = schedulerB.dispatch(genuineAt120);
    printResult("genuine same slot re-sent", recoveryResult);
    DEMO_CHECK(recoveryResult.accepted);
    DEMO_CHECK(recoveryResult.payload == tamperPayload);
    DEMO_CHECK(terminalB.replayWindow().highWater() == 120ULL);

    // ---- Scenario 4: illegal plaintext downgrade frame ----------------------
    std::printf("\n[4] Plaintext downgrade attempt (L=160)\n");
    const link16::SlotCoordinate downgradeCoordinate =
        link16::SlotCoordinate::fromLinear(160, geometry);
    std::vector<uint8_t> downgradeFrame = terminalA.seal(
        makeDemoHeader(6, 1, 202, 11), tacticalReport(4), downgradeCoordinate);
    downgradeFrame[5] = link16::kFlagPlaintextDowngrade;
    const link16::OpenResult downgradeResult = terminalB.open(downgradeFrame);
    printResult("plaintext downgrade", downgradeResult);
    DEMO_CHECK(!downgradeResult.accepted);
    DEMO_CHECK(downgradeResult.reason == link16::RejectReason::PlaintextDowngrade);
    DEMO_CHECK(terminalB.stats().rejectedDowngrade == 1ULL);

    // ---- Scenario 5: cross-period CVLL injection from a desynced terminal --
    std::printf("\n[5] Cross-period CVLL injection (stuck on period 0 at L=300)\n");
    link16::EngineConfig rogueConfig = demoConfig();
    rogueConfig.transportRotationSlots = 1000000; // rogue schedule never rotates
    rogueConfig.messageRotationSlots = 1000000;
    link16::Link16SecurityEngine rogueTerminal(rogueConfig, sharedRoots);
    const link16::SlotCoordinate rogueCoordinate =
        link16::SlotCoordinate::fromLinear(300, geometry);
    const std::vector<uint8_t> rogueFrame = rogueTerminal.seal(
        makeDemoHeader(7, 2, 303, 12), tacticalReport(5), rogueCoordinate);
    const link16::OpenResult rogueResult = terminalB.open(rogueFrame);
    printResult("expired-period injection", rogueResult);
    DEMO_CHECK(!rogueResult.accepted);
    DEMO_CHECK(rogueResult.reason == link16::RejectReason::KeyPeriodInvalid);
    DEMO_CHECK(terminalB.replayWindow().highWater() == 120ULL);

    // ---- Scenario 6: forgery with a foreign COMSEC root ---------------------
    std::printf("\n[6] Foreign-key forged frame (L=200)\n");
    link16::Link16SecurityEngine foreignTerminal(demoConfig(), demoRoots(0x99));
    const link16::SlotCoordinate foreignCoordinate =
        link16::SlotCoordinate::fromLinear(200, geometry);
    const std::vector<uint8_t> foreignFrame = foreignTerminal.seal(
        makeDemoHeader(3, 2, 404, 13), tacticalReport(6), foreignCoordinate);
    const link16::OpenResult foreignResult = terminalB.open(foreignFrame);
    printResult("foreign root forgery", foreignResult);
    DEMO_CHECK(!foreignResult.accepted);
    DEMO_CHECK(foreignResult.reason == link16::RejectReason::TransportAuthFailed ||
               foreignResult.reason == link16::RejectReason::MessageAuthFailed);

    // ---- Scenario 7: dual-layer CVLL rotation and continued service --------
    std::printf("\n[7] CVLL lifecycle rotation (transport per 128 slots, message per 256)\n");
    const std::vector<link16::CvllRotationEvent> rotations =
        terminalA.advanceClockLinear(400);
    for (const link16::CvllRotationEvent& event : rotations) {
        std::printf("  [cvll] %s period %u -> %u at linear slot %llu\n",
                    link16::keyLayerName(event.layer), event.oldPeriodId,
                    event.newPeriodId,
                    static_cast<unsigned long long>(event.atLinearSlot));
    }
    DEMO_CHECK(!rotations.empty());

    const link16::SlotCoordinate rotatedCoordinate =
        link16::SlotCoordinate::fromLinear(400, geometry);
    const std::vector<uint8_t> rotatedFrame = terminalA.seal(
        makeDemoHeader(3, 2, 101, 14), tacticalReport(7), rotatedCoordinate);
    const link16::OpenResult rotatedResult = schedulerB.dispatch(rotatedFrame);
    printResult("post-rotation J3.2 report", rotatedResult);
    DEMO_CHECK(rotatedResult.accepted);
    DEMO_CHECK(rotatedResult.jHeader.serial == 14u);
    DEMO_CHECK(terminalB.replayWindow().highWater() == 400ULL);
    // Three initial reports + the L=120 recovery + the post-rotation report.
    DEMO_CHECK(deliveredReports == 5);

    // ---- Audit summary ------------------------------------------------------
    const link16::EngineStats& stats = terminalB.stats();
    std::printf("\n============================================================\n");
    std::printf(" Receiver B audit counters:\n");
    std::printf("   accepted=%llu  sealed(A)=%llu\n",
                static_cast<unsigned long long>(stats.accepted),
                static_cast<unsigned long long>(terminalA.stats().sealed));
    std::printf("   rejected malformed=%llu downgrade=%llu slot(replay/stale)=%llu\n",
                static_cast<unsigned long long>(stats.rejectedMalformed),
                static_cast<unsigned long long>(stats.rejectedDowngrade),
                static_cast<unsigned long long>(stats.rejectedSlot));
    std::printf("   rejected key-period=%llu auth(MIC)=%llu j-header=%llu policy=%llu\n",
                static_cast<unsigned long long>(stats.rejectedKeyPeriod),
                static_cast<unsigned long long>(stats.rejectedAuth),
                static_cast<unsigned long long>(stats.rejectedJHeader),
                static_cast<unsigned long long>(stats.rejectedPolicy));
    std::printf("   replay window high-water=%llu tracked=%llu capacity=%u\n",
                static_cast<unsigned long long>(terminalB.replayWindow().highWater()),
                static_cast<unsigned long long>(terminalB.replayWindow().committedSlots()),
                terminalB.replayWindow().capacity());
    std::printf("============================================================\n");

    if (g_demoFailures == 0) {
        std::printf("DEMO OK: all Link 16 security scenarios passed.\n");
        return 0;
    }
    std::printf("DEMO FAILED: %d assertion(s) failed.\n", g_demoFailures);
    return 1;
}
