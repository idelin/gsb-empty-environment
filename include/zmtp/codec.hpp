#pragma once

#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace zmtp {

// ZMTP 3.1 frame flag octet bits (RFC 37).
namespace frame_flag {
constexpr Byte MORE = 0x01;      // More frames of the same message follow.
constexpr Byte LONG = 0x02;      // 8-octet big-endian length follows.
constexpr Byte COMMAND = 0x04;   // Frame carries a protocol command.
constexpr Byte KNOWN_MASK = MORE | LONG | COMMAND;
}  // namespace frame_flag

struct Frame {
    Bytes payload;
    bool more = false;
    bool command = false;
};

// Encode a single ZMTP frame, appending the header and body to `out`.
// The short form (1 length octet) is used for bodies <= 255 octets and the
// long form (LONG flag + 8 big-endian length octets) otherwise.
void encodeFrame(const Byte* payload, std::size_t length, bool more, bool command,
                 Bytes& out);
Bytes encodeFrame(const Byte* payload, std::size_t length, bool more, bool command);
Bytes encodeFrame(const Bytes& payload, bool more, bool command);

// Encode every part of a message group as one ZMTP frame each; all frames
// except the last carry the MORE flag.
Bytes encodeMessageFrames(const Message& message);

enum class DecodeError {
    None,
    FrameTooLarge,
    ReservedFlags
};

// Streaming incremental ZMTP frame parser.
//
// Feed arbitrary byte chunks (including one byte at a time or chunks that
// split every header/body boundary); complete frames are queued and popped
// with nextFrame(). The parser never assumes a feed corresponds to a frame
// boundary.
class FrameDecoder {
public:
    explicit FrameDecoder(std::size_t maxFrameBytes = 64u * 1024u * 1024u,
                          bool rejectReservedFlags = false);

    void feed(const Byte* data, std::size_t length);
    void feed(const Bytes& chunk) { feed(chunk.data(), chunk.size()); }

    // Pop one fully parsed frame. Returns false when no complete frame is
    // available (or the decoder is in an error state).
    bool nextFrame(Frame& out);

    bool hasError() const { return error_; }
    DecodeError errorCode() const { return errorCode_; }
    const std::string& errorMessage() const { return errorMessage_; }
    void reset();

    std::uint64_t framesDecoded() const { return framesDecoded_; }
    std::size_t bufferedBytes() const { return buffer_.size() - consumed_; }

private:
    void parseAvailable();
    void fail(DecodeError code, std::string message);
    void compact();

    Bytes buffer_;
    std::size_t consumed_ = 0;
    std::deque<Frame> ready_;
    std::size_t maxFrameBytes_;
    bool rejectReservedFlags_;
    bool error_ = false;
    DecodeError errorCode_ = DecodeError::None;
    std::string errorMessage_;
    std::uint64_t framesDecoded_ = 0;
};

// Groups decoded frames into atomic Message groups. The onMessage callback is
// invoked exactly once per complete group, only after the final (MORE=0)
// frame is parsed. A partially received group is never delivered.
class MessageAssembler {
public:
    using MessageHandler = std::function<void(Message)>;
    using ErrorHandler = std::function<void(const std::string&)>;

    MessageAssembler(MessageHandler onMessage, ErrorHandler onError = nullptr,
                     std::size_t maxFrameBytes = 64u * 1024u * 1024u);

    void feed(const Byte* data, std::size_t length);
    void feed(const Bytes& chunk) { feed(chunk.data(), chunk.size()); }
    void reset();

    std::uint64_t messagesDelivered() const { return messagesDelivered_; }

private:
    void handleFrame(Frame frame);

    FrameDecoder decoder_;
    MessageHandler onMessage_;
    ErrorHandler onError_;
    Message group_;
    bool groupActive_ = false;
    std::uint64_t messagesDelivered_ = 0;
};

}  // namespace zmtp
