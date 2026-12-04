// Shared helpers for the PANA engine unit tests.
#pragma once

#include "pana/endpoint.hpp"

#include <memory>

namespace panatest {

using namespace pana;

inline Bytes testMsk32() {
    return fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
}

struct LoopbackPair {
    std::unique_ptr<PanaEndpoint> client;
    std::unique_ptr<PanaEndpoint> agent;
    Bytes msk;
};

// Build a PaC/PAA pair with deterministic distinct RNG streams and the same
// provisioned MSK. Nonces/Session-Ids are therefore reproducible.
inline LoopbackPair makeLoopbackPair(std::uint8_t clientSeed = 0x10,
                                     std::uint8_t agentSeed = 0x40) {
    LoopbackPair pair;
    pair.msk = testMsk32();

    PanaConfig clientConfig;
    clientConfig.role = Role::Client;
    clientConfig.msk = pair.msk;
    clientConfig.keyId = 1;
    clientConfig.initialSequence = 1;
    clientConfig.rng = std::make_shared<DeterministicRandom>(clientSeed);

    PanaConfig agentConfig;
    agentConfig.role = Role::Agent;
    agentConfig.msk = pair.msk;
    agentConfig.keyId = 1;
    agentConfig.initialSequence = 1;
    agentConfig.rng = std::make_shared<DeterministicRandom>(agentSeed);
    agentConfig.agentInitialEap = Bytes{0x01, 0x01};

    pair.client = std::make_unique<PanaEndpoint>(clientConfig);
    pair.agent = std::make_unique<PanaEndpoint>(agentConfig);
    return pair;
}

// A trivial scripted EAP responder used by the loopback tests.
inline std::function<Bytes(const Bytes&)> scriptedEapResponder() {
    return [](const Bytes&) { return Bytes{0x02, 0x01, 0x00}; };
}

// Drive the PaC-initiated handshake up to (and including) the authenticated
// completion PAN(C). Returns the captured messages for further security tests.
struct HandshakeArtifacts {
    Bytes pci;
    Bytes parStart;
    Bytes panStart;
    Bytes parRound;
    Bytes panRound;
    Bytes parComplete;
    Bytes panComplete;
};

inline HandshakeArtifacts runHandshakeToCompletion(LoopbackPair& pair) {
    pair.client->setEapResponder(scriptedEapResponder());
    HandshakeArtifacts art;

    art.pci = pair.client->initiateClient();
    ReceiveResult r = pair.agent->receive(art.pci);
    if (!r.accepted) {
        throw std::runtime_error("agent rejected PCI: " + r.errorText);
    }
    art.parStart = r.reply;

    r = pair.client->receive(art.parStart);
    if (!r.accepted) {
        throw std::runtime_error("client rejected PAR(S): " + r.errorText);
    }
    art.panStart = r.reply;

    r = pair.agent->receive(art.panStart);
    if (!r.accepted) {
        throw std::runtime_error("agent rejected PAN(S): " + r.errorText);
    }

    art.parRound = pair.agent->sendAuthRound(Bytes{0x01, 0x02});
    r = pair.client->receive(art.parRound);
    if (!r.accepted) {
        throw std::runtime_error("client rejected PAR round: " + r.errorText);
    }
    art.panRound = r.reply;
    r = pair.agent->receive(art.panRound);
    if (!r.accepted) {
        throw std::runtime_error("agent rejected PAN round: " + r.errorText);
    }

    art.parComplete = pair.agent->sendCompletion(ResultCode::Success,
                                                 Bytes{0x04, 0x02}, 600);
    r = pair.client->receive(art.parComplete);
    if (!r.accepted) {
        throw std::runtime_error("client rejected PAR(C): " + r.errorText);
    }
    art.panComplete = r.reply;
    r = pair.agent->receive(art.panComplete);
    if (!r.accepted) {
        throw std::runtime_error("agent rejected PAN(C): " + r.errorText);
    }
    return art;
}

struct StagedStart {
    Bytes pci;
    Bytes parStart;
    Bytes panStart;
};

// Drive PCI -> PAR(S) -> PAN(S) so both endpoints hold PANA_AUTH_KEY and are
// in Authenticating. Used by the negative/security tests.
inline StagedStart stageKeyEstablished(LoopbackPair& pair) {
    pair.client->setEapResponder(scriptedEapResponder());
    StagedStart staged;
    staged.pci = pair.client->initiateClient();
    ReceiveResult ra = pair.agent->receive(staged.pci);
    if (!ra.accepted) {
        throw std::runtime_error("agent rejected PCI: " + ra.errorText);
    }
    staged.parStart = ra.reply;
    ReceiveResult rc = pair.client->receive(staged.parStart);
    if (!rc.accepted) {
        throw std::runtime_error("client rejected PAR(S): " + rc.errorText);
    }
    staged.panStart = rc.reply;
    ReceiveResult ra2 = pair.agent->receive(staged.panStart);
    if (!ra2.accepted) {
        throw std::runtime_error("agent rejected PAN(S): " + ra2.errorText);
    }
    return staged;
}

}  // namespace panatest
