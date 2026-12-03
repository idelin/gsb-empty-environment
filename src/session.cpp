// SPDX-License-Identifier: MIT

#include "doe/session.hpp"

#include <chrono>
#include <utility>

namespace doe {

const char* toString(SessionState state) {
    switch (state) {
        case SessionState::Open: return "open";
        case SessionState::Active: return "active";
        case SessionState::Complete: return "complete";
        case SessionState::Failed: return "failed";
        case SessionState::Aborted: return "aborted";
        case SessionState::Closed: return "closed";
    }
    return "unknown";
}

const std::string SessionManager::Lease::kEmpty;

DoeSession::DoeSession(std::uint64_t id, std::string party,
                       PolicyLimits limits, std::size_t chunk_max_bytes)
    : id_(id),
      party_(std::move(party)),
      decoder_(limits),
      chunks_(chunk_max_bytes) {}

void DoeSession::markActive() {
    state_.store(SessionState::Active);
}

void DoeSession::markComplete() {
    state_.store(SessionState::Complete);
}

void DoeSession::markFailed(ErrorCode code, std::string reason) {
    terminal_error_ = Status::failure(code, std::move(reason));
    state_.store(SessionState::Failed);
}

void DoeSession::markAborted() {
    if (state_.load() != SessionState::Complete) {
        state_.store(SessionState::Aborted);
    }
}

SessionManager::SessionManager(const SecurityPolicy& policy, AuditLog* audit,
                               Clock clock)
    : policy_(policy), audit_(audit), clock_(std::move(clock)) {}

std::uint64_t SessionManager::nowMs() const {
    return clock_ ? clock_() : 0U;
}

void SessionManager::emit(AuditCategory category, ErrorCode code,
                          const std::string& party, std::uint64_t session_id,
                          ProtocolId protocol, std::uint32_t length_dwords,
                          std::string detail) {
    if (audit_ != nullptr) {
        audit_->append(category, code, party, session_id, protocol,
                       length_dwords, std::move(detail), nowMs());
    }
}

Result<std::shared_ptr<DoeSession>> SessionManager::openSession(
    std::string party) {
    if (party.empty()) {
        return Result<std::shared_ptr<DoeSession>>(
            ErrorCode::InvalidArgument, "party identifier must not be empty");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t id = next_session_id_++;
    auto session = std::shared_ptr<DoeSession>(new DoeSession(
        id, std::move(party), policy_.limits,
        static_cast<std::size_t>(policy_.limits.max_total_dwords) * 4U));
    sessions_.emplace(id, session);
    emit(AuditCategory::SessionOpened, ErrorCode::Ok, session->party(), id,
         ProtocolId{}, 0, "session opened");
    return session;
}

std::shared_ptr<DoeSession> SessionManager::session(std::uint64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : it->second;
}

void SessionManager::closeSession(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end()) {
        return;
    }
    const std::string party = it->second->party();
    if (holder_id_ == id) {
        holder_id_ = 0;
        cv_.notify_all();
    }
    it->second->state_.store(SessionState::Closed);
    sessions_.erase(it);
    emit(AuditCategory::SessionClosed, ErrorCode::Ok, party, id,
         ProtocolId{}, 0, "session closed");
}

std::size_t SessionManager::sessionCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

bool SessionManager::mailboxHeld() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return holder_id_ != 0;
}

std::uint64_t SessionManager::holderSessionId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return holder_id_;
}

std::string SessionManager::holderParty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (holder_id_ == 0) {
        return {};
    }
    auto it = sessions_.find(holder_id_);
    return it == sessions_.end() ? std::string{} : it->second->party();
}

Status SessionManager::acquire(const std::shared_ptr<DoeSession>& session,
                               std::uint32_t timeout_ms) {
    if (!session) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "null session for lease acquisition");
    }

    std::unique_lock<std::mutex> lock(mutex_);
    const std::uint64_t id = session->id();
    auto it = sessions_.find(id);
    if (it == sessions_.end() || it->second != session) {
        return Status::failure(ErrorCode::SessionNotFound,
                               "session is not registered with this manager");
    }
    if (session->state() == SessionState::Closed) {
        return Status::failure(ErrorCode::SessionClosed,
                               "cannot acquire lease on closed session");
    }
    if (holder_id_ == id) {
        return Status::success();
    }

    const auto free_or_mine = [&] {
        return holder_id_ == 0 || holder_id_ == id;
    };

    bool acquired = false;
    if (timeout_ms == kTryOnce) {
        acquired = free_or_mine();
    } else if (timeout_ms == kWaitForever) {
        cv_.wait(lock, free_or_mine);
        acquired = true;
    } else {
        acquired = cv_.wait_for(
            lock, std::chrono::milliseconds(timeout_ms), free_or_mine);
    }

    if (!acquired || holder_id_ != 0) {
        std::string holder_party;
        auto holder_it = sessions_.find(holder_id_);
        if (holder_it != sessions_.end()) {
            holder_party = holder_it->second->party();
        }
        std::string detail = "mailbox held by session " +
                              std::to_string(holder_id_) + " (" +
                              holder_party + "); session " +
                              std::to_string(id) + " (" + session->party() +
                              ") denied exclusive access";
        emit(AuditCategory::LeaseContention, ErrorCode::SessionBusy,
             session->party(), id, ProtocolId{}, 0, std::move(detail));
        return Status::failure(ErrorCode::SessionBusy,
                              "DOE mailbox lease held by another session");
    }

    holder_id_ = id;
    session->markActive();
    emit(AuditCategory::LeaseGranted, ErrorCode::Ok, session->party(), id,
         ProtocolId{}, 0, "exclusive mailbox lease acquired");
    return Status::success();
}

void SessionManager::release(const std::shared_ptr<DoeSession>& session) {
    if (!session) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (holder_id_ == session->id()) {
        holder_id_ = 0;
        cv_.notify_all();
    }
}

SessionManager::Lease::Lease(SessionManager* manager,
                             std::shared_ptr<DoeSession> session)
    : manager_(manager), session_(std::move(session)), held_(true) {}

SessionManager::Lease::~Lease() {
    release();
}

SessionManager::Lease::Lease(Lease&& other) noexcept
    : manager_(other.manager_),
      session_(std::move(other.session_)),
      held_(other.held_) {
    other.manager_ = nullptr;
    other.held_ = false;
}

SessionManager::Lease& SessionManager::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        release();
        manager_ = other.manager_;
        session_ = std::move(other.session_);
        held_ = other.held_;
        other.manager_ = nullptr;
        other.held_ = false;
    }
    return *this;
}

void SessionManager::Lease::release() {
    if (held_ && manager_ != nullptr && session_ != nullptr) {
        manager_->release(session_);
    }
    held_ = false;
}

Result<SessionManager::Lease> SessionManager::lease(
    const std::shared_ptr<DoeSession>& session, std::uint32_t timeout_ms) {
    Status status = acquire(session, timeout_ms);
    if (!status.ok()) {
        return Result<Lease>(status);
    }
    return Lease{this, session};
}

Status SessionManager::routeReadDword(std::uint32_t dword) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (holder_id_ == 0) {
        const std::string detail =
            "unsolicited DOE read DW with no session holding the mailbox";
        emit(AuditCategory::FrameRejected, ErrorCode::SessionNotFound,
             std::string{}, 0, ProtocolId{}, 0, detail);
        return Status::failure(ErrorCode::SessionNotFound, detail);
    }
    auto it = sessions_.find(holder_id_);
    if (it == sessions_.end()) {
        holder_id_ = 0;
        cv_.notify_all();
        return Status::failure(ErrorCode::SessionNotFound,
                               "lease holder session disappeared");
    }
    DoeSession& session = *it->second;
    Status feed_error;
    const bool ok = session.decoder().pushDword(dword, &feed_error);
    session.noteRoutedDword();
    if (!ok) {
        session.markFailed(feed_error.code, feed_error.message);
        emit(AuditCategory::FrameRejected, feed_error.code, session.party(),
             session.id(), session.decoder().object().header.protocol,
             session.decoder().expectedDwords(), feed_error.message);
        return feed_error;
    }
    if (session.decoder().finished()) {
        const DoeDataObject& object = session.decoder().object();
        session.markComplete();
        emit(AuditCategory::ObjectAccepted, ErrorCode::Ok, session.party(),
             session.id(), object.header.protocol,
             object.header.length_dwords,
             "session reassembled complete DOE object");
    }
    return Status::success();
}

Status SessionManager::routeReadBytes(const std::uint8_t* data,
                                      std::size_t size) {
    if (data == nullptr && size != 0) {
        return Status::failure(ErrorCode::InvalidArgument, "null byte stream");
    }
    // Feed byte-by-byte through the DW router semantics by letting the
    // decoder accumulate; lock is held for the whole sequence to keep routing
    // atomic with respect to lease changes.
    std::lock_guard<std::mutex> lock(mutex_);
    if (holder_id_ == 0) {
        return Status::failure(ErrorCode::SessionNotFound,
                              "no session holds the mailbox");
    }
    auto it = sessions_.find(holder_id_);
    if (it == sessions_.end()) {
        return Status::failure(ErrorCode::SessionNotFound,
                               "lease holder session disappeared");
    }
    DoeSession& session = *it->second;
    Status feed_error;
    const bool ok = session.decoder().pushBytes(data, size, &feed_error);
    if (!ok) {
        session.markFailed(feed_error.code, feed_error.message);
        emit(AuditCategory::FrameRejected, feed_error.code, session.party(),
             session.id(), ProtocolId{},
             session.decoder().expectedDwords(), feed_error.message);
        return feed_error;
    }
    if (session.decoder().finished()) {
        const DoeDataObject& object = session.decoder().object();
        session.markComplete();
        emit(AuditCategory::ObjectAccepted, ErrorCode::Ok, session.party(),
             session.id(), object.header.protocol,
             object.header.length_dwords,
             "session reassembled complete DOE object");
    }
    return Status::success();
}

Status SessionManager::submitChunk(std::uint64_t session_id,
                                  std::uint32_t sequence,
                                  const std::uint8_t* data,
                                  std::size_t size) {
    std::shared_ptr<DoeSession> session;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(session_id);
        if (it == sessions_.end()) {
            return Status::failure(ErrorCode::SessionNotFound,
                                   "unknown session id for chunk submission");
        }
        session = it->second;
    }
    Status status = session->chunkAssembler().submit(sequence, data, size);
    if (!status.ok()) {
        std::lock_guard<std::mutex> lock(mutex_);
        emit(AuditCategory::FragmentRejected, status.code, session->party(),
             session_id, ProtocolId{}, 0, status.message);
    }
    return status;
}

} // namespace doe
