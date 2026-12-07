#include "eap_ikev2/engine.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace eap_ikev2;

namespace {

Bytes textBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

EngineConfig demoConfig(Role role, const std::string& local, const std::string& remote,
                        std::uint64_t seed) {
    EngineConfig config;
    config.role = role;
    config.localIdentity = textBytes(local);
    config.expectedRemoteIdentity = textBytes(remote);
    config.serverCredential = textBytes("demo-server-credential");
    config.peerCredential = textBytes("demo-peer-credential");
    config.fragmentChunkBytes = 64;
    config.randomSource = std::make_unique<DeterministicRandom>(seed);
    return config;
}

void printKeys(const SessionKeys& keys) {
    std::cout << "  MSK      (" << keys.msk.size() << " bytes): " << toHex(keys.msk) << '\n';
    std::cout << "  EMSK     (" << keys.emsk.size() << " bytes): " << toHex(keys.emsk) << '\n';
    std::cout << "  SessionID(" << keys.sessionId.size() << " bytes): " << keys.sessionIdHex << '\n';
}

} // namespace

int main() {
    try {
        EapIkeEngine server(demoConfig(Role::Server, "radius.example", "client.example", 0x1234));
        EapIkeEngine peer(demoConfig(Role::Peer, "client.example", "radius.example", 0x5678));

        std::vector<Bytes> toPeer = server.start().frames;
        std::vector<Bytes> toServer;
        SessionKeys serverKeys;
        SessionKeys peerKeys;
        bool peerCompleted = false;

        std::cout << "EAP-IKEv2 loopback demo (64-byte IKE fragments)\n";
        for (int step = 0; step < 500; ++step) {
            if (!toPeer.empty()) {
                Bytes frame = toPeer.front();
                toPeer.clear();
                std::cout << "peer <- server EAP frame " << frame.size() << " bytes, phase="
                          << phaseName(peer.phase()) << '\n';
                EngineOutput output = peer.handleFrame(frame);
                std::cout << "peer  -> server output phase=" << phaseName(output.phase)
                          << " frames=" << output.frames.size() << '\n';
                if (output.completed && output.keys.has_value()) {
                    peerKeys = *output.keys;
                    peerCompleted = true;
                    break;
                }
                toServer = std::move(output.frames);
            } else if (!toServer.empty()) {
                Bytes frame = toServer.front();
                toServer.clear();
                std::cout << "server <- peer EAP frame " << frame.size() << " bytes, phase="
                          << phaseName(server.phase()) << '\n';
                EngineOutput output = server.handleFrame(frame);
                std::cout << "server -> peer output phase=" << phaseName(output.phase)
                          << " frames=" << output.frames.size() << '\n';
                if (output.completed && output.keys.has_value()) serverKeys = *output.keys;
                toPeer = std::move(output.frames);
            } else {
                std::cerr << "loopback transport stalled\n";
                return 1;
            }
        }

        if (!peerCompleted) {
            std::cerr << "demo did not complete\n";
            return 1;
        }
        std::cout << "Authentication complete; derived keying material:\n";
        std::cout << "server:\n";
        printKeys(serverKeys);
        std::cout << "peer:\n";
        printKeys(peerKeys);
        std::cout << "MSK match: " << (serverKeys.msk == peerKeys.msk ? "yes" : "no") << '\n';
        return serverKeys.msk == peerKeys.msk ? 0 : 1;
    } catch (const EngineError& error) {
        std::cerr << "EAP-IKEv2 failure [" << errorCodeName(error.code()) << "]: " << error.what() << '\n';
        return 2;
    }
}
