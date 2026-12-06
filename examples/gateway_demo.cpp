// Embedding example: a transport session layer feeds complete SimulCrypt
// frames into SecureGateway and relays the produced response frames.
//
// Build with the project (target simcrypt_demo) or compile directly:
//   clang++ -std=c++17 -Iinclude examples/gateway_demo.cpp \
//       src/sha256.cpp src/hmac.cpp src/protocol.cpp src/gateway.cpp -o demo

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "simcrypt/gateway.hpp"

using namespace simcrypt;

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& description) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL",
                description.c_str());
    if (!condition) {
        ++g_failures;
    }
}

Bytes demoKey() {
    const char* key = "gateway-demo-shared-hmac-key-0123456789ab";
    const std::uint8_t* begin = reinterpret_cast<const std::uint8_t*>(key);
    return Bytes(begin, begin + std::strlen(key));
}

Bytes demoCw(std::uint8_t seed) {
    return Bytes{seed,
                 static_cast<std::uint8_t>(seed + 1),
                 static_cast<std::uint8_t>(seed + 2),
                 static_cast<std::uint8_t>(seed + 3),
                 static_cast<std::uint8_t>(seed + 4),
                 static_cast<std::uint8_t>(seed + 5),
                 static_cast<std::uint8_t>(seed + 6),
                 static_cast<std::uint8_t>(seed + 7)};
}

}  // namespace

int main() {
    const Bytes key = demoKey();
    GatewayConfig config;
    config.hmac_key = key;
    config.cp_window = 8;
    SecureGateway gateway(config);

    const std::uint16_t channel_id = 0x0001;
    const std::uint16_t stream_id = 0x0002;
    const Bytes access_criteria = Bytes{0xC9, 0x72, 0xBF, 0xD7, 0x70, 0x1E};

    std::printf("SimulCrypt secure gateway demo\n");

    // 1) Channel setup (peer -> gateway); gateway answers signed response.
    std::printf("[1] channel_setup\n");
    GatewayResult channel_result = gateway.process(
        buildChannelSetupFrame(channel_id, 0x0001, key, true));
    expect(channel_result.accepted(), "channel_setup accepted");
    expect(!channel_result.response_frame.empty(),
           "channel_setup_response produced for the session layer");

    ParsedMessage response;
    FrameError frame_error = FrameError::None;
    expect(parseFrame(channel_result.response_frame, response, frame_error),
           "response frame is canonical");
    expect(response.type ==
               static_cast<std::uint16_t>(MessageType::ChannelSetupResponse) &&
           verifyAuthentication(response, key) == AuthStatus::Ok,
           "response is type channel_setup_response and authenticated");

    // 2) Stream setup attached to the channel.
    std::printf("[2] stream_setup\n");
    GatewayResult stream_result = gateway.process(
        buildStreamSetupFrame(channel_id, stream_id, 1, key, true));
    expect(stream_result.accepted(), "stream_setup accepted on channel");
    expect(gateway.hasStream(channel_id, stream_id),
           "stream context registered under channel");

    // 3) First authenticated CW_provision lands at the wrap edge CP=0xFFFE.
    std::printf("[3] CW_provision CP=0xFFFE (first CP on the stream)\n");
    std::vector<CwCombination> first_cw{{0xFFFE, demoCw(0x4E)}};
    GatewayResult cw_result = gateway.process(buildCwProvisionFrame(
        channel_id, stream_id, 0xFFFE, access_criteria, 1, first_cw, key,
        true));
    expect(cw_result.accepted(), "CW_provision CP=0xFFFE accepted");
    expect(cw_result.cw_deliveries.size() == 1 &&
           cw_result.cw_deliveries[0].cw->size() == 8,
           "validated 8-byte CW delivered to the scrambler session");
    std::shared_ptr<SecureBuffer> cw_lease = cw_result.cw_deliveries[0].cw;

    // 4) Modular wrap 0xFFFF -> 0x0000 -> 0x0001 stays inside the window.
    std::printf("[4] CP wrap sequence\n");
    for (std::uint16_t cp : {std::uint16_t(0xFFFF), std::uint16_t(0x0000),
                             std::uint16_t(0x0001)}) {
        std::vector<CwCombination> combo{{cp, demoCw(static_cast<std::uint8_t>(cp))}};
        GatewayResult result = gateway.process(buildCwProvisionFrame(
            channel_id, stream_id, cp, access_criteria, 1, combo, key, true));
        expect(result.accepted(),
               "wrap CP " + std::to_string(cp) + " accepted");
    }

    // 5) Replay of an old cycle is blocked.
    std::printf("[5] replay CP=0x0000\n");
    std::vector<CwCombination> replay_combo{{0x0000, demoCw(0x4E)}};
    GatewayResult replay = gateway.process(buildCwProvisionFrame(
        channel_id, stream_id, 0x0000, access_criteria, 1, replay_combo, key,
        true));
    expect(!replay.accepted() &&
               replay.reason == RejectReason::CpDuplicate,
           "replayed CP_number blocked as duplicate");

    // 6) A tampered frame fails HMAC and does not move the CP window.
    std::printf("[6] tampered CW_provision\n");
    Bytes tampered = buildCwProvisionFrame(
        channel_id, stream_id, 0x0002, access_criteria, 1,
        {{0x0002, demoCw(0xAB)}}, key, true);
    tampered[tampered.size() - 37] ^= 0xFF;
    GatewayResult tamper_result = gateway.process(tampered);
    expect(!tamper_result.accepted() &&
               tamper_result.reason == RejectReason::AuthMismatch,
           "tampered frame rejected by constant-time HMAC check");
    std::uint16_t last_cp = 0;
    expect(gateway.lastAcceptedCp(channel_id, stream_id, last_cp) &&
               last_cp == 0x0001,
           "CP window unchanged after authentication failure");

    // 7) Channel close cascades: streams destroyed and CW memory zeroed.
    std::printf("[7] channel_close cascade\n");
    GatewayResult close_result =
        gateway.process(buildChannelCloseFrame(channel_id, key, true));
    expect(close_result.accepted(), "channel_close accepted");
    expect(!gateway.hasChannel(channel_id) &&
               gateway.streamCount(channel_id) == 0,
           "all stream contexts cascaded and destroyed");
    expect(cw_lease->allZero(),
           "retained CW memory zeroed on channel teardown");

    GatewayResult late_cw = gateway.process(buildCwProvisionFrame(
        channel_id, stream_id, 0x0003, access_criteria, 1,
        {{0x0003, demoCw(0x01)}}, key, true));
    expect(!late_cw.accepted() &&
               late_cw.reason == RejectReason::ChannelClosed,
           "CW_provision after channel close rejected");

    std::printf("\nDemo finished with %d failure(s).\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
