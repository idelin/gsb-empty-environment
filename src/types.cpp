#include "link16/types.hpp"

namespace link16 {

const char* keyLayerName(KeyLayer layer) {
    switch (layer) {
    case KeyLayer::Transport:
        return "transport-cvll";
    case KeyLayer::Message:
        return "message-cvll";
    }
    return "unknown-cvll";
}

const char* rejectReasonName(RejectReason reason) {
    switch (reason) {
    case RejectReason::None:
        return "accepted";
    case RejectReason::MalformedFrame:
        return "malformed-frame";
    case RejectReason::BadMagic:
        return "bad-magic";
    case RejectReason::UnsupportedVersion:
        return "unsupported-version";
    case RejectReason::BadFlags:
        return "bad-flags";
    case RejectReason::PlaintextDowngrade:
        return "plaintext-downgrade";
    case RejectReason::BadSlotCoordinate:
        return "bad-slot-coordinate";
    case RejectReason::StaleSlot:
        return "stale-slot";
    case RejectReason::Replay:
        return "replay";
    case RejectReason::KeyPeriodInvalid:
        return "key-period-invalid";
    case RejectReason::UnknownKeyPeriod:
        return "unknown-key-period";
    case RejectReason::TransportAuthFailed:
        return "transport-auth-failed";
    case RejectReason::MessageAuthFailed:
        return "message-auth-failed";
    case RejectReason::JHeaderInvalid:
        return "j-header-invalid";
    case RejectReason::PayloadTooLarge:
        return "payload-too-large";
    }
    return "unknown-reject";
}

uint64_t SlotCoordinate::linear(const TimeGeometry& geometry) const {
    return (epoch * static_cast<uint64_t>(geometry.framesPerEpoch) + frame) *
               static_cast<uint64_t>(geometry.slotsPerFrame) +
           slot;
}

SlotCoordinate SlotCoordinate::fromLinear(uint64_t linearSlot,
                                          const TimeGeometry& geometry) {
    SlotCoordinate coordinate;
    coordinate.slot = static_cast<uint32_t>(linearSlot % geometry.slotsPerFrame);
    const uint64_t globalFrame = linearSlot / geometry.slotsPerFrame;
    coordinate.frame =
        static_cast<uint32_t>(globalFrame % geometry.framesPerEpoch);
    coordinate.epoch = globalFrame / geometry.framesPerEpoch;
    return coordinate;
}

bool SlotCoordinate::isValid(const TimeGeometry& geometry) const {
    return geometry.slotsPerFrame > 0 && geometry.framesPerEpoch > 0 &&
           slot < geometry.slotsPerFrame && frame < geometry.framesPerEpoch;
}

bool SlotCoordinate::operator==(const SlotCoordinate& other) const {
    return epoch == other.epoch && frame == other.frame && slot == other.slot;
}

bool SlotCoordinate::operator!=(const SlotCoordinate& other) const {
    return !(*this == other);
}

} // namespace link16
