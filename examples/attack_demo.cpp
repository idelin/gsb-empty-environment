// examples/attack_demo.cpp - Scripted EIGRP anti-tampering / anti-flap demo.
//
// Simulates a secured router (AdjacencyGuard) and a link attacker that tries
// unauthenticated Goodbye/Init injection, replay of captured signed control
// packets and source-address spoofing. Every security invariant is checked;
// the process exits non-zero if any invariant is violated.
#include "eigrpsec/eigrpsec.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace eigrpsec;

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& description) {
    std::printf("  %s ... %s\n", condition ? "[PASS]" : "[FAIL]", description.c_str());
    if (!condition) {
        ++g_failures;
    }
}

KValues defaultK() {
    KValues values;
    values.k = {1, 0, 1, 0, 0, 0};
    values.holdTimeSeconds = 15;
    return values;
}

Tlv parametersTlv(const KValues& values) {
    std::vector<uint8_t> value(18, 0);
    for (int index = 0; index < 6; ++index) {
        value[static_cast<std::size_t>(index)] = values.k[static_cast<std::size_t>(index)];
    }
    writeBe16(value.data() + 6, values.holdTimeSeconds);
    return Tlv{kTlvParameters, value};
}

std::vector<uint8_t> hello(const Key& key, const IpAddress& source, uint32_t sequence,
                          const KValues& k, uint32_t keySequence = 1) {
    EigrpHeader header{};
    header.version = kEigrpVersion;
    header.opcode = static_cast<uint8_t>(EigrpOpcode::Hello);
    header.sequence = sequence;
    header.autonomousSystem = 100;
    return signEigrpPacket(header, {parametersTlv(k)}, source, key, keySequence);
}

std::vector<uint8_t> initUpdate(const Key& key, const IpAddress& source, uint32_t sequence) {
    EigrpHeader header{};
    header.version = kEigrpVersion;
    header.opcode = static_cast<uint8_t>(EigrpOpcode::Update);
    header.flags = kFlagInit;
    header.sequence = sequence;
    header.autonomousSystem = 100;
    std::vector<Tlv> tlvs = {Tlv{kTlvIpv4InternalRoutes,
                                 {10, 1, 0, 0, 24, 0, 0, 0, 0}}};
    return signEigrpPacket(header, tlvs, source, key, sequence);
}

std::vector<uint8_t> goodbye(const Key& key, const IpAddress& source, uint32_t sequence) {
    KValues marker;
    marker.k.fill(0xff);
    marker.holdTimeSeconds = 15;
    return hello(key, source, sequence, marker, sequence);
}

std::vector<uint8_t> unsignedGoodbye(const IpAddress& source) {
    (void)source; // Source address is supplied to handlePacket for HMAC binding.
    KValues marker;
    marker.k.fill(0xff);
    EigrpHeader header{};
    header.version = kEigrpVersion;
    header.opcode = static_cast<uint8_t>(EigrpOpcode::Hello);
    header.autonomousSystem = 100;
    return buildUnsignedPacket(header, {parametersTlv(marker)});
}

void printDecision(const GuardDecision& decision) {
    std::printf("    -> accepted=%d event=%-13s state=%s/%s reason=%s\n",
                decision.accepted ? 1 : 0, decision.event.c_str(),
                neighborStateName(decision.stateBefore),
                neighborStateName(decision.stateAfter),
                rejectReasonCode(decision.reason));
}

} // namespace

int main() {
    const IpAddress peer = IpAddress::ipv4({10, 0, 0, 2});
    const IpAddress attacker = IpAddress::ipv4({10, 0, 0, 66});
    const NeighborKey peerKey = makeNeighborKey(peer, 100, 0);

    GuardConfig config;
    config.localAsn = 100;
    config.localVrid = 0;
    config.localK = defaultK();
    AdjacencyGuard guard(config);

    Key sharedKey;
    sharedKey.id = 1;
    sharedKey.secret = {'d', 'e', 'm', 'o', '-', 'e', 'i', 'g', 'r', 'p', '-', 'k', 'e', 'y'};
    guard.addKey(sharedKey);

    std::printf("=== EIGRP secured control plane attack simulation ===\n\n");

    std::printf("[1] Legitimate authenticated Hello establishes adjacency\n");
    GuardDecision d1 = guard.handlePacket(hello(sharedKey, peer, 0, defaultK(), 1), peer, 1000);
    printDecision(d1);
    expect(d1.accepted && d1.stateAfter == NeighborState::Up, "Pending -> Up");

    std::printf("\n[2] Attacker sends an unsigned forged Goodbye\n");
    GuardDecision d2 = guard.handlePacket(unsignedGoodbye(peer), peer, 2000);
    printDecision(d2);
    expect(!d2.accepted && d2.reason == RejectReason::MissingAuthentication,
           "forged Goodbye rejected at authentication gate");
    expect(guard.findNeighbor(peerKey)->state == NeighborState::Up,
           "legitimate adjacency remains Up");

    std::printf("\n[3] Attacker replays a captured signed Init Update (seq=1)\n");
    const std::vector<uint8_t> capturedInit = initUpdate(sharedKey, peer, 1);
    GuardDecision d3a = guard.handlePacket(capturedInit, peer, 3000);
    printDecision(d3a);
    expect(d3a.accepted && d3a.event == "init-resync", "original Init accepted");
    GuardDecision d3b = guard.handlePacket(capturedInit, peer, 3100);
    printDecision(d3b);
    expect(!d3b.accepted && d3b.reason == RejectReason::StaleSequence,
           "replayed Init rejected by sequence high-water mark");
    expect(guard.findNeighbor(peerKey)->state == NeighborState::Up,
           "Init replay does not reset adjacency");

    std::printf("\n[4] Attacker replays a captured signed Goodbye (seq=2 old)\n");
    const std::vector<uint8_t> oldGoodbye = goodbye(sharedKey, peer, 2);
    // Advance the control water mark with a fresh Init seq=5 first.
    GuardDecision d4pre = guard.handlePacket(initUpdate(sharedKey, peer, 5), peer, 4000);
    printDecision(d4pre);
    GuardDecision d4 = guard.handlePacket(oldGoodbye, peer, 4100);
    printDecision(d4);
    expect(!d4.accepted && d4.reason == RejectReason::StaleSequence,
           "stale Goodbye replay rejected");
    expect(guard.findNeighbor(peerKey)->state == NeighborState::Up,
           "Goodbye replay does not cause neighbor flapping");

    std::printf("\n[5] Source-address spoofing: valid peer signature re-injected from 10.0.0.66\n");
    GuardDecision d5 = guard.handlePacket(capturedInit, attacker, 5000);
    printDecision(d5);
    expect(!d5.accepted && d5.reason == RejectReason::BadDigest,
           "source IP/AS HMAC binding fails for spoofed source");
    expect(guard.findNeighbor(peerKey)->state == NeighborState::Up,
           "real peer adjacency unaffected by spoofed-source packet");

    std::printf("\n[6] Legitimate fresh Goodbye (seq=6) tears adjacency down\n");
    GuardDecision d6 = guard.handlePacket(goodbye(sharedKey, peer, 6), peer, 6000);
    printDecision(d6);
    expect(d6.accepted && d6.event == "goodbye" &&
               d6.stateAfter == NeighborState::Down,
           "authenticated fresh Goodbye cleanly tears down adjacency");

    std::printf("\n[7] Hold timer expiry sweep on a second idle neighbor\n");
    const IpAddress peer2 = IpAddress::ipv4({10, 0, 0, 3});
    const NeighborKey peer2Key = makeNeighborKey(peer2, 100, 0);
    guard.handlePacket(hello(sharedKey, peer2, 0, defaultK(), 1), peer2, 0);
    const std::size_t expired = guard.expireHoldTimers(20000);
    std::printf("    expired neighbors: %zu\n", expired);
    expect(expired >= 1, "idle neighbor hold timer expires");
    expect(guard.findNeighbor(peer2Key)->state == NeighborState::Down,
           "idle neighbor transitions to Down");

    std::printf("\n=== demo result: %s (%d failure(s)) ===\n",
                g_failures == 0 ? "ALL INVARIANTS HELD" : "INVARIANT FAILURES", g_failures);
    return g_failures == 0 ? 0 : 1;
}
