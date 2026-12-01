#include "sshv/packet.hpp"

#include <algorithm>

namespace sshv {

PacketFramer::PacketFramer(FramerConfig config) : config_(config) {
    if (config_.blockSize < kDefaultBlockSize) {
        config_.blockSize = kDefaultBlockSize;
    }
    if (config_.minPaddingLength < kMinPaddingLength) {
        config_.minPaddingLength = kMinPaddingLength;
    }
}

void PacketFramer::feed(ByteView bytes) {
    if (error_ != Error::Ok || bytes.empty()) {
        return;
    }
    buffer_.insert(buffer_.end(), bytes.ptr, bytes.ptr + bytes.len);
}

void PacketFramer::fail(Error error) {
    error_ = error;
    frameReady_ = false;
}

PacketFramer::PollStatus PacketFramer::poll(Frame& out) {
    if (error_ != Error::Ok) {
        return PollStatus::Error;
    }
    if (frameReady_) {
        out = current_;
        return PollStatus::Frame;
    }

    if (buffer_.size() < 4) {
        return PollStatus::NeedMore;
    }

    const std::uint32_t packetLength = readBe32(buffer_.data());
    if (packetLength == 0) {
        fail(Error::PacketLengthInvalid);
        return PollStatus::Error;
    }
    if (packetLength > config_.maxPacketLength) {
        fail(Error::PacketLengthTooLarge);
        return PollStatus::Error;
    }

    const std::size_t wireLength = static_cast<std::size_t>(4) +
                                  static_cast<std::size_t>(packetLength);
    if (wireLength % config_.blockSize != 0) {
        fail(Error::PaddingAlignment);
        return PollStatus::Error;
    }

    // The padding_length byte is available as soon as 5 header bytes arrive.
    if (buffer_.size() >= 5) {
        const std::uint8_t paddingLength = buffer_[4];
        if (paddingLength < config_.minPaddingLength) {
            fail(Error::PaddingLengthTooShort);
            return PollStatus::Error;
        }
        if (static_cast<std::uint32_t>(paddingLength) + 1u > packetLength) {
            fail(Error::PaddingLengthInvalid);
            return PollStatus::Error;
        }
    }

    if (buffer_.size() < wireLength) {
        return PollStatus::NeedMore;
    }

    const std::uint8_t paddingLength = buffer_[4];
    const std::uint32_t payloadLength =
        packetLength - 1u - static_cast<std::uint32_t>(paddingLength);
    if (payloadLength == 0) {
        // Every SSH packet carries at least its one-byte message type.
        fail(Error::PacketLengthInvalid);
        return PollStatus::Error;
    }

    Frame frame;
    frame.packetLength = packetLength;
    frame.paddingLength = paddingLength;
    frame.wireLength = wireLength;
    frame.payload = ByteView(buffer_.data() + 5, static_cast<std::size_t>(payloadLength));
    frame.padding = ByteView(buffer_.data() + 5 + static_cast<std::size_t>(payloadLength),
                             static_cast<std::size_t>(paddingLength));

    current_ = frame;
    frameReady_ = true;
    out = frame;
    return PollStatus::Frame;
}

void PacketFramer::consumeFrame() {
    if (!frameReady_) {
        return;
    }
    const std::size_t wireLength = current_.wireLength;
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(wireLength));
    frameReady_ = false;
    current_ = Frame{};
}

std::vector<std::uint8_t> PacketBuilder::build(ByteView payload,
                                               std::size_t blockSize,
                                               std::uint8_t minPaddingLength,
                                               std::uint8_t paddingFill) {
    if (payload.empty() || blockSize < kDefaultBlockSize) {
        return {};
    }

    std::size_t padding = 0;
    bool found = false;
    for (std::size_t candidate = static_cast<std::size_t>(minPaddingLength);
         candidate <= 255u; ++candidate) {
        const std::size_t packetLength = 1u + payload.size() + candidate;
        const std::size_t wireLength = 4u + packetLength;
        if (wireLength % blockSize == 0) {
            padding = candidate;
            found = true;
            break;
        }
    }
    if (!found) {
        return {};
    }

    const std::uint32_t packetLength =
        static_cast<std::uint32_t>(1u + payload.size() + padding);
    std::vector<std::uint8_t> frame;
    frame.resize(static_cast<std::size_t>(4) + static_cast<std::size_t>(packetLength));

    writeBe32(frame.data(), packetLength);
    frame[4] = static_cast<std::uint8_t>(padding);
    std::copy(payload.ptr, payload.ptr + payload.len, frame.begin() + 5);
    for (std::size_t i = 0; i < padding; ++i) {
        frame[5 + payload.size() + i] =
            static_cast<std::uint8_t>(paddingFill ^ static_cast<std::uint8_t>(i & 0xFFu));
    }
    return frame;
}

std::vector<std::uint8_t> PacketBuilder::buildMessage(std::uint8_t messageType,
                                                     ByteView body,
                                                     std::size_t blockSize) {
    std::vector<std::uint8_t> payload;
    payload.reserve(1u + body.size());
    payload.push_back(messageType);
    payload.insert(payload.end(), body.ptr, body.ptr + body.len);
    return build(ByteView(payload), blockSize);
}

}  // namespace sshv
