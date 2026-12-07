// End-to-end scenario for the uwb_sts_guard component: a legitimate SP3
// ranging exchange followed by SP0 downgrade, replay, relay delay, ED/LC
// timing and cross-session prefix attacks.

#include "uwb_sts/uwb_sts.h"

#include <array>
#include <cstdio>
#include <string>

using namespace uwb_sts;

namespace {

Aes128Key keyFromHex(const char* hex) {
    std::vector<std::uint8_t> bytes = hexDecode(hex).value();
    Aes128Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = bytes[i];
    return key;
}

VUpper upperFromHex(const char* hex) {
    std::vector<std::uint8_t> bytes = hexDecode(hex).value();
    VUpper upper{};
    for (std::size_t i = 0; i < upper.size(); ++i) upper[i] = bytes[i];
    return upper;
}

void printVerdict(const char* title, const Verdict& verdict) {
    std::printf("  %-22s accepted=%d reason=%-26s", title,
                verdict.accepted ? 1 : 0, rejectReasonName(verdict.reason));
    if (verdict.accepted) {
        std::printf(" tof=%lld ns distance=%.3f m v_lower=%u",
                    static_cast<long long>(verdict.tof_ns),
                    verdict.distance_m, verdict.accepted_v_lower);
    }
    std::printf("\n      %s\n", verdict.message.c_str());
}

} // namespace

int main() {
    const Aes128Key session_key = keyFromHex("00112233445566778899aabbccddeeff");
    const VUpper v_upper = upperFromHex("aabbccddeeff001122334455");
    const VUpper other_upper = upperFromHex("112233445566778899aabbcc");
    constexpr const char* kPeer = "digital-key-A7";

    TimingPolicy policy;
    policy.max_tof_ns = 200;              // ~60 m anti-relay ceiling
    policy.sts_twr_consistency_ns = 8;
    policy.ed_lc_tolerance_ns = 16;

    RangingGuard guard(policy);
    guard.registerPeer(kPeer, session_key, v_upper, 0x00010000u);

    const StsFrameConfig sp3 = makeCanonicalConfig(StsMode::Sp3, {2, 1, 2});
    const StsFrameMaterial material = createStsFrame(session_key, v_upper, 1, sp3);

    RangingFrameInput frame;
    frame.peer_id = kPeer;
    frame.config = sp3;
    frame.v_upper = v_upper;
    frame.v_lower = 1;
    frame.sts_captured = material.sts;
    frame.frame_time_ns = 0;
    frame.arrival_ns = 2'500'000;
    frame.timestamps = {0, 10, 5010, 5020}; // ToF = 10 ns (~3.0 m)
    frame.has_sts_correlation_tof = true;
    frame.sts_correlation_tof_ns = 10;

    std::printf("uwb_sts_guard demo — IEEE 802.15.4z STS anti-relay adjudication\n\n");

    std::printf("[1] legitimate SP3 frame (5 STS blocks, 3 segments)\n");
    printVerdict("legitimate SP3", guard.verify(frame));

    std::printf("[2] SP0 downgrade attempt (high-security policy)\n");
    RangingFrameInput sp0_frame = frame;
    sp0_frame.config = makeCanonicalConfig(StsMode::Sp0, {});
    sp0_frame.v_lower = 2;
    sp0_frame.sts_captured.clear();
    printVerdict("SP0 downgrade", guard.verify(sp0_frame));

    std::printf("[3] replay of the already accepted frame\n");
    printVerdict("replay", guard.verify(frame));

    std::printf("[4] relay delay attack (ToF inflated to 400 ns ~ 120 m)\n");
    RangingFrameInput relay = frame;
    relay.v_lower = 2;
    relay.sts_captured = createStsFrame(session_key, v_upper, 2, sp3).sts;
    relay.timestamps = {0, 400, 5400, 5800};
    relay.sts_correlation_tof_ns = 400;
    printVerdict("relay delay", guard.verify(relay));

    std::printf("[5] ED/LC preamble early-detect anomaly (-37 ns)\n");
    RangingFrameInput edlc = frame;
    edlc.v_lower = 3;
    edlc.sts_captured = createStsFrame(session_key, v_upper, 3, sp3).sts;
    edlc.pulse.preamble_ed_residual_ns = -37;
    printVerdict("ED/LC anomaly", guard.verify(edlc));

    std::printf("[6] cross-session V_upper prefix mixing\n");
    RangingFrameInput prefix_mix = frame;
    prefix_mix.v_lower = 4;
    prefix_mix.v_upper = other_upper;
    printVerdict("prefix mix", guard.verify(prefix_mix));

    std::printf("[7] next legitimate frame with V_lower = 2 (attack rejects did not advance state)\n");
    RangingFrameInput next = frame;
    next.v_lower = 2;
    next.sts_captured = createStsFrame(session_key, v_upper, 2, sp3).sts;
    printVerdict("legitimate v_lower=2", guard.verify(next));

    std::printf("\nDone.\n");
    return 0;
}
