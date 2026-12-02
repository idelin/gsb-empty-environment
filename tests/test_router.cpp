#include "zt_test.hpp"

#include "zmtp/context.hpp"

#include <map>
#include <set>

using namespace zmtp;

namespace {

void pumpRounds(Context& context, int rounds) {
    for (int i = 0; i < rounds; ++i) context.pump();
}

SocketOptions routerOptions(bool mandatory = false, bool handover = false,
                            std::size_t hwm = 1024) {
    SocketOptions options;
    options.routerMandatory = mandatory;
    options.routerHandover = handover;
    options.hwm = hwm;
    return options;
}

SocketOptions dealerOptions(std::string identity) {
    SocketOptions options;
    options.identity = std::move(identity);
    return options;
}

std::vector<Message> decodeWireGroups(const Bytes& wire) {
    std::vector<Message> groups;
    std::string error;
    MessageAssembler assembler(
        [&](Message message) { groups.push_back(std::move(message)); },
        [&](const std::string& text) { error = text; });
    assembler.feed(wire);
    ZT_CHECK(error.empty());
    return groups;
}

}  // namespace

void testRouterDealerEnvelopeShape() {
    std::printf("  testRouterDealerEnvelopeShape\n");
    Context context;
    Socket& router = context.createSocket(SocketType::Router, routerOptions());
    Socket& dealer = context.createSocket(SocketType::Dealer,
                                          dealerOptions("client-1"));
    const std::size_t linkId = context.connect(router, dealer);
    Link* link = context.link(linkId);
    pumpRounds(context, 3);

    ZT_CHECK_EQ(router.peerCount(), 1u);
    ZT_CHECK_EQ(router.routingIds().size(), 1u);
    ZT_CHECK(toString(router.routingIds()[0]) == "client-1");
    ZT_CHECK(link->open());

    Message request;
    request.pushString("");
    request.pushString("ping");
    ZT_CHECK_EQ(dealer.send(std::move(request)), SendStatus::Ok);
    pumpRounds(context, 2);

    std::optional<Message> envelope = router.recv();
    ZT_CHECK(envelope.has_value());
    ZT_CHECK_EQ(envelope->size(), 3u);
    ZT_CHECK(toString((*envelope)[0]) == "client-1");
    ZT_CHECK_EQ((*envelope)[1], Bytes{});
    ZT_CHECK(toString((*envelope)[2]) == "ping");
    ZT_CHECK(!router.hasMessage());

    Message reply;
    reply.push((*envelope)[0]);
    reply.pushString("");
    reply.pushString("pong");
    ZT_CHECK_EQ(router.send(std::move(reply)), SendStatus::Ok);
    pumpRounds(context, 2);

    std::optional<Message> got = dealer.recv();
    ZT_CHECK(got.has_value());
    ZT_CHECK_EQ(got->size(), 2u);
    ZT_CHECK_EQ((*got)[0], Bytes{});
    ZT_CHECK(toString((*got)[1]) == "pong");
}

void testMultiplePeersAndAutoIdentity() {
    std::printf("  testMultiplePeersAndAutoIdentity\n");
    Context context;
    Socket& router = context.createSocket(SocketType::Router, routerOptions());
    Socket& alice = context.createSocket(SocketType::Dealer, dealerOptions("alice"));
    Socket& bob = context.createSocket(SocketType::Dealer, dealerOptions("bob"));
    Socket& anonymous = context.createSocket(SocketType::Dealer, dealerOptions(""));

    context.connect(router, alice);
    context.connect(router, bob);
    context.connect(router, anonymous);
    pumpRounds(context, 3);

    ZT_CHECK_EQ(router.peerCount(), 3u);
    std::vector<Bytes> ids = router.routingIds();
    ZT_CHECK_EQ(ids.size(), 3u);
    std::set<std::string> idStrings;
    for (const Bytes& id : ids) idStrings.insert(toString(id));
    ZT_CHECK(idStrings.count("alice") == 1);
    ZT_CHECK(idStrings.count("bob") == 1);
    std::string autoId;
    for (const std::string& id : idStrings) {
        if (id.rfind("zmtp-rid-", 0) == 0) autoId = id;
    }
    ZT_CHECK(!autoId.empty());

    alice.send(Message::single("from-alice"));
    bob.send(Message::single("from-bob"));
    anonymous.send(Message::single("from-anon"));
    pumpRounds(context, 3);

    std::map<std::string, std::string> received;
    while (auto message = router.recv()) {
        ZT_CHECK(message->size() >= 2);
        received[toString((*message)[0])] = toString((*message)[1]);
    }
    ZT_CHECK(received["alice"] == "from-alice");
    ZT_CHECK(received["bob"] == "from-bob");
    ZT_CHECK(received[autoId] == "from-anon");

    for (const std::string& id : idStrings) {
        Message reply;
        reply.push(toBytes(id));
        reply.pushString("reply-to-" + id);
        ZT_CHECK_EQ(router.send(std::move(reply)), SendStatus::Ok);
    }
    pumpRounds(context, 3);

    std::optional<Message> aliceReply = alice.recv();
    ZT_CHECK(aliceReply.has_value());
    ZT_CHECK(toString((*aliceReply)[0]) == "reply-to-alice");
    std::optional<Message> bobReply = bob.recv();
    ZT_CHECK(bobReply.has_value());
    ZT_CHECK(toString((*bobReply)[0]) == "reply-to-bob");
    std::optional<Message> anonReply = anonymous.recv();
    ZT_CHECK(anonReply.has_value());
    ZT_CHECK(toString((*anonReply)[0]) == "reply-to-" + autoId);
}

void testMandatoryAndSilentUnreachable() {
    std::printf("  testMandatoryAndSilentUnreachable\n");

    {
        Context context;
        Socket& router = context.createSocket(SocketType::Router,
                                              routerOptions(true, false));
        pumpRounds(context, 1);
        Message message;
        message.pushString("ghost");
        message.pushString("payload");
        ZT_CHECK_EQ(router.send(std::move(message)), SendStatus::Unreachable);
        ZT_CHECK_EQ(router.mandatoryErrorCount(), 1u);
        ZT_CHECK_EQ(router.silentDiscardCount(), 0u);
        ZT_CHECK(!router.hasMessage());

        Message empty;
        ZT_CHECK_EQ(router.send(std::move(empty)), SendStatus::EmptyMessage);
    }

    {
        Context context;
        Socket& router = context.createSocket(SocketType::Router,
                                              routerOptions(false, false));
        pumpRounds(context, 1);
        Message message;
        message.pushString("ghost");
        message.pushString("payload");
        ZT_CHECK_EQ(router.send(std::move(message)), SendStatus::SilentDrop);
        ZT_CHECK_EQ(router.silentDiscardCount(), 1u);
        ZT_CHECK_EQ(router.mandatoryErrorCount(), 0u);
    }

    {
        Context context;
        Socket& dealer = context.createSocket(SocketType::Dealer, dealerOptions("lonely"));
        ZT_CHECK_EQ(dealer.send(Message::single("x")), SendStatus::NoLink);
    }
}

void testDuplicateIdentityRejectedByDefault() {
    std::printf("  testDuplicateIdentityRejectedByDefault\n");
    Context context;
    Socket& router = context.createSocket(SocketType::Router,
                                          routerOptions(false, false));
    Socket& first = context.createSocket(SocketType::Dealer, dealerOptions("dup"));
    Socket& second = context.createSocket(SocketType::Dealer, dealerOptions("dup"));
    const std::size_t link1 = context.connect(router, first);
    const std::size_t link2 = context.connect(router, second);
    Link* oldLink = context.link(link1);
    Link* newLink = context.link(link2);

    pumpRounds(context, 3);

    ZT_CHECK_EQ(router.peerCount(), 1u);
    ZT_CHECK_EQ(router.identityRejectCount(), 1u);
    ZT_CHECK(oldLink->open());
    ZT_CHECK(!newLink->open());
    ZT_CHECK(toString(router.routingIds()[0]) == "dup");

    Message toOld;
    toOld.pushString("dup");
    toOld.pushString("reaches-first");
    ZT_CHECK_EQ(router.send(std::move(toOld)), SendStatus::Ok);
    pumpRounds(context, 2);
    std::optional<Message> firstGot = first.recv();
    ZT_CHECK(firstGot.has_value());
    ZT_CHECK(toString((*firstGot)[0]) == "reaches-first");
    ZT_CHECK(!second.hasMessage());
    ZT_CHECK_EQ(second.send(Message::single("from-rejected")), SendStatus::NoLink);
}

void testRouterHandoverReplacesPeer() {
    std::printf("  testRouterHandoverReplacesPeer\n");
    Context context;
    Socket& router = context.createSocket(SocketType::Router,
                                        routerOptions(false, true));
    Socket& first = context.createSocket(SocketType::Dealer, dealerOptions("dup"));
    Socket& second = context.createSocket(SocketType::Dealer, dealerOptions("dup"));
    const std::size_t link1 = context.connect(router, first);
    const std::size_t link2 = context.connect(router, second);
    Link* oldLink = context.link(link1);
    Link* newLink = context.link(link2);

    pumpRounds(context, 3);

    ZT_CHECK_EQ(router.peerCount(), 1u);
    ZT_CHECK_EQ(router.handoverCount(), 1u);
    ZT_CHECK(!oldLink->open());
    ZT_CHECK(newLink->open());
    ZT_CHECK_EQ(router.routingIds().size(), 1u);
    ZT_CHECK(toString(router.routingIds()[0]) == "dup");

    Message toNew;
    toNew.pushString("dup");
    toNew.pushString("reaches-second");
    ZT_CHECK_EQ(router.send(std::move(toNew)), SendStatus::Ok);
    pumpRounds(context, 2);

    std::optional<Message> secondGot = second.recv();
    ZT_CHECK(secondGot.has_value());
    ZT_CHECK(toString((*secondGot)[0]) == "reaches-second");
    ZT_CHECK(!first.hasMessage());
    ZT_CHECK_EQ(first.send(Message::single("old-dead")), SendStatus::NoLink);

    // The replaced identity still routes to the current owner after recovery.
    Message again;
    again.pushString("dup");
    again.pushString("again");
    ZT_CHECK_EQ(router.send(std::move(again)), SendStatus::Ok);
    pumpRounds(context, 2);
    std::optional<Message> secondAgain = second.recv();
    ZT_CHECK(secondAgain.has_value());
    ZT_CHECK(toString((*secondAgain)[0]) == "again");
}

void testHwmDropsWholeGroupsAtomically() {
    std::printf("  testHwmDropsWholeGroupsAtomically\n");
    Context context;
    Socket& router = context.createSocket(SocketType::Router,
                                          routerOptions(false, false, 3));
    Socket& dealer = context.createSocket(SocketType::Dealer, dealerOptions("hwm-peer"));
    LinkOptions linkOptions;
    linkOptions.shard = ShardPolicy::adversarial(0xC0FFEE, 4);
    const std::size_t linkId = context.connect(router, dealer, linkOptions);
    Link* link = context.link(linkId);

    // Complete handshake and register the routing id, but keep the link idle.
    pumpRounds(context, 2);
    ZT_CHECK_EQ(router.peerCount(), 1u);
    ZT_CHECK_EQ(link->outboxSize(0), 0u);  // router is socket side 0.

    constexpr std::size_t total = 20;
    std::size_t accepted = 0;
    for (std::size_t i = 0; i < total; ++i) {
        Message group;
        group.pushString("hwm-peer");  // Routing-id frame (stripped by ROUTER).
        for (std::size_t part = 0; part < 4; ++part) {
            Bytes body(64);
            for (std::size_t k = 0; k < body.size(); ++k) {
                body[k] = static_cast<Byte>((i * 31 + part * 7 + k) & 0xFF);
            }
            group.push(std::move(body));
            group.pushString("tag-" + std::to_string(i) + "-" +
                             std::to_string(part));
        }
        const SendStatus status = router.send(std::move(group));
        if (status == SendStatus::Ok) ++accepted;
        ZT_CHECK(status == (i < 3 ? SendStatus::Ok : SendStatus::HwmDrop));
    }
    ZT_CHECK_EQ(accepted, 3u);
    ZT_CHECK_EQ(router.hwmDroppedCount(), total - 3);
    ZT_CHECK_EQ(link->outboxSize(0), 3u);

    // Nothing was encoded yet: the data wire log must be empty.
    ZT_CHECK(link->dataWireLog(0).empty());

    // Drain the reactor: the three accepted whole groups cross the sharded
    // byte stream and arrive intact.
    pumpRounds(context, 3);

    std::vector<Message> received;
    while (auto message = dealer.recv()) received.push_back(std::move(*message));
    ZT_CHECK_EQ(received.size(), 3u);
    for (std::size_t i = 0; i < received.size(); ++i) {
        // Four binary parts + four tag parts = 8 body frames after rid strip.
        ZT_CHECK_EQ(received[i].size(), 8u);
        for (std::size_t part = 0; part < 4; ++part) {
            const Bytes& binary = received[i][part * 2];
            ZT_CHECK_EQ(binary.size(), 64u);
            ZT_CHECK(toString(received[i][part * 2 + 1]) ==
                     "tag-" + std::to_string(i) + "-" + std::to_string(part));
        }
    }

    // The exact wire bytes decode into exactly the three accepted groups and
    // nothing from the dropped overflow (no residual frames).
    const std::vector<Message> wireGroups = decodeWireGroups(link->dataWireLog(0));
    ZT_CHECK_EQ(wireGroups.size(), 3u);
    for (std::size_t i = 0; i < wireGroups.size(); ++i) {
        ZT_CHECK_EQ(wireGroups[i].size(), 8u);
        ZT_CHECK(wireGroups[i] == received[i]);
    }

    // Queue has drained: a new group is accepted and delivered, proving
    // backpressure recovery without any leftover partial state.
    Message after;
    after.pushString("hwm-peer");
    after.pushString("after-drain");
    ZT_CHECK_EQ(router.send(std::move(after)), SendStatus::Ok);
    pumpRounds(context, 3);
    std::optional<Message> recovery = dealer.recv();
    ZT_CHECK(recovery.has_value());
    ZT_CHECK_EQ(recovery->size(), 1u);
    ZT_CHECK(toString((*recovery)[0]) == "after-drain");
}

int main() {
    testRouterDealerEnvelopeShape();
    testMultiplePeersAndAutoIdentity();
    testMandatoryAndSilentUnreachable();
    testDuplicateIdentityRejectedByDefault();
    testRouterHandoverReplacesPeer();
    testHwmDropsWholeGroupsAtomically();
    std::printf("Router/Dealer tests: %d checks, %d failures\n", zt::checkCount(),
                zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
