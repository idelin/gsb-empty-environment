#pragma once

#include <cstdint>
#include <set>

#include "ldacs/common.hpp"
#include "ldacs/frame.hpp"
#include "ldacs/handover.hpp"
#include "ldacs/replay_window.hpp"

namespace ldacs {

// Provisioned MAKE session material and policy for one aircraft. The ground
// station host keeps one profile per registered ICAO address; the aircraft
// host keeps exactly its own profile.
struct AircraftProfile {
    uint32_t icaoAddress = 0;          // 24-bit ICAO address
    Key32 makeRoot{};                  // MAKE session root key (32 bytes)
    uint16_t homeGsId = 0;             // initially serving GS
    uint8_t keyEpoch = 0;              // root/key epoch selector
    uint64_t replayWindowBits = 64;    // anti-replay window width

    // GS-IDs allowed to authenticate frames for this aircraft. An empty set
    // means "no roster enforcement" (not recommended).
    std::set<uint16_t> authorizedGs;

    // DCH channel/slot identifiers this aircraft may use. An empty set means
    // any channel is accepted at the policy layer.
    std::set<uint8_t> authorizedDataChannels;
};

// Per-aircraft cryptographic context plus anti-replay and handover state.
class AircraftSession {
public:
    explicit AircraftSession(AircraftProfile profile);

    const AircraftProfile& profile() const { return profile_; }
    AircraftProfile& profile() { return profile_; }

    // Derive the 32-byte control-plane HMAC-SHA-256 key for the given
    // direction / channel context. Channel class is always Control here.
    Key32 controlMacKey(Direction direction, uint16_t gsId, uint8_t channelId) const;

    // Derive the 16-byte AES-128 key for the DCH user plane.
    Key16 dataAesKey(Direction direction, uint16_t gsId, uint8_t channelId) const;

    AntiReplayTracker& replay() { return replay_; }
    HandoverSession& handover() { return handover_; }
    const HandoverSession& handover() const { return handover_; }

private:
    Bytes derivationInfo(Direction direction, ChannelClass channelClass,
                         uint16_t gsId, uint8_t channelId) const;

    AircraftProfile profile_;
    AntiReplayTracker replay_;
    HandoverSession handover_;
};

} // namespace ldacs
