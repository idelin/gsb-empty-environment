#include "pivguard/piv_session.hpp"

#include <utility>

namespace pivguard {

namespace {

constexpr std::uint32_t kTagDynamicTemplate = 0x7C;
constexpr std::uint32_t kTagWitness = 0x80;
constexpr std::uint32_t kTagChallenge = 0x81;
constexpr std::uint32_t kTagResponse = 0x82;

}  // namespace

VerifyResult parseGaTemplate(const Bytes& templateTlv, GaTemplate& out) {
    out = GaTemplate{};
    out.rawTemplate = templateTlv;

    BerTlvNode root;
    VerifyResult result = BerTlvNode::parse(templateTlv, root);
    if (!result.ok()) {
        return result;
    }
    if (root.tag != kTagDynamicTemplate) {
        return VerifyResult::failure(
            ErrorCode::GaTemplateMalformed,
            "GENERAL AUTHENTICATE data must be a 7C dynamic authentication template",
            "root tag=0x" + toHex(root.tagBytes));
    }

    // 7C is the protocol container; its value is a flat sequence of the
    // context-specific 80/81/82 leaf TLVs. Parse explicitly (the framing parser
    // keeps values opaque, which is also required for PIV leaf tags whose tag
    // bytes carry the constructed bit pattern).
    std::vector<BerTlvNode> children;
    result = root.parseChildrenAsSequence(children);
    if (!result.ok()) {
        return result;
    }
    root.children = std::move(children);
    out.children = root.children;

    result = root.requireUniqueCriticalTags(
        {kTagWitness, kTagChallenge, kTagResponse});
    if (!result.ok()) {
        return VerifyResult::failure(ErrorCode::GaDuplicateSubtag,
                                    "duplicate sub-tag inside 7C template: " +
                                        result.reason,
                                    result.detail);
    }

    const BerTlvNode* witness = root.find(kTagWitness);
    const BerTlvNode* challenge = root.find(kTagChallenge);
    const BerTlvNode* response = root.find(kTagResponse);

    if (witness != nullptr) {
        out.hasWitness = true;
        out.witness = witness->value;
    }
    if (challenge != nullptr) {
        out.hasChallenge = true;
        out.challenge = challenge->value;
    }
    if (response != nullptr) {
        out.hasResponse = true;
        out.response = response->value;
    }
    return VerifyResult::success("7C template parsed");
}

Bytes buildGaTranscript(const GaRequest& request) {
    Bytes transcript;
    if (request.mutual) {
        const Bytes witnessTlv = BerTlvNode::encodeTlv(kTagWitness, request.witness);
        transcript.insert(transcript.end(), witnessTlv.begin(), witnessTlv.end());
    }
    const Bytes challengeTlv = BerTlvNode::encodeTlv(kTagChallenge, request.challenge);
    transcript.insert(transcript.end(), challengeTlv.begin(), challengeTlv.end());
    return transcript;
}

PivSession::PivSession(PivSessionConfig config) : config_(std::move(config)) {
    if (config_.pivAid.empty()) {
        config_.pivAid = pivDefaultAid();
    }
}

void PivSession::reset() {
    const Bytes aid = config_.pivAid;
    const std::uint32_t today = config_.todayYyyymmdd;
    config_ = PivSessionConfig{};
    config_.pivAid = aid;
    config_.todayYyyymmdd = today;
    state_ = SessionState::Idle;
    pin_ = PinStatus{};
    gaPending_ = false;
    pendingRequest_ = GaRequest{};
    pendingTranscript_.clear();
}

Bytes PivSession::buildSelectAidCommand() const {
    return buildSelectPivAidCommand(config_.pivAid);
}

VerifyResult PivSession::handleSelectResponse(const Bytes& responseApdu) {
    ApduResponse response;
    VerifyResult result = parseApduResponse(responseApdu, response);
    if (!result.ok()) {
        return result;
    }
    if (!response.isSuccess()) {
        return VerifyResult::failure(
            ErrorCode::ApduStatusWord, "SELECT PIV AID failed",
            "SW=" + response.statusHex());
    }
    // A successful SELECT establishes the PIV application for this card session.
    if (state_ == SessionState::Idle) {
        state_ = SessionState::Selected;
    }
    return VerifyResult::success("PIV AID selected");
}

Bytes PivSession::buildVerifyPinCommand(const std::string& pin) const {
    return ::pivguard::buildVerifyPinCommand(pin);
}

VerifyResult PivSession::handleVerifyResponse(const Bytes& responseApdu) {
    ApduResponse response;
    VerifyResult result = parseApduResponse(responseApdu, response);
    if (!result.ok()) {
        return result;
    }

    if (response.isSuccess()) {
        pin_.verified = true;
        pin_.locked = false;
        pin_.retriesRemaining = -1;
        state_ = SessionState::PinVerified;
        return VerifyResult::success("PIN verified for current session");
    }

    if (response.isPinLocked()) {
        pin_.verified = false;
        pin_.locked = true;
        pin_.retriesRemaining = 0;
        state_ = SessionState::PinLocked;
        return VerifyResult::failure(
            ErrorCode::SessionPinLocked,
            "card reports PIN authentication method blocked (69 83); PIN-protected "
            "slots are unavailable",
            "SW=" + response.statusHex());
    }

    if (response.isPinRetryCounter()) {
        const int retries = response.pinRetriesRemaining();
        pin_.verified = false;
        pin_.retriesRemaining = retries;
        if (retries <= 0) {
            pin_.locked = true;
            state_ = SessionState::PinLocked;
            return VerifyResult::failure(
                ErrorCode::SessionPinLocked,
                "PIN retry counter exhausted",
                "SW=" + response.statusHex());
        }
        pin_.locked = false;
        if (state_ == SessionState::PinVerified ||
            state_ == SessionState::GaVerified || state_ == SessionState::PinLocked) {
            state_ = SessionState::Selected;
        }
        return VerifyResult::failure(
            ErrorCode::ApduStatusWord, "VERIFY PIN rejected (wrong PIN)",
            "SW=" + response.statusHex() + " retriesRemaining=" +
                std::to_string(retries));
    }

    return VerifyResult::failure(ErrorCode::ApduStatusWord,
                                "VERIFY PIN returned an error status word",
                                "SW=" + response.statusHex());
}

Bytes PivSession::buildGetChuidCommand() const {
    return pivguard::buildGetChuidCommand();
}

VerifyResult PivSession::handleChuidResponse(
    const Bytes& responseApdu, const ChuidSignatureVerifier& verifier,
    ChuidDocument* document, std::uint32_t todayYyyymmdd) {
    ApduResponse response;
    VerifyResult result = parseApduResponse(responseApdu, response);
    if (!result.ok()) {
        return result;
    }
    if (!response.isSuccess()) {
        return VerifyResult::failure(ErrorCode::ApduStatusWord,
                                    "GET DATA CHUID failed",
                                    "SW=" + response.statusHex());
    }
    const std::uint32_t today =
        todayYyyymmdd != 0 ? todayYyyymmdd : config_.todayYyyymmdd;
    return verifyChuid(response.data, verifier, today, document);
}

VerifyResult PivSession::ensureSlotAllowed(std::uint8_t algorithmId,
                                           std::uint8_t keyReference) const {
    if (state_ == SessionState::Idle) {
        return VerifyResult::failure(
            ErrorCode::SessionNotSelected,
            "PIV AID has not been selected in this session; SELECT must precede "
            "any authentication operation");
    }

    VerifyResult policy = checkSlotAlgorithmPolicy(algorithmId, keyReference);
    if (!policy.ok()) {
        return policy;
    }

    if (slotRequiresPin(keyReference)) {
        if (pin_.locked || pin_.retriesRemaining == 0) {
            return VerifyResult::failure(
                ErrorCode::SessionPinLocked,
                "PIN is locked or retry count is zero; slot " +
                    std::string(slotName(keyReference)) + " (P2=0x" +
                    [&] {
                        Byte ref = keyReference;
                        return toHex(&ref, 1);
                    }() + ") is forbidden");
        }
        if (!pin_.verified) {
            return VerifyResult::failure(
                ErrorCode::SessionPinNotVerified,
                "slot " + std::string(slotName(keyReference)) +
                    " is PIN-protected but the current session has not passed "
                    "VERIFY PIN (INS=0x20); using the PIN-free 9E card-auth slot "
                    "response is not an acceptable substitute",
                "P2=0x" + [&] {
                    Byte ref = keyReference;
                    return toHex(&ref, 1);
                }());
        }
    }
    return VerifyResult::success("slot allowed by session state and policy");
}

VerifyResult PivSession::beginGeneralAuthenticate(const GaRequest& request,
                                                 Bytes& commandApdu) {
    if (gaPending_) {
        return VerifyResult::failure(
            ErrorCode::SessionGaPending,
            "a GENERAL AUTHENTICATE exchange is already awaiting its response");
    }

    VerifyResult gate = ensureSlotAllowed(request.algorithmId, request.keyReference);
    if (!gate.ok()) {
        return gate;
    }
    if (request.challenge.empty()) {
        return VerifyResult::failure(ErrorCode::GaMissingChallenge,
                                     "GA request requires a non-empty 0x81 challenge");
    }
    if (request.mutual && request.witness.empty()) {
        return VerifyResult::failure(ErrorCode::GaMissingWitness,
                                     "mutual GA requires a non-empty 0x80 witness");
    }
    if (!request.mutual && !request.witness.empty()) {
        // A witness without the mutual flag is ambiguous; require explicit mode.
        return VerifyResult::failure(ErrorCode::InvalidArgument,
                                     "witness provided but mutual=false");
    }

    const Bytes templateBody = buildGaTranscript(request);
    const Bytes templateTlv = BerTlvNode::encodeTlv(kTagDynamicTemplate, templateBody);
    commandApdu = encodeCommandApdu(0x00, 0x87, request.algorithmId,
                                   request.keyReference, templateTlv);

    pendingRequest_ = request;
    pendingTranscript_ = std::move(templateBody);
    gaPending_ = true;
    return VerifyResult::success("GENERAL AUTHENTICATE command built");
}

VerifyResult PivSession::handleGeneralAuthenticateResponse(
    const Bytes& responseApdu, const GaResponseVerifier& verifier,
    GaOutcome* outcome) {
    ApduResponse apduResponse;
    VerifyResult result = parseApduResponse(responseApdu, apduResponse);
    if (!result.ok()) {
        gaPending_ = false;
        return result;
    }

    if (!apduResponse.isSuccess()) {
        gaPending_ = false;
        if (apduResponse.isPinLocked()) {
            pin_.verified = false;
            pin_.locked = true;
            pin_.retriesRemaining = 0;
            state_ = SessionState::PinLocked;
            return VerifyResult::failure(
                ErrorCode::SessionPinLocked,
                "GENERAL AUTHENTICATE reported PIN blocked (69 83)",
                "SW=" + apduResponse.statusHex());
        }
        return VerifyResult::failure(
            ErrorCode::ApduStatusWord, "GENERAL AUTHENTICATE failed on card",
            "SW=" + apduResponse.statusHex());
    }

    if (!gaPending_) {
        return VerifyResult::failure(
            ErrorCode::SessionNoPendingGa,
            "GA response received without a preceding beginGeneralAuthenticate");
    }

    GaTemplate template_;
    result = parseGaTemplate(apduResponse.data, template_);
    if (!result.ok()) {
        gaPending_ = false;
        return result;
    }
    if (!template_.hasResponse || template_.response.empty()) {
        gaPending_ = false;
        return VerifyResult::failure(ErrorCode::GaMissingResponse,
                                    "GA response 7C template lacks tag 0x82 response");
    }

    // Re-check state/policy against the recorded request (defense in depth).
    result = ensureSlotAllowed(pendingRequest_.algorithmId,
                               pendingRequest_.keyReference);
    if (!result.ok()) {
        gaPending_ = false;
        return result;
    }

    if (!verifier) {
        gaPending_ = false;
        return VerifyResult::failure(ErrorCode::CryptoCallbackMissing,
                                     "no GA response verification callback injected");
    }

    VerifyResult verified = verifier(pendingRequest_.algorithmId,
                                     pendingRequest_.keyReference,
                                     pendingTranscript_, template_.response);
    gaPending_ = false;
    if (!verified.ok()) {
        return VerifyResult::failure(
            ErrorCode::SignatureRejected,
            "GA 0x82 response failed slot-bound signature verification "
            "(challenge/witness transcript or slot key mismatch)",
            verified.toString());
    }

    state_ = SessionState::GaVerified;
    if (outcome != nullptr) {
        outcome->algorithmId = pendingRequest_.algorithmId;
        outcome->keyReference = pendingRequest_.keyReference;
        outcome->mutual = pendingRequest_.mutual;
        outcome->challenge = pendingRequest_.challenge;
        outcome->witness = pendingRequest_.witness;
        outcome->transcript = pendingTranscript_;
        outcome->responseSignature = std::move(template_.response);
    }
    return VerifyResult::success("GENERAL AUTHENTICATE response verified");
}

}  // namespace pivguard
