#pragma once

#include "zmtp/socket.hpp"

#include <cstddef>

namespace zmtp {

// Opaque ROUTER-DEALER proxy relay (equivalent to a single zmq_proxy step).
//
// Every complete message popped from the front ROUTER (which already carries
// the peer routing-id frame) is forwarded verbatim to the back DEALER, and
// every message from the back DEALER is forwarded verbatim to the front
// ROUTER. The nested envelope stack is therefore preserved across hops and
// unwound layer by layer on the return path.
class Proxy {
public:
    Proxy(Socket& front, Socket& back) : front_(front), back_(back) {}

    // Move all currently queued messages in both directions. Returns the
    // total number of message groups forwarded.
    std::size_t pump();

    Socket& front() { return front_; }
    Socket& back() { return back_; }

private:
    Socket& front_;
    Socket& back_;
};

}  // namespace zmtp
