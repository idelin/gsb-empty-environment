#include "tcg_opal/session.hpp"

namespace tcg::opal {

Result<std::uint32_t> SessionManager::open(std::uint32_t hostSessionNumber) {
    const std::uint32_t tperId = nextTperSessionNumber_++;
    Session session;
    session.tperSessionNumber = tperId;
    session.hostSessionNumber = hostSessionNumber;
    session.expectedSequence = 0;
    session.lastConsumedSequence = 0;
    sessions_[tperId] = session;
    return tperId;
}

Session* SessionManager::find(std::uint32_t tperSessionNumber) {
    auto it = sessions_.find(tperSessionNumber);
    if (it == sessions_.end() || !it->second.active) {
        return nullptr;
    }
    return &it->second;
}

Session* SessionManager::find(std::uint32_t tperSessionNumber,
                              std::uint32_t hostSessionNumber) {
    Session* session = find(tperSessionNumber);
    if (session == nullptr || session->hostSessionNumber != hostSessionNumber) {
        return nullptr;
    }
    return session;
}

Status SessionManager::markAuthenticated(std::uint32_t tperSessionNumber,
                                         Authority authority,
                                         std::uint32_t ownedRangeId) {
    Session* session = find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                            "tper session " + std::to_string(tperSessionNumber));
    }
    session->authenticated = true;
    session->authority = authority;
    session->ownedRangeId = ownedRangeId;
    return Status::success();
}

Status SessionManager::close(std::uint32_t tperSessionNumber) {
    Session* session = find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                            "tper session " + std::to_string(tperSessionNumber));
    }
    session->active = false;
    sessions_.erase(tperSessionNumber);
    return Status::success();
}

Status SessionManager::consumeSequence(Session& session, std::uint32_t sequenceNumber) {
    if (!session.active) {
        return Status::fail(OpalError::SessionClosed, "session is not active");
    }
    if (sequenceNumber < session.expectedSequence) {
        return Status::fail(OpalError::SequenceReplay,
                            "sequence " + std::to_string(sequenceNumber) +
                            " already consumed; expected " +
                            std::to_string(session.expectedSequence));
    }
    if (sequenceNumber > session.expectedSequence) {
        return Status::fail(OpalError::InvalidSequence,
                            "sequence gap: got " + std::to_string(sequenceNumber) +
                            ", expected " + std::to_string(session.expectedSequence));
    }
    session.lastConsumedSequence = sequenceNumber;
    session.expectedSequence = sequenceNumber + 1;
    ++session.commandCount;
    return Status::success();
}

std::vector<std::uint32_t> SessionManager::activeSessionIds() const {
    std::vector<std::uint32_t> ids;
    ids.reserve(sessions_.size());
    for (const auto& entry : sessions_) {
        if (entry.second.active) {
            ids.push_back(entry.first);
        }
    }
    return ids;
}

void SessionManager::reset() {
    sessions_.clear();
    nextTperSessionNumber_ = 1;
}

} // namespace tcg::opal
