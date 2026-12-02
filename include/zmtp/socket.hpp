#pragma once

#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace zmtp {

class Context;
class Link;

struct SocketOptions {
    // Advertised as the ZMTP Identity metadata in READY; used by peer ROUTERs
    // as the routing id. Empty => peer ROUTER generates a unique id.
    std::string identity;

    // ZMQ_ROUTER_MANDATORY: unknown routing id makes send() report Unreachable
    // instead of silently dropping.
    bool routerMandatory = false;

    // ZMQ_ROUTER_HANDOVER: a new peer claiming an existing routing id replaces
    // (and disconnects) the old peer. When false, the duplicate connection is
    // rejected.
    bool routerHandover = false;

    // Per-peer outgoing queue limit measured in whole multi-frame messages.
    // Overflow drops the entire new group atomically.
    std::size_t hwm = 1024;

    // Maximum accepted frame body size.
    std::size_t maxFrameBytes = 64u * 1024u * 1024u;
};

// A ROUTER or DEALER socket driven by a Context reactor.
//
// ROUTER receive delivers [routing-id, ...peer-frames]; ROUTER send expects the
// first part to be the target routing id and strips it before forwarding.
// DEALER is envelope-transparent: it sends and receives message groups as-is.
class Socket {
public:
    Socket(Context& context, SocketType type, SocketOptions options = {});

    SocketType type() const { return type_; }
    const SocketOptions& options() const { return options_; }
    Context& context() const { return context_; }

    void setIdentity(std::string identity) { options_.identity = std::move(identity); }
    void setRouterMandatory(bool enabled) { options_.routerMandatory = enabled; }
    void setRouterHandover(bool enabled) { options_.routerHandover = enabled; }
    void setHwm(std::size_t hwm) { options_.hwm = hwm; }

    // Enqueue an application message for delivery. ROUTER messages must start
    // with the target routing-id frame. The call is non-blocking and never
    // partially enqueues a multi-frame group.
    SendStatus send(Message message);

    // Pop one complete inbound message group (ROUTER groups include the
    // prepended routing-id frame).
    std::optional<Message> recv();
    bool hasMessage() const { return !incoming_.empty(); }
    std::size_t inboundSize() const { return incoming_.size(); }

    // Diagnostics / counters.
    std::uint64_t sentCount() const { return sentCount_; }
    std::uint64_t receivedCount() const { return receivedCount_; }
    std::uint64_t hwmDroppedCount() const { return hwmDroppedCount_; }
    std::uint64_t mandatoryErrorCount() const { return mandatoryErrorCount_; }
    std::uint64_t silentDiscardCount() const { return silentDiscardCount_; }
    std::uint64_t identityRejectCount() const { return identityRejectCount_; }
    std::uint64_t handoverCount() const { return handoverCount_; }

    // ROUTER: currently registered routing ids in registration order.
    std::vector<Bytes> routingIds() const;
    std::size_t peerCount() const;

    // Number of links attached to this socket.
    std::size_t linkCount() const { return links_.size(); }

private:
    friend class Context;
    friend class Link;

    struct RouterPeer {
        Link* link = nullptr;
        int routerSide = 0;
        Bytes id;
    };

    void attachLink(Link* link) { links_.push_back(link); }
    void pushIncoming(Message message) { incoming_.push_back(std::move(message)); }

    Link* selectDealerLink();
    SendStatus sendRouter(Message message);
    SendStatus sendDealer(Message message);

    void registerRouterPeer(const Bytes& id, Link* link, int routerSide);
    void rejectDuplicatePeer(Link* newLink);
    void handleHandover(const Bytes& id, Link* newLink, int newSide);

    Context& context_;
    SocketType type_;
    SocketOptions options_;

    std::deque<Message> incoming_;
    std::vector<Link*> links_;
    std::map<Bytes, RouterPeer> routerPeers_;
    std::size_t dealerCursor_ = 0;

    std::uint64_t sentCount_ = 0;
    std::uint64_t receivedCount_ = 0;
    std::uint64_t hwmDroppedCount_ = 0;
    std::uint64_t mandatoryErrorCount_ = 0;
    std::uint64_t silentDiscardCount_ = 0;
    std::uint64_t identityRejectCount_ = 0;
    std::uint64_t handoverCount_ = 0;
};

}  // namespace zmtp
