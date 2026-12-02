#include "secoc/receiver.hpp"

#include "secoc/frame_codec.hpp"

#include <algorithm>
#include <sstream>

namespace secoc {

const char* verifyStatusName(VerifyStatus status) {
    switch (status) {
    case VerifyStatus::Accepted: return "Accepted";
    case VerifyStatus::ReplayRejected: return "ReplayRejected";
    case VerifyStatus::MacVerificationFailed: return "MacVerificationFailed";
    case VerifyStatus::UnknownDataId: return "UnknownDataId";
    case VerifyStatus::FrameTooShort: return "FrameTooShort";
    case VerifyStatus::FrameTooLong: return "FrameTooLong";
    case VerifyStatus::LayoutInvalid: return "LayoutInvalid";
    case VerifyStatus::MissingCmacCallback: return "MissingCmacCallback";
    case VerifyStatus::CmacCallbackFailed: return "CmacCallbackFailed";
    }
    return "Unknown";
}

SecOcReceiver::SecOcReceiver(const SecOcConfig& config) : config_(config) {}

void SecOcReceiver::setCmacCallback(CmacCallbackFn callback, void* userContext,
                                    const uint8_t* key, size_t keyLength) {
    cmacCallback_ = callback;
    cmacUserContext_ = userContext;
    cmacKey_.assign(key == nullptr ? nullptr : key,
                    key == nullptr ? nullptr : key + keyLength);
}

const DataIdConfig* SecOcReceiver::dataIdConfig(uint16_t dataId) const {
    return config_.find(dataId);
}

bool SecOcReceiver::hasDataId(uint16_t dataId) const {
    return config_.find(dataId) != nullptr;
}

DataIdRuntimeState& SecOcReceiver::mutableState(uint16_t dataId) {
    return states_[dataId];
}

const DataIdRuntimeState* SecOcReceiver::state(uint16_t dataId) const {
    const auto it = states_.find(dataId);
    return it == states_.end() ? nullptr : &it->second;
}

void SecOcReceiver::resetState(uint16_t dataId) {
    states_.erase(dataId);
}

void SecOcReceiver::resetAllStates() {
    states_.clear();
}

SecOcReceiver::SyncResult SecOcReceiver::ingestSync(uint16_t dataId, uint64_t fullFv) {
    SyncResult result;
    result.fullFv = fullFv;
    const DataIdConfig* cfg = config_.find(dataId);
    if (cfg == nullptr) {
        result.verdict = SyncVerdict::UnknownDataId;
        result.reason = "no configuration for DataId";
        return result;
    }

    DataIdRuntimeState& runtime = mutableState(dataId);
    const FvSegments segments = FvSegments::from(*cfg);
    const SyncDecision decision =
        evaluateSync(segments, fullFv, runtime.hasSyncWatermark,
                     runtime.syncTripWatermark, runtime.syncResetWatermark);
    result.verdict = decision.verdict;

    if (decision.verdict != SyncVerdict::Accepted) {
        // Rejected Sync must not move any local synchronization watermark/cache.
        result.reason = std::string("stale Sync Message: ") + syncVerdictName(decision.verdict) +
                        " (trip=" + std::to_string(decision.trip) +
                        ", reset=" + std::to_string(decision.reset) + ")";
        return result;
    }

    runtime.hasSyncFv = true;
    runtime.latestSyncFv = fullFv;
    runtime.hasSyncWatermark = true;
    runtime.syncTripWatermark = decision.trip;
    runtime.syncResetWatermark = decision.reset;
    result.reason = "Sync accepted";
    return result;
}

VerifyResult SecOcReceiver::verifyFrame(uint16_t dataId, const uint8_t* frame,
                                        size_t frameLength) {
    VerifyResult result;

    const DataIdConfig* cfg = config_.find(dataId);
    if (cfg == nullptr) {
        result.status = VerifyStatus::UnknownDataId;
        result.reason = "no configuration for DataId 0x" +
                        [&] { std::ostringstream out; out << std::hex << dataId; return out.str(); }();
        return result;
    }
    result.candidateBudget = cfg->verifyAttempts;

    if (frameLength == 0 || frame == nullptr) {
        result.status = VerifyStatus::FrameTooShort;
        result.reason = "empty frame";
        return result;
    }
    if (frameLength > 64u) {
        result.status = VerifyStatus::FrameTooLong;
        result.reason = "CAN-FD frames are at most 64 bytes";
        return result;
    }
    std::string configError;
    if (!cfg->validate(configError)) {
        result.status = VerifyStatus::LayoutInvalid;
        result.reason = configError;
        return result;
    }

    ExtractedFrame extracted;
    if (!extractSecuredFrame(*cfg, frame, frameLength, extracted)) {
        result.status = (extracted.error.find("shorter") != std::string::npos ||
                         extracted.error.find("extends beyond") != std::string::npos)
                            ? VerifyStatus::FrameTooShort
                            : VerifyStatus::LayoutInvalid;
        result.reason = extracted.error;
        return result;
    }

    if (cmacCallback_ == nullptr) {
        result.status = VerifyStatus::MissingCmacCallback;
        result.reason = "CMAC callback not injected";
        return result;
    }

    DataIdRuntimeState& runtime = mutableState(dataId);

    const std::optional<uint64_t> authAnchor =
        runtime.hasAuthFv ? std::optional<uint64_t>(runtime.lastAuthFv) : std::nullopt;
    const std::optional<uint64_t> syncAnchor =
        runtime.hasSyncFv ? std::optional<uint64_t>(runtime.latestSyncFv) : std::nullopt;

    const std::vector<uint64_t> candidates =
        buildFvCandidates(*cfg, extracted.truncatedFv, authAnchor, syncAnchor);

    const unsigned budget = cfg->verifyAttempts;
    for (size_t index = 0; index < candidates.size(); ++index) {
        if (result.candidatesTried >= budget) {
            break;
        }
        const uint64_t candidateFv = candidates[index];

        size_t messageBits = 0;
        std::vector<uint8_t> message =
            buildMacMessage(*cfg, extracted.payload, candidateFv, messageBits);
        if (message.empty()) {
            result.status = VerifyStatus::LayoutInvalid;
            result.reason = "failed constructing DataToAuthenticator";
            return result;
        }

        std::vector<uint8_t> mac(cfg->cmacFullLength, 0u);
        const bool callbackOk = cmacCallback_(
            cmacKey_.data(), cmacKey_.size(), message.data(), message.size(),
            mac.data(), mac.size(), cmacUserContext_);
        ++runtime.cmacCallCount;
        ++result.candidatesTried;

        if (!callbackOk) {
            // Non-recoverable crypto/key failure: stop immediately; no state
            // is touched (candidate probing is purely local).
            result.status = VerifyStatus::CmacCallbackFailed;
            result.reason = "CMAC callback reported failure";
            return result;
        }

        uint64_t expectedMac = 0;
        if (!topMacBitsToU64(mac.data(), mac.size(), cfg->authInfoTxLength, expectedMac)) {
            result.status = VerifyStatus::CmacCallbackFailed;
            result.reason = "CMAC output too short for AuthInfoTxLength";
            return result;
        }

        if (!constantTimeEqualU64(expectedMac, extracted.truncatedMac)) {
            continue;
        }

        // Truncated MAC matched: this is the only point where state may commit.
        result.acceptedFv = candidateFv;

        if (cfg->replayGate && runtime.hasAuthFv) {
            if (candidateFv == runtime.lastAuthFv) {
                ++runtime.replayRejectedFrames;
                result.status = VerifyStatus::ReplayRejected;
                result.reason = "MAC valid but Freshness Value duplicates the "
                                "committed authenticated cache (replay)";
                return result;
            }
            if (candidateFv < runtime.lastAuthFv) {
                // Late/reordered authentic frame inside the backward window:
                // accept the authentication result but keep the high-water cache
                // (never roll the monotonic cache backwards on a late frame).
                result.lateCandidate = true;
                ++runtime.acceptedFrames;
                result.status = VerifyStatus::Accepted;
                result.reason = "accepted late candidate below high-water mark";
                return result;
            }
        }

        runtime.hasAuthFv = true;
        runtime.lastAuthFv = candidateFv;
        ++runtime.acceptedFrames;
        result.status = VerifyStatus::Accepted;
        result.reason = result.lateCandidate ? "accepted (late)" : "accepted";
        return result;
    }

    ++runtime.failedFrames;
    result.status = VerifyStatus::MacVerificationFailed;
    result.reason = "no candidate FV produced a matching truncated MAC within " +
                    std::to_string(budget) + " attempt(s)";
    return result;
}

} // namespace secoc
