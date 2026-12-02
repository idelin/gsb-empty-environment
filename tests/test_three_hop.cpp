#include "zt_test.hpp"

#include "zmtp/context.hpp"
#include "zmtp/proxy.hpp"

#include <cstdlib>
#include <map>

using namespace zmtp;

namespace {

Bytes bigPayload(int index, std::size_t size, std::uint8_t salt) {
    Bytes payload(size);
    payload[0] = static_cast<Byte>((index >> 24) & 0xFF);
    payload[1] = static_cast<Byte>((index >> 16) & 0xFF);
    payload[2] = static_cast<Byte>((index >> 8) & 0xFF);
    payload[3] = static_cast<Byte>(index & 0xFF);
    for (std::size_t i = 4; i < size; ++i) {
        payload[i] = static_cast<Byte>((i * 31u + static_cast<unsigned>(index) * 7u + salt) & 0xFF);
    }
    return payload;
}

Message clientRequest(int index) {
    Message request;
    request.pushString("req-" + std::to_string(index));  // Correlation frame.
    switch (index % 3) {
        case 0:
            request.pushString("");  // Empty delimiter frame.
            request.pushString("payload-A-" + std::to_string(index));
            break;
        case 1:
            request.pushString("separator");
            request.pushString("");  // Empty frame in the middle.
            request.push(bigPayload(index, 280 + static_cast<std::size_t>((index % 40) * 13), 0x11));
            break;
        default:
            request.pushString("");
            request.pushString("f0-" + std::to_string(index));
            request.pushString("f1-" + std::to_string(index));
            request.pushString("f2-" + std::to_string(index));
            break;
    }
    return request;
}

Message clientReplySuffix(int index) {
    Message reply;
    reply.pushString("ack-" + std::to_string(index));
    switch (index % 3) {
        case 0:
            reply.pushString("");
            reply.pushString("reply-A-" + std::to_string(index));
            break;
        case 1:
            reply.pushString("reply-separator");
            reply.pushString("");
            reply.push(bigPayload(index, 320 + static_cast<std::size_t>((index % 30) * 17), 0x5A));
            break;
        default:
            reply.pushString("");
            reply.pushString("r0-" + std::to_string(index));
            reply.pushString("r1-" + std::to_string(index));
            reply.pushString("r2-" + std::to_string(index));
            break;
    }
    return reply;
}

int tokenIndex(const Bytes& frame, const std::string& prefix) {
    const std::string text = toString(frame);
    const std::size_t position = text.find(prefix);
    if (position == std::string::npos) return -1;
    return std::atoi(text.substr(position + prefix.size()).c_str());
}

Message prependFrames(std::initializer_list<const char*> routingIds,
                     const Message& suffix) {
    Message stacked;
    for (const char* id : routingIds) stacked.pushString(id);
    for (const Bytes& part : suffix.parts) stacked.push(part);
    return stacked;
}

std::vector<Message> decodeDataWire(const Bytes& wire) {
    std::vector<Message> groups;
    std::string error;
    MessageAssembler assembler(
        [&](Message message) { groups.push_back(std::move(message)); },
        [&](const std::string& text) { error = text; });
    assembler.feed(wire);
    ZT_CHECK(error.empty());
    return groups;
}

void assertGroupSequence(const std::vector<Message>& actual,
                         const std::vector<Message>& expected,
                         const char* label) {
    if (actual.size() != expected.size()) {
        std::fprintf(stderr, "  [%s] group count %zu != %zu\n", label,
                     actual.size(), expected.size());
        ZT_CHECK_EQ(actual.size(), expected.size());
        return;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (actual[i] != expected[i]) {
            std::fprintf(stderr, "  [%s] group %zu mismatch:\n    actual   %s\n    expected %s\n",
                         label, i, zt::describeMessage(actual[i]).c_str(),
                         zt::describeMessage(expected[i]).c_str());
            ZT_CHECK(actual[i] == expected[i]);
        }
    }
}

void runCascade(const ShardPolicy& shard1, const ShardPolicy& shard2,
                const ShardPolicy& shard3, int messageCount, const char* label) {
    std::printf("  runCascade(%s, N=%d)\n", label, messageCount);

    Context context;

    SocketOptions clientOptions;
    clientOptions.identity = "C";
    Socket& client = context.createSocket(SocketType::Dealer, clientOptions);

    SocketOptions routerOptions;
    routerOptions.hwm = 1024;
    Socket& front1 = context.createSocket(SocketType::Router, routerOptions);

    SocketOptions back1Options;
    back1Options.identity = "B1";
    Socket& back1 = context.createSocket(SocketType::Dealer, back1Options);

    Socket& front2 = context.createSocket(SocketType::Router, routerOptions);

    SocketOptions back2Options;
    back2Options.identity = "B2";
    Socket& back2 = context.createSocket(SocketType::Dealer, back2Options);

    Socket& server = context.createSocket(SocketType::Router, routerOptions);

    LinkOptions link1Options;
    link1Options.shard = shard1;
    LinkOptions link2Options;
    link2Options.shard = shard2;
    LinkOptions link3Options;
    link3Options.shard = shard3;

    const std::size_t link1Id = context.connect(client, front1, link1Options);
    const std::size_t link2Id = context.connect(back1, front2, link2Options);
    const std::size_t link3Id = context.connect(back2, server, link3Options);
    Link* link1 = context.link(link1Id);
    Link* link2 = context.link(link2Id);
    Link* link3 = context.link(link3Id);

    Proxy proxy1(front1, back1);
    Proxy proxy2(front2, back2);

    // Complete the ZMTP handshakes and ROUTER identity registration.
    for (int round = 0; round < 4; ++round) context.pump();
    ZT_CHECK_EQ(front1.peerCount(), 1u);
    ZT_CHECK_EQ(front2.peerCount(), 1u);
    ZT_CHECK_EQ(server.peerCount(), 1u);
    ZT_CHECK(toString(front1.routingIds()[0]) == "C");
    ZT_CHECK(toString(front2.routingIds()[0]) == "B1");
    ZT_CHECK(toString(server.routingIds()[0]) == "B2");

    // Client fires the full request batch.
    for (int i = 0; i < messageCount; ++i) {
        ZT_CHECK_EQ(client.send(clientRequest(i)), SendStatus::Ok);
    }

    std::map<int, Message> serverEnvelopes;
    std::map<int, Message> clientReplies;

    for (int iteration = 0;
         iteration < 4000 && static_cast<int>(clientReplies.size()) < messageCount;
         ++iteration) {
        context.pump();
        proxy1.pump();
        proxy2.pump();

        // Server application: inspect the nested envelope stack and answer by
        // keeping the three routing frames so the stack unwinds hop by hop.
        while (auto envelope = server.recv()) {
            const int index = tokenIndex((*envelope)[3], "req-");
            ZT_CHECK(index >= 0 && index < messageCount);
            serverEnvelopes[index] = *envelope;

            Message reply;
            reply.push((*envelope)[0]);  // B2 routing id (outermost).
            reply.push((*envelope)[1]);  // B1 routing id.
            reply.push((*envelope)[2]);  // C routing id (innermost).
            const Message suffix = clientReplySuffix(index);
            for (const Bytes& part : suffix.parts) reply.push(part);

            ZT_CHECK_EQ(server.send(std::move(reply)), SendStatus::Ok);
        }

        while (auto reply = client.recv()) {
            const int index = tokenIndex((*reply)[0], "ack-");
            ZT_CHECK(index >= 0 && index < messageCount);
            clientReplies[index] = std::move(*reply);
        }
    }

    ZT_CHECK_EQ(static_cast<int>(serverEnvelopes.size()), messageCount);
    ZT_CHECK_EQ(static_cast<int>(clientReplies.size()), messageCount);

    // Application-level envelope stack verification at every index.
    for (int i = 0; i < messageCount; ++i) {
        const auto envelopeIt = serverEnvelopes.find(i);
        const auto replyIt = clientReplies.find(i);
        ZT_CHECK(envelopeIt != serverEnvelopes.end());
        ZT_CHECK(replyIt != clientReplies.end());
        if (envelopeIt == serverEnvelopes.end() || replyIt == clientReplies.end()) continue;

        const Message expectedServerEnvelope =
            prependFrames({"B2", "B1", "C"}, clientRequest(i));
        ZT_CHECK(envelopeIt->second == expectedServerEnvelope);
        if (envelopeIt->second != expectedServerEnvelope) {
            std::fprintf(stderr, "  [%s] server envelope %d:\n    actual %s\n    expect %s\n",
                         label, i, zt::describeMessage(envelopeIt->second).c_str(),
                         zt::describeMessage(expectedServerEnvelope).c_str());
        }

        ZT_CHECK(replyIt->second == clientReplySuffix(i));
        if (replyIt->second != clientReplySuffix(i)) {
            std::fprintf(stderr, "  [%s] client reply %d mismatch:\n    actual %s\n    expect %s\n",
                         label, i, zt::describeMessage(replyIt->second).c_str(),
                         zt::describeMessage(clientReplySuffix(i)).c_str());
        }
    }

    // Wire-level stack verification: decode the exact ZMTP data bytes captured
    // on each of the three sharded links, in both directions.
    std::vector<Message> expectedL1Up;
    std::vector<Message> expectedL1Down;
    std::vector<Message> expectedL2Up;
    std::vector<Message> expectedL2Down;
    std::vector<Message> expectedL3Up;
    std::vector<Message> expectedL3Down;
    for (int i = 0; i < messageCount; ++i) {
        const Message request = clientRequest(i);
        const Message reply = clientReplySuffix(i);
        expectedL1Up.push_back(request);
        expectedL1Down.push_back(reply);
        expectedL2Up.push_back(prependFrames({"C"}, request));
        expectedL2Down.push_back(prependFrames({"C"}, reply));
        expectedL3Up.push_back(prependFrames({"B1", "C"}, request));
        expectedL3Down.push_back(prependFrames({"B1", "C"}, reply));
    }

    assertGroupSequence(decodeDataWire(link1->dataWireLog(0)), expectedL1Up,
                        (std::string(label) + " L1 C->F1").c_str());
    assertGroupSequence(decodeDataWire(link1->dataWireLog(1)), expectedL1Down,
                        (std::string(label) + " L1 F1->C").c_str());
    assertGroupSequence(decodeDataWire(link2->dataWireLog(0)), expectedL2Up,
                        (std::string(label) + " L2 B1->F2").c_str());
    assertGroupSequence(decodeDataWire(link2->dataWireLog(1)), expectedL2Down,
                        (std::string(label) + " L2 F2->B1").c_str());
    assertGroupSequence(decodeDataWire(link3->dataWireLog(0)), expectedL3Up,
                        (std::string(label) + " L3 B2->R").c_str());
    assertGroupSequence(decodeDataWire(link3->dataWireLog(1)), expectedL3Down,
                        (std::string(label) + " L3 R->B2").c_str());

    ZT_CHECK(context.lastError().empty());
}

}  // namespace

int main() {
    // Maximum fragmentation: every wire octet is its own chunk on every link.
    ShardPolicy byteShards;
    byteShards.seed = 0xB17E;
    byteShards.minChunk = 1;
    byteShards.maxChunk = 1;
    byteShards.randomize = true;
    runCascade(byteShards, byteShards, byteShards, 6, "byte-per-chunk");

    // Mixed adversarial random boundaries with long frames and empty parts.
    runCascade(ShardPolicy::adversarial(101, 5),
                ShardPolicy::adversarial(202, 8),
                ShardPolicy::adversarial(303, 3), 12, "random-shards");

    // Contiguous chunks baseline.
    runCascade(ShardPolicy::whole(), ShardPolicy::whole(),
               ShardPolicy::whole(), 8, "whole-chunks");

    std::printf("Three-hop cascade tests: %d checks, %d failures\n",
                zt::checkCount(), zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
