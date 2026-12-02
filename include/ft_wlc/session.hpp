#pragma once

#include "ft_wlc/ie.hpp"
#include "ft_wlc/status.hpp"

#include <map>
#include <vector>

namespace ft_wlc {

enum class FtMessageKind {
    AuthRequest,
    AuthResponse,
    ReassociationRequest,
    ReassociationResponse
};

enum class FtHandshakeStage {
    Idle,
    AuthRequestReceived,
    AuthResponseReceived,
    ReassociationRequestReceived,
    Complete
};

struct FtSessionKey {
    MacAddress staMac;
    MacAddress targetBssid;

    bool operator<(const FtSessionKey& other) const {
        if (staMac < other.staMac) return true;
        if (other.staMac < staMac) return false;
        return targetBssid < other.targetBssid;
    }
};

struct FtMessageIdentity {
    FtMessageKind kind = FtMessageKind::AuthRequest;
    MacAddress staMac;
    MacAddress targetBssid;
    Bytes mdid;
    Bytes r0khId;
    Bytes r1khId;
    Bytes snonce;
    Bytes anonce;
};

FtMessageIdentity identityFromElements(FtMessageKind kind,
                                       const MacAddress& staMac,
                                       const MacAddress& targetBssid,
                                       const FtElements& elements);

struct FtSession {
    FtSessionKey key;
    FtHandshakeStage stage = FtHandshakeStage::Idle;
    Bytes mdid;
    Bytes r0khId;
    Bytes r1khId;
    Bytes snonce;
    Bytes anonce;
    std::vector<Bytes> consumedSnonces;
    std::vector<Bytes> consumedAnonces;
    std::uint64_t messagesAccepted = 0;
};

class FtSessionTable {
public:
    FtSession* find(const FtSessionKey& key);
    const FtSession* find(const FtSessionKey& key) const;

    // Validates stage order, cross-frame binding equality, and replay history
    // without mutating the table.
    Status inspect(const FtMessageIdentity& message, const FtSession*& current) const;

    // Commits a previously inspected message after all cryptographic checks.
    Status commit(const FtMessageIdentity& message);

    // Convenience atomic-ish path for callers that do not need pre-commit checks.
    Status acceptMessage(const FtMessageIdentity& message);

    void clear();
    std::size_t size() const noexcept { return sessions_.size(); }

private:
    std::map<FtSessionKey, FtSession> sessions_;
};

const char* ftMessageKindName(FtMessageKind kind);
const char* ftStageName(FtHandshakeStage stage);

}  // namespace ft_wlc
