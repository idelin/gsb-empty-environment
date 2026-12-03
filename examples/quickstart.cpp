// Quick integration example for afdx_guard.
// Simulates one configured AFDX VL carried on redundant networks A/B,
// followed by an injection attempt and a BAG burst.

#include "afdx_guard/afdx_guard.hpp"

#include <cstdio>
#include <cstdint>
#include <string>

using namespace afdx_guard;

namespace {

Frame frame(uint16_t vl, uint16_t port, Network net, uint8_t sn,
            int64_t t_ns) {
    Frame f{};
    f.vl_id = vl;
    f.dst_port = port;
    f.network = net;
    f.sequence = sn;
    f.timestamp_ns = t_ns;
    f.length = 256;
    return f;
}

void report(const char* tag, const Verdict& v) {
    std::printf("  %-28s -> %-20s / %s\n", tag, toString(v.disposition),
                toString(v.reason));
}

} // namespace

int main() {
    constexpr uint16_t kVl = 1001;
    constexpr uint16_t kPort = 4000;
    constexpr int64_t kMs = 1'000'000LL;

    GateConfig config;
    config.sequence.reorder_window = 2;
    config.default_bag = BagPolicy{8, 2}; // 8 ms BAG, bounded burst of 2

    VlSecurityGate gate(config);
    gate.addBinding(kVl, kPort);

    std::printf("Legal dual-redundant VL %u -> UDP port %u\n", kVl, kPort);
    const int64_t t0 = 1'000'000'000LL;
    for (uint8_t sn = 1; sn <= 3; ++sn) {
        const int64_t ta = t0 + static_cast<int64_t>(sn) * 10 * kMs;
        report(("A sn=" + std::to_string(sn)).c_str(),
               gate.inspect(frame(kVl, kPort, Network::A, sn, ta)));
        const int64_t tb = ta + kMs;
        report(("B sn=" + std::to_string(sn)).c_str(),
               gate.inspect(frame(kVl, kPort, Network::B, sn, tb)));
    }

    std::printf("\nAttack / anomaly scenarios\n");
    uint8_t rogue_mac[6] = {0};
    buildDestinationMac(7777, rogue_mac);
    uint16_t rogue_vl = 0;
    extractVlIdFromDestinationMac(rogue_mac, rogue_vl);
    report("forged MAC VL=7777",
           gate.inspect(frame(rogue_vl, kPort, Network::A, 1, t0 + 40 * kMs)));
    report("VL 1001 wrong port",
           gate.inspect(frame(kVl, 9999, Network::A, 4, t0 + 41 * kMs)));
    report("BAG burst (3x same instant)",
           gate.inspect(frame(kVl, kPort, Network::A, 4, t0 + 50 * kMs)));
    report("BAG burst 2nd frame",
           gate.inspect(frame(kVl, kPort, Network::A, 5, t0 + 50 * kMs)));
    report("BAG burst 3rd frame",
           gate.inspect(frame(kVl, kPort, Network::A, 6, t0 + 50 * kMs)));
    report("sequence jump +9",
           gate.inspect(frame(kVl, kPort, Network::A, 15,
                              t0 + 60 * kMs)));

    const Statistics& s = gate.statistics();
    std::printf("\nStatistics: total=%llu delivered=%llu reordered=%llu "
                "redundant_dup=%llu retransmit=%llu | "
                "bad_whitelist=%llu bad_bag=%llu bad_seq=%llu\n",
                static_cast<unsigned long long>(s.total),
                static_cast<unsigned long long>(s.delivered),
                static_cast<unsigned long long>(s.reordered),
                static_cast<unsigned long long>(s.duplicate_redundant),
                static_cast<unsigned long long>(s.duplicate_retransmit),
                static_cast<unsigned long long>(s.rejected_whitelist),
                static_cast<unsigned long long>(s.rejected_bag),
                static_cast<unsigned long long>(s.rejected_sequence));
    return 0;
}
