#include "zmtp/session.hpp"

#include "zmtp/command.hpp"

namespace zmtp {

ZmtpSession::ZmtpSession(std::string socketType, std::string identity,
                         std::size_t maxFrameBytes)
    : socketType_(std::move(socketType)),
      identity_(std::move(identity)),
      maxFrameBytes_(maxFrameBytes),
      decoder_(maxFrameBytes, false) {}

Bytes ZmtpSession::initialBytes() const {
    Greeting greeting;
    greeting.mechanism = "NULL";
    greeting.major = Greeting::MAJOR_VERSION;
    greeting.minor = Greeting::MINOR_VERSION;
    greeting.asServer = false;

    Bytes wire = greeting.encode();
    ReadyCommand ready = ReadyCommand::forSocket(socketType_, identity_);
    Bytes readyFrame = ready.encodeFrame();
    wire.insert(wire.end(), readyFrame.begin(), readyFrame.end());
    return wire;
}

void ZmtpSession::feed(const Byte* data, std::size_t length) {
    if (data == nullptr || length == 0) return;

    if (!greetingParsed_) {
        greetingBuffer_.insert(greetingBuffer_.end(), data, data + length);
        if (greetingBuffer_.size() < Greeting::SIZE) return;

        Greeting greeting;
        std::string error;
        if (!Greeting::parse(greetingBuffer_.data(), greetingBuffer_.size(),
                             greeting, error)) {
            pushEvent(SessionEvent{SessionEventKind::ProtocolError, {}, {},
                                   Message{}, std::move(error)});
            greetingParsed_ = true;
            greetingBuffer_.clear();
            return;
        }
        greetingParsed_ = true;
        const std::size_t leftover = greetingBuffer_.size() - Greeting::SIZE;
        if (leftover > 0) {
            decoder_.feed(greetingBuffer_.data() + Greeting::SIZE, leftover);
        }
        greetingBuffer_.clear();
        drainFrames();
    } else {
        decoder_.feed(data, length);
        drainFrames();
    }

    if (decoder_.hasError()) {
        group_.parts.clear();
        groupActive_ = false;
        pushEvent(SessionEvent{SessionEventKind::ProtocolError, {}, {},
                               Message{}, decoder_.errorMessage()});
        decoder_.reset();
    }
}

bool ZmtpSession::popEvent(SessionEvent& out) {
    if (events_.empty()) return false;
    out = std::move(events_.front());
    events_.pop_front();
    return true;
}

void ZmtpSession::pushEvent(SessionEvent event) {
    events_.push_back(std::move(event));
}

void ZmtpSession::drainFrames() {
    Frame frame;
    while (decoder_.nextFrame(frame)) {
        if (frame.command) {
            handleCommandFrame(std::move(frame));
        } else {
            handleDataFrame(std::move(frame));
        }
    }
}

void ZmtpSession::handleDataFrame(Frame frame) {
    group_.parts.push_back(std::move(frame.payload));
    groupActive_ = true;
    if (!frame.more) {
        Message completed = std::move(group_);
        group_ = Message();
        groupActive_ = false;
        pushEvent(SessionEvent{SessionEventKind::Message, {}, {},
                               std::move(completed), {}});
    }
}

void ZmtpSession::handleCommandFrame(Frame frame) {
    Command command;
    std::string error;
    if (!Command::parseFrame(frame, command, error)) {
        pushEvent(SessionEvent{SessionEventKind::ProtocolError, {}, {},
                               Message{}, std::move(error)});
        return;
    }

    if (command.name == ReadyCommand::NAME) {
        ReadyCommand ready;
        if (!ReadyCommand::parse(command, ready, error)) {
            pushEvent(SessionEvent{SessionEventKind::ProtocolError, {}, {},
                                   Message{}, std::move(error)});
            return;
        }
        peerIdentity_ = ready.routingId();
        peerSocketType_ = ready.socketType();
        peerReady_ = true;
        pushEvent(SessionEvent{SessionEventKind::PeerReady, peerIdentity_,
                               peerSocketType_, Message{}, {}});
        return;
    }

    // Other ZMTP 3.1 commands (PING/PONG/JOIN/...) are accepted and ignored;
    // this library only needs the NULL handshake and data traffic.
}

}  // namespace zmtp
