#include "sshv/inspector.hpp"

#include <utility>

namespace sshv {

HandshakeInspector::HandshakeInspector(InspectorConfig config)
    : config_(std::move(config)),
      machine_(config_.strict),
      decoders_{DirectionDecoder(config_), DirectionDecoder(config_)} {}

HandshakeInspector::DirectionDecoder& HandshakeInspector::decoder(Direction direction) {
    return decoders_[static_cast<std::size_t>(direction)];
}

const HandshakeInspector::DirectionDecoder& HandshakeInspector::decoder(
    Direction direction) const {
    return decoders_[static_cast<std::size_t>(direction)];
}

Error HandshakeInspector::fail(Error error) {
    if (fatal_ == Error::Ok) {
        fatal_ = error;
    }
    return fatal_;
}

Error HandshakeInspector::feedText(Direction direction, std::string_view text) {
    return feed(direction, ByteView(text));
}

Error HandshakeInspector::feed(Direction direction, ByteView bytes) {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }
    if (bytes.empty()) {
        return Error::Ok;
    }

    DirectionDecoder& current = decoder(direction);

    if (!current.versionDone) {
        current.scanner.feed(bytes);
        VersionInfo parsed;
        const VersionScanner::Status status = current.scanner.poll(parsed);
        if (status == VersionScanner::Status::Failed) {
            return fail(current.scanner.error());
        }
        if (status == VersionScanner::Status::NeedMore) {
            return Error::Ok;
        }

        current.version = std::move(parsed);
        current.versionDone = true;

        // A TCP segment may carry the version line and the first binary frame
        // together; hand the leftover bytes to the frame parser.
        const ByteView tail = current.scanner.tail();
        if (!tail.empty()) {
            current.framer.feed(tail);
        }
        current.scanner.clear();
    } else if (!current.newkeysSeen) {
        current.framer.feed(bytes);
    } else {
        // The cleartext epoch is over; retain encrypted bytes for the crypto
        // plane instead of attempting plaintext framing on them.
        current.postNewkeysRaw.insert(current.postNewkeysRaw.end(), bytes.ptr,
                                      bytes.ptr + bytes.len);
        return Error::Ok;
    }

    return drainFrames(direction);
}

Error HandshakeInspector::drainFrames(Direction direction) {
    DirectionDecoder& current = decoder(direction);

    for (;;) {
        Frame frame;
        const PacketFramer::PollStatus status = current.framer.poll(frame);
        if (status == PacketFramer::PollStatus::NeedMore) {
            return Error::Ok;
        }
        if (status == PacketFramer::PollStatus::Error) {
            return fail(current.framer.error());
        }

        const std::uint32_t sequence = current.frameSequence;
        ++current.frameSequence;
        const std::uint8_t messageType =
            frame.payload.empty() ? 0 : frame.payload[0];

        const KexInitMessage* kexPointer = nullptr;
        if (messageType == static_cast<std::uint8_t>(SSH_MSG_KEXINIT)) {
            const Error parseResult = parseKexInit(frame.payload, current.kex);
            if (parseResult != Error::Ok) {
                current.framer.consumeFrame();
                return fail(parseResult);
            }

            std::vector<AlgorithmViolation> found =
                policy_.inspect(current.kex.algorithms);
            for (AlgorithmViolation& violation : found) {
                violations_.push_back(SessionViolation{direction, std::move(violation)});
            }
            if (config_.blockWeakAlgorithms && !found.empty()) {
                current.framer.consumeFrame();
                return fail(Error::WeakAlgorithmDetected);
            }
            kexPointer = &current.kex;
        }

        const Error machineResult =
            machine_.onClearPacket(direction, sequence, messageType, kexPointer);
        current.framer.consumeFrame();
        if (machineResult != Error::Ok) {
            return fail(machineResult);
        }

        if (messageType == static_cast<std::uint8_t>(SSH_MSG_NEWKEYS)) {
            current.newkeysSeen = true;
        }
    }
}

Error HandshakeInspector::observeEncrypted(Direction direction,
                                           std::uint8_t messageType,
                                           std::uint32_t sequence) {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }
    const Error result = machine_.onEncrypted(direction, sequence, messageType);
    if (result != Error::Ok) {
        return fail(result);
    }
    return Error::Ok;
}

Error HandshakeInspector::finalize() {
    if (fatal_ != Error::Ok) {
        return fatal_;
    }
    if (config_.requireStrictKex && !machine_.strictActive()) {
        return fail(Error::StrictKexNotNegotiated);
    }
    const Direction directions[2] = {Direction::Client, Direction::Server};
    for (Direction direction : directions) {
        const Error result = machine_.onStreamEnd(direction);
        if (result != Error::Ok) {
            return fail(result);
        }
    }
    return Error::Ok;
}

const VersionInfo& HandshakeInspector::version(Direction direction) const {
    return decoder(direction).version;
}

const KexInitMessage& HandshakeInspector::kexInit(Direction direction) const {
    return decoder(direction).kex;
}

bool HandshakeInspector::newKeysSeen(Direction direction) const {
    return decoder(direction).newkeysSeen;
}

std::uint32_t HandshakeInspector::clearSequence(Direction direction) const {
    return decoder(direction).frameSequence;
}

std::uint32_t HandshakeInspector::postNewkeysSequence(Direction direction) const {
    return machine_.postNewkeysExpectedSeq(direction);
}

const std::vector<std::uint8_t>& HandshakeInspector::postNewkeysRaw(
    Direction direction) const {
    return decoder(direction).postNewkeysRaw;
}

}  // namespace sshv
