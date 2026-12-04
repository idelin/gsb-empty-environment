#include "ldacs/handover.hpp"

namespace ldacs {

Bytes encodeHandoverCommand(const HandoverCommand& command) {
    Bytes payload(HANDOVER_COMMAND_SIZE, 0);
    payload[0] = HANDOVER_COMMAND_VERSION;
    payload[1] = command.reason;
    putBe16(payload.data() + 2, command.targetGsId);
    payload[4] = command.targetChannelId;
    putBe32(payload.data() + 5, command.targetSuperframe);
    putBe16(payload.data() + 9, command.hoSequence);
    payload[11] = 0x00;
    return payload;
}

bool decodeHandoverCommand(const Bytes& payload, HandoverCommand& command) {
    if (payload.size() != HANDOVER_COMMAND_SIZE) {
        return false;
    }
    if (payload[0] != HANDOVER_COMMAND_VERSION || payload[11] != 0x00) {
        return false;
    }
    command.reason = payload[1];
    command.targetGsId = getBe16(payload.data() + 2);
    command.targetChannelId = payload[4];
    command.targetSuperframe = getBe32(payload.data() + 5);
    command.hoSequence = getBe16(payload.data() + 9);
    return true;
}

HandoverSession::HandoverSession() = default;

void HandoverSession::attach(uint16_t servingGsId) {
    servingGsId_ = servingGsId;
    state_ = HoState::Attached;
    pendingTargetGsId_ = 0;
    pendingTargetChannelId_ = 0;
    pendingTargetSuperframe_ = 0;
}

AuthError HandoverSession::acceptCommand(const HandoverCommand& command,
                                       uint16_t senderGsId,
                                       const std::set<uint16_t>& authorizedGs) {
    // A handover command may only originate from the currently serving GS.
    // This is the policy barrier against forged/rogue BCCH inducing a switch.
    if (senderGsId != servingGsId_) {
        return AuthError::HoSenderNotServing;
    }
    if (command.targetGsId == 0 ||
        authorizedGs.find(command.targetGsId) == authorizedGs.end()) {
        return AuthError::HoTargetUnauthorized;
    }
    if (command.targetGsId == servingGsId_) {
        return AuthError::HoTargetSameAsServing;
    }
    if (hasHoSequence_ && command.hoSequence <= lastHoSequence_) {
        return AuthError::HoSequenceStale;
    }

    state_ = HoState::Pending;
    pendingTargetGsId_ = command.targetGsId;
    pendingTargetChannelId_ = command.targetChannelId;
    pendingTargetSuperframe_ = command.targetSuperframe;
    lastHoSequence_ = command.hoSequence;
    hasHoSequence_ = true;
    return AuthError::Ok;
}

AuthError HandoverSession::complete(uint16_t targetGsId, uint8_t targetChannelId) {
    if (state_ != HoState::Pending || targetGsId != pendingTargetGsId_) {
        return AuthError::HoStateConflict;
    }
    if (pendingTargetChannelId_ != 0 && targetChannelId != pendingTargetChannelId_) {
        return AuthError::HoStateConflict;
    }

    servingGsId_ = targetGsId;
    state_ = HoState::Attached;
    pendingTargetGsId_ = 0;
    pendingTargetChannelId_ = 0;
    pendingTargetSuperframe_ = 0;
    ++completedHandovers_;
    return AuthError::Ok;
}

void HandoverSession::cancel() {
    state_ = HoState::Attached;
    pendingTargetGsId_ = 0;
    pendingTargetChannelId_ = 0;
    pendingTargetSuperframe_ = 0;
}

} // namespace ldacs
