#include "scmi/arbitrator.hpp"

#include <algorithm>
#include <utility>

namespace scmi::arbitration {
namespace {

std::vector<std::uint8_t> encodeWireStatus(std::int32_t status) {
    std::vector<std::uint8_t> bytes(sizeof(std::uint32_t));
    writeLe32(bytes.data(), static_cast<std::uint32_t>(status));
    return bytes;
}

std::int32_t scmiStatusCode(Error error) {
    switch (error) {
    case Error::None:
        return 0;
    case Error::UnsupportedCommand:
    case Error::UnknownProtocol:
        return -1; // SCMI_NOT_SUPPORTED
    case Error::InvalidArgument:
    case Error::MailboxTooSmall:
    case Error::LengthBelowMinimum:
    case Error::LengthExceedsCapacity:
    case Error::InvalidMessageHeader:
    case Error::PayloadTooShort:
    case Error::InvalidPermissionFlags:
    case Error::InvalidTargetAgent:
        return -2; // SCMI_INVALID_PARAMETERS
    case Error::PermissionDenied:
    case Error::ProtocolNotAllowed:
    case Error::DeviceNotAllowed:
    case Error::AgentInactive:
    case Error::DoorbellOwnerMismatch:
    case Error::DoorbellRevoked:
    case Error::DanglingAccess:
        return -3; // SCMI_DENIED
    case Error::UnknownAgent:
    case Error::UnknownDevice:
    case Error::UnknownDoorbell:
        return -4; // SCMI_NOT_FOUND
    case Error::ChannelBusy:
        return -5; // SCMI_BUSY
    case Error::ChannelErrorStatus:
    case Error::ChannelIdle:
        return -6; // SCMI_COMMUNICATION_ERROR
    }
    return -7; // SCMI_GENERIC_ERROR
}

Decision makeDecision(Error error) {
    Decision decision;
    decision.error = error;
    decision.allowed = (error == Error::None);
    const std::int32_t status = scmiStatusCode(error);
    decision.scmi_status = static_cast<std::uint32_t>(status);
    decision.response = encodeWireStatus(status);
    return decision;
}

bool isSupportedProtocol(std::uint32_t protocol_id) {
    return std::any_of(std::begin(kSupportedProtocolIds),
                       std::end(kSupportedProtocolIds),
                       [protocol_id](std::uint32_t candidate) {
                           return candidate == protocol_id;
                       });
}

} // namespace

const char* toString(Error error) {
    switch (error) {
    case Error::None: return "None";
    case Error::InvalidArgument: return "InvalidArgument";
    case Error::MailboxTooSmall: return "MailboxTooSmall";
    case Error::LengthBelowMinimum: return "LengthBelowMinimum";
    case Error::LengthExceedsCapacity: return "LengthExceedsCapacity";
    case Error::ChannelErrorStatus: return "ChannelErrorStatus";
    case Error::ChannelBusy: return "ChannelBusy";
    case Error::ChannelIdle: return "ChannelIdle";
    case Error::InvalidMessageHeader: return "InvalidMessageHeader";
    case Error::PayloadTooShort: return "PayloadTooShort";
    case Error::InvalidPermissionFlags: return "InvalidPermissionFlags";
    case Error::UnknownAgent: return "UnknownAgent";
    case Error::UnknownDevice: return "UnknownDevice";
    case Error::UnknownProtocol: return "UnknownProtocol";
    case Error::AgentInactive: return "AgentInactive";
    case Error::PermissionDenied: return "PermissionDenied";
    case Error::ProtocolNotAllowed: return "ProtocolNotAllowed";
    case Error::DeviceNotAllowed: return "DeviceNotAllowed";
    case Error::UnknownDoorbell: return "UnknownDoorbell";
    case Error::DoorbellOwnerMismatch: return "DoorbellOwnerMismatch";
    case Error::DoorbellRevoked: return "DoorbellRevoked";
    case Error::DanglingAccess: return "DanglingAccess";
    case Error::UnsupportedCommand: return "UnsupportedCommand";
    case Error::InvalidTargetAgent: return "InvalidTargetAgent";
    }
    return "UnknownError";
}

std::uint32_t readLe32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

void writeLe32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

std::uint32_t encodeMessageHeader(std::uint8_t token, MessageType type,
                                   std::uint32_t protocol_id,
                                   std::uint32_t message_id) {
    return (static_cast<std::uint32_t>(token) & kHeaderTokenMask) |
           ((static_cast<std::uint32_t>(type) & kHeaderTypeMask) <<
            kHeaderTypeShift) |
           ((protocol_id & kHeaderProtocolMask) << kHeaderProtocolShift) |
           ((message_id & kHeaderMessageMask) << kHeaderMessageShift);
}

MessageHeader decodeMessageHeader(std::uint32_t header) {
    MessageHeader decoded;
    decoded.raw = header;
    decoded.token = static_cast<std::uint8_t>(header & kHeaderTokenMask);
    decoded.type = static_cast<MessageType>(
        (header >> kHeaderTypeShift) & kHeaderTypeMask);
    decoded.protocol_id = static_cast<std::uint16_t>(
        (header >> kHeaderProtocolShift) & kHeaderProtocolMask);
    decoded.message_id = static_cast<std::uint16_t>(
        (header >> kHeaderMessageShift) & kHeaderMessageMask);
    return decoded;
}

ParseResult decodeMailbox(const MailboxView& mailbox) {
    ParseResult result;
    MailboxMessage& message = result.message;

    if (mailbox.data == nullptr ||
        mailbox.size < kMessageHeaderOffset + kMessageHeaderSize) {
        result.error = Error::MailboxTooSmall;
        return result;
    }

    const std::uint32_t capacity = mailbox.capacity_bytes != 0U
                                       ? mailbox.capacity_bytes
                                       : static_cast<std::uint32_t>(mailbox.size);
    message.channel_status = readLe32(mailbox.data + kTransportStatusOffset);
    message.channel_flags = readLe32(mailbox.data + kTransportFlagsOffset);
    message.length = readLe32(mailbox.data + kTransportLengthOffset);

    if (message.length < kMinimumMessageLength) {
        result.error = Error::LengthBelowMinimum;
        return result;
    }

    const std::uint64_t required_bytes =
        static_cast<std::uint64_t>(kMessageHeaderOffset) + message.length;
    if (required_bytes > capacity || required_bytes > mailbox.size) {
        result.error = Error::LengthExceedsCapacity;
        return result;
    }

    message.header =
        decodeMessageHeader(readLe32(mailbox.data + kMessageHeaderOffset));
    if (static_cast<std::uint8_t>(message.header.type) >
        static_cast<std::uint8_t>(MessageType::Event)) {
        result.error = Error::InvalidMessageHeader;
        return result;
    }

    const std::uint32_t payload_length = message.length - kMessageHeaderSize;
    const std::uint8_t* payload_begin =
        mailbox.data + kMessageHeaderOffset + kMessageHeaderSize;
    message.payload.assign(payload_begin, payload_begin + payload_length);
    return result;
}

MailboxChannel::MailboxChannel(std::uint32_t capacity_bytes)
    : memory_(std::max<std::uint32_t>(capacity_bytes,
                                       kMessageHeaderOffset + kMessageHeaderSize)),
      capacity_(static_cast<std::uint32_t>(memory_.size())) {
    writeLe32(memory_.data() + kTransportStatusOffset, kChannelStatusFree);
    writeLe32(memory_.data() + kTransportFlagsOffset, 0);
    writeLe32(memory_.data() + kTransportLengthOffset, 0);
}

std::uint32_t MailboxChannel::capacity() const noexcept {
    return capacity_;
}

std::vector<std::uint8_t> MailboxChannel::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return memory_;
}

std::uint32_t MailboxChannel::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (memory_.size() < sizeof(std::uint32_t)) {
        return 0;
    }
    return readLe32(memory_.data() + kTransportStatusOffset);
}

bool MailboxChannel::isFree() const {
    return (status() & kChannelStatusFree) != 0;
}

Error MailboxChannel::publish(const MailboxMessage& message,
                              std::uint32_t channel_flags) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (memory_.size() < kMessageHeaderOffset + kMessageHeaderSize) {
        return Error::MailboxTooSmall;
    }

    const std::uint32_t current_status =
        readLe32(memory_.data() + kTransportStatusOffset);
    if ((current_status & kChannelStatusFree) == 0) {
        return Error::ChannelBusy;
    }

    const std::uint64_t message_length =
        static_cast<std::uint64_t>(kMessageHeaderSize) + message.payload.size();
    const std::uint64_t required_bytes =
        static_cast<std::uint64_t>(kMessageHeaderOffset) + message_length;
    if (message_length < kMinimumMessageLength || required_bytes > capacity_) {
        return Error::LengthExceedsCapacity;
    }

    std::uint8_t* base = memory_.data();
    writeLe32(base + kTransportFlagsOffset,
              channel_flags & kChannelFlagsPolling);
    writeLe32(base + kTransportLengthOffset,
              static_cast<std::uint32_t>(message_length));
    writeLe32(base + kMessageHeaderOffset,
              encodeMessageHeader(message.header.token, message.header.type,
                                  message.header.protocol_id,
                                  message.header.message_id));

    std::copy(message.payload.begin(), message.payload.end(),
              base + kMessageHeaderOffset + kMessageHeaderSize);

    // The Free bit is cleared only after the complete frame is visible.
    writeLe32(base + kTransportStatusOffset, 0);
    return Error::None;
}

ParseResult MailboxChannel::consume() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const MailboxView view{memory_.data(), memory_.size(), capacity_};
    return decodeMailbox(view);
}

void MailboxChannel::release(bool channel_error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (memory_.size() < sizeof(std::uint32_t)) {
        return;
    }
    const std::uint32_t status =
        kChannelStatusFree |
        (channel_error ? kChannelStatusError : 0U);
    writeLe32(memory_.data() + kTransportStatusOffset, status);
}

Arbitrator::Arbitrator() = default;

bool Arbitrator::registerAgent(const AgentConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (agents_.find(config.id) != agents_.end()) {
        return false;
    }

    AgentState state;
    state.config = config;
    if (state.config.protocols.empty() &&
        (config.role == AgentRole::Trusted || config.role == AgentRole::Ospm)) {
        state.config.protocols.assign(std::begin(kSupportedProtocolIds),
                                      std::end(kSupportedProtocolIds));
    }
    for (const std::uint32_t protocol_id : state.config.protocols) {
        state.protocols.insert(protocol_id);
    }
    for (const std::uint32_t device_id : state.config.devices) {
        state.devices.insert(device_id);
    }
    agents_.emplace(config.id, std::move(state));
    return true;
}

bool Arbitrator::registerDevice(const DeviceDescriptor& device) {
    std::lock_guard<std::mutex> lock(mutex_);
    return devices_.emplace(device.id, device).second;
}

const Arbitrator::AgentState* Arbitrator::findAgentLocked(
    std::uint32_t agent_id) const {
    const auto iterator = agents_.find(agent_id);
    if (iterator == agents_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

Arbitrator::AgentState* Arbitrator::findAgentLocked(std::uint32_t agent_id) {
    auto iterator = agents_.find(agent_id);
    if (iterator == agents_.end()) {
        return nullptr;
    }
    return &iterator->second;
}

bool Arbitrator::agentExists(std::uint32_t agent_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return findAgentLocked(agent_id) != nullptr;
}

bool Arbitrator::isProtocolAllowed(std::uint32_t agent_id,
                                   std::uint32_t protocol_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const AgentState* agent = findAgentLocked(agent_id);
    return agent != nullptr && agent->protocols.count(protocol_id) != 0;
}

bool Arbitrator::isDeviceAllowed(std::uint32_t agent_id,
                                 std::uint32_t device_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const AgentState* agent = findAgentLocked(agent_id);
    return agent != nullptr && agent->devices.count(device_id) != 0;
}

Error Arbitrator::registerFastChannel(const FastChannelDescriptor& channel) {
    if (channel.doorbell_address == 0) {
        return Error::InvalidArgument;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (doorbells_.find(channel.doorbell_address) != doorbells_.end()) {
        return Error::InvalidArgument;
    }
    const AgentState* agent = findAgentLocked(channel.agent_id);
    if (agent == nullptr) {
        return Error::UnknownAgent;
    }
    if (!agent->config.active) {
        return Error::AgentInactive;
    }
    if (!isSupportedProtocol(channel.protocol_id) ||
        channel.protocol_id == kBaseProtocolId) {
        return Error::UnknownProtocol;
    }

    DoorbellState state;
    state.descriptor = channel;
    state.revoked = false;
    state.dangling = false;
    doorbells_.emplace(channel.doorbell_address, state);
    return Error::None;
}

Error Arbitrator::revokeFastChannel(std::uint64_t doorbell_address) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto iterator = doorbells_.find(doorbell_address);
    if (iterator == doorbells_.end()) {
        return Error::UnknownDoorbell;
    }
    iterator->second.revoked = true;
    iterator->second.dangling = false;
    return Error::None;
}

Error Arbitrator::checkDoorbell(std::uint32_t agent_id,
                                std::uint64_t doorbell_address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return checkDoorbellLocked(agent_id, doorbell_address);
}

Error Arbitrator::checkDoorbellLocked(std::uint32_t agent_id,
                                     std::uint64_t doorbell_address) const {
    const auto iterator = doorbells_.find(doorbell_address);
    if (iterator == doorbells_.end()) {
        return Error::UnknownDoorbell;
    }

    const DoorbellState& doorbell = iterator->second;
    if (doorbell.dangling) {
        return Error::DanglingAccess;
    }
    if (doorbell.revoked) {
        return Error::DoorbellRevoked;
    }
    if (doorbell.descriptor.agent_id != agent_id) {
        return Error::DoorbellOwnerMismatch;
    }

    const AgentState* agent = findAgentLocked(agent_id);
    if (agent == nullptr) {
        return Error::UnknownAgent;
    }
    if (!agent->config.active) {
        return Error::AgentInactive;
    }
    if (agent->protocols.count(doorbell.descriptor.protocol_id) == 0) {
        return Error::ProtocolNotAllowed;
    }
    if (agent->devices.count(doorbell.descriptor.device_id) == 0) {
        return Error::DeviceNotAllowed;
    }
    return Error::None;
}

PermissionSnapshot Arbitrator::snapshotAgent(std::uint32_t agent_id) const {
    PermissionSnapshot snapshot;
    std::lock_guard<std::mutex> lock(mutex_);
    const AgentState* agent = findAgentLocked(agent_id);
    if (agent == nullptr) {
        return snapshot;
    }

    snapshot.agent_id = agent->config.id;
    snapshot.role = agent->config.role;
    snapshot.active = agent->config.active;
    snapshot.protocols.assign(agent->protocols.begin(), agent->protocols.end());
    snapshot.devices.assign(agent->devices.begin(), agent->devices.end());
    std::sort(snapshot.protocols.begin(), snapshot.protocols.end());
    std::sort(snapshot.devices.begin(), snapshot.devices.end());

    for (const auto& entry : doorbells_) {
        const DoorbellState& doorbell = entry.second;
        if (doorbell.descriptor.agent_id == agent_id && !doorbell.revoked) {
            snapshot.doorbells.push_back(doorbell.descriptor.doorbell_address);
        }
    }
    std::sort(snapshot.doorbells.begin(), snapshot.doorbells.end());
    return snapshot;
}

Error Arbitrator::resolveTargetLocked(const AgentState& actor,
                                      std::uint32_t requested,
                                      const AgentState*& target) const {
    if (requested == kAgentIdOwn) {
        target = &actor;
        return Error::None;
    }
    target = findAgentLocked(requested);
    if (target == nullptr) {
        return Error::UnknownAgent;
    }
    if (!target->config.active) {
        return Error::AgentInactive;
    }
    return Error::None;
}

Error Arbitrator::authorizeConfigurationChangeLocked(
    const AgentState& actor, const AgentState& target) const {
    if (actor.config.role == AgentRole::Trusted) {
        return Error::None;
    }
    if (actor.config.role == AgentRole::Ospm &&
        target.config.role == AgentRole::Unprivileged) {
        return Error::None;
    }
    return Error::PermissionDenied;
}

Error Arbitrator::authorizeResetLocked(const AgentState& actor,
                                      const AgentState& target) const {
    if (actor.config.role == AgentRole::Trusted) {
        return Error::None;
    }
    if (actor.config.role == AgentRole::Ospm &&
        target.config.role == AgentRole::Unprivileged) {
        return Error::None;
    }
    return Error::PermissionDenied;
}

Error Arbitrator::applyDevicePermissionLocked(AgentState& target,
                                              std::uint32_t device_id,
                                              bool allow) {
    if (allow) {
        target.devices.insert(device_id);
    } else {
        target.devices.erase(device_id);
        for (auto& entry : doorbells_) {
            DoorbellState& doorbell = entry.second;
            if (doorbell.descriptor.agent_id == target.config.id &&
                doorbell.descriptor.device_id == device_id) {
                doorbell.revoked = true;
                doorbell.dangling = true;
            }
        }
    }
    return Error::None;
}

Error Arbitrator::applyProtocolPermissionLocked(AgentState& target,
                                                 std::uint32_t protocol_id,
                                                 bool allow) {
    if (!isSupportedProtocol(protocol_id)) {
        return Error::UnknownProtocol;
    }
    if (allow) {
        target.protocols.insert(protocol_id);
    } else {
        target.protocols.erase(protocol_id);
        for (auto& entry : doorbells_) {
            DoorbellState& doorbell = entry.second;
            if (doorbell.descriptor.agent_id == target.config.id &&
                doorbell.descriptor.protocol_id == protocol_id) {
                doorbell.revoked = true;
                doorbell.dangling = true;
            }
        }
    }
    return Error::None;
}

void Arbitrator::invalidateAgentDoorbellsLocked(std::uint32_t agent_id) {
    for (auto& entry : doorbells_) {
        DoorbellState& doorbell = entry.second;
        if (doorbell.descriptor.agent_id == agent_id) {
            doorbell.revoked = true;
            doorbell.dangling = true;
        }
    }
}

Error Arbitrator::setDevicePermissions(std::uint32_t actor_agent_id,
                                       std::uint32_t target_agent_id,
                                       std::uint32_t device_id, bool allow) {
    std::lock_guard<std::mutex> lock(mutex_);
    AgentState* actor = findAgentLocked(actor_agent_id);
    if (actor == nullptr) {
        return Error::UnknownAgent;
    }
    if (!actor->config.active) {
        return Error::AgentInactive;
    }

    const AgentState* target = nullptr;
    Error error = resolveTargetLocked(*actor, target_agent_id, target);
    if (error != Error::None) {
        return error;
    }
    error = authorizeConfigurationChangeLocked(*actor, *target);
    if (error != Error::None) {
        return error;
    }

    AgentState* mutable_target = findAgentLocked(target->config.id);
    return applyDevicePermissionLocked(*mutable_target, device_id, allow);
}

Error Arbitrator::setProtocolPermissions(std::uint32_t actor_agent_id,
                                         std::uint32_t target_agent_id,
                                         std::uint32_t protocol_id, bool allow) {
    if (!isSupportedProtocol(protocol_id)) {
        return Error::UnknownProtocol;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    AgentState* actor = findAgentLocked(actor_agent_id);
    if (actor == nullptr) {
        return Error::UnknownAgent;
    }
    if (!actor->config.active) {
        return Error::AgentInactive;
    }

    const AgentState* target = nullptr;
    Error error = resolveTargetLocked(*actor, target_agent_id, target);
    if (error != Error::None) {
        return error;
    }
    error = authorizeConfigurationChangeLocked(*actor, *target);
    if (error != Error::None) {
        return error;
    }

    AgentState* mutable_target = findAgentLocked(target->config.id);
    return applyProtocolPermissionLocked(*mutable_target, protocol_id, allow);
}

Error Arbitrator::resetAgentConfiguration(std::uint32_t actor_agent_id,
                                           std::uint32_t target_agent_id,
                                           std::uint32_t flags) {
    if ((flags & ~kResetFlagPermissionsReset) != 0U ||
        (flags & kResetFlagPermissionsReset) == 0U) {
        return Error::InvalidPermissionFlags;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    AgentState* actor = findAgentLocked(actor_agent_id);
    if (actor == nullptr) {
        return Error::UnknownAgent;
    }
    if (!actor->config.active) {
        return Error::AgentInactive;
    }

    const AgentState* target = nullptr;
    Error error = resolveTargetLocked(*actor, target_agent_id, target);
    if (error != Error::None) {
        return error;
    }
    error = authorizeResetLocked(*actor, *target);
    if (error != Error::None) {
        return error;
    }

    AgentState* mutable_target = findAgentLocked(target->config.id);
    mutable_target->protocols.clear();
    mutable_target->devices.clear();
    invalidateAgentDoorbellsLocked(mutable_target->config.id);
    return Error::None;
}

std::vector<std::uint8_t> Arbitrator::encodeStatusResponse(
    std::int32_t scmi_status) {
    return encodeWireStatus(scmi_status);
}

Decision Arbitrator::handle(const AgentRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    const MailboxMessage& message = request.mailbox;

    if (message.channel_error()) {
        return makeDecision(Error::ChannelErrorStatus);
    }
    if (message.header.type != MessageType::Command) {
        return makeDecision(Error::UnsupportedCommand);
    }

    AgentState* actor = findAgentLocked(request.agent_id);
    if (actor == nullptr) {
        return makeDecision(Error::UnknownAgent);
    }
    if (!actor->config.active) {
        return makeDecision(Error::AgentInactive);
    }

    if (request.doorbell_address != 0) {
        const Error doorbell_error =
            checkDoorbellLocked(request.agent_id, request.doorbell_address);
        if (doorbell_error != Error::None) {
            return makeDecision(doorbell_error);
        }
    }

    if (message.header.protocol_id == kBaseProtocolId) {
        return dispatchBaseLocked(request, *actor);
    }
    return handleOrdinaryCommandLocked(request, *actor);
}

Decision Arbitrator::dispatchBaseLocked(const AgentRequest& request,
                                       const AgentState& actor) {
    const MailboxMessage& message = request.mailbox;
    if (actor.protocols.count(kBaseProtocolId) == 0) {
        return makeDecision(Error::ProtocolNotAllowed);
    }

    const std::vector<std::uint8_t>& payload = message.payload;
    switch (message.header.message_id) {
    case kBaseCommandSetDevicePermissions: {
        if (payload.size() != 12U) {
            return makeDecision(payload.size() < 12U
                                    ? Error::PayloadTooShort
                                    : Error::InvalidArgument);
        }
        const std::uint32_t target_agent_id = readLe32(payload.data() + 0);
        const std::uint32_t device_id = readLe32(payload.data() + 4);
        const std::uint32_t flags = readLe32(payload.data() + 8);
        if ((flags & ~kPermissionFlagAllow) != 0U) {
            return makeDecision(Error::InvalidPermissionFlags);
        }

        const AgentState* target = nullptr;
        Error error = resolveTargetLocked(actor, target_agent_id, target);
        if (error != Error::None) {
            return makeDecision(error);
        }
        error = authorizeConfigurationChangeLocked(actor, *target);
        if (error != Error::None) {
            return makeDecision(error);
        }

        AgentState* mutable_target = findAgentLocked(target->config.id);
        error = applyDevicePermissionLocked(
            *mutable_target, device_id,
            (flags & kPermissionFlagAllow) != 0U);
        return makeDecision(error);
    }

    case kBaseCommandSetProtocolPermissions: {
        if (payload.size() != 12U) {
            return makeDecision(payload.size() < 12U
                                    ? Error::PayloadTooShort
                                    : Error::InvalidArgument);
        }
        const std::uint32_t target_agent_id = readLe32(payload.data() + 0);
        const std::uint32_t protocol_id = readLe32(payload.data() + 4);
        const std::uint32_t flags = readLe32(payload.data() + 8);
        if ((flags & ~kPermissionFlagAllow) != 0U) {
            return makeDecision(Error::InvalidPermissionFlags);
        }
        if (!isSupportedProtocol(protocol_id)) {
            return makeDecision(Error::UnknownProtocol);
        }

        const AgentState* target = nullptr;
        Error error = resolveTargetLocked(actor, target_agent_id, target);
        if (error != Error::None) {
            return makeDecision(error);
        }
        error = authorizeConfigurationChangeLocked(actor, *target);
        if (error != Error::None) {
            return makeDecision(error);
        }

        AgentState* mutable_target = findAgentLocked(target->config.id);
        error = applyProtocolPermissionLocked(
            *mutable_target, protocol_id,
            (flags & kPermissionFlagAllow) != 0U);
        return makeDecision(error);
    }

    case kBaseCommandResetAgentConfiguration: {
        if (payload.size() != 8U) {
            return makeDecision(payload.size() < 8U
                                    ? Error::PayloadTooShort
                                    : Error::InvalidArgument);
        }
        const std::uint32_t target_agent_id = readLe32(payload.data() + 0);
        const std::uint32_t flags = readLe32(payload.data() + 4);
        if ((flags & ~kResetFlagPermissionsReset) != 0U ||
            (flags & kResetFlagPermissionsReset) == 0U) {
            return makeDecision(Error::InvalidPermissionFlags);
        }

        const AgentState* target = nullptr;
        Error error = resolveTargetLocked(actor, target_agent_id, target);
        if (error != Error::None) {
            return makeDecision(error);
        }
        error = authorizeResetLocked(actor, *target);
        if (error != Error::None) {
            return makeDecision(error);
        }

        AgentState* mutable_target = findAgentLocked(target->config.id);
        mutable_target->protocols.clear();
        mutable_target->devices.clear();
        invalidateAgentDoorbellsLocked(mutable_target->config.id);
        return makeDecision(Error::None);
    }

    case kBaseCommandVersion:
    case kBaseCommandAttributes:
    case kBaseCommandMessageAttributes:
    case kBaseCommandDiscoverVendor:
    case kBaseCommandDiscoverSubVendor:
    case kBaseCommandDiscoverImplementationVersion:
    case kBaseCommandDiscoverListProtocols:
    case kBaseCommandDiscoverAgent:
    case kBaseCommandNotifyErrors:
        return makeDecision(Error::None);

    default:
        return makeDecision(Error::UnsupportedCommand);
    }
}

Decision Arbitrator::handleOrdinaryCommandLocked(
    const AgentRequest& request, const AgentState& actor) const {
    const MailboxMessage& message = request.mailbox;
    const std::uint32_t protocol_id = message.header.protocol_id;
    if (!isSupportedProtocol(protocol_id)) {
        return makeDecision(Error::UnknownProtocol);
    }
    if (actor.protocols.count(protocol_id) == 0) {
        return makeDecision(Error::ProtocolNotAllowed);
    }

    // For the resource protocols in scope, SCMI command payloads begin with the
    // domain/device identifier for commands other than protocol introspection.
    if (message.header.message_id >= 0x03U && !message.payload.empty()) {
        if (message.payload.size() < sizeof(std::uint32_t)) {
            return makeDecision(Error::PayloadTooShort);
        }
        const std::uint32_t device_id = readLe32(message.payload.data());
        if (actor.devices.count(device_id) == 0) {
            return makeDecision(Error::DeviceNotAllowed);
        }
    }
    return makeDecision(Error::None);
}

Decision Arbitrator::handleRawMailbox(std::uint32_t agent_id,
                                       std::uint64_t doorbell_address,
                                       const MailboxView& mailbox) {
    ParseResult parsed = decodeMailbox(mailbox);
    if (parsed.error != Error::None) {
        return makeDecision(parsed.error);
    }

    AgentRequest request;
    request.agent_id = agent_id;
    request.doorbell_address = doorbell_address;
    request.mailbox = std::move(parsed.message);
    return handle(request);
}

} // namespace scmi::arbitration
