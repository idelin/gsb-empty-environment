#include "lorawan11/security.hpp"

namespace lorawan11 {

MacSecurityEngine::MacSecurityEngine(std::size_t uplinkWindowSize,
                                   std::size_t downlinkWindowSize)
    : uplink_(uplinkWindowSize), downlink_(downlinkWindowSize) {}

void MacSecurityEngine::setProtocol(ProtocolVersion version) {
    protocol_ = version;
    micMode_ = (version == ProtocolVersion::V1_1) ? MicMode::Dual11
                                                  : MicMode::LegacySingle;
}

void MacSecurityEngine::setMicMode(MicMode mode) {
    micMode_ = mode;
}

void MacSecurityEngine::setSessionKeys11(const SessionKeys11& keys) {
    keys11_ = keys;
    hasKeys11_ = true;
}

void MacSecurityEngine::setLegacyNetworkKey(const Key128& nwkSKey) {
    legacyKey_ = nwkSKey;
    hasLegacyKey_ = true;
}

void MacSecurityEngine::resetCounters(uint32_t initialFcntUp,
                                      uint32_t initialFcntDown) {
    uplink_.reset(initialFcntUp);
    downlink_.reset(initialFcntDown);
}

SecurityReport MacSecurityEngine::verifyUplink(const uint8_t* frame,
                                              std::size_t length,
                                              const UplinkOptions& options) {
    return verifyDataDirection(frame, length, /*uplink=*/true, &options);
}

SecurityReport MacSecurityEngine::verifyUplink(ByteView frame,
                                               const UplinkOptions& options) {
    return verifyUplink(frame.data(), frame.size(), options);
}

SecurityReport MacSecurityEngine::verifyDownlink(const uint8_t* frame,
                                                 std::size_t length) {
    return verifyDataDirection(frame, length, /*uplink=*/false, nullptr);
}

SecurityReport MacSecurityEngine::verifyDownlink(ByteView frame) {
    return verifyDownlink(frame.data(), frame.size());
}

SecurityReport MacSecurityEngine::verifyDataDirection(
    const uint8_t* frame, std::size_t length, bool uplink,
    const UplinkOptions* optionsPtr) {
    const UplinkOptions defaultOptions;
    const UplinkOptions& options = optionsPtr != nullptr ? *optionsPtr
                                                       : defaultOptions;
    const Direction direction =
        uplink ? Direction::Uplink : Direction::Downlink;
    const MicMode mode = micMode_;

    SecurityReport report;

    FrameParseResult parsed = parseDataFrame(frame, length);
    if (!parsed.ok()) {
        report.status = parsed.status;
        report.reason = statusToString(parsed.status);
        return report;
    }

    const ParsedFrame& f = parsed.frame;
    report.frameParsed = true;
    report.frame = f;

    ReplayWindow& window = uplink ? uplink_ : downlink_;
    const uint32_t fullFcnt = window.restoreTruncated(f.fhdr.fcnt16);
    report.fcnt32 = fullFcnt;

    UplinkMicParams params;
    params.confFcnt = options.confFcnt;
    params.txDr = options.txDr;
    params.txCh = options.txCh;
    params.direction = direction;
    params.devAddr = f.fhdr.devAddr;
    params.fcntUp = fullFcnt;

    // ---- Integrity verification happens BEFORE window commitment ---------
    if (uplink && mode == MicMode::Dual11) {
        if (!hasKeys11_) {
            report.status = Status::InvalidArgument;
            report.reason = "LoRaWAN 1.1 session keys not configured";
            return report;
        }
        const DualMicCheck micCheck = verifyUplinkDualMic(
            keys11_.fNwkSIntKey, keys11_.sNwkSIntKey, params, f.message,
            f.mic);
        report.forwardingMicValid = micCheck.forwardingValid;
        report.serviceMicValid = micCheck.serviceValid;
        if (!micCheck.forwardingValid) {
            report.status = Status::ForwardingMicMismatch;
            report.reason = statusToString(Status::ForwardingMicMismatch);
            return report;
        }
        if (!micCheck.serviceValid) {
            report.status = Status::ServiceMicMismatch;
            report.reason = statusToString(Status::ServiceMicMismatch);
            return report;
        }
    } else if (uplink && mode == MicMode::ForwardingOnly) {
        if (!hasKeys11_) {
            report.status = Status::InvalidArgument;
            report.reason = "FNwkSIntKey not configured";
            return report;
        }
        report.forwardingMicValid = verifyForwardingMicHalf(
            keys11_.fNwkSIntKey, params, f.message, f.mic);
        if (!report.forwardingMicValid) {
            report.status = Status::ForwardingMicMismatch;
            report.reason = statusToString(Status::ForwardingMicMismatch);
            return report;
        }
    } else {
        // Legacy single-MIC path (1.0.x NwkSKey; 1.1 downlink SNwkSIntKey;
        // or 1.1-device/1.0-NS interop using the configured network key).
        const Key128& key = uplink
                                ? (hasLegacyKey_ ? legacyKey_
                                                 : keys11_.fNwkSIntKey)
                                : (hasKeys11_ ? keys11_.sNwkSIntKey
                                              : legacyKey_);
        const bool keyAvailable =
            uplink ? (hasLegacyKey_ || hasKeys11_) : (hasKeys11_ || hasLegacyKey_);
        if (!keyAvailable) {
            report.status = Status::InvalidArgument;
            report.reason = "network integrity key not configured";
            return report;
        }
        report.legacyMicValid = verifyDataMicB0(
            key, direction, f.fhdr.devAddr, fullFcnt, f.message, f.mic);
        report.forwardingMicValid = report.legacyMicValid;
        if (!report.legacyMicValid) {
            report.status = Status::MicMismatch;
            report.reason = statusToString(Status::MicMismatch);
            return report;
        }
    }

    // ---- Authenticated frame: apply the anti-replay window --------------
    if (options.checkReplay) {
        const FCntDecision decision = window.checkAndAccept(fullFcnt);
        report.fcntDecision = decision;
        report.counterAccepted = decision.accepted();
        if (decision.verdict == FCntVerdict::DuplicateReplay) {
            report.status = Status::ReplayDetected;
            report.reason = statusToString(Status::ReplayDetected);
            return report;
        }
        if (decision.verdict == FCntVerdict::StaleOutsideWindow) {
            report.status = Status::StaleFrameCounter;
            report.reason = statusToString(Status::StaleFrameCounter);
            return report;
        }
    } else {
        report.counterAccepted = true;
    }

    report.status = Status::Ok;
    report.reason = "frame accepted";
    return report;
}

JoinEvaluation MacSecurityEngine::processJoinAccept(
    DowngradeGuard& guard, const uint8_t* frame, std::size_t length,
    const Key128* joinMicKey) {
    JoinAcceptParseResult parsed = parseJoinAccept(frame, length);
    if (!parsed.ok()) {
        JoinEvaluation evaluation;
        evaluation.decision = JoinDecision::Malformed;
        evaluation.offered = ProtocolVersion::V1_1;
        evaluation.floor = guard.policy().minimumVersion;
        evaluation.reason = statusToString(parsed.status);
        return evaluation;
    }

    if (joinMicKey != nullptr) {
        if (!verifyJoinMic(*joinMicKey, parsed.info.message, parsed.info.mic)) {
            JoinEvaluation evaluation;
            evaluation.decision = JoinDecision::Malformed;
            evaluation.offered = parsed.info.version;
            evaluation.floor = guard.establishedVersion();
            evaluation.reason = "JoinAccept MIC verification failed";
            return evaluation;
        }
    }

    return guard.evaluate(parsed.info);
}

JoinEvaluation MacSecurityEngine::processJoinAccept(DowngradeGuard& guard,
                                                   ByteView frame,
                                                   const Key128* joinMicKey) {
    return processJoinAccept(guard, frame.data(), frame.size(), joinMicKey);
}

JoinEvaluation checkJoinAcceptNegotiation(const uint8_t* frame,
                                          std::size_t length,
                                          const JoinNegotiationPolicy& policy,
                                          ProtocolVersion sessionVersion) {
    DowngradeGuard guard(policy);
    guard.beginSession(sessionVersion);
    return negotiateJoinAccept(guard, frame, length);
}

}  // namespace lorawan11
