// Minimal embeddable usage demo: build a TESLA chain, seal a small burst of
// broadcast packets with simulated loss/reordering, and run the receiver
// state machine with synthetic monotonic timestamps.

#include "tesla/tesla.hpp"

#include <cstdio>
#include <string>

using namespace tesla;

int main() {
    constexpr uint32_t N = 16;
    constexpr uint32_t d = 2;
    constexpr uint8_t mac_len = 10;
    constexpr Time T_int = 1000;
    constexpr Time T_0 = 0;

    Key seed = Sha256::hash(std::string("tesla-demo-terminal-seed"));
    KeyChain chain = KeyChain::build(N, seed);

    Params params;
    params.N = N;
    params.d = d;
    params.mac_len = mac_len;
    params.T_0 = T_0;
    params.T_int = T_int;
    params.K0 = chain.key(0);

    Sender sender(params, chain);
    Receiver receiver(params);

    auto run = [&](uint32_t interval, uint32_t seq, const std::string& payload,
                   Time now) {
        ByteVector wire = sender.seal(interval, seq, payload);
        ProcessReport report = receiver.process(wire, now);
        std::printf("i=%2u seq=%u t=%6lld -> %-12s", interval, seq,
                    static_cast<long long>(now), verdictName(report.verdict));
        if (report.reason != DropReason::None) {
            std::printf(" (%s)", dropReasonName(report.reason));
        }
        for (const auto& msg : report.bulk_authenticated) {
            std::printf("  [batch auth i=%u seq=%u payload='%s']", msg.interval,
                        msg.seq, toString(msg.payload).c_str());
        }
        for (const auto& bad : report.bulk_tampered) {
            std::printf("  [batch tamper i=%u seq=%u]", bad.interval, bad.seq);
        }
        std::printf("\n");
    };

    std::printf("TESLA demo (N=%u d=%u mac_len=%u)\n", N, d, mac_len);
    run(0, 0, "satellite-ephemeris-frame-0", 10);   // K0 known -> immediate
    run(1, 0, "market-tick-1", 1010);               // zero-key disclosure -> stage
    run(2, 0, "market-tick-2", 2010);               // carries K0 -> stage
    run(4, 0, "market-tick-4", 4010);               // interval 3 lost: K2 jump
    run(6, 0, "market-tick-6", 6010);               // reorder ahead of i=5
    run(5, 0, "market-tick-5", 5050);               // late but inside window
    run(7, 0, "market-tick-7", 7010);               // frontier disclosure
    run(16, 999, "chain-close-carrier", 16010);    // closes interval 14

    std::printf("\nReceiver stats: authenticated_inline=%llu bulk=%llu staged=%llu "
                "tampered=%llu unsafe_time_drops=%llu duplicate_drops=%llu\n",
                static_cast<unsigned long long>(receiver.stats().authenticated_inline),
                static_cast<unsigned long long>(receiver.stats().bulk_authenticated),
                static_cast<unsigned long long>(receiver.stats().staged),
                static_cast<unsigned long long>(receiver.stats().mac_tampered),
                static_cast<unsigned long long>(receiver.stats().drops_unsafe_time),
                static_cast<unsigned long long>(receiver.stats().drops_duplicate));
    std::printf("Final anchor K_%u, buffered packets=%zu\n", receiver.anchorIndex(),
                receiver.bufferedCount());
    return 0;
}
