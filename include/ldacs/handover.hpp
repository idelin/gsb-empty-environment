#pragma once

#include <cstdint>
#include <set>

#include "ldacs/common.hpp"

namespace ldacs {

// Payload of an authenticated BCCH/DCCH handover command. Wire encoding is a
// fixed 12-byte little-free big-endian structure:
//   offset 0  : command format version (1)
//   offset 1  : handover reason
//   offset 2-3: target GS-ID (big-endian)
//   offset 4  : target channel identifier
//   offset 5-8: target superframe reference (big-endian 32-bit)
//   offset 9-10: handover sequence number (big-endian 16-bit, monotonic)
//   offset 11 : reserved flags (must be zero)
constexpr size_t HANDOVER_COMMAND_SIZE = 12;
constexpr uint8_t HANDOVER_COMMAND_VERSION = 1;

struct HandoverCommand {
    uint8_t reason = 0;
    uint16_t targetGsId = 0;
    uint8_t targetChannelId = 0;
    uint32_t targetSuperframe = 0;
    uint16_t hoSequence = 0;
};

Bytes encodeHandoverCommand(const HandoverCommand& command);
bool decodeHandoverCommand(const Bytes& payload, HandoverCommand& command);

enum class HoState : uint8_t {
    Attached = 0,  // linked to the current serving GS
    Pending = 1    // authenticated HO command accepted, radio retuning pending
};

// Per-aircraft handover session state. The same state machine runs inside the
// aircraft host and inside each ground-station host that tracks the aircraft.
class HandoverSession {
public:
    HandoverSession();

    // Validate an authenticated HO command received from `senderGsId` against
    // the current serving GS and the provisioned neighbor roster. On success
    // the session moves to Pending and the command is recorded.
    AuthError acceptCommand(const HandoverCommand& command, uint16_t senderGsId,
                            const std::set<uint16_t>& authorizedGs);

    // Confirm the radio switch to the pending target GS.
    AuthError complete(uint16_t targetGsId, uint8_t targetChannelId);

    // Abort the handover and stay on the serving GS.
    void cancel();

    HoState state() const { return state_; }
    uint16_t servingGsId() const { return servingGsId_; }
    uint16_t pendingTargetGsId() const { return pendingTargetGsId_; }
    uint8_t pendingTargetChannelId() const { return pendingTargetChannelId_; }
    uint32_t pendingTargetSuperframe() const { return pendingTargetSuperframe_; }
    uint16_t lastHoSequence() const { return lastHoSequence_; }
    bool hasHoSequence() const { return hasHoSequence_; }
    uint32_t completedHandovers() const { return completedHandovers_; }

    // Initialise the serving GS at link establishment.
    void attach(uint16_t servingGsId);

private:
    HoState state_ = HoState::Attached;
    uint16_t servingGsId_ = 0;
    uint16_t pendingTargetGsId_ = 0;
    uint8_t pendingTargetChannelId_ = 0;
    uint32_t pendingTargetSuperframe_ = 0;
    uint16_t lastHoSequence_ = 0;
    bool hasHoSequence_ = false;
    uint32_t completedHandovers_ = 0;
};

} // namespace ldacs
