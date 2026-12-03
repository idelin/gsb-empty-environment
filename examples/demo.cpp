// rdma_guard end-to-end demo: scripts a realistic RoCEv2 attack sequence and
// checks that the verifier returns the expected decision for every frame.
//
// Build with CMake (rdma_guard_demo target) or:
//   clang++ -std=c++17 -O2 -Iinclude examples/demo.cpp \
//       src/*.cpp -o rdma_guard_demo

#include "rdma_guard/rdma_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace rdma_guard;
using rdma_guard::wire::storeBe16;
using rdma_guard::wire::storeBe24;
using rdma_guard::wire::storeBe32;
using rdma_guard::wire::storeBe64;

namespace {

struct RethArgs {
    uint64_t va;
    uint32_t rkey;
    uint32_t length;
};

// Minimal RoCEv2 frame builder (UDP header + BTH + optional RETH + payload).
std::vector<uint8_t> makeRoceFrame(uint8_t opcode, uint32_t qp, uint32_t psn,
                                   const RethArgs* reth,
                                   const std::vector<uint8_t>& payload,
                                   uint16_t udp_dport = kRoceV2UdpPort) {
    std::vector<uint8_t> frame;
    const size_t bth_len = 12;
    const size_t reth_len = reth ? 16 : 0;
    const uint16_t udp_length =
        static_cast<uint16_t>(8 + bth_len + reth_len + payload.size());

    uint8_t udp[8] = {};
    storeBe16(udp + 0, 40000);          // source port (ephemeral)
    storeBe16(udp + 2, udp_dport);      // RoCEv2 destination port 4791
    storeBe16(udp + 4, udp_length);
    storeBe16(udp + 6, 0);              // UDP checksum (omitted)
    frame.insert(frame.end(), udp, udp + sizeof(udp));

    uint8_t bth[12] = {};
    bth[0] = opcode;
    bth[1] = 0x00;                      // no SE/M, pad count 0
    storeBe16(bth + 2, 0xFFFF);         // P_Key
    storeBe24(bth + 5, qp);             // destination QP
    bth[8] = 0x80;                      // ACK request
    storeBe24(bth + 9, psn);            // 24-bit PSN
    frame.insert(frame.end(), bth, bth + sizeof(bth));

    if (reth != nullptr) {
        uint8_t reth_bytes[16] = {};
        storeBe64(reth_bytes, reth->va);
        storeBe32(reth_bytes + 8, reth->rkey);
        storeBe32(reth_bytes + 12, reth->length);
        frame.insert(frame.end(), reth_bytes, reth_bytes + sizeof(reth_bytes));
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

std::vector<uint8_t> payloadOf(size_t bytes, uint8_t fill = 0xA5) {
    return std::vector<uint8_t>(bytes, fill);
}

int failures = 0;
int scenario_count = 0;

void runScenario(SecurityVerifier& verifier, const std::string& title,
                 const std::vector<uint8_t>& frame, Reason expected) {
    ++scenario_count;
    const Verdict verdict = verifier.verifyRoceV2(frame.data(), frame.size());
    const bool match = verdict.reason == expected;
    if (!match) {
        ++failures;
    }
    std::printf("[%02d] %-38s expected=%-26s actual=%-26s %s\n",
                scenario_count, title.c_str(), reasonName(expected),
                reasonName(verdict.reason), match ? "MATCH" : "MISMATCH");
    std::printf("     %s\n", verdict.describe().c_str());
}

}  // namespace

int main() {
    std::printf("=== rdma_guard RoCEv2 memory-access security demo ===\n");

    VerifierConfig config;
    config.psn_window_slots = 256;
    SecurityVerifier verifier(config);

    constexpr uint32_t qp_a = 0x000100;
    constexpr uint32_t qp_b = 0x000200;
    verifier.addQp(QpDescriptor{qp_a, 1, QpState::Rts,
                                 kAccessRemoteAll | kAccessLocalWrite});
    verifier.addQp(QpDescriptor{qp_b, 1, QpState::Rts,
                                kAccessRemoteAll | kAccessLocalWrite});

    const uint64_t main_base = 0x10000000ull;
    const uint64_t main_size = 1ull << 20;  // 1 MiB registered MR
    const uint32_t main_rkey = verifier.registerMemoryRegion(MrDescriptor{
        main_base, main_size, kAccessRemoteAll, 1, 0, 0, "main-dma-buffer",
        {qp_a}});

    const uint64_t ro_base = 0x20000000ull;
    const uint32_t ro_rkey = verifier.registerMemoryRegion(MrDescriptor{
        ro_base, 4096, kAccessRemoteRead, 1, 0, 0, "read-only-buffer",
        {qp_a}});

    std::printf("registered QP A=0x%06X QP B=0x%06X; main R_Key=0x%08X "
                "[base=0x%llX size=%llu]; read-only R_Key=0x%08X\n\n",
                qp_a, qp_b, main_rkey,
                static_cast<unsigned long long>(main_base),
                static_cast<unsigned long long>(main_size), ro_rkey);

    // 1. Legitimate single-packet RDMA Write.
    const RethArgs legit{main_base, main_rkey, 256};
    std::vector<uint8_t> legit_frame =
        makeRoceFrame(0x0A, qp_a, 1, &legit, payloadOf(256));
    runScenario(verifier, "legit RDMA Write Only", legit_frame, Reason::Ok);

    // 2. Exact replay of the same PSN.
    runScenario(verifier, "replay identical frame/PSN", legit_frame,
                Reason::PsnDuplicate);

    // 3. Cross-QP attack: valid R_Key reused against a different target QP.
    runScenario(verifier, "cross-QP R_Key reuse attack",
                makeRoceFrame(0x0A, qp_b, 1, &legit, payloadOf(256)),
                Reason::RkeyQpNotBound);

    // 4. Out-of-bounds write past the registered MR.
    const RethArgs oob{main_base + main_size - 16, main_rkey, 64};
    runScenario(verifier, "write beyond registered MR",
                makeRoceFrame(0x0A, qp_a, 2, &oob, payloadOf(64)),
                Reason::RangeOutOfBounds);

    // 5. Unknown / forged R_Key.
    const RethArgs forged{main_base, 0x12345678u, 64};
    runScenario(verifier, "forged unknown R_Key",
                makeRoceFrame(0x0A, qp_a, 3, &forged, payloadOf(64)),
                Reason::UnknownRkey);

    // 6. Injected continuation packet with no verified First transfer.
    runScenario(verifier, "injected Write Middle",
                makeRoceFrame(0x07, qp_a, 4, nullptr, payloadOf(256)),
                Reason::ContinuationWithoutTransfer);

    // 7. Write against a read-only MR (permission mask).
    const RethArgs ro_write{ro_base, ro_rkey, 64};
    runScenario(verifier, "write to read-only MR",
                makeRoceFrame(0x0A, qp_a, 5, &ro_write, payloadOf(64)),
                Reason::PermissionDenied);

    // 8. Read request against the read-only MR is allowed.
    runScenario(verifier, "RDMA Read on read-only MR",
                makeRoceFrame(0x0C, qp_a, 6, &ro_write, payloadOf(0)),
                Reason::Ok);

    // 9-11. Verified multi-packet write chain: First -> Middle -> Last.
    const RethArgs chain{main_base, main_rkey, 4096};
    runScenario(verifier, "write chain First (RETH, 4096B)",
                makeRoceFrame(0x06, qp_a, 10, &chain, payloadOf(1024)),
                Reason::Ok);
    runScenario(verifier, "write chain Middle",
                makeRoceFrame(0x07, qp_a, 11, nullptr, payloadOf(1024)),
                Reason::Ok);
    runScenario(verifier, "write chain Last (close)",
                makeRoceFrame(0x08, qp_a, 12, nullptr, payloadOf(2048)),
                Reason::Ok);

    // 12. Aligned atomic Fetch&Add inside the MR.
    const RethArgs atomic{main_base + 0x100, main_rkey, 8};
    runScenario(verifier, "aligned Atomic Fetch&Add",
                makeRoceFrame(0x14, qp_a, 20, &atomic, payloadOf(8)),
                Reason::Ok);

    // 13. PSN far outside the 256-slot window.
    runScenario(verifier, "PSN far ahead (injection)",
                makeRoceFrame(0x0A, qp_a, 999999, &legit, payloadOf(256)),
                Reason::PsnOutsideWindow);

    const Stats stats = verifier.getStats();
    std::printf("\nstats: frames=%llu allowed=%llu denied=%llu "
                "active_chains=%zu\n",
                static_cast<unsigned long long>(stats.frames_seen),
                static_cast<unsigned long long>(stats.allowed),
                static_cast<unsigned long long>(stats.denied),
                verifier.activeTransferCount());

    if (failures == 0) {
        std::printf("DEMO_RESULT=OK (%d scenarios matched expected verdicts)\n",
                    scenario_count);
        return 0;
    }
    std::printf("DEMO_RESULT=FAILED (%d/%d mismatches)\n", failures,
                scenario_count);
    return 1;
}
