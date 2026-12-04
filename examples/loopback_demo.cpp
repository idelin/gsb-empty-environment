// Self-contained loopback demo: drives a complete PaC <-> PAA PANA session
// through PCI, PAR/PAN (start + EAP round + complete), PNR/PNA ping and
// re-authentication, and PTR/PTN termination using only the engine API.
#include "pana/endpoint.hpp"

#include <cstdlib>
#include <iostream>

using namespace pana;

namespace {

void printMessage(const char* direction, const Bytes& wire) {
    const PanaMessage msg = decodeMessage(wire);
    const FlagView f = msg.flagView();
    std::cout << "  " << direction << " " << messageTypeName(msg.type)
              << " len=" << wire.size() << " sid=" << msg.sessionId
              << " seq=" << msg.sequence << " flags=[";
    if (f.request) std::cout << 'R';
    if (f.start) std::cout << 'S';
    if (f.complete) std::cout << 'C';
    if (f.reauth) std::cout << 'A';
    if (f.ping) std::cout << 'P';
    if (f.ipReconfig) std::cout << 'I';
    std::cout << "] avps=" << msg.avps.size()
              << (msg.hasAuth() ? " AUTH=yes" : " AUTH=no") << '\n';
}

ReceiveResult check(ReceiveResult result, const std::string& what) {
    if (!result.accepted) {
        std::cerr << "FAIL at " << what << ": " << pana::errorText(result.error)
                  << " - " << result.errorText << '\n';
        std::exit(1);
    }
    return result;
}

}  // namespace

int main() {
    const Bytes msk = fromHex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");

    PanaConfig clientConfig;
    clientConfig.role = Role::Client;
    clientConfig.msk = msk;
    clientConfig.rng = std::make_shared<DeterministicRandom>(0x10);

    PanaConfig agentConfig;
    agentConfig.role = Role::Agent;
    agentConfig.msk = msk;
    agentConfig.rng = std::make_shared<DeterministicRandom>(0x40);
    agentConfig.agentInitialEap = Bytes{0x01, 0x01};  // simulated EAP-Request/Identity

    PanaEndpoint client(clientConfig);
    PanaEndpoint agent(agentConfig);
    client.setEapResponder([](const Bytes&) { return Bytes{0x02, 0x01, 0x00}; });

    std::cout << "PANA RFC 5191 engine loopback demo (HMAC-SHA-256 profile)\n";

    const Bytes pci = client.initiateClient();
    printMessage("PaC->PAA", pci);
    ReceiveResult r = check(agent.receive(pci), "agent PCI");
    printMessage("PAA->PaC", r.reply);

    r = check(client.receive(r.reply), "client PAR(S)");
    printMessage("PaC->PAA", r.reply);
    check(agent.receive(r.reply), "agent PAN(S)");

    const Bytes parRound = agent.sendAuthRound(Bytes{0x01, 0x02});
    printMessage("PAA->PaC", parRound);
    r = check(client.receive(parRound), "client PAR round");
    printMessage("PaC->PAA", r.reply);
    check(agent.receive(r.reply), "agent PAN round");

    const Bytes parC = agent.sendCompletion(ResultCode::Success,
                                            Bytes{0x04, 0x02}, 600);
    printMessage("PAA->PaC", parC);
    r = check(client.receive(parC), "client PAR(C)");
    printMessage("PaC->PAA", r.reply);
    check(agent.receive(r.reply), "agent PAN(C)");

    if (!client.established() || !agent.established()) {
        std::cerr << "session did not reach Established\n";
        return 1;
    }
    std::cout << "Session established: sid=" << client.sessionId()
              << " PANA_AUTH_KEY=" << toHex(client.authKey()) << '\n';

    const Bytes ping = client.sendPing();
    printMessage("PaC->PAA", ping);
    r = check(agent.receive(ping), "agent PNR(P)");
    printMessage("PAA->PaC", r.reply);
    check(client.receive(r.reply), "client PNA(P)");

    const Bytes reauth = client.sendReauthNotify();
    printMessage("PaC->PAA", reauth);
    r = check(agent.receive(reauth), "agent PNR(A)");
    printMessage("PAA->PaC", r.reply);
    check(client.receive(r.reply), "client PNA(A)");

    const Bytes ptr = client.sendTermination(TerminationCause::Logout);
    printMessage("PaC->PAA", ptr);
    r = check(agent.receive(ptr), "agent PTR");
    printMessage("PAA->PaC", r.reply);
    check(client.receive(r.reply), "client PTN");

    if (client.state() != FsmState::Terminated ||
        agent.state() != FsmState::Terminated) {
        std::cerr << "session did not reach Terminated\n";
        return 1;
    }

    const bool transcriptMatch =
        client.transcript().verifyChain() && agent.transcript().verifyChain() &&
        constantTimeEqual(client.transcript().chainHash(),
                          agent.transcript().chainHash());
    std::cout << "Transcript messages: client=" << client.transcript().size()
              << " agent=" << agent.transcript().size() << '\n';
    std::cout << "Transcript chain hash: " << toHex(client.transcript().chainHash())
              << (transcriptMatch ? " (match, verified)\n" : " (MISMATCH)\n");

    if (!transcriptMatch) {
        return 1;
    }
    std::cout << "DEMO OK: PCI/PAR-PAN/PTR-PTN/PNR-PNA state machine, AUTH and "
                 "transcript verification all passed.\n";
    return 0;
}
