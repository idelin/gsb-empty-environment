#include "zmtp/context.hpp"

#include <cstdio>
#include <utility>

namespace zmtp {

Link::Link(Context* context, std::size_t id, Socket* a, Socket* b,
           const LinkOptions& options)
    : context_(context),
      id_(id),
      sockets_{a, b},
      pipe_(options.shard),
      sessions_{
          std::make_unique<ZmtpSession>(
              a->type() == SocketType::Router ? "ROUTER" : "DEALER",
              a->options().identity, options.maxFrameBytes),
          std::make_unique<ZmtpSession>(
              b->type() == SocketType::Router ? "ROUTER" : "DEALER",
              b->options().identity, options.maxFrameBytes)} {
    // Both peers announce greeting + READY immediately.
    Bytes initial0 = sessions_[0]->initialBytes();
    wireLog_[0].insert(wireLog_[0].end(), initial0.begin(), initial0.end());
    pipe_.write(0, initial0);

    Bytes initial1 = sessions_[1]->initialBytes();
    wireLog_[1].insert(wireLog_[1].end(), initial1.begin(), initial1.end());
    pipe_.write(1, initial1);
}

int Link::sideOf(const Socket* socket) const {
    if (sockets_[0] == socket) return 0;
    if (sockets_[1] == socket) return 1;
    return -1;
}

void Link::close() {
    if (!open_) return;
    open_ = false;
    pipe_.closeAll();
    outbox_[0].clear();
    outbox_[1].clear();
}

bool Link::enqueue(int side, Message message, std::size_t hwm) {
    if ((side != 0 && side != 1) || !open_) return false;
    if (outbox_[side].size() >= hwm) return false;
    outbox_[side].push_back(std::move(message));
    return true;
}

void Link::pump() {
    if (!open_) return;
    for (int side = 0; side < 2; ++side) {
        pipe_.deliver(side, [this, side](const Byte* data, std::size_t length) {
            sessions_[side]->feed(data, length);
        });

        SessionEvent event;
        while (sessions_[side]->popEvent(event)) {
            handleEvent(side, event);
        }

        flushOutbox(side);
    }
}

void Link::flushOutbox(int side) {
    ZmtpSession& session = *sessions_[side];
    while (!outbox_[side].empty()) {
        // ZMTP NULL peers may only send data after both READY exchanges.
        if (!session.inboundHandshakeComplete()) break;
        Message message = std::move(outbox_[side].front());
        outbox_[side].pop_front();
        Bytes wire = session.encodeMessage(message);
        wireLog_[side].insert(wireLog_[side].end(), wire.begin(), wire.end());
        dataWireLog_[side].insert(dataWireLog_[side].end(), wire.begin(), wire.end());
        pipe_.write(side, wire);
    }
}

void Link::handleEvent(int side, const SessionEvent& event) {
    context_->handleLinkEvent(*this, side, event);
}

Context::Context() : idRng_(0x5eed1234ULL) {}

Context::~Context() = default;

Socket& Context::createSocket(SocketType type, SocketOptions options) {
    auto socket = std::make_unique<Socket>(*this, type, std::move(options));
    Socket* raw = socket.get();
    sockets_.push_back(std::move(socket));
    return *raw;
}

std::size_t Context::connect(Socket& a, Socket& b, LinkOptions options) {
    const std::size_t id = links_.size() + 1;
    std::unique_ptr<Link> link(new Link(this, id, &a, &b, options));
    Link* raw = link.get();
    links_.push_back(std::move(link));
    a.attachLink(raw);
    b.attachLink(raw);
    return id;
}

Link* Context::link(std::size_t id) const {
    for (const auto& link : links_) {
        if (link->id() == id) return link.get();
    }
    return nullptr;
}

void Context::pump() {
    for (const auto& link : links_) {
        if (link->open()) link->pump();
    }
}

std::size_t Context::pumpUntilIdle(std::size_t maxRounds) {
    for (std::size_t round = 0; round < maxRounds; ++round) {
        pump();
        bool pending = false;
        for (const auto& link : links_) {
            if (!link->open()) continue;
            if (link->outboxSize(0) != 0 || link->outboxSize(1) != 0) {
                pending = true;
            }
            if (link->pipe_.queuedChunks(0) != 0 || link->pipe_.queuedChunks(1) != 0) {
                pending = true;
            }
        }
        if (!pending) return round + 1;
    }
    return maxRounds;
}

std::string Context::generateRoutingId() {
    ++routingIdCounter_;
    const std::uint64_t randomPart = nextRandom();
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "zmtp-rid-%llu-%016llx",
                   static_cast<unsigned long long>(routingIdCounter_),
                   static_cast<unsigned long long>(randomPart));
    return buffer;
}

std::uint64_t Context::nextRandom() {
    return idRng_.next();
}

void Context::handleLinkEvent(Link& link, int side, const SessionEvent& event) {
    Socket& socket = link.socket(side);

    switch (event.kind) {
        case SessionEventKind::PeerReady: {
            if (socket.type() != SocketType::Router) {
                link.peerRoutingId_[side] = event.peerIdentity;
                return;
            }

            Bytes routingId = toBytes(event.peerIdentity);
            if (routingId.empty()) {
                routingId = toBytes(generateRoutingId());
            }

            auto& peers = socket.routerPeers_;
            auto existing = peers.find(routingId);
            if (existing != peers.end() && existing->second.link != &link) {
                if (socket.options().routerHandover) {
                    // ROUTER_HANDOVER=1: new connection takes the identity and
                    // the previous owner is disconnected.
                    Link* oldLink = existing->second.link;
                    if (oldLink != nullptr) oldLink->close();
                    peers.erase(existing);
                    ++socket.handoverCount_;
                } else {
                    // Default: reject the duplicate-identity connection.
                    link.close();
                    ++socket.identityRejectCount_;
                    return;
                }
            } else if (existing != peers.end()) {
                link.peerRoutingId_[side] = toString(routingId);
                return;
            }

            peers.emplace(routingId, Socket::RouterPeer{&link, side, routingId});
            link.peerRoutingId_[side] = toString(routingId);
            return;
        }

        case SessionEventKind::Message: {
            if (socket.type() == SocketType::Router) {
                const std::string& routingId = link.peerRoutingId_[side];
                if (routingId.empty()) {
                    // Connection was rejected or never registered.
                    return;
                }
                Message envelope;
                envelope.parts.reserve(event.message.parts.size() + 1);
                envelope.parts.push_back(toBytes(routingId));
                for (const Bytes& part : event.message.parts) {
                    envelope.parts.push_back(part);
                }
                socket.pushIncoming(std::move(envelope));
            } else {
                socket.pushIncoming(Message(event.message.parts));
            }
            ++socket.receivedCount_;
            return;
        }

        case SessionEventKind::ProtocolError: {
            lastError_ = "link " + std::to_string(link.id()) + " side " +
                         std::to_string(side) + ": " + event.error;
            link.close();
            return;
        }
    }
}

}  // namespace zmtp
