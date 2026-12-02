#pragma once

#include "zmtp/pipe.hpp"
#include "zmtp/session.hpp"
#include "zmtp/socket.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace zmtp {

struct LinkOptions {
    ShardPolicy shard = ShardPolicy::whole();
    std::uint64_t seed = 0x9e224f870bULL;
    std::size_t maxFrameBytes = 64u * 1024u * 1024u;
};

// One ZMTP 3.1 byte-stream connection between two Socket endpoints.
//
// The link owns the sharded byte pipe, the two protocol sessions and the
// per-direction whole-message outboxes. All movement is driven by pump().
class Link {
public:
    std::size_t id() const { return id_; }

    Socket& socket(int side) const { return *sockets_[side]; }
    // Returns the side index (0/1) of `socket`, or -1 if not attached.
    int sideOf(const Socket* socket) const;

    bool open() const { return open_; }
    void close();

    // Run one reactor round for this link: deliver queued bytes to sessions,
    // dispatch events to sockets, and flush outbox groups onto the wire.
    void pump();

    // Exact ZMTP bytes emitted in each direction (0: socket 0 -> socket 1,
    // 1: socket 1 -> socket 0), including greeting/READY and all frames.
    const Bytes& wireLog(int direction) const { return wireLog_[direction]; }

    // Only the data-message frames emitted in each direction (no greeting or
    // READY), useful for decoding the exact application wire groups.
    const Bytes& dataWireLog(int direction) const { return dataWireLog_[direction]; }

    std::size_t outboxSize(int side) const { return outbox_[side].size(); }
    // Routing id that socket at `side` assigned to its peer (ROUTER side).
    const std::string& peerRoutingId(int side) const { return peerRoutingId_[side]; }

    // Atomically enqueue a complete group from socket `side`. Returns false
    // when the per-peer HWM would be exceeded; the group is then dropped and
    // never encoded.
    bool enqueue(int side, Message message, std::size_t hwm);

private:
    friend class Context;
    friend class Socket;

    Link(Context* context, std::size_t id, Socket* a, Socket* b,
         const LinkOptions& options);

    void handleEvent(int side, const SessionEvent& event);
    void flushOutbox(int side);

    Context* context_;
    std::size_t id_;
    Socket* sockets_[2];
    BytePipe pipe_;
    std::unique_ptr<ZmtpSession> sessions_[2];
    std::deque<Message> outbox_[2];
    Bytes wireLog_[2];
    Bytes dataWireLog_[2];
    std::string peerRoutingId_[2];
    bool open_ = true;
};

// Owns sockets and links and drives the cooperative reactor.
//
// This is a single-threaded, deterministic async transport core: call pump()
// to advance every link one round. The protocol/session layers are sans-I/O,
// so the same codec can be attached to real TCP/Unix byte streams.
class Context {
public:
    Context();
    ~Context();

    Socket& createSocket(SocketType type, SocketOptions options = {});

    // Wire two existing sockets together with a ZMTP link.
    std::size_t connect(Socket& a, Socket& b, LinkOptions options = {});

    Link* link(std::size_t id) const;
    const std::vector<std::unique_ptr<Link>>& links() const { return links_; }
    std::size_t socketCount() const { return sockets_.size(); }

    // Advance all links one reactor round.
    void pump();

    // Pump repeatedly until a full round makes no progress or maxRounds is
    // reached. Returns the number of rounds executed.
    std::size_t pumpUntilIdle(std::size_t maxRounds = 100000);

    std::string generateRoutingId();
    std::uint64_t nextRandom();

    const std::string& lastError() const { return lastError_; }

private:
    friend class Link;

    void setLastError(std::string error) { lastError_ = std::move(error); }
    void handleLinkEvent(Link& link, int side, const SessionEvent& event);

    std::vector<std::unique_ptr<Socket>> sockets_;
    std::vector<std::unique_ptr<Link>> links_;
    std::uint64_t routingIdCounter_ = 0;
    Rng idRng_;
    std::string lastError_;
};

}  // namespace zmtp
