#pragma once

// zmtp: zero-dependency C++17 ZMTP 3.1 frame codec and multi-hop
// ROUTER/DEALER envelope routing library.
//
// Layered entry points:
//   zmtp/types.hpp        - Message / Bytes / SendStatus
//   zmtp/codec.hpp        - streaming FrameDecoder + atomic MessageAssembler
//   zmtp/greeting.hpp     - 64-octet ZMTP 3.1 Greeting codec/reader
//   zmtp/command.hpp      - Command frames + READY metadata
//   zmtp/pipe.hpp         - sharded in-memory byte pipe / PRNG
//   zmtp/session.hpp      - sans-I/O ZMTP NULL handshake + frame session
//   zmtp/socket.hpp       - ROUTER/DEALER socket semantics and options
//   zmtp/context.hpp      - Context reactor, Link, byte-stream wiring
//   zmtp/proxy.hpp        - opaque ROUTER-DEALER proxy relay

#include "zmtp/codec.hpp"
#include "zmtp/command.hpp"
#include "zmtp/context.hpp"
#include "zmtp/greeting.hpp"
#include "zmtp/pipe.hpp"
#include "zmtp/proxy.hpp"
#include "zmtp/session.hpp"
#include "zmtp/socket.hpp"
#include "zmtp/types.hpp"
