#include "link16/engine.hpp"

#include "link16/crypto.hpp"

#include <stdexcept>
#include <utility>

namespace link16 {

namespace {

constexpr uint8_t kMsgMicDomain[] = "LINK16/J-MSG-MIC/v1";
constexpr uint8_t kTxMicDomain[] = "LINK16/L16-TX-MIC/v1";
constexpr uint8_t kJHeaderCtrDomain[] = "LINK16/JHDR-CTR/v1";
constexpr uint8_t kPayloadCtrDomain[] = "LINK16/PLD-CTR/v1";

} // namespace

Link16SecurityEngine::Link16SecurityEngine(const EngineConfig& config,
                                           const RootKeyMaterial& roots)
    : config_(config),
      keys_(roots, config.transportRotationSlots, config.messageRotationSlots),
      window_(config.replayWindowSlots) {
    if (config_.geometry.slotsPerFrame == 0 || config_.geometry.framesPerEpoch == 0) {
        throw std::invalid_argument("Link16SecurityEngine: invalid time geometry");
    }
    if (config_.replayWindowSlots == 0) {
        throw std::invalid_argument("Link16SecurityEngine: replay window capacity must be > 0");
    }
    if (config_.transportRotationSlots == 0 || config_.messageRotationSlots == 0) {
        throw std::invalid_argument("Link16SecurityEngine: CVLL rotation interval must be > 0");
    }
}

const EngineConfig& Link16SecurityEngine::config() const {
    return config_;
}

CvllManager& Link16SecurityEngine::keyManager() {
    return keys_;
}

const CvllManager& Link16SecurityEngine::keyManager() const {
    return keys_;
}

SlidingReplayWindow& Link16SecurityEngine::replayWindow() {
    return window_;
}

const SlidingReplayWindow& Link16SecurityEngine::replayWindow() const {
    return window_;
}

const EngineStats& Link16SecurityEngine::stats() const {
    return stats_;
}

std::vector<CvllRotationEvent> Link16SecurityEngine::advanceClock(
    const SlotCoordinate& coordinate) {
    return advanceClockLinear(coordinate.linear(config_.geometry));
}

std::vector<CvllRotationEvent> Link16SecurityEngine::advanceClockLinear(
    uint64_t linearSlot) {
    return keys_.advanceClock(linearSlot);
}

OpenResult Link16SecurityEngine::reject(OpenResult& result, RejectReason reason) {
    result.accepted = false;
    result.reason = reason;
    switch (reason) {
    case RejectReason::MalformedFrame:
    case RejectReason::BadMagic:
    case RejectReason::UnsupportedVersion:
    case RejectReason::BadFlags:
        ++stats_.rejectedMalformed;
        break;
    case RejectReason::PlaintextDowngrade:
        ++stats_.rejectedDowngrade;
        break;
    case RejectReason::BadSlotCoordinate:
    case RejectReason::PayloadTooLarge:
        ++stats_.rejectedPolicy;
        break;
    case RejectReason::StaleSlot:
    case RejectReason::Replay:
        ++stats_.rejectedSlot;
        break;
    case RejectReason::KeyPeriodInvalid:
    case RejectReason::UnknownKeyPeriod:
        ++stats_.rejectedKeyPeriod;
        break;
    case RejectReason::TransportAuthFailed:
    case RejectReason::MessageAuthFailed:
        ++stats_.rejectedAuth;
        break;
    case RejectReason::JHeaderInvalid:
        ++stats_.rejectedJHeader;
        break;
    case RejectReason::None:
        break;
    }
    return result;
}

std::vector<uint8_t> Link16SecurityEngine::seal(const JSeriesHeader& jHeader,
                                               const std::vector<uint8_t>& payload,
                                               const SlotCoordinate& coordinate) {
    if (!jHeader.isValid()) {
        throw std::invalid_argument("Link16SecurityEngine: invalid J-series header");
    }
    if (!coordinate.isValid(config_.geometry)) {
        throw std::invalid_argument("Link16SecurityEngine: slot coordinate out of geometry");
    }
    if (payload.size() > config_.maxPayloadBytes) {
        throw std::invalid_argument("Link16SecurityEngine: payload exceeds maxPayloadBytes");
    }

    const uint64_t linearSlot = coordinate.linear(config_.geometry);
    keys_.advanceClock(linearSlot);

    const uint32_t transportPeriod = keys_.transport().active().periodId;
    const uint32_t messagePeriod = keys_.message().active().periodId;
    const std::array<uint8_t, kKeySize> transportKey = keys_.transport().active().cvll;
    const std::array<uint8_t, kKeySize> messageKey = keys_.message().active().cvll;

    std::array<uint8_t, kJHeaderSize> plainJHeader{};
    if (!jHeader.encode(plainJHeader)) {
        throw std::invalid_argument("Link16SecurityEngine: J-header encode failed");
    }
    const std::vector<uint8_t> plainJHeaderVector(plainJHeader.begin(), plainJHeader.end());

    // Transport layer protects the canonical J-series header.
    const std::vector<uint8_t> protectedJHeader =
        crypto::ctrCrypt(transportKey, kJHeaderCtrDomain, sizeof(kJHeaderCtrDomain) - 1,
                         linearSlot, plainJHeaderVector);
    std::array<uint8_t, kJHeaderSize> protectedJHeaderArray{};
    std::copy(protectedJHeader.begin(), protectedJHeader.end(),
              protectedJHeaderArray.begin());

    // Message layer protects the tactical payload.
    const std::vector<uint8_t> encryptedPayload =
        crypto::ctrCrypt(messageKey, kPayloadCtrDomain, sizeof(kPayloadCtrDomain) - 1,
                         linearSlot, payload);

    OuterFrameHeader outer;
    outer.flags = static_cast<uint8_t>(kFlagEncrypted | kFlagAuthenticated | kFlagJSeries);
    outer.epoch = coordinate.epoch;
    outer.frame = static_cast<uint16_t>(coordinate.frame);
    outer.slot = static_cast<uint16_t>(coordinate.slot);
    outer.transportPeriod = transportPeriod;
    outer.messagePeriod = messagePeriod;
    outer.jHeaderLength = kJHeaderSize;
    outer.payloadLength = static_cast<uint32_t>(encryptedPayload.size());

    std::array<uint8_t, kOuterHeaderSize> outerBytes{};
    outer.encode(outerBytes);

    // Message MIC covers the J-header, payload and the outer security context.
    std::array<uint8_t, kTagSize> messageTag{};
    {
        crypto::HmacSha256 messageMic(messageKey);
        messageMic.update(kMsgMicDomain, sizeof(kMsgMicDomain) - 1);
        messageMic.update(outerBytes.data(), outerBytes.size());
        messageMic.update(protectedJHeader.data(), protectedJHeader.size());
        messageMic.update(encryptedPayload.data(), encryptedPayload.size());
        messageTag = messageMic.finalize();
    }

    // Transport MIC covers the complete frame prefix including the message tag.
    std::array<uint8_t, kTagSize> transportTag{};
    {
        crypto::HmacSha256 transportMic(transportKey);
        transportMic.update(kTxMicDomain, sizeof(kTxMicDomain) - 1);
        transportMic.update(outerBytes.data(), outerBytes.size());
        transportMic.update(protectedJHeader.data(), protectedJHeader.size());
        transportMic.update(encryptedPayload.data(), encryptedPayload.size());
        transportMic.update(messageTag.data(), messageTag.size());
        transportTag = transportMic.finalize();
    }

    ++stats_.sealed;
    return buildWireFrame(outer, protectedJHeaderArray, encryptedPayload,
                         messageTag, transportTag);
}

OpenResult Link16SecurityEngine::open(const std::vector<uint8_t>& wire) {
    OpenResult result;

    DecodedFrame frame;
    RejectReason parseReason = RejectReason::MalformedFrame;
    if (!parseWireFrame(wire, frame, parseReason)) {
        return reject(result, parseReason);
    }

    const OuterFrameHeader& outer = frame.outer;
    result.coordinate = SlotCoordinate{outer.epoch, outer.frame, outer.slot};

    if (!result.coordinate.isValid(config_.geometry)) {
        return reject(result, RejectReason::BadSlotCoordinate);
    }
    const uint64_t linearSlot = result.coordinate.linear(config_.geometry);
    result.linearSlot = linearSlot;
    result.transportPeriod = outer.transportPeriod;
    result.messagePeriod = outer.messagePeriod;

    if (outer.payloadLength > config_.maxPayloadBytes) {
        return reject(result, RejectReason::PayloadTooLarge);
    }

    const bool plaintextDowngrade = (outer.flags & kFlagPlaintextDowngrade) != 0;
    const bool secureBitsPresent =
        (outer.flags & kFlagEncrypted) != 0 && (outer.flags & kFlagAuthenticated) != 0;
    if (plaintextDowngrade || (config_.requireSecureFrame && !secureBitsPresent)) {
        return reject(result, RejectReason::PlaintextDowngrade);
    }

    // Non-mutating replay classification first: expired and duplicate frames
    // are dropped before any cryptographic work or state commit.
    const SlidingReplayWindow::Probe windowProbe = window_.probe(linearSlot);
    if (windowProbe == SlidingReplayWindow::Probe::TooOld) {
        return reject(result, RejectReason::StaleSlot);
    }
    if (windowProbe == SlidingReplayWindow::Probe::Duplicate) {
        return reject(result, RejectReason::Replay);
    }

    // CVLL period schedule check: a period id that does not match the slot
    // (expired key period or cross-cycle injection) is rejected outright.
    if (!keys_.checkPeriods(outer.transportPeriod, outer.messagePeriod, linearSlot)) {
        return reject(result, RejectReason::KeyPeriodInvalid);
    }
    const std::array<uint8_t, kKeySize> transportKey =
        keys_.transportKey(outer.transportPeriod);
    const std::array<uint8_t, kKeySize> messageKey =
        keys_.messageKey(outer.messagePeriod);

    // Constant-time transport MIC over the verbatim frame prefix
    // (outer header || protected J-header || encrypted payload || message tag).
    std::array<uint8_t, kTagSize> transportTagExpected{};
    {
        crypto::HmacSha256 transportMic(transportKey);
        transportMic.update(kTxMicDomain, sizeof(kTxMicDomain) - 1);
        transportMic.update(wire.data(), frame.transportTagOffset);
        transportTagExpected = transportMic.finalize();
    }
    if (!crypto::constantTimeEqual(transportTagExpected.data(),
                                   frame.transportTagBytes(), kTagSize)) {
        return reject(result, RejectReason::TransportAuthFailed);
    }

    // Constant-time inner message MIC over outer context + J-header + payload.
    std::array<uint8_t, kTagSize> messageTagExpected{};
    {
        crypto::HmacSha256 messageMic(messageKey);
        messageMic.update(kMsgMicDomain, sizeof(kMsgMicDomain) - 1);
        messageMic.update(wire.data(), kOuterHeaderSize);
        messageMic.update(frame.jHeaderBytes(), kJHeaderSize);
        messageMic.update(frame.payloadBytes(), outer.payloadLength);
        messageTagExpected = messageMic.finalize();
    }
    if (!crypto::constantTimeEqual(messageTagExpected.data(),
                                   frame.messageTagBytes(), kTagSize)) {
        return reject(result, RejectReason::MessageAuthFailed);
    }

    // Tags verified: remove the two CVLL stream layers.
    const std::vector<uint8_t> protectedJHeader(
        frame.jHeaderBytes(), frame.jHeaderBytes() + kJHeaderSize);
    const std::vector<uint8_t> plainJHeader =
        crypto::ctrCrypt(transportKey, kJHeaderCtrDomain, sizeof(kJHeaderCtrDomain) - 1,
                         linearSlot, protectedJHeader);

    JSeriesHeader jHeader;
    if (!JSeriesHeader::decode(plainJHeader.data(), plainJHeader.size(), jHeader)) {
        return reject(result, RejectReason::JHeaderInvalid);
    }

    const std::vector<uint8_t> encryptedPayload(
        frame.payloadBytes(), frame.payloadBytes() + outer.payloadLength);
    std::vector<uint8_t> payload =
        crypto::ctrCrypt(messageKey, kPayloadCtrDomain, sizeof(kPayloadCtrDomain) - 1,
                         linearSlot, encryptedPayload);

    // Single commit point for security state: only a fully authenticated,
    // fresh frame advances the sliding window.
    window_.commit(linearSlot);

    result.accepted = true;
    result.reason = RejectReason::None;
    result.jHeader = jHeader;
    result.payload = std::move(payload);
    ++stats_.accepted;
    return result;
}

void Link16SecurityEngine::resetSecurityState() {
    window_.reset();
    keys_.reset();
    stats_ = EngineStats{};
}

} // namespace link16
