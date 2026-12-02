#include "zt_test.hpp"

#include "zmtp/pipe.hpp"
#include "zmtp/session.hpp"

#include <algorithm>

using namespace zmtp;

namespace {

struct PeerHarness {
    BytePipe& pipe;
    ZmtpSession& session;
    int side;
    std::vector<SessionEvent> events;

    void deliverInbound() {
        pipe.deliver(side, [this](const Byte* data, std::size_t length) {
            session.feed(data, length);
        });
        SessionEvent event;
        while (session.popEvent(event)) events.push_back(std::move(event));
    }

    std::vector<Message> messages() const {
        std::vector<Message> result;
        for (const SessionEvent& event : events) {
            if (event.kind == SessionEventKind::Message) result.push_back(event.message);
        }
        return result;
    }

    std::vector<SessionEvent> errors() const {
        std::vector<SessionEvent> result;
        for (const SessionEvent& event : events) {
            if (event.kind == SessionEventKind::ProtocolError) result.push_back(event);
        }
        return result;
    }

    const SessionEvent* ready() const {
        for (const SessionEvent& event : events) {
            if (event.kind == SessionEventKind::PeerReady) return &event;
        }
        return nullptr;
    }

    void send(const Message& message) {
        Bytes wire = session.encodeMessage(message);
        pipe.write(side, wire);
    }
};

std::vector<Message> sampleMessages() {
    std::vector<Message> messages;

    Message m0;
    m0.pushString("");
    m0.pushString("first-request");
    messages.push_back(std::move(m0));

    Message m1;
    m1.pushString("header");
    m1.push(Bytes(512, 0x7E));
    m1.pushString("tail");
    messages.push_back(std::move(m1));

    Message m2;
    for (int i = 0; i < 6; ++i) m2.pushString("part-" + std::to_string(i));
    messages.push_back(std::move(m2));

    Message m3;
    m3.push(Bytes(1, 0x00));  // Single empty-ish? no: one zero byte body.
    messages.push_back(std::move(m3));

    Message m4;
    m4.push(Bytes{});  // Truly empty frame group.
    messages.push_back(std::move(m4));

    return messages;
}

void assertSameMessages(const std::vector<Message>& actual,
                        const std::vector<Message>& expected) {
    ZT_CHECK_EQ(actual.size(), expected.size());
    for (std::size_t i = 0; i < std::min(actual.size(), expected.size()); ++i) {
        ZT_CHECK_EQ(actual[i].size(), expected[i].size());
        for (std::size_t j = 0; j < std::min(actual[i].size(), expected[i].size()); ++j) {
            ZT_CHECK(actual[i][j] == expected[i][j]);
            if (actual[i][j] != expected[i][j]) {
                std::fprintf(stderr, "mismatch message %zu part %zu\n", i, j);
            }
        }
    }
}

}  // namespace

void runShardedExchange(ShardPolicy policy, const char* label) {
    std::printf("  runShardedExchange(%s)\n", label);

    BytePipe pipe(policy);
    ZmtpSession client("DEALER", "session-client");
    ZmtpSession server("ROUTER", "session-server");

    PeerHarness clientPeer{pipe, client, 0, {}};
    PeerHarness serverPeer{pipe, server, 1, {}};

    // Connect: both sides emit greeting + READY.
    pipe.write(0, client.initialBytes());
    pipe.write(1, server.initialBytes());

    for (int round = 0; round < 4; ++round) {
        clientPeer.deliverInbound();
        serverPeer.deliverInbound();
    }

    const SessionEvent* clientReady = clientPeer.ready();
    const SessionEvent* serverReady = serverPeer.ready();
    ZT_CHECK(clientReady != nullptr);
    ZT_CHECK(serverReady != nullptr);
    if (clientReady) {
        ZT_CHECK(clientReady->peerSocketType == "ROUTER");
        ZT_CHECK(clientReady->peerIdentity == "session-server");
    }
    if (serverReady) {
        ZT_CHECK(serverReady->peerSocketType == "DEALER");
        ZT_CHECK(serverReady->peerIdentity == "session-client");
    }
    ZT_CHECK(clientPeer.errors().empty());
    ZT_CHECK(serverPeer.errors().empty());

    const std::vector<Message> outgoing = sampleMessages();
    for (const Message& message : outgoing) clientPeer.send(message);
    for (const Message& message : outgoing) serverPeer.send(message);

    for (int round = 0; round < 6; ++round) {
        clientPeer.deliverInbound();
        serverPeer.deliverInbound();
    }

    ZT_CHECK(clientPeer.errors().empty());
    ZT_CHECK(serverPeer.errors().empty());
    assertSameMessages(serverPeer.messages(), outgoing);
    assertSameMessages(clientPeer.messages(), outgoing);
}

int main() {
    runShardedExchange(ShardPolicy::whole(), "whole-chunks");
    runShardedExchange(ShardPolicy::adversarial(0x1234, 1), "byte-at-a-time");
    runShardedExchange(ShardPolicy::adversarial(0xabcdef, 5), "random-1..5");
    runShardedExchange(ShardPolicy::adversarial(0x777, 37), "random-1..37");
    std::printf("Session/pipe tests: %d checks, %d failures\n", zt::checkCount(),
                zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
