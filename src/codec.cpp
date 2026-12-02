#include "zmtp/codec.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

namespace zmtp {

void encodeFrame(const Byte* payload, std::size_t length, bool more,
                 bool command, Bytes& out) {
    Byte flags = 0;
    if (more) flags |= frame_flag::MORE;
    if (command) flags |= frame_flag::COMMAND;

    if (length <= 0xFFu) {
        out.push_back(flags);
        out.push_back(static_cast<Byte>(length));
    } else {
        flags |= frame_flag::LONG;
        out.push_back(flags);
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<Byte>((length >> shift) & 0xFFu));
        }
    }

    if (length != 0 && payload != nullptr) {
        out.insert(out.end(), payload, payload + length);
    }
}

Bytes encodeFrame(const Byte* payload, std::size_t length, bool more,
                 bool command) {
    Bytes out;
    encodeFrame(payload, length, more, command, out);
    return out;
}

Bytes encodeFrame(const Bytes& payload, bool more, bool command) {
    return encodeFrame(payload.data(), payload.size(), more, command);
}

Bytes encodeMessageFrames(const Message& message) {
    Bytes wire;
    const std::size_t count = message.parts.size();
    for (std::size_t i = 0; i < count; ++i) {
        const Bytes& part = message.parts[i];
        const bool more = (i + 1 < count);
        encodeFrame(part.data(), part.size(), more, false, wire);
    }
    return wire;
}

FrameDecoder::FrameDecoder(std::size_t maxFrameBytes, bool rejectReservedFlags)
    : maxFrameBytes_(maxFrameBytes), rejectReservedFlags_(rejectReservedFlags) {}

void FrameDecoder::feed(const Byte* data, std::size_t length) {
    if (error_ || data == nullptr || length == 0) return;
    buffer_.insert(buffer_.end(), data, data + length);
    parseAvailable();
}

bool FrameDecoder::nextFrame(Frame& out) {
    if (ready_.empty()) return false;
    out = std::move(ready_.front());
    ready_.pop_front();
    return true;
}

void FrameDecoder::reset() {
    buffer_.clear();
    consumed_ = 0;
    ready_.clear();
    error_ = false;
    errorCode_ = DecodeError::None;
    errorMessage_.clear();
    framesDecoded_ = 0;
}

void FrameDecoder::fail(DecodeError code, std::string message) {
    error_ = true;
    errorCode_ = code;
    errorMessage_ = std::move(message);
    ready_.clear();
}

void FrameDecoder::compact() {
    if (consumed_ == 0) return;
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(consumed_));
    consumed_ = 0;
}

void FrameDecoder::parseAvailable() {
    while (!error_) {
        const std::size_t available = buffer_.size() - consumed_;
        if (available < 1) {
            compact();
            return;
        }

        const Byte flags = buffer_[consumed_];
        const bool longFrame = (flags & frame_flag::LONG) != 0;
        const std::size_t headerLength = longFrame ? 9u : 2u;

        if (available < headerLength) {
            // Header split across feeds; wait for more bytes.
            return;
        }

        if (rejectReservedFlags_ && (flags & static_cast<Byte>(~frame_flag::KNOWN_MASK)) != 0) {
            fail(DecodeError::ReservedFlags,
                 "ZMTP frame flags byte has reserved bits set: 0x" +
                     [](Byte value) {
                         char hex[4];
                         std::snprintf(hex, sizeof(hex), "%02x", value);
                         return std::string(hex);
                     }(flags));
            return;
        }

        std::uint64_t length = 0;
        if (!longFrame) {
            length = buffer_[consumed_ + 1];
        } else {
            for (std::size_t i = 1; i <= 8; ++i) {
                length = (length << 8) | buffer_[consumed_ + i];
            }
        }

        if (length > maxFrameBytes_) {
            fail(DecodeError::FrameTooLarge,
                 "ZMTP frame body length " + std::to_string(length) +
                     " exceeds limit " + std::to_string(maxFrameBytes_));
            return;
        }

        const std::size_t bodyStart = consumed_ + headerLength;
        const std::size_t frameEnd = bodyStart + static_cast<std::size_t>(length);
        if (buffer_.size() < frameEnd) {
            // Body (or tail of it) has not arrived yet.
            return;
        }

        Frame frame;
        frame.more = (flags & frame_flag::MORE) != 0;
        frame.command = (flags & frame_flag::COMMAND) != 0;
        frame.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(bodyStart),
                             buffer_.begin() + static_cast<std::ptrdiff_t>(frameEnd));

        ready_.push_back(std::move(frame));
        consumed_ = frameEnd;
        ++framesDecoded_;

        // Compact periodically so a long-lived stream does not retain the
        // whole history of consumed frames.
        if (consumed_ > 4096 && consumed_ * 2 >= buffer_.size()) {
            compact();
        }
    }
}

MessageAssembler::MessageAssembler(MessageHandler onMessage, ErrorHandler onError,
                                  std::size_t maxFrameBytes)
    : decoder_(maxFrameBytes, false),
      onMessage_(std::move(onMessage)),
      onError_(std::move(onError)) {}

void MessageAssembler::feed(const Byte* data, std::size_t length) {
    decoder_.feed(data, length);
    Frame frame;
    while (decoder_.nextFrame(frame)) {
        handleFrame(std::move(frame));
    }
    if (decoder_.hasError()) {
        group_.parts.clear();
        groupActive_ = false;
        if (onError_) onError_(decoder_.errorMessage());
        decoder_.reset();
    }
}

void MessageAssembler::reset() {
    decoder_.reset();
    group_.parts.clear();
    groupActive_ = false;
}

void MessageAssembler::handleFrame(Frame frame) {
    if (frame.command) {
        // Command frames are standalone single-frame protocol events; they do
        // not participate in message-group assembly.
        return;
    }
    group_.parts.push_back(std::move(frame.payload));
    groupActive_ = true;
    if (!frame.more) {
        Message completed = std::move(group_);
        group_ = Message();
        groupActive_ = false;
        ++messagesDelivered_;
        if (onMessage_) onMessage_(std::move(completed));
    }
}

}  // namespace zmtp
