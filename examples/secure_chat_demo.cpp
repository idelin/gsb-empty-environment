// End-to-end NFC-SEC SCH demo: two in-process endpoints run the full
// ACT -> VFY -> ENC -> TER machine over an in-memory relay and the attack
// scenarios from the test suite are shown being rejected.
//
// Build with CMake (NFCSEC_BUILD_EXAMPLES=ON) or directly:
//   clang++ -std=c++17 -Iinclude examples/secure_chat_demo.cpp src/*.cpp \
//       -o nfcsec_demo

#include <nfcsec/nfcsec.hpp>

#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace nfcsec;

namespace {

Bytes to_bytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

// Stand-in for a real ECDH provider: production firmware injects a callback
// backed by a secure element / HSM / platform ECDH. Here both endpoints agree
// on a deterministic shared secret and carry opaque public blobs in ACT.
struct DemoKex : IKeyExchange {
    explicit DemoKex(std::string label) : label_(std::move(label)) {}

    Bytes local_public() override {
        Bytes blob(8);
        for (std::size_t i = 0; i < blob.size(); ++i) {
            blob[i] = static_cast<std::uint8_t>(
                label_[i % label_.size()] + static_cast<char>(i));
        }
        return blob;
    }

    Bytes shared_secret(const Bytes& /*peer_public*/) override {
        return Bytes(32, 0x5A);  // Result of the injected ECDH operation
    }

private:
    std::string label_;
};

void log_frame(const char* direction, const Bytes& frame) {
    std::cout << "  " << direction << " [" << frame.size() << " B] "
              << bytes_to_hex(frame) << '\n';
}

}  // namespace

int main() {
    std::cout
        << "NFC-SEC (ECMA-385/386 profile, AES-128-GCM + HMAC-SHA-256)\n";

    DemoKex kex_alice("alice-kex");
    DemoKex kex_bob("bob-kex");

    SessionConfig alice_config;
    alice_config.role = Role::Initiator;
    alice_config.kex = kex_callbacks(kex_alice);
    alice_config.random = [](std::size_t length) {
        return Bytes(length, 0x11);
    };

    SessionConfig bob_config;
    bob_config.role = Role::Responder;
    bob_config.kex = kex_callbacks(kex_bob);
    bob_config.random = [](std::size_t length) {
        return Bytes(length, 0x22);
    };

    SecureChannel alice(alice_config);
    SecureChannel bob(bob_config);

    std::cout << "\n[1] Handshake (ACT -> VFY)\n";
    Bytes act_req = alice.start_activation();
    log_frame("A->B ACT_REQ", act_req);

    Bytes act_res = bob.handle_act_request(act_req);
    log_frame("B->A ACT_RES", act_res);

    Bytes vfy_req = alice.handle_act_response(act_res);
    log_frame("A->B VFY_REQ", vfy_req);

    Bytes vfy_res = bob.handle_vfy_request(vfy_req);
    log_frame("B->A VFY_RES", vfy_res);
    alice.handle_vfy_response(vfy_res);

    std::cout << "  states: alice=" << session_state_name(alice.state())
              << " bob=" << session_state_name(bob.state()) << '\n';

    std::cout << "\n[2] Encrypted data exchange (ENC)\n";
    const std::vector<std::string> messages = {
        "Hello, NFC-SEC secure channel!",
        "\xe4\xbd\xa0\xe5\xa5\xbd\xef\xbc\x8cNFC-SEC!"  // 你好，NFC-SEC！
    };
    for (const std::string& message : messages) {
        Bytes frame = alice.seal(to_bytes(message));
        log_frame("A->B ENC", frame);
        Bytes plaintext = bob.open(frame);
        std::cout << "  Bob decrypted: "
                  << std::string(plaintext.begin(), plaintext.end()) << '\n';
    }

    std::cout << "\n[3] Replay of an accepted ENC frame\n";
    Bytes replay_frame = alice.seal(to_bytes("replay probe"));
    Bytes replay_plain = bob.open(replay_frame);
    if (replay_plain != to_bytes("replay probe")) {
        std::cout << "  FAIL: legitimate frame decrypted incorrectly\n";
        return 1;
    }
    try {
        bob.open(replay_frame);
        std::cout << "  FAIL: replayed frame was accepted\n";
        return 1;
    } catch (const NfcSecError& error) {
        std::cout << "  blocked: " << error_code_name(error.code()) << '\n';
    }

    std::cout << "\n[4] PID downgrade to plaintext passthrough\n";
    {
        DemoKex kex_mallory("mallory-kex");
        SessionConfig mallory_config;
        mallory_config.role = Role::Initiator;
        mallory_config.kex = kex_callbacks(kex_mallory);
        mallory_config.random = [](std::size_t length) {
            return Bytes(length, 0x33);
        };
        SecureChannel mallory(mallory_config);
        mallory.start_activation();
        ActResponsePayload evil_response;
        evil_response.selected_pid = PID_PLAINTEXT_PASSTHROUGH;
        evil_response.challenge = Bytes(CHALLENGE_LEN, 0x07);
        evil_response.ephemeral_public = Bytes(8, 0x01);
        Bytes downgrade_res = encode_frame(
            SepService::Sch, SepMessage::ActRes, PID_NFC_SEC_01,
            encode_act_response(evil_response));
        try {
            mallory.handle_act_response(downgrade_res);
            std::cout << "  FAIL: plaintext PID was accepted\n";
            return 1;
        } catch (const NfcSecError& error) {
            std::cout << "  blocked: " << error_code_name(error.code()) << '\n';
        }
    }

    std::cout << "\n[5] Termination (TER) and residual injection\n";
    Bytes ter = alice.terminate(TER_REASON_NORMAL);
    log_frame("A->B TER", ter);
    bob.receive(ter);
    try {
        bob.receive(replay_frame);
        std::cout << "  FAIL: residual frame after TER was accepted\n";
        return 1;
    } catch (const NfcSecError& error) {
        std::cout << "  post-TER injection blocked: "
                  << error_code_name(error.code()) << '\n';
    }

    std::cout << "\nDemo completed successfully.\n";
    return 0;
}
