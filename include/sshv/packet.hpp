#ifndef SSHV_PACKET_HPP
#define SSHV_PACKET_HPP

#include "sshv/byte_io.hpp"
#include "sshv/error.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sshv {

struct FramerConfig {
    // Maximum accepted value of the 4-byte packet_length field.
    std::uint32_t maxPacketLength = kDefaultMaxPacketLength;
    // Cipher block size in bytes for the current epoch. Before NEWKEYS the
    // "none" cipher uses 8-byte alignment (RFC 4253 section 6.1).
    std::size_t blockSize = kDefaultBlockSize;
    // Minimum allowed padding_length (RFC 4253 mandates at least 4).
    std::uint8_t minPaddingLength = kMinPaddingLength;
};

// A validated SSH binary packet frame. The views reference the framer's
// internal buffer and remain valid until the next poll()/feed()/consume().
struct Frame {
    std::uint32_t packetLength = 0;  // value of the length field
    std::uint8_t paddingLength = 0;   // value of the padding_length byte
    std::size_t wireLength = 0;       // 4 + packetLength (full frame on wire)
    ByteView payload;                 // packet data (first byte is message type)
    ByteView padding;                 // random padding bytes
};

// Streaming, strictly-validating SSH transport frame parser.
class PacketFramer {
public:
    enum class PollStatus { NeedMore, Frame, Error };

    explicit PacketFramer(FramerConfig config = FramerConfig{});

    void feed(ByteView bytes);
    void feed(const std::vector<std::uint8_t>& bytes) { feed(ByteView(bytes)); }

    PollStatus poll(Frame& out);
    // Remove the frame most recently returned by poll(Frame).
    void consumeFrame();

    Error error() const { return error_; }
    std::size_t bufferedBytes() const { return buffer_.size(); }
    const FramerConfig& config() const { return config_; }

private:
    void fail(Error error);

    FramerConfig config_;
    std::vector<std::uint8_t> buffer_;
    Error error_ = Error::Ok;
    bool frameReady_ = false;
    Frame current_;
};

// Builds well-formed SSH binary frames (used by tests and by data-plane
// components that need to emit verified transcripts).
class PacketBuilder {
public:
    // Build a complete frame whose payload already includes the message type
    // byte. Padding is chosen to satisfy padding_length >= minPadding and
    // (4 + packet_length) % blockSize == 0. Returns an empty vector if the
    // configuration cannot be satisfied.
    static std::vector<std::uint8_t> build(ByteView payload,
                                           std::size_t blockSize = kDefaultBlockSize,
                                           std::uint8_t minPaddingLength = kMinPaddingLength,
                                           std::uint8_t paddingFill = 0x5Au);

    // Convenience: prepend the message type byte to a message body.
    static std::vector<std::uint8_t> buildMessage(std::uint8_t messageType,
                                                   ByteView body,
                                                   std::size_t blockSize = kDefaultBlockSize);
};

}  // namespace sshv

#endif  // SSHV_PACKET_HPP
