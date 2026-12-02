// Minimal end-to-end demonstration of the ZMTP 3.1 codec + ROUTER/DEALER
// multi-hop envelope stack over sharded in-memory byte streams.

#include "zmtp/context.hpp"
#include "zmtp/proxy.hpp"

#include <cstdio>

using namespace zmtp;

static std::string text(const Bytes& part) {
    return std::string(reinterpret_cast<const char*>(part.data()), part.size());
}

int main() {
    Context context;

    SocketOptions clientOptions;
    clientOptions.identity = "client-7";
    Socket& client = context.createSocket(SocketType::Dealer, clientOptions);

    Socket& router1Front = context.createSocket(SocketType::Router, SocketOptions{});

    SocketOptions proxy1BackOptions;
    proxy1BackOptions.identity = "proxy1-back";
    Socket& proxy1Back = context.createSocket(SocketType::Dealer, proxy1BackOptions);

    Socket& router2Front = context.createSocket(SocketType::Router, SocketOptions{});

    SocketOptions proxy2BackOptions;
    proxy2BackOptions.identity = "proxy2-back";
    Socket& proxy2Back = context.createSocket(SocketType::Dealer, proxy2BackOptions);

    Socket& server = context.createSocket(SocketType::Router, SocketOptions{});

    LinkOptions sharded;
    sharded.shard = ShardPolicy::adversarial(42, 5);
    context.connect(client, router1Front, sharded);
    context.connect(proxy1Back, router2Front, sharded);
    context.connect(proxy2Back, server, sharded);

    Proxy proxy1(router1Front, proxy1Back);
    Proxy proxy2(router2Front, proxy2Back);

    for (int i = 0; i < 4; ++i) context.pump();

    Message request;
    request.pushString("");
    request.pushString("hello over three hops");
    client.send(std::move(request));

    Message serverEnvelope;
    for (int iteration = 0; iteration < 200; ++iteration) {
        context.pump();
        proxy1.pump();
        proxy2.pump();

        if (auto envelope = server.recv()) {
            serverEnvelope = std::move(*envelope);
            break;
        }
    }

    std::printf("Server received nested envelope (%zu frames):\n",
                serverEnvelope.size());
    for (std::size_t i = 0; i < serverEnvelope.size(); ++i) {
        std::printf("  [%zu] %s\n", i, text(serverEnvelope[i]).c_str());
    }

    Message reply;
    reply.push(serverEnvelope[0]);
    reply.push(serverEnvelope[1]);
    reply.push(serverEnvelope[2]);
    reply.pushString("");
    reply.pushString("reply along the original path");
    server.send(std::move(reply));

    for (int iteration = 0; iteration < 200; ++iteration) {
        context.pump();
        proxy1.pump();
        proxy2.pump();
        if (auto response = client.recv()) {
            std::printf("Client received (%zu frames):\n", response->size());
            for (std::size_t i = 0; i < response->size(); ++i) {
                std::printf("  [%zu] %s\n", i, text((*response)[i]).c_str());
            }
            break;
        }
    }

    return 0;
}
