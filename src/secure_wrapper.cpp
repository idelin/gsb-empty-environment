#include "knx_firewall/secure_wrapper.hpp"

#include <algorithm>
#include <cstring>

namespace knxfw {

std::array<Byte, kIso22510NonceSize> buildIso22510Nonce(
    const SecureWrapperFields& fields) {
    std::array<Byte, kIso22510NonceSize> nonce{};

    // Bytes 0..5:   48-bit Sequence Identifier (big-endian)
    beStoreU48(nonce.data(), fields.sequence);
    // Bytes 6..11: 48-bit Serial Number (raw device serial octets)
    std::copy(fields.serial.begin(), fields.serial.end(),
              nonce.begin() + kSequenceIdSize);
    // Bytes 12..13: 16-bit Message Tag (big-endian)
    beStoreU16(nonce.data() + kSequenceIdSize + kSerialNumberSize,
               fields.messageTag);
    return nonce;
}

SecureWrapperParseResult parseSecureWrapper(ByteView buffer) {
    SecureWrapperParseResult result;
    ParsedSecureWrapper& frame = result.frame;
    frame.raw = buffer;

    // --- 6-byte KNXnet/IP header -------------------------------------------
    if (buffer.size() < kKnxnetIpHeaderSize) {
        result.error = ErrorCode::BufferTooShort;
        return result;
    }

    frame.header.headerLength = buffer[0];
    frame.header.protocolVersion = buffer[1];
    frame.header.serviceType = beLoadU16(buffer.data() + 2);
    frame.header.totalLength = beLoadU16(buffer.data() + 4);

    // Header Length is fixed at 0x06 for KNXnet/IP. Any other value means a
    // malformed/unsupported (possibly reserved/extended) header.
    if (frame.header.headerLength != kKnxnetIpHeaderLength) {
        result.error = ErrorCode::BadHeaderLength;
        return result;
    }
    if (frame.header.protocolVersion != kKnxnetIpProtocolVersion) {
        result.error = ErrorCode::BadProtocolVersion;
        return result;
    }
    if (frame.header.serviceType != kServiceTypeSecureWrapper) {
        result.error = ErrorCode::BadServiceType;
        return result;
    }
    // Total Length covers the whole datagram including the 6-byte header and
    // must equal the actual buffer length.
    if (static_cast<std::size_t>(frame.header.totalLength) != buffer.size()) {
        result.error = ErrorCode::TotalLengthMismatch;
        return result;
    }

    // --- Fixed Secure Wrapper fields + trailing MAC -----------------------
    // Minimum frame = 22-byte outer header + 16-byte MAC (empty ciphertext).
    if (buffer.size() < kOuterHeaderSize + kCcmMacSize) {
        result.error = ErrorCode::BufferTooShort;
        return result;
    }

    std::size_t offset = kKnxnetIpHeaderSize;

    frame.fields.sessionId = beLoadU16(buffer.data() + offset);
    offset += kSessionIdSize;

    frame.fields.sequence = beLoadU48(buffer.data() + offset);
    offset += kSequenceIdSize;

    std::memcpy(frame.fields.serial.data(), buffer.data() + offset,
                kSerialNumberSize);
    offset += kSerialNumberSize;

    frame.fields.messageTag = beLoadU16(buffer.data() + offset);
    offset += kMessageTagSize;

    // offset == kOuterHeaderSize (22).
    const std::size_t macOffset = buffer.size() - kCcmMacSize;

    frame.outerHeader = buffer.subview(0, kOuterHeaderSize);
    frame.ciphertext = buffer.subview(kOuterHeaderSize,
                                      macOffset - kOuterHeaderSize);
    frame.mac = buffer.subview(macOffset, kCcmMacSize);

    frame.nonce = buildIso22510Nonce(frame.fields);

    // Defensive invariant: the decoded 48-bit sequence cannot exceed the
    // 48-bit space because it was read from six octets.
    if (frame.fields.sequence > kSequenceIdentifierMax) {
        result.error = ErrorCode::ReservedFieldViolation;
        return result;
    }

    result.error = ErrorCode::Ok;
    return result;
}

// --- ReplayKey --------------------------------------------------------------

bool ReplayKey::operator<(const ReplayKey& other) const {
    if (sessionId != other.sessionId) {
        return sessionId < other.sessionId;
    }
    return std::lexicographical_compare(serial.begin(), serial.end(),
                                        other.serial.begin(), other.serial.end());
}

bool ReplayKey::operator==(const ReplayKey& other) const {
    return sessionId == other.sessionId && serial == other.serial;
}

// --- ReplayGuard ------------------------------------------------------------

ReplayGuard::ReplayGuard(std::size_t toleranceWindow)
    : windowSize_(toleranceWindow == 0 ? 1 : toleranceWindow) {}

ReplayGuard::ReplayGuard(const ReplayWindowConfig& config)
    : windowSize_(config.toleranceWindow == 0 ? 1 : config.toleranceWindow) {}

void ReplayGuard::pruneWindow(Window& window) const {
    const std::uint64_t floor =
        window.highWater >= windowSize_ - 1
            ? window.highWater - static_cast<std::uint64_t>(windowSize_ - 1)
            : 0;
    window.recent.erase(
        std::remove_if(window.recent.begin(), window.recent.end(),
                       [floor](std::uint64_t value) { return value < floor; }),
        window.recent.end());
}

ErrorCode ReplayGuard::checkAndCommit(
    std::uint16_t sessionId,
    const std::array<Byte, kSerialNumberSize>& serial,
    std::uint64_t sequence) {
    if (sequence > kSequenceIdentifierMax) {
        return ErrorCode::InternalError;
    }

    // The 48-bit counter is saturated at all-ones. Accepting that value would
    // leave no valid successor and any subsequent zero would be a wrap; the
    // specification therefore treats the saturated identifier as invalid.
    if (sequence == kSequenceIdentifierMax) {
        return ErrorCode::SequenceSaturated;
    }

    ReplayKey key{sessionId, serial};
    Window& window = windows_[key];

    if (!window.initialized) {
        window.initialized = true;
        window.highWater = sequence;
        window.recent.push_back(sequence);
        return ErrorCode::Ok;
    }

    if (sequence > window.highWater) {
        // Monotonic advance (including a forward drift jump).
        window.highWater = sequence;
        window.recent.push_back(sequence);
        pruneWindow(window);
        return ErrorCode::Ok;
    }

    // sequence <= highWater: exact duplicates are always replays.
    if (std::find(window.recent.begin(), window.recent.end(), sequence) !=
        window.recent.end()) {
        return ErrorCode::ReplayDetected;
    }

    // A smaller value is tolerable only inside the clock-drift/reorder
    // window and only if it has not been accepted before.
    const std::uint64_t floor =
        window.highWater >= windowSize_ - 1
            ? window.highWater - static_cast<std::uint64_t>(windowSize_ - 1)
            : 0;
    if (sequence >= floor) {
        window.recent.push_back(sequence);
        pruneWindow(window);
        return ErrorCode::Ok;
    }

    // Too old: stale replay or a 48-bit wrap to a low value.
    if (window.highWater == kSequenceIdentifierMax - 1 && sequence < floor) {
        return ErrorCode::SequenceWrapDetected;
    }
    return ErrorCode::ReplayDetected;
}

void ReplayGuard::reset() {
    windows_.clear();
}

std::size_t ReplayGuard::trackedKeyCount() const {
    return windows_.size();
}

std::size_t ReplayGuard::acceptedCountFor(
    std::uint16_t sessionId,
    const std::array<Byte, kSerialNumberSize>& serial) const {
    ReplayKey key{sessionId, serial};
    const auto it = windows_.find(key);
    if (it == windows_.end()) {
        return 0;
    }
    return it->second.recent.size();
}

// --- Combined verification -------------------------------------------------

ErrorCode verifySecureWrapper(ByteView buffer,
                              const CcmVerifyDecryptCallback& ccm,
                              ReplayGuard& replayGuard,
                              ParsedSecureWrapper& outFrame,
                              ByteVector& outPlaintext) {
    SecureWrapperParseResult parsed = parseSecureWrapper(buffer);
    if (parsed.error != ErrorCode::Ok) {
        return parsed.error;
    }
    outFrame = std::move(parsed.frame);

    if (!ccm) {
        return ErrorCode::CryptoCallbackMissing;
    }

    CcmVerificationRequest request;
    request.nonce = ByteView(outFrame.nonce);
    request.associatedData = outFrame.outerHeader;
    request.ciphertext = outFrame.ciphertext;
    request.mac = outFrame.mac;

    bool verified = false;
    try {
        verified = ccm(request, outPlaintext);
    } catch (...) {
        // Fail closed: a misbehaving callback must never bypass integrity.
        outPlaintext.clear();
        return ErrorCode::CcmAuthenticationFailed;
    }

    if (!verified) {
        outPlaintext.clear();
        return ErrorCode::CcmAuthenticationFailed;
    }
    if (outPlaintext.size() != outFrame.ciphertext.size()) {
        outPlaintext.clear();
        return ErrorCode::InternalError;
    }

    return replayGuard.checkAndCommit(outFrame.fields.sessionId,
                                      outFrame.fields.serial,
                                      outFrame.fields.sequence);
}

}  // namespace knxfw
