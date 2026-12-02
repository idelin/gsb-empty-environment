#include "zt_test.hpp"

#include "zmtp/context.hpp"
#include "zmtp/proxy.hpp"

#include <cstdlib>
#include <map>
#include <vector>

using namespace zmtp;

namespace {

ShardPolicy randomShards(Rng& rng) {
    ShardPolicy policy;
    policy.seed = rng.next();
    policy.randomize = true;
    policy.minChunk = 1;
    policy.maxChunk = rng.bounded(1, 24);
    return policy;
}

Message randomMessage(Rng& rng, int index) {
    Message message;
    message.pushString("req-" + std::to_string(index));
    const std::size_t extraParts = rng.bounded(0, 4);
    for (std::size_t part = 0; part < extraParts; ++part) {
        switch (rng.bounded(0, 2)) {
            case 0:
                message.push(Bytes{});  // Empty separator frame.
                break;
            case 1: {
                const std::size_t size = rng.bounded(1, 420);
                Bytes binary(size);
                for (Byte& value : binary) value = static_cast<Byte>(rng.next() & 0xFF);
                message.push(std::move(binary));
                break;
            }
            default:
                message.pushString("p-" + std::to_string(index) + "-" +
                                   std::to_string(part) + "-" +
                                   std::to_string(rng.next() % 100000));
                break;
        }
    }
    return message;
}

int tokenIndex(const Bytes& frame, const std::string& prefix) {
    const std::string text = toString(frame);
    const std::size_t position = text.find(prefix);
    if (position == std::string::npos) return -1;
    return std::atoi(text.substr(position + prefix.size()).c_str());
}

void stressRandomCascade(Rng& rng, int topologyIndex) {
    const int count = static_cast<int>(rng.bounded(1, 25));
    ShardPolicy s1 = randomShards(rng);
    ShardPolicy s2 = randomShards(rng);
    ShardPolicy s3 = randomShards(rng);

    Context context;
    SocketOptions clientOptions;
    clientOptions.identity = "C";
    Socket& client = context.createSocket(SocketType::Dealer, clientOptions);
    Socket& front1 = context.createSocket(SocketType::Router, SocketOptions{});
    SocketOptions back1Options;
    back1Options.identity = "B1";
    Socket& back1 = context.createSocket(SocketType::Dealer, back1Options);
    Socket& front2 = context.createSocket(SocketType::Router, SocketOptions{});
    SocketOptions back2Options;
    back2Options.identity = "B2";
    Socket& back2 = context.createSocket(SocketType::Dealer, back2Options);
    Socket& server = context.createSocket(SocketType::Router, SocketOptions{});

    LinkOptions o1; o1.shard = s1;
    LinkOptions o2; o2.shard = s2;
    LinkOptions o3; o3.shard = s3;
    context.connect(client, front1, o1);
    context.connect(back1, front2, o2);
    context.connect(back2, server, o3);

    Proxy proxy1(front1, back1);
    Proxy proxy2(front2, back2);
    for (int round = 0; round < 4; ++round) context.pump();

    std::vector<Message> requests(count);
    for (int i = 0; i < count; ++i) {
        requests[i] = randomMessage(rng, i);
        ZT_CHECK_EQ(client.send(requests[i]), SendStatus::Ok);
    }

    std::map<int, Message> replies;
    std::size_t serverEnvelopes = 0;
    for (int iteration = 0;
         iteration < 4000 && static_cast<int>(replies.size()) < count;
         ++iteration) {
        context.pump();
        proxy1.pump();
        proxy2.pump();

        while (auto envelope = server.recv()) {
            ++serverEnvelopes;
            const int index = tokenIndex((*envelope)[3], "req-");
            ZT_CHECK(index >= 0 && index < count);
            if (index < 0 || index >= count) continue;
            ZT_CHECK((*envelope)[0] == toBytes("B2"));
            ZT_CHECK((*envelope)[1] == toBytes("B1"));
            ZT_CHECK((*envelope)[2] == toBytes("C"));
            Message suffix;
            for (std::size_t j = 3; j < envelope->size(); ++j) {
                suffix.push((*envelope)[j]);
            }
            ZT_CHECK(suffix == requests[index]);

            Message reply;
            reply.push((*envelope)[0]);
            reply.push((*envelope)[1]);
            reply.push((*envelope)[2]);
            for (const Bytes& part : requests[index].parts) reply.push(part);
            ZT_CHECK_EQ(server.send(std::move(reply)), SendStatus::Ok);
        }

        while (auto reply = client.recv()) {
            const int index = tokenIndex((*reply)[0], "req-");
            if (index >= 0 && index < count) replies[index] = std::move(*reply);
        }
    }

    ZT_CHECK_EQ(static_cast<int>(serverEnvelopes), count);
    ZT_CHECK_EQ(static_cast<int>(replies.size()), count);
    for (int i = 0; i < count; ++i) {
        auto it = replies.find(i);
        ZT_CHECK(it != replies.end());
        if (it != replies.end()) ZT_CHECK(it->second == requests[i]);
    }
    ZT_CHECK(context.lastError().empty());
    std::printf("    cascade topology %d: N=%d shards=%zu/%zu/%zu ok\n",
                topologyIndex, count, s1.maxChunk, s2.maxChunk, s3.maxChunk);
}

void stressMultiPeerFanout(Rng& rng) {
    constexpr int peerCount = 6;
    constexpr int messagesPerPeer = 10;

    Context context;
    Socket& router = context.createSocket(SocketType::Router, SocketOptions{});
    std::vector<Socket*> dealers;
    std::vector<std::vector<Message>> expected(peerCount);

    for (int peer = 0; peer < peerCount; ++peer) {
        SocketOptions options;
        options.identity = "peer-" + std::to_string(peer);
        Socket& dealer = context.createSocket(SocketType::Dealer, options);
        LinkOptions linkOptions;
        linkOptions.shard = randomShards(rng);
        context.connect(dealer, router, linkOptions);
        dealers.push_back(&dealer);

        for (int message = 0; message < messagesPerPeer; ++message) {
            Message group = randomMessage(rng, peer * 100 + message);
            group.parts[0] = toBytes("tag-" + std::to_string(peer) + "-" +
                                     std::to_string(message));
            expected[peer].push_back(group);
            ZT_CHECK_EQ(dealer.send(group), SendStatus::Ok);
        }
    }
    for (int round = 0; round < 4; ++round) context.pump();
    ZT_CHECK_EQ(router.peerCount(), static_cast<std::size_t>(peerCount));

    std::vector<std::vector<Message>> received(peerCount);
    for (int iteration = 0; iteration < 4000; ++iteration) {
        context.pump();

        while (auto envelope = router.recv()) {
            const std::string rid = toString((*envelope)[0]);
            const int peer = std::atoi(rid.c_str() + 5);  // "peer-" prefix.
            ZT_CHECK(peer >= 0 && peer < peerCount);
            Message reply;
            reply.push((*envelope)[0]);
            for (std::size_t j = 1; j < envelope->size(); ++j) {
                reply.push((*envelope)[j]);
            }
            ZT_CHECK_EQ(router.send(std::move(reply)), SendStatus::Ok);
        }

        for (int peer = 0; peer < peerCount; ++peer) {
            while (auto message = dealers[peer]->recv()) {
                received[peer].push_back(std::move(*message));
            }
        }

        bool allDone = true;
        for (int peer = 0; peer < peerCount; ++peer) {
            if (received[peer].size() != static_cast<std::size_t>(messagesPerPeer)) {
                allDone = false;
            }
        }
        if (allDone) break;
    }

    for (int peer = 0; peer < peerCount; ++peer) {
        ZT_CHECK_EQ(received[peer].size(), expected[peer].size());
        for (std::size_t i = 0; i < std::min(received[peer].size(), expected[peer].size()); ++i) {
            ZT_CHECK(received[peer][i] == expected[peer][i]);
        }
    }
    ZT_CHECK(context.lastError().empty());
    std::printf("    multi-peer fanout: %d peers x %d messages ok\n",
                peerCount, messagesPerPeer);
}

void stressHwmParameters(Rng& rng) {
    const std::size_t hwms[] = {1, 2, 5, 10};
    for (std::size_t hwm : hwms) {
        Context context;
        SocketOptions routerOptions;
        routerOptions.hwm = hwm;
        Socket& router = context.createSocket(SocketType::Router, routerOptions);
        SocketOptions dealerOptions;
        dealerOptions.identity = "hwm-stress";
        Socket& dealer = context.createSocket(SocketType::Dealer, dealerOptions);
        LinkOptions linkOptions;
        linkOptions.shard = randomShards(rng);
        const std::size_t linkId = context.connect(router, dealer, linkOptions);
        Link* link = context.link(linkId);
        for (int round = 0; round < 3; ++round) context.pump();

        const std::size_t burst = hwm * 5 + 7;
        std::size_t accepted = 0;
        for (std::size_t i = 0; i < burst; ++i) {
            Message group;
            group.pushString("hwm-stress");
            group.pushString("payload-" + std::to_string(i));
            const SendStatus status = router.send(std::move(group));
            if (status == SendStatus::Ok) ++accepted;
            ZT_CHECK(status == (i < hwm ? SendStatus::Ok : SendStatus::HwmDrop));
        }
        ZT_CHECK_EQ(accepted, hwm);
        ZT_CHECK_EQ(router.hwmDroppedCount(), burst - hwm);
        ZT_CHECK_EQ(link->outboxSize(0), hwm);

        for (int round = 0; round < 4; ++round) context.pump();
        std::size_t delivered = 0;
        while (dealer.recv()) ++delivered;
        ZT_CHECK_EQ(delivered, hwm);

        Message recovery;
        recovery.pushString("hwm-stress");
        recovery.pushString("recovered");
        ZT_CHECK_EQ(router.send(std::move(recovery)), SendStatus::Ok);
        for (int round = 0; round < 4; ++round) context.pump();
        std::optional<Message> after = dealer.recv();
        ZT_CHECK(after.has_value());
        if (after) ZT_CHECK(toString((*after)[0]) == "recovered");
        ZT_CHECK(context.lastError().empty());
        std::printf("    HWM hwm=%zu burst=%zu accepted=%zu dropped=%zu ok\n",
                    hwm, burst, accepted, burst - hwm);
    }
}

}  // namespace

int main() {
    Rng rng(0x57A7E20261203ULL);
    std::printf("  stressRandomCascade\n");
    for (int topology = 0; topology < 12; ++topology) {
        stressRandomCascade(rng, topology);
    }
    std::printf("  stressMultiPeerFanout\n");
    stressMultiPeerFanout(rng);
    std::printf("  stressHwmParameters\n");
    stressHwmParameters(rng);
    std::printf("Stress tests: %d checks, %d failures\n", zt::checkCount(),
                zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
