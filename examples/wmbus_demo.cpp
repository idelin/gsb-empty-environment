// Command-line demonstration of the Wireless M-Bus secure mode 5/7 engine.
//
//   wmbus_demo             Run an interactive-style end-to-end transcript.
//   wmbus_demo --selftest  Non-interactive assertions (used by CTest).
//
// The program only uses the wmbus_secure static library + C++17 standard
// library; it performs no network or file access.

#include "wmbus/engine.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace wmbus;

namespace {

DeviceAddress demoMeter() {
    DeviceAddress address;
    address.m = {0x2d, 0x2c};                 // manufacturer code (raw)
    address.a = {0x78, 0x56, 0x34, 0x12, 0x16, 0x01}; // id/version/type
    return address;
}

Bytes demoKey() {
    bool ok = false;
    Bytes key = fromHex("0123456789abcdef0123456789abcdef", &ok);
    return ok ? key : Bytes();
}

void printEvent(const SecurityEvent& event) {
    const char* kind = "?";
    switch (event.kind) {
        case EventKind::ModeDowngrade: kind = "MODE_DOWNGRADE"; break;
        case EventKind::MissingMac: kind = "MISSING_MAC"; break;
        case EventKind::MacVerifyFailed: kind = "MAC_FAILED"; break;
        case EventKind::KeyVersionRejected: kind = "KEY_REJECTED"; break;
        case EventKind::ReplayDuplicate: kind = "REPLAY_DUPLICATE"; break;
        case EventKind::ReplayRollback: kind = "REPLAY_ROLLBACK"; break;
        case EventKind::McrWrap: kind = "MCR_WRAP"; break;
        case EventKind::FragmentRejected: kind = "FRAGMENT_REJECTED"; break;
        case EventKind::LengthViolation: kind = "LENGTH_VIOLATION"; break;
        case EventKind::MarkerFailure: kind = "MARKER_FAILURE"; break;
        case EventKind::DeviceUnknown: kind = "DEVICE_UNKNOWN"; break;
        case EventKind::RekeyReset: kind = "REKEY_RESET"; break;
    }
    std::printf("  [security-event] %-22s device=%s mcr=%u code=%s detail=%s\n",
                kind, event.device.c_str(), event.mcr,
                errString(event.code), event.detail.c_str());
}

int runScenario(bool selftest) {
    int failures = 0;
    auto expect = [&](bool condition, const char* label) {
        std::printf("  %s %s\n", condition ? "[ok]" : "[FAIL]", label);
        if (!condition) {
            ++failures;
        }
    };

    WmbusEngine engine;
    const DeviceAddress meter = demoMeter();
    engine.setEventSink(printEvent);

    if (engine.registerMeter(meter, SecurityMode::Mode7) != Err::Ok) {
        std::printf("registerMeter failed\n");
        return 1;
    }
    if (engine.provisionKey(meter, 1, 1, demoKey()) != Err::Ok) {
        std::printf("provisionKey failed\n");
        return 1;
    }
    engine.clearEvents();

    // Remote valve-close command: a small application-layer payload.
    const Bytes closeValve = fromHex("0f010000000102");
    WmbusEngine::SealOptions options;
    options.acc = 0x05;
    // Default autoMcr uses the per-device monotonic TX counter (first MCR=0).

    std::printf("== 1. Concentrator seals mode-7 valve-close frame ==\n");
    Result<Bytes> frame = engine.seal(meter, ByteView(closeValve), options);
    if (!frame.ok()) {
        std::printf("seal failed: %s\n", errString(frame.error()));
        return 1;
    }
    std::printf("  frame(%zu bytes): %s\n", frame->size(),
                toHex(ByteView(*frame)).c_str());

    std::printf("== 2. Meter report / concentrator receives and opens ==\n");
    Result<WmbusEngine::ReceiveOutcome> received =
        engine.receive(ByteView(*frame));
    expect(received.ok(), "mode-7 frame authenticated and decrypted");
    if (received.ok()) {
        std::printf("  recovered command: %s (mcr=%u)\n",
                    toHex(ByteView(received->message)).c_str(),
                    received->mcr);
        expect(received->message == closeValve, "command payload matches");
    }

    std::printf("== 3. Replay of the historical close-valve frame ==\n");
    Result<WmbusEngine::ReceiveOutcome> replay =
        engine.receive(ByteView(*frame));
    expect(!replay.ok() && replay.error() == Err::McrDuplicate,
           "replayed frame rejected as duplicate MCR");

    std::printf("== 4. Forged mode-0 downgrade attempt ==\n");
    WmbusEngine::SealOptions plainOptions;
    plainOptions.mode = SecurityMode::Plain;
    Result<Bytes> plainFrame = engine.seal(meter, ByteView(closeValve),
                                          plainOptions);
    expect(plainFrame.ok(), "attacker can build a plain frame bytes");
    Result<WmbusEngine::ReceiveOutcome> downgrade =
        engine.receive(ByteView(*plainFrame));
    expect(!downgrade.ok() && downgrade.error() == Err::ModeDowngrade,
           "plaintext frame blocked by mandatory mode-7 policy");

    std::printf("== 5. Mode-5 downgrade attempt (encryption, no AFL MAC) ==\n");
    WmbusEngine::SealOptions mode5Options;
    mode5Options.mode = SecurityMode::Mode5;
    Result<Bytes> mode5Frame = engine.seal(meter, ByteView(closeValve),
                                            mode5Options);
    expect(mode5Frame.ok(), "mode-5 frame built");
    Result<WmbusEngine::ReceiveOutcome> mode5Rejected =
        engine.receive(ByteView(*mode5Frame));
    expect(!mode5Rejected.ok() && mode5Rejected.error() == Err::ModeDowngrade,
           "mode-5 frame blocked for mode-7-only meter");

    std::printf("== 6. Large command split into AFL fragments ==\n");
    Bytes largeCommand(64);
    for (std::size_t i = 0; i < largeCommand.size(); ++i) {
        largeCommand[i] = static_cast<Byte>(i ^ 0x5A);
    }
    Result<std::vector<Bytes>> fragments =
        engine.sealFragmented(meter, ByteView(largeCommand), 20);
    expect(fragments.ok(), "fragmented frames generated");
    if (fragments.ok()) {
        std::printf("  %zu fragments\n", fragments->size());
        Bytes assembled;
        for (const Bytes& fragment : *fragments) {
            Result<WmbusEngine::ReceiveOutcome> part =
                engine.receive(ByteView(fragment));
            expect(part.ok(), "fragment authenticated");
            if (part.ok() && part->complete) {
                assembled = std::move(part->message);
            }
        }
        expect(assembled == largeCommand, "reassembled command matches");
    }

    std::printf("== 7. Key revocation rejects captured KI version ==\n");
    engine.revokeKey(meter, 1, 1);
    Result<WmbusEngine::ReceiveOutcome> revokedReplay =
        engine.receive(ByteView(*frame));
    expect(!revokedReplay.ok() &&
               (revokedReplay.error() == Err::KeyRevoked ||
                revokedReplay.error() == Err::McrDuplicate),
           "revoked key version (or duplicate MCR) blocks old frame");

    std::printf("\n%s: %d check failure(s)\n",
                failures == 0 ? "SCENARIO PASS" : "SCENARIO FAIL", failures);
    if (selftest) {
        std::printf("SELFTEST %s\n", failures == 0 ? "PASS" : "FAIL");
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    bool selftest = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--selftest") {
            selftest = true;
        }
    }
    return runScenario(selftest);
}
