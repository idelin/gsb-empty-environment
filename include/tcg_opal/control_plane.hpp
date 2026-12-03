#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "tcg_opal/command.hpp"
#include "tcg_opal/mbr_shadow.hpp"
#include "tcg_opal/ranges.hpp"
#include "tcg_opal/session.hpp"
#include "tcg_opal/sha256.hpp"
#include "tcg_opal/types.hpp"

namespace tcg::opal {

struct DeviceConfig {
    // Device user LBA capacity in sectors (the Global Range extent).
    std::uint64_t capacityLba = 1'048'576;
    std::uint32_t maxSubRanges = 8;
    std::uint16_t comId = kOpalDiscoveryComId;
    // Strict TCG framing validation (reserved zero, alignment, zero padding).
    bool strictFraming = true;

    // Provisioned credentials for the library model. Real firmware derives
    // these through the Opal credential/SP machinery; the library stores only
    // salted SHA-256 verifiers.
    std::string deviceSalt = "tcg-opal-2.0-control-plane";
    std::string adminCredential = "opal-admin";
    // Default PIN assigned to a newly configured sub-range user; override
    // per range with setUserCredential().
    std::string defaultUserCredential = "opal-user";
    // Consecutive failed authentications before an authority is locked out;
    // 0 disables lockout.
    std::uint32_t maxAuthFailures = 5;
    // Audit ring buffer capacity.
    std::size_t auditCapacity = 256;
};

struct AuditEvent {
    std::uint64_t sequence = 0;
    std::string action;
    std::uint32_t sessionId = 0;
    Authority authority = Authority::None;
    bool permitted = false;
    OpalError code = OpalError::Ok;
    std::string detail;
};

// Salted hash verifier for the small credential model used by the control
// plane. Passwords are never stored in plain text.
class CredentialStore {
public:
    explicit CredentialStore(std::string salt);

    void setAdminPassword(std::string password);
    void setRangeUserPassword(std::uint32_t rangeId, std::string password);

    bool checkAdmin(std::string_view password) const;
    bool checkRangeUser(std::uint32_t rangeId, std::string_view password) const;
    // Provision a range-user verifier only when none exists yet.
    void ensureRangeUserPassword(std::uint32_t rangeId, std::string password);

    // Failure accounting / lockout. `authority` + `rangeId` identify the
    // credential namespace (admin uses rangeId 0).
    void recordFailure(Authority authority, std::uint32_t rangeId,
                       std::uint32_t maxFailures);
    void recordSuccess(Authority authority, std::uint32_t rangeId);
    bool lockedOut(Authority authority, std::uint32_t rangeId) const;

private:
    Sha256Digest hashPassword(std::string_view password) const;

    struct UserCredential {
        Sha256Digest digest{};
        bool provisioned = false;
        std::uint32_t failures = 0;
        bool locked = false;
    };

    std::string salt_;
    UserCredential admin_;
    std::map<std::uint32_t, UserCredential> users_;
};

// Firmware control-plane facade. This is the single entry point the storage
// firmware calls: either through the native C++ policy API or by feeding a
// raw TCG ComPacket byte stream to processComPacket(). Both paths share the
// same session, range, credential and MBR-shadow policy engine, so wire
// attacks and direct control calls are enforced identically.
class ControlPlane {
public:
    explicit ControlPlane(DeviceConfig config = {});

    const DeviceConfig& config() const { return config_; }

    // ---- Native control-plane API (called directly by firmware) ----

    // Open a session; returns the device-assigned TPer session number.
    Result<std::uint32_t> startSession(std::uint32_t hostSessionNumber);
    Status authenticate(std::uint32_t tperSessionNumber, Authority authority,
                         std::uint32_t rangeId, std::string_view credential);
    Status closeSession(std::uint32_t tperSessionNumber);

    Status configureRange(std::uint32_t tperSessionNumber, const LockingRange& range);
    Status removeRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId);
    Status setRangeLockState(std::uint32_t tperSessionNumber, std::uint32_t rangeId,
                             bool readLocked, bool writeLocked);
    Status lockRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId, AccessMode mode);
    Status unlockRange(std::uint32_t tperSessionNumber, std::uint32_t rangeId, AccessMode mode);

    // Data-path decision for a host LBA access (no session required; the
    // firmware data path resolves the current lock state).
    AccessDecision checkDataAccess(std::uint64_t lba, AccessMode mode) const;

    Status provisionMbrShadow(std::uint32_t tperSessionNumber, ByteView image);
    Result<std::vector<Byte>> readMbrShadow() const;
    Status verifyMbrShadow() const;
    Status patchMbrShadow(std::uint32_t tperSessionNumber, std::uint64_t offset,
                          ByteView data);

    void setUserCredential(std::uint32_t rangeId, std::string password);

    // ---- TCG wire entry ----

    // Parse, authenticate and dispatch one complete ComPacket. Returns the
    // encoded response ComPacket. Well-framed but policy-rejected commands
    // produce a response frame carrying the error status; structural/framing
    // attacks return an error Status (the stream is rejected).
    Result<std::vector<Byte>> processComPacket(ByteView comPacket);

    // ---- Observability / integration ----

    RangeTable& ranges() { return ranges_; }
    const RangeTable& ranges() const { return ranges_; }
    MbrShadowArea& mbr() { return mbr_; }
    const MbrShadowArea& mbr() const { return mbr_; }
    SessionManager& sessions() { return sessions_; }
    CredentialStore& credentials() { return credentials_; }
    const std::vector<AuditEvent>& auditLog() const { return audit_; }
    std::vector<AuditEvent> recentAudit(std::size_t limit) const;

private:
    struct DispatchResult {
        OpalError status = OpalError::Ok;
        std::vector<Token> results;
        // When set (StartSession), the response Packet carries these new
        // session numbers instead of echoing the zero control-session ids.
        bool overrideSessionIds = false;
        std::uint32_t responseTperSession = 0;
        std::uint32_t responseHostSession = 0;
    };

    void audit(const std::string& action, std::uint32_t sessionId, Authority authority,
               bool permitted, OpalError code, const std::string& detail);
    void audit(const std::string& action, const Session* session, bool permitted,
               OpalError code, const std::string& detail);

    // Core operations assume mutex_ is held by the public entry point.
    Result<std::uint32_t> startSessionLocked(std::uint32_t hostSessionNumber);
    Status authenticateLocked(Session& session, Authority authority,
                              std::uint32_t rangeId, std::string_view credential);
    Status configureRangeLocked(Session& session, const LockingRange& range);
    Status removeRangeLocked(Session& session, std::uint32_t rangeId);
    Status setRangeLockStateLocked(Session& session, std::uint32_t rangeId,
                                    bool readLocked, bool writeLocked);
    Status lockRangeLocked(Session& session, std::uint32_t rangeId, AccessMode mode);
    Status unlockRangeLocked(Session& session, std::uint32_t rangeId, AccessMode mode);
    Status provisionMbrLocked(Session& session, ByteView image);
    Status patchMbrLocked(Session& session, std::uint64_t offset, ByteView data);

    // Authorization helper for range mutations.
    Status authorizeRangeAccess(const Session& session, std::uint32_t rangeId) const;

    DispatchResult dispatchCommand(const CommandRequest& request, Session* session);
    DispatchResult handleStartSession(const CommandRequest& request);
    DispatchResult handleAuthenticate(const CommandRequest& request, Session& session);
    DispatchResult handleConfigureRange(const CommandRequest& request, Session& session);
    DispatchResult handleRemoveRange(const CommandRequest& request, Session& session);
    DispatchResult handleSetRangeLock(const CommandRequest& request, Session& session);
    DispatchResult handleLockUnlock(const CommandRequest& request, Session& session,
                                     bool lock);
    DispatchResult handleQueryRange(const CommandRequest& request);
    DispatchResult handleCheckAccess(const CommandRequest& request);
    DispatchResult handleMbrProvision(const CommandRequest& request, Session& session);
    DispatchResult handleMbrRead();
    DispatchResult handleMbrVerify();
    DispatchResult handleMbrPatch(const CommandRequest& request, Session& session);

    mutable std::mutex mutex_;
    DeviceConfig config_;
    RangeTable ranges_;
    MbrShadowArea mbr_;
    SessionManager sessions_;
    CredentialStore credentials_;
    std::vector<AuditEvent> audit_;
    std::uint64_t auditSequence_ = 0;
};

} // namespace tcg::opal
