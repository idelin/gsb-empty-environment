#pragma once

#include "zmtp/codec.hpp"
#include "zmtp/greeting.hpp"
#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>

namespace zmtp {

enum class SessionEventKind {
    PeerReady,    // Peer Greeting + READY parsed; handshake complete inbound.
    Message,      // One atomic multi-frame message group.
    ProtocolError // Malformed greeting/frame/command.
};

struct SessionEvent {
    SessionEventKind kind = SessionEventKind::ProtocolError;
    std::string peerIdentity;  // From READY Identity/Routing-Id metadata.
    std::string peerSocketType;
    Message message;
    std::string error;
};

// A sans-I/O ZMTP 3.1 (NULL mechanism) session.
//
// The session owns the greeting exchange, READY command and the streaming
// frame decoder. It never performs I/O: initialBytes() produces the wire bytes
// to send on connect, feed() consumes received bytes, popEvent() returns
// decoded events, and encodeMessage() serializes an outgoing group.
class ZmtpSession {
public:
    ZmtpSession(std::string socketType, std::string identity = {},
                std::size_t maxFrameBytes = 64u * 1024u * 1024u);

    // Greeting (64 bytes) followed by the READY command frame.
    Bytes initialBytes() const;

    // Feed raw bytes arriving from the transport in any chunk boundaries.
    void feed(const Byte* data, std::size_t length);
    void feed(const Bytes& chunk) { feed(chunk.data(), chunk.size()); }

    bool popEvent(SessionEvent& out);

    // Serialize a complete message group to ZMTP data frames.
    Bytes encodeMessage(const Message& message) const {
        return encodeMessageFrames(message);
    }

    // True once the peer's READY has been received (our own READY is sent
    // immediately with initialBytes()).
    bool inboundHandshakeComplete() const { return peerReady_; }

    const std::string& peerIdentity() const { return peerIdentity_; }
    const std::string& peerSocketType() const { return peerSocketType_; }

    std::uint64_t framesDecoded() const { return decoder_.framesDecoded(); }

private:
    void drainFrames();
    void handleDataFrame(Frame frame);
    void handleCommandFrame(Frame frame);
    void pushEvent(SessionEvent event);

    std::string socketType_;
    std::string identity_;
    std::size_t maxFrameBytes_;

    Bytes greetingBuffer_;
    bool greetingParsed_ = false;

    FrameDecoder decoder_;
    Message group_;
    bool groupActive_ = false;

    std::deque<SessionEvent> events_;
    bool peerReady_ = false;
    std::string peerIdentity_;
    std::string peerSocketType_;
};

}  // namespace zmtp
