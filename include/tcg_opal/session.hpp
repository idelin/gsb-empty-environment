#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Authenticated authority level of a session.
enum class Authority : std::uint8_t {
    None = 0,
    // Range user (Opal User1..User8), scoped to one Locking Range.
    User = 1,
    // Administrator (Admin1 / SID-equivalent control authority).
    Admin = 2,
};

// One active host<->TPer management session. Sequence numbers enforce the
// packet ordering / anti-replay boundary of the token stream.
struct Session {
    std::uint32_t tperSessionNumber = 0;
    std::uint32_t hostSessionNumber = 0;

    // Next SequenceNumber expected from the host on this session.
    std::uint32_t expectedSequence = 0;
    std::uint32_t lastConsumedSequence = 0;

    bool active = true;
    bool authenticated = false;
    Authority authority = Authority::None;
    // For Authority::User, the Locking Range id the credential owns.
    std::uint32_t ownedRangeId = 0;

    std::uint64_t commandCount = 0;
};

class SessionManager {
public:
    SessionManager() = default;

    // Allocate a device session number and register a session bound to the
    // host-chosen host session number.
    Result<std::uint32_t> open(std::uint32_t hostSessionNumber);

    Session* find(std::uint32_t tperSessionNumber);
    Session* find(std::uint32_t tperSessionNumber, std::uint32_t hostSessionNumber);

    Status markAuthenticated(std::uint32_t tperSessionNumber, Authority authority,
                              std::uint32_t ownedRangeId);
    Status close(std::uint32_t tperSessionNumber);

    // Validate and consume a request sequence number. Exact match with the
    // expectation is required: older numbers are replays, gaps are desync.
    Status consumeSequence(Session& session, std::uint32_t sequenceNumber);

    std::vector<std::uint32_t> activeSessionIds() const;
    void reset();

private:
    std::uint32_t nextTperSessionNumber_ = 1;
    std::map<std::uint32_t, Session> sessions_;
};

} // namespace tcg::opal
