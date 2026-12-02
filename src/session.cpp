#include "ft_wlc/session.hpp"

#include <algorithm>

namespace ft_wlc {

namespace {

bool containsBytes(const std::vector<Bytes>& values, const Bytes& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

void appendUnique(std::vector<Bytes>& values, const Bytes& value) {
    if (!containsBytes(values, value)) values.push_back(value);
}

}  // namespace

FtMessageIdentity identityFromElements(FtMessageKind kind,
                                       const MacAddress& staMac,
                                       const MacAddress& targetBssid,
                                       const FtElements& elements) {
    FtMessageIdentity identity;
    identity.kind = kind;
    identity.staMac = staMac;
    identity.targetBssid = targetBssid;
    identity.mdid = elements.mdie.mdid;
    if (const Bytes* value = elements.ftie.r0khId()) identity.r0khId = *value;
    if (const Bytes* value = elements.ftie.r1khId()) identity.r1khId = *value;
    identity.snonce = elements.ftie.snonce;
    identity.anonce = elements.ftie.anonce;
    return identity;
}

FtSession* FtSessionTable::find(const FtSessionKey& key) {
    auto iterator = sessions_.find(key);
    return iterator == sessions_.end() ? nullptr : &iterator->second;
}

const FtSession* FtSessionTable::find(const FtSessionKey& key) const {
    auto iterator = sessions_.find(key);
    return iterator == sessions_.end() ? nullptr : &iterator->second;
}

Status FtSessionTable::inspect(const FtMessageIdentity& message,
                               const FtSession*& current) const {
    current = nullptr;
    const FtSessionKey key{message.staMac, message.targetBssid};
    const FtSession* session = find(key);
    if (session == nullptr) {
        if (message.kind != FtMessageKind::AuthRequest) {
            return failStatus(ErrorCode::StageOrderViolation,
                              "First frame for a roaming session must be FT Authentication Request");
        }
        return okStatus();
    }
    current = session;

    if (message.mdid != session->mdid) {
        return failStatus(ErrorCode::IdentityMismatch,
                          "MDID changed between FT frames");
    }
    if (message.r0khId != session->r0khId) {
        return failStatus(ErrorCode::IdentityMismatch,
                          "R0KH-ID changed between FT frames");
    }
    if (message.r1khId != session->r1khId) {
        return failStatus(ErrorCode::IdentityMismatch,
                          "R1KH-ID changed between FT frames");
    }
    if (message.snonce != session->snonce) {
        return failStatus(ErrorCode::NonceMismatch,
                          "SNonce changed between FT frames");
    }
    if (message.anonce != session->anonce) {
        return failStatus(ErrorCode::NonceMismatch,
                          "ANonce changed between FT frames");
    }

    switch (message.kind) {
        case FtMessageKind::AuthRequest:
            if (containsBytes(session->consumedSnonces, message.snonce) ||
                (session->stage != FtHandshakeStage::Complete &&
                 message.snonce == session->snonce &&
                 session->stage != FtHandshakeStage::Idle)) {
                return failStatus(ErrorCode::ReplayedSNonce,
                                  "Consumed or active SNonce was replayed in an Authentication Request");
            }
            if (containsBytes(session->consumedAnonces, message.anonce)) {
                return failStatus(ErrorCode::ReplayedANonce,
                                  "Consumed ANonce was reused in an Authentication Request");
            }
            if (session->stage == FtHandshakeStage::Complete) return okStatus();
            if (session->stage == FtHandshakeStage::AuthRequestReceived) {
                return failStatus(ErrorCode::ReplayedSNonce,
                                 "Duplicate FT Authentication Request for the active SNonce");
            }
            return failStatus(ErrorCode::StageOrderViolation,
                              "Authentication Request is not valid in the current session stage");

        case FtMessageKind::AuthResponse:
            if (session->stage != FtHandshakeStage::AuthRequestReceived) {
                return failStatus(ErrorCode::StageOrderViolation,
                                  "Authentication Response requires a received Authentication Request");
            }
            return okStatus();

        case FtMessageKind::ReassociationRequest:
            if (session->stage != FtHandshakeStage::AuthResponseReceived) {
                return failStatus(ErrorCode::StageOrderViolation,
                                  "Reassociation Request requires a received Authentication Response");
            }
            return okStatus();

        case FtMessageKind::ReassociationResponse:
            if (session->stage != FtHandshakeStage::ReassociationRequestReceived) {
                return failStatus(ErrorCode::StageOrderViolation,
                                  "Reassociation Response requires a received Reassociation Request");
            }
            return okStatus();
    }
    return failStatus(ErrorCode::StageOrderViolation, "Unknown FT message kind");
}

Status FtSessionTable::commit(const FtMessageIdentity& message) {
    const FtSessionKey key{message.staMac, message.targetBssid};
    FtSession& session = sessions_[key];
    session.key = key;
    session.mdid = message.mdid;
    session.r0khId = message.r0khId;
    session.r1khId = message.r1khId;
    session.snonce = message.snonce;
    session.anonce = message.anonce;
    ++session.messagesAccepted;

    switch (message.kind) {
        case FtMessageKind::AuthRequest:
            session.stage = FtHandshakeStage::AuthRequestReceived;
            break;
        case FtMessageKind::AuthResponse:
            session.stage = FtHandshakeStage::AuthResponseReceived;
            break;
        case FtMessageKind::ReassociationRequest:
            session.stage = FtHandshakeStage::ReassociationRequestReceived;
            break;
        case FtMessageKind::ReassociationResponse:
            session.stage = FtHandshakeStage::Complete;
            appendUnique(session.consumedSnonces, message.snonce);
            appendUnique(session.consumedAnonces, message.anonce);
            break;
    }
    return okStatus();
}

Status FtSessionTable::acceptMessage(const FtMessageIdentity& message) {
    const FtSession* current = nullptr;
    Status status = inspect(message, current);
    if (!status) return status;
    return commit(message);
}

void FtSessionTable::clear() {
    sessions_.clear();
}

const char* ftMessageKindName(FtMessageKind kind) {
    switch (kind) {
        case FtMessageKind::AuthRequest: return "FT Auth Req";
        case FtMessageKind::AuthResponse: return "FT Auth Resp";
        case FtMessageKind::ReassociationRequest: return "Reassoc Req";
        case FtMessageKind::ReassociationResponse: return "Reassoc Resp";
    }
    return "Unknown";
}

const char* ftStageName(FtHandshakeStage stage) {
    switch (stage) {
        case FtHandshakeStage::Idle: return "Idle";
        case FtHandshakeStage::AuthRequestReceived: return "AuthReqReceived";
        case FtHandshakeStage::AuthResponseReceived: return "AuthRespReceived";
        case FtHandshakeStage::ReassociationRequestReceived: return "ReassocReqReceived";
        case FtHandshakeStage::Complete: return "Complete";
    }
    return "Unknown";
}

}  // namespace ft_wlc
