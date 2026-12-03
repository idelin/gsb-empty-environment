#include "tcg_opal/control_plane.hpp"

#include <algorithm>
#include <sstream>

namespace tcg::opal {

namespace {

std::string bytesToString(const std::vector<Byte>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::string_view bytesToStringView(const std::vector<Byte>& bytes) {
    return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::uint8_t flagBit(std::uint8_t flags, unsigned bit) {
    return static_cast<std::uint8_t>((flags >> bit) & 0x01u);
}

} // namespace

// ---------------------------------------------------------------------------
// CredentialStore
// ---------------------------------------------------------------------------

CredentialStore::CredentialStore(std::string salt) : salt_(std::move(salt)) {}

Sha256Digest CredentialStore::hashPassword(std::string_view password) const {
    std::string material;
    material.reserve(salt_.size() + 1 + password.size());
    material += salt_;
    material.push_back(':');
    material.append(password.data(), password.size());
    return sha256String(material);
}

void CredentialStore::setAdminPassword(std::string password) {
    admin_.digest = hashPassword(password);
    admin_.provisioned = true;
    admin_.failures = 0;
    admin_.locked = false;
}

void CredentialStore::setRangeUserPassword(std::uint32_t rangeId, std::string password) {
    UserCredential& credential = users_[rangeId];
    credential.digest = hashPassword(password);
    credential.provisioned = true;
    credential.failures = 0;
    credential.locked = false;
}

void CredentialStore::ensureRangeUserPassword(std::uint32_t rangeId, std::string password) {
    auto it = users_.find(rangeId);
    if (it == users_.end() || !it->second.provisioned) {
        setRangeUserPassword(rangeId, std::move(password));
    }
}

bool CredentialStore::checkAdmin(std::string_view password) const {
    if (!admin_.provisioned || admin_.locked) {
        return false;
    }
    return constantTimeEqual(hashPassword(password), admin_.digest);
}

bool CredentialStore::checkRangeUser(std::uint32_t rangeId, std::string_view password) const {
    auto it = users_.find(rangeId);
    if (it == users_.end() || !it->second.provisioned || it->second.locked) {
        return false;
    }
    return constantTimeEqual(hashPassword(password), it->second.digest);
}

void CredentialStore::recordFailure(Authority authority, std::uint32_t rangeId,
                                    std::uint32_t maxFailures) {
    UserCredential* credential = nullptr;
    if (authority == Authority::Admin) {
        credential = &admin_;
    } else {
        credential = &users_[rangeId];
    }
    ++credential->failures;
    if (maxFailures > 0 && credential->failures >= maxFailures) {
        credential->locked = true;
    }
}

void CredentialStore::recordSuccess(Authority authority, std::uint32_t rangeId) {
    if (authority == Authority::Admin) {
        admin_.failures = 0;
        admin_.locked = false;
        return;
    }
    auto it = users_.find(rangeId);
    if (it != users_.end()) {
        it->second.failures = 0;
        it->second.locked = false;
    }
}

bool CredentialStore::lockedOut(Authority authority, std::uint32_t rangeId) const {
    if (authority == Authority::Admin) {
        return admin_.locked;
    }
    auto it = users_.find(rangeId);
    return it != users_.end() && it->second.locked;
}

// ---------------------------------------------------------------------------
// ControlPlane construction / audit
// ---------------------------------------------------------------------------

ControlPlane::ControlPlane(DeviceConfig config)
    : config_(std::move(config)),
      ranges_(config_.capacityLba, config_.maxSubRanges),
      mbr_(4096),
      credentials_(config_.deviceSalt) {
    ranges_.initializeGlobal();
    credentials_.setAdminPassword(config_.adminCredential);
}

void ControlPlane::audit(const std::string& action, std::uint32_t sessionId,
                         Authority authority, bool permitted, OpalError code,
                         const std::string& detail) {
    AuditEvent event;
    event.sequence = ++auditSequence_;
    event.action = action;
    event.sessionId = sessionId;
    event.authority = authority;
    event.permitted = permitted;
    event.code = code;
    event.detail = detail;
    audit_.push_back(std::move(event));
    if (audit_.size() > config_.auditCapacity) {
        const std::ptrdiff_t removeCount =
            static_cast<std::ptrdiff_t>(audit_.size() - config_.auditCapacity);
        audit_.erase(audit_.begin(), audit_.begin() + removeCount);
    }
}

void ControlPlane::audit(const std::string& action, const Session* session, bool permitted,
                         OpalError code, const std::string& detail) {
    audit(action, session == nullptr ? 0 : session->tperSessionNumber,
          session == nullptr ? Authority::None : session->authority, permitted, code, detail);
}

std::vector<AuditEvent> ControlPlane::recentAudit(std::size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t count = std::min(limit, audit_.size());
    return std::vector<AuditEvent>(audit_.end() - static_cast<std::ptrdiff_t>(count),
                                    audit_.end());
}

void ControlPlane::setUserCredential(std::uint32_t rangeId, std::string password) {
    std::lock_guard<std::mutex> lock(mutex_);
    credentials_.setRangeUserPassword(rangeId, std::move(password));
    audit("SetUserCredential", nullptr, true, OpalError::Ok,
          "provisioned credential for range " + std::to_string(rangeId));
}

// ---------------------------------------------------------------------------
// Session API
// ---------------------------------------------------------------------------

Result<std::uint32_t> ControlPlane::startSession(std::uint32_t hostSessionNumber) {
    std::lock_guard<std::mutex> lock(mutex_);
    Result<std::uint32_t> tperId = startSessionLocked(hostSessionNumber);
    if (tperId.ok()) {
        audit("StartSession", sessions_.find(tperId.value()), true, OpalError::Ok,
              "host session " + std::to_string(hostSessionNumber));
    }
    return tperId;
}

Result<std::uint32_t> ControlPlane::startSessionLocked(std::uint32_t hostSessionNumber) {
    return sessions_.open(hostSessionNumber);
}

Status ControlPlane::authenticate(std::uint32_t tperSessionNumber, Authority authority,
                                  std::uint32_t rangeId, std::string_view credential) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = authenticateLocked(*session, authority, rangeId, credential);
    audit("Authenticate", session, result.ok(), result.code(),
          std::string("authority=") + (authority == Authority::Admin ? "Admin" : "User") +
              " range=" + std::to_string(rangeId) + (result.ok() ? "" : " failed"));
    return result;
}

Status ControlPlane::authenticateLocked(Session& session, Authority authority,
                                        std::uint32_t rangeId,
                                        std::string_view credential) {
    if (authority == Authority::None) {
        return Status::fail(OpalError::InvalidArgument, "authority is required");
    }
    if (credentials_.lockedOut(authority, rangeId)) {
        return Status::fail(OpalError::AuthLockedOut,
                             "authority is locked after repeated failures");
    }
    bool valid = false;
    if (authority == Authority::Admin) {
        valid = credentials_.checkAdmin(credential);
    } else {
        valid = credentials_.checkRangeUser(rangeId, credential);
    }
    if (!valid) {
        credentials_.recordFailure(authority, rangeId, config_.maxAuthFailures);
        if (credentials_.lockedOut(authority, rangeId)) {
            return Status::fail(OpalError::AuthLockedOut,
                                 "too many failed authentication attempts");
        }
        return Status::fail(OpalError::BadCredentials, "credential verification failed");
    }
    credentials_.recordSuccess(authority, rangeId);
    return sessions_.markAuthenticated(session.tperSessionNumber, authority, rangeId);
}

Status ControlPlane::closeSession(std::uint32_t tperSessionNumber) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    const Authority authority = session->authority;
    const Status result = sessions_.close(tperSessionNumber);
    audit("CloseSession", nullptr, result.ok(), result.code(),
          "session " + std::to_string(tperSessionNumber) +
              (authority == Authority::Admin ? " admin" : authority == Authority::User ? " user"
                                                                                       : ""));
    return result;
}

// ---------------------------------------------------------------------------
// Range policy API
// ---------------------------------------------------------------------------

Status ControlPlane::authorizeRangeAccess(const Session& session, std::uint32_t rangeId) const {
    if (!session.authenticated) {
        return Status::fail(OpalError::SessionNotAuthenticated,
                             "session " + std::to_string(session.tperSessionNumber) +
                                 " is not authenticated");
    }
    if (session.authority == Authority::Admin) {
        return Status::success();
    }
    if (session.authority == Authority::User && rangeId != 0 &&
        session.ownedRangeId == rangeId) {
        return Status::success();
    }
    return Status::fail(OpalError::AuthorityDenied,
                         "session authority may not manage range " + std::to_string(rangeId));
}

Status ControlPlane::configureRange(std::uint32_t tperSessionNumber,
                                     const LockingRange& range) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = configureRangeLocked(*session, range);
    audit("ConfigureRange", session, result.ok(), result.code(),
          "range=" + std::to_string(range.id) + " start=" + std::to_string(range.lba.start) +
              " length=" + std::to_string(range.lba.length));
    return result;
}

Status ControlPlane::configureRangeLocked(Session& session, const LockingRange& range) {
    if (!session.authenticated) {
        return Status::fail(OpalError::SessionNotAuthenticated, "authentication required");
    }
    if (session.authority != Authority::Admin) {
        return Status::fail(OpalError::AuthorityDenied,
                             "range geometry configuration requires Admin authority");
    }
    const Status configured = ranges_.configure(range);
    if (!configured.ok()) {
        return configured;
    }
    if (range.id != 0) {
        credentials_.ensureRangeUserPassword(range.id, config_.defaultUserCredential);
    }
    return Status::success();
}

Status ControlPlane::removeRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = removeRangeLocked(*session, rangeId);
    audit("RemoveRange", session, result.ok(), result.code(),
          "range=" + std::to_string(rangeId));
    return result;
}

Status ControlPlane::removeRangeLocked(Session& session, std::uint32_t rangeId) {
    const Status authorized = authorizeRangeAccess(session, rangeId);
    if (!authorized.ok()) {
        return authorized;
    }
    if (session.authority != Authority::Admin) {
        return Status::fail(OpalError::AuthorityDenied, "only Admin may remove ranges");
    }
    return ranges_.remove(rangeId);
}

Status ControlPlane::setRangeLockState(std::uint32_t tperSessionNumber,
                                        std::uint32_t rangeId, bool readLocked,
                                        bool writeLocked) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = setRangeLockStateLocked(*session, rangeId, readLocked, writeLocked);
    audit("SetRangeLock", session, result.ok(), result.code(),
          "range=" + std::to_string(rangeId) + " readLocked=" + (readLocked ? "1" : "0") +
              " writeLocked=" + (writeLocked ? "1" : "0"));
    return result;
}

Status ControlPlane::setRangeLockStateLocked(Session& session, std::uint32_t rangeId,
                                              bool readLocked, bool writeLocked) {
    const Status authorized = authorizeRangeAccess(session, rangeId);
    if (!authorized.ok()) {
        return authorized;
    }
    return ranges_.setLockState(rangeId, readLocked, writeLocked);
}

Status ControlPlane::lockRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId,
                                AccessMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = lockRangeLocked(*session, rangeId, mode);
    audit("LockRange", session, result.ok(), result.code(),
          "range=" + std::to_string(rangeId) + " mode=" + std::to_string(static_cast<unsigned>(mode)));
    return result;
}

Status ControlPlane::lockRangeLocked(Session& session, std::uint32_t rangeId, AccessMode mode) {
    const Status authorized = authorizeRangeAccess(session, rangeId);
    if (!authorized.ok()) {
        return authorized;
    }
    LockingRange* range = ranges_.findMutable(rangeId);
    if (range == nullptr) {
        return Status::fail(OpalError::RangeNotFound, "range " + std::to_string(rangeId));
    }
    const bool readLocked = hasRead(mode) ? true : range->readLocked;
    const bool writeLocked = hasWrite(mode) ? true : range->writeLocked;
    return ranges_.setLockState(rangeId, readLocked, writeLocked);
}

Status ControlPlane::unlockRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId,
                                  AccessMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = unlockRangeLocked(*session, rangeId, mode);
    audit("UnlockRange", session, result.ok(), result.code(),
          "range=" + std::to_string(rangeId) + " mode=" + std::to_string(static_cast<unsigned>(mode)));
    return result;
}

Status ControlPlane::unlockRangeLocked(Session& session, std::uint32_t rangeId,
                                       AccessMode mode) {
    const Status authorized = authorizeRangeAccess(session, rangeId);
    if (!authorized.ok()) {
        return authorized;
    }
    LockingRange* range = ranges_.findMutable(rangeId);
    if (range == nullptr) {
        return Status::fail(OpalError::RangeNotFound, "range " + std::to_string(rangeId));
    }
    const bool readLocked = hasRead(mode) ? false : range->readLocked;
    const bool writeLocked = hasWrite(mode) ? false : range->writeLocked;
    return ranges_.setLockState(rangeId, readLocked, writeLocked);
}

AccessDecision ControlPlane::checkDataAccess(std::uint64_t lba, AccessMode mode) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ranges_.evaluate(lba, mode);
}

// ---------------------------------------------------------------------------
// MBR shadow API
// ---------------------------------------------------------------------------

Status ControlPlane::provisionMbrShadow(std::uint32_t tperSessionNumber, ByteView image) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = provisionMbrLocked(*session, image);
    audit("MbrProvision", session, result.ok(), result.code(),
          "image bytes=" + std::to_string(image.size()));
    return result;
}

Status ControlPlane::provisionMbrLocked(Session& session, ByteView image) {
    if (!session.authenticated || session.authority != Authority::Admin) {
        return Status::fail(session.authenticated ? OpalError::AuthorityDenied
                                                   : OpalError::SessionNotAuthenticated,
                             "MBR shadow provisioning requires Admin authority");
    }
    return mbr_.provision(image);
}

Result<std::vector<Byte>> ControlPlane::readMbrShadow() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mbr_.readView();
}

Status ControlPlane::verifyMbrShadow() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mbr_.bootVerify();
}

Status ControlPlane::patchMbrShadow(std::uint32_t tperSessionNumber, std::uint64_t offset,
                                     ByteView data) {
    std::lock_guard<std::mutex> lock(mutex_);
    Session* session = sessions_.find(tperSessionNumber);
    if (session == nullptr) {
        return Status::fail(OpalError::SessionNotFound,
                             "tper session " + std::to_string(tperSessionNumber));
    }
    Status result = patchMbrLocked(*session, offset, data);
    audit("MbrPatch", session, result.ok(), result.code(),
          "offset=" + std::to_string(offset) + " bytes=" + std::to_string(data.size()));
    return result;
}

Status ControlPlane::patchMbrLocked(Session& session, std::uint64_t offset, ByteView data) {
    if (!session.authenticated || session.authority != Authority::Admin) {
        return Status::fail(session.authenticated ? OpalError::AuthorityDenied
                                                   : OpalError::MbrUnauthorized,
                             "MBR shadow mutation requires an authenticated Administrator");
    }
    return mbr_.patch(static_cast<std::size_t>(offset), data);
}

// ---------------------------------------------------------------------------
// Wire dispatch
// ---------------------------------------------------------------------------

ControlPlane::DispatchResult ControlPlane::handleStartSession(const CommandRequest& request) {
    if (request.params.size() != 1) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint64_t> hostId = paramUint(request.params[0], "hostSessionNumber");
    if (!hostId.ok()) {
        return {hostId.code(), {}, false, 0, 0};
    }
    Result<std::uint32_t> tperId = startSessionLocked(static_cast<std::uint32_t>(hostId.value()));
    if (!tperId.ok()) {
        return {tperId.code(), {}, false, 0, 0};
    }
    DispatchResult result;
    result.results.push_back(Token::integer(static_cast<std::uint64_t>(tperId.value())));
    result.overrideSessionIds = true;
    result.responseTperSession = tperId.value();
    result.responseHostSession = static_cast<std::uint32_t>(hostId.value());
    return result;
}

ControlPlane::DispatchResult ControlPlane::handleAuthenticate(const CommandRequest& request,
                                                                Session& session) {
    if (request.params.size() != 3) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> authorityCode = paramU8(request.params[0], "authority");
    Result<std::uint8_t> rangeId = paramU8(request.params[1], "rangeId");
    Result<std::vector<Byte>> credential = paramBytes(request.params[2], "credential");
    if (!authorityCode.ok() || !rangeId.ok() || !credential.ok()) {
        const OpalError code = !authorityCode.ok() ? authorityCode.code()
                               : !rangeId.ok() ? rangeId.code()
                                               : credential.code();
        return {code, {}, false, 0, 0};
    }
    const Authority authority = authorityCode.value() == 1 ? Authority::Admin
                              : authorityCode.value() == 2 ? Authority::User
                                                            : Authority::None;
    if (authority == Authority::None) {
        return {OpalError::InvalidArgument, {}, false, 0, 0};
    }
    const Status status = authenticateLocked(session, authority, rangeId.value(),
                                             bytesToStringView(credential.value()));
    if (!status.ok()) {
        return {status.code(), {}, false, 0, 0};
    }
    DispatchResult result;
    result.results.push_back(Token::tinyUint(static_cast<std::uint8_t>(authority)));
    result.results.push_back(Token::integer(static_cast<std::uint64_t>(session.ownedRangeId)));
    return result;
}

ControlPlane::DispatchResult ControlPlane::handleConfigureRange(const CommandRequest& request,
                                                                 Session& session) {
    if (request.params.size() != 5) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> id = paramU8(request.params[0], "rangeId");
    Result<std::uint8_t> flags = paramU8(request.params[1], "flags");
    Result<std::uint64_t> start = paramUint(request.params[2], "start");
    Result<std::uint64_t> length = paramUint(request.params[3], "length");
    Result<std::vector<Byte>> name = paramBytes(request.params[4], "name");
    if (!id.ok() || !flags.ok() || !start.ok() || !length.ok() || !name.ok()) {
        const OpalError code = !id.ok() ? id.code() : !flags.ok() ? flags.code()
                               : !start.ok() ? start.code() : !length.ok() ? length.code()
                                                                             : name.code();
        return {code, {}, false, 0, 0};
    }
    LockingRange range;
    range.id = id.value();
    range.name = bytesToString(name.value());
    range.lba = LbaRange{start.value(), length.value()};
    const std::uint8_t f = flags.value();
    range.enabled = flagBit(f, 0) != 0;
    range.readLockingEnabled = flagBit(f, 1) != 0;
    range.writeLockingEnabled = flagBit(f, 2) != 0;
    range.readLocked = flagBit(f, 3) != 0;
    range.writeLocked = flagBit(f, 4) != 0;
    range.ownerRangeUser = range.id;
    const Status status = configureRangeLocked(session, range);
    if (!status.ok()) {
        return {status.code(), {}, false, 0, 0};
    }
    return {OpalError::Ok, {Token::integer(static_cast<std::uint64_t>(range.id))}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleRemoveRange(const CommandRequest& request,
                                                              Session& session) {
    if (request.params.size() != 1) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> id = paramU8(request.params[0], "rangeId");
    if (!id.ok()) {
        return {id.code(), {}, false, 0, 0};
    }
    const Status status = removeRangeLocked(session, id.value());
    return status.ok() ? DispatchResult{OpalError::Ok, {}, false, 0, 0}
                       : DispatchResult{status.code(), {}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleSetRangeLock(const CommandRequest& request,
                                                               Session& session) {
    if (request.params.size() != 3) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> id = paramU8(request.params[0], "rangeId");
    Result<std::uint8_t> readLocked = paramU8(request.params[1], "readLocked");
    Result<std::uint8_t> writeLocked = paramU8(request.params[2], "writeLocked");
    if (!id.ok() || !readLocked.ok() || !writeLocked.ok()) {
        const OpalError code = !id.ok() ? id.code() : !readLocked.ok() ? readLocked.code()
                                                                         : writeLocked.code();
        return {code, {}, false, 0, 0};
    }
    const Status status =
        setRangeLockStateLocked(session, id.value(), readLocked.value() != 0,
                                writeLocked.value() != 0);
    return status.ok() ? DispatchResult{OpalError::Ok, {}, false, 0, 0}
                       : DispatchResult{status.code(), {}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleLockUnlock(const CommandRequest& request,
                                                             Session& session, bool lock) {
    if (request.params.size() != 2) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> id = paramU8(request.params[0], "rangeId");
    Result<std::uint8_t> modeCode = paramU8(request.params[1], "accessMode");
    if (!id.ok() || !modeCode.ok()) {
        return {!id.ok() ? id.code() : modeCode.code(), {}, false, 0, 0};
    }
    const std::uint8_t rawMode = modeCode.value();
    if ((rawMode & ~static_cast<std::uint8_t>(AccessMode::ReadWrite)) != 0 || rawMode == 0) {
        return {OpalError::InvalidArgument, {}, false, 0, 0};
    }
    const AccessMode mode = static_cast<AccessMode>(rawMode);
    const Status status = lock ? lockRangeLocked(session, id.value(), mode)
                               : unlockRangeLocked(session, id.value(), mode);
    return status.ok() ? DispatchResult{OpalError::Ok, {}, false, 0, 0}
                       : DispatchResult{status.code(), {}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleQueryRange(const CommandRequest& request) {
    if (request.params.size() != 1) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint8_t> id = paramU8(request.params[0], "rangeId");
    if (!id.ok()) {
        return {id.code(), {}, false, 0, 0};
    }
    const LockingRange* range = ranges_.find(id.value());
    if (range == nullptr) {
        return {OpalError::RangeNotFound, {}, false, 0, 0};
    }
    std::uint8_t flags = 0;
    flags |= static_cast<std::uint8_t>(range->enabled ? 0x01 : 0);
    flags |= static_cast<std::uint8_t>(range->readLockingEnabled ? 0x02 : 0);
    flags |= static_cast<std::uint8_t>(range->writeLockingEnabled ? 0x04 : 0);
    flags |= static_cast<std::uint8_t>(range->readLocked ? 0x08 : 0);
    flags |= static_cast<std::uint8_t>(range->writeLocked ? 0x10 : 0);
    DispatchResult result;
    result.results.push_back(Token::integer(static_cast<std::uint64_t>(range->id)));
    result.results.push_back(Token::tinyUint(flags));
    result.results.push_back(Token::integer(range->lba.start));
    result.results.push_back(Token::integer(range->lba.length));
    result.results.push_back(Token::text(range->name));
    return result;
}

ControlPlane::DispatchResult ControlPlane::handleCheckAccess(const CommandRequest& request) {
    if (request.params.size() != 2) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint64_t> lba = paramUint(request.params[0], "lba");
    Result<std::uint8_t> modeCode = paramU8(request.params[1], "accessMode");
    if (!lba.ok() || !modeCode.ok()) {
        return {!lba.ok() ? lba.code() : modeCode.code(), {}, false, 0, 0};
    }
    const std::uint8_t rawMode = modeCode.value();
    if ((rawMode & ~static_cast<std::uint8_t>(AccessMode::ReadWrite)) != 0 || rawMode == 0) {
        return {OpalError::InvalidArgument, {}, false, 0, 0};
    }
    const AccessDecision decision =
        ranges_.evaluate(lba.value(), static_cast<AccessMode>(rawMode));
    DispatchResult result;
    result.results.push_back(Token::tinyUint(decision.allowed ? 1 : 0));
    result.results.push_back(Token::integer(static_cast<std::uint64_t>(decision.rangeId)));
    return result;
}

ControlPlane::DispatchResult ControlPlane::handleMbrProvision(const CommandRequest& request,
                                                               Session& session) {
    if (request.params.size() != 1) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::vector<Byte>> image = paramBytes(request.params[0], "image");
    if (!image.ok()) {
        return {image.code(), {}, false, 0, 0};
    }
    const Status status = provisionMbrLocked(session, ByteView(image.value()));
    return status.ok() ? DispatchResult{OpalError::Ok, {}, false, 0, 0}
                       : DispatchResult{status.code(), {}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleMbrRead() {
    const Status integrity = mbr_.bootVerify();
    if (!integrity.ok()) {
        return {integrity.code(), {}, false, 0, 0};
    }
    Result<std::vector<Byte>> view = mbr_.readView();
    if (!view.ok()) {
        return {view.code(), {}, false, 0, 0};
    }
    return {OpalError::Ok, {Token::bytes(view.value())}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::handleMbrVerify() {
    const Status integrity = mbr_.bootVerify();
    DispatchResult result;
    result.status = OpalError::Ok;
    result.results.push_back(Token::tinyUint(integrity.ok() ? 0 : 1));
    result.results.push_back(Token::bytes(ByteView(mbr_.manifest().digest)));
    return result;
}

ControlPlane::DispatchResult ControlPlane::handleMbrPatch(const CommandRequest& request,
                                                           Session& session) {
    if (request.params.size() != 2) {
        return {OpalError::MalformedCommand, {}, false, 0, 0};
    }
    Result<std::uint64_t> offset = paramUint(request.params[0], "offset");
    Result<std::vector<Byte>> data = paramBytes(request.params[1], "data");
    if (!offset.ok() || !data.ok()) {
        return {!offset.ok() ? offset.code() : data.code(), {}, false, 0, 0};
    }
    const Status status =
        patchMbrLocked(session, offset.value(), ByteView(data.value()));
    return status.ok() ? DispatchResult{OpalError::Ok, {}, false, 0, 0}
                       : DispatchResult{status.code(), {}, false, 0, 0};
}

ControlPlane::DispatchResult ControlPlane::dispatchCommand(const CommandRequest& request,
                                                           Session* session) {
    switch (request.id) {
        case CommandId::Ping:
            return {OpalError::Ok, {Token::integer(std::uint64_t{0x504F4E47u})}, false, 0, 0};
        case CommandId::StartSession:
            return handleStartSession(request);
        case CommandId::Authenticate:
            if (session == nullptr) {
                return {OpalError::SessionNotFound, {}, false, 0, 0};
            }
            return handleAuthenticate(request, *session);
        case CommandId::CloseSession:
            if (session == nullptr) {
                return {OpalError::SessionNotFound, {}, false, 0, 0};
            }
            sessions_.close(session->tperSessionNumber);
            return {OpalError::Ok, {}, false, 0, 0};
        case CommandId::ConfigureRange:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleConfigureRange(request, *session);
        case CommandId::RemoveRange:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleRemoveRange(request, *session);
        case CommandId::SetRangeLock:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleSetRangeLock(request, *session);
        case CommandId::LockRange:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleLockUnlock(request, *session, true);
        case CommandId::UnlockRange:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleLockUnlock(request, *session, false);
        case CommandId::QueryRange:
            return handleQueryRange(request);
        case CommandId::CheckAccess:
            return handleCheckAccess(request);
        case CommandId::MbrProvision:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleMbrProvision(request, *session);
        case CommandId::MbrRead:
            return handleMbrRead();
        case CommandId::MbrVerify:
            return handleMbrVerify();
        case CommandId::MbrPatch:
            return session == nullptr
                       ? DispatchResult{OpalError::SessionNotFound, {}, false, 0, 0}
                       : handleMbrPatch(request, *session);
    }
    return {OpalError::UnknownCommand, {}, false, 0, 0};
}

Result<std::vector<Byte>> ControlPlane::processComPacket(ByteView comPacket) {
    std::lock_guard<std::mutex> lock(mutex_);

    Result<ParsedComPacket> parsedResult = parseComPacket(comPacket, config_.strictFraming);
    if (!parsedResult.ok()) {
        audit("ComPacket", nullptr, false, parsedResult.code(), parsedResult.message());
        return Result<std::vector<Byte>>(parsedResult.status());
    }
    const ParsedComPacket& parsed = parsedResult.value();

    if (parsed.com.comId != config_.comId) {
        audit("ComPacket", 0, Authority::None, false, OpalError::UnsupportedComId,
              "unsupported comId");
        return Result<std::vector<Byte>>(Status(OpalError::UnsupportedComId,
                                                 "comId is not configured for this plane"));
    }

    Result<std::vector<Token>> tokensResult = parseTokenStream(parsed.tokens);
    if (!tokensResult.ok()) {
        audit("TokenStream", 0, Authority::None, false, tokensResult.code(),
              tokensResult.message());
        return Result<std::vector<Byte>>(tokensResult.status());
    }
    Result<CommandRequest> commandResult = parseCommandTokens(tokensResult.value());
    if (!commandResult.ok()) {
        audit("Command", 0, Authority::None, false, commandResult.code(),
              commandResult.message());
        return Result<std::vector<Byte>>(commandResult.status());
    }
    const CommandRequest& command = commandResult.value();

    const PacketFields& wirePacket = parsed.packet;
    Session* session = nullptr;
    std::uint32_t auditSessionId = 0;
    Authority auditAuthority = Authority::None;
    const bool controlSession =
        wirePacket.tperSessionNumber == 0 && wirePacket.hostSessionNumber == 0;

    if (controlSession) {
        if (command.id != CommandId::StartSession) {
            audit(commandName(command.id), nullptr, false,
                  OpalError::NoControlSessionCommand,
                  "non-StartSession command on zero control session");
            return Result<std::vector<Byte>>(
                Status(OpalError::NoControlSessionCommand,
                       "control session only accepts StartSession"));
        }
    } else {
        session = sessions_.find(wirePacket.tperSessionNumber, wirePacket.hostSessionNumber);
        if (session == nullptr) {
            audit(commandName(command.id), nullptr, false, OpalError::SessionNotFound,
                  "tper=" + std::to_string(wirePacket.tperSessionNumber) +
                      " host=" + std::to_string(wirePacket.hostSessionNumber));
            return Result<std::vector<Byte>>(Status(OpalError::SessionNotFound,
                                                      "no matching active session"));
        }
        auditSessionId = session->tperSessionNumber;
        auditAuthority = session->authority;
        const Status sequence = sessions_.consumeSequence(*session, wirePacket.sequenceNumber);
        if (!sequence.ok()) {
            audit(commandName(command.id), auditSessionId, auditAuthority, false,
                  sequence.code(), sequence.message());
            return Result<std::vector<Byte>>(sequence);
        }
    }

    DispatchResult dispatch = dispatchCommand(command, session);

    audit(commandName(command.id), auditSessionId, auditAuthority,
          dispatch.status == OpalError::Ok, dispatch.status,
          dispatch.status == OpalError::Ok ? "command accepted"
                                            : errorDescription(dispatch.status));

    std::vector<Token> responseTokens =
        buildResponseTokens(dispatch.status, std::move(dispatch.results));

    std::uint32_t responseTper = wirePacket.tperSessionNumber;
    std::uint32_t responseHost = wirePacket.hostSessionNumber;
    if (dispatch.overrideSessionIds) {
        responseTper = dispatch.responseTperSession;
        responseHost = dispatch.responseHostSession;
    }

    return buildResponseComPacket(config_.comId, responseTper, responseHost,
                                   wirePacket.sequenceNumber, responseTokens);
}

} // namespace tcg::opal
