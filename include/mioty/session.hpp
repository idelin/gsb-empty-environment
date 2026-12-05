#pragma once

#include "mioty/common.hpp"
#include "mioty/replay_window.hpp"

#include <map>
#include <cstdint>

namespace mioty {

// Terminal session lifecycle per ETSI TS 103 357 style attach procedure:
//
//   UNATTACHED --attach request--> ATTACH_REQUEST --accept--> ATTACHED
//                                       |                          |
//                                   reject/timeout            detach / counter
//                                       v                       exhaustion
//                                   DETACHED <-------------------+
//   DETACHED --attach request--> ATTACH_REQUEST (re-attach)
enum class SessionState : std::uint8_t {
    Unattached = 0,
    AttachRequest = 1,
    Attached = 2,
    Detached = 3,
};

const char* sessionStateName(SessionState state);

class SessionFsm {
public:
    SessionState state() const { return state_; }
    bool reattachRequired() const { return reattachRequired_; }

    // UNATTACHED/DETACHED -> ATTACH_REQUEST.
    Error requestAttach();
    // ATTACH_REQUEST -> ATTACHED.
    Error confirmAttach();
    // ATTACH_REQUEST -> DETACHED (attach rejected).
    Error rejectAttach();
    // ATTACHED (or ATTACH_REQUEST) -> DETACHED.
    Error detach();
    // Any state -> DETACHED and latch the re-attach request (counter
    // exhaustion path). The latched flag is cleared by resetAssociation().
    Error forceReattach();
    // Any state -> UNATTACHED and clear the re-attach latch.
    void reset();

private:
    SessionState state_ = SessionState::Unattached;
    bool reattachRequired_ = false;
};

// Bidirectional EUI-64 <-> 16-bit short address mapping registry.
class AddressRegistry {
public:
    // Insert or confirm a mapping. A conflicting mapping is rejected.
    Error addMapping(const Eui64& eui, std::uint16_t shortAddress);
    void removeEui(const Eui64& eui);

    bool lookupShort(const Eui64& eui, std::uint16_t& shortAddress) const;
    bool lookupEui(std::uint16_t shortAddress, Eui64& eui) const;

    // Returns UnknownEui when the EUI is not provisioned and
    // AddressMappingMismatch when the carried short address disagrees.
    Error verifyMapping(const Eui64& eui, std::uint16_t shortAddress) const;

    std::size_t size() const { return euiToShort_.size(); }

private:
    std::map<Eui64, std::uint16_t> euiToShort_;
    std::map<std::uint16_t, Eui64> shortToEui_;
};

// Per-terminal security session: key, address mapping, lifecycle FSM,
// receive replay window and send counter allocator.
class TerminalSession {
public:
    TerminalSession(Eui64 eui, std::uint16_t shortAddress, Bytes key);

    const Eui64& eui() const { return eui_; }
    std::uint16_t shortAddress() const { return shortAddress_; }

    const Bytes& key() const { return key_; }
    Error rotateKey(Bytes newKey);

    SessionFsm& fsm() { return fsm_; }
    const SessionFsm& fsm() const { return fsm_; }

    ReplayWindow& rxWindow() { return rxWindow_; }
    const ReplayWindow& rxWindow() const { return rxWindow_; }

    CounterAllocator& txCounter() { return txCounter_; }
    const CounterAllocator& txCounter() const { return txCounter_; }

    // Full association restart after detach / counter exhaustion: fresh replay
    // window and send counter, FSM back to UNATTACHED. The key is rotated
    // separately (rotateKey) so a re-attached association never reuses a
    // keystream under the same key.
    void resetAssociation(std::uint32_t txStart = 0);

private:
    Eui64 eui_{};
    std::uint16_t shortAddress_ = 0;
    Bytes key_;
    SessionFsm fsm_;
    ReplayWindow rxWindow_;
    CounterAllocator txCounter_;
};

} // namespace mioty
