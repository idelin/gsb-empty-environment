#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace scmi::arbitration {

inline constexpr std::uint32_t kBaseProtocolId = 0x10U;
inline constexpr std::uint32_t kPowerProtocolId = 0x11U;
inline constexpr std::uint32_t kClockProtocolId = 0x14U;
inline constexpr std::uint32_t kSensorProtocolId = 0x15U;
inline constexpr std::uint32_t kResetProtocolId = 0x16U;
inline constexpr std::uint32_t kVoltageProtocolId = 0x17U;

inline constexpr std::uint32_t kSupportedProtocolIds[] = {
    kBaseProtocolId, kPowerProtocolId, kClockProtocolId,
    kSensorProtocolId, kResetProtocolId, kVoltageProtocolId};

inline constexpr std::uint32_t kBaseCommandVersion = 0x00U;
inline constexpr std::uint32_t kBaseCommandAttributes = 0x01U;
inline constexpr std::uint32_t kBaseCommandMessageAttributes = 0x02U;
inline constexpr std::uint32_t kBaseCommandDiscoverVendor = 0x03U;
inline constexpr std::uint32_t kBaseCommandDiscoverSubVendor = 0x04U;
inline constexpr std::uint32_t kBaseCommandDiscoverImplementationVersion = 0x05U;
inline constexpr std::uint32_t kBaseCommandDiscoverListProtocols = 0x06U;
inline constexpr std::uint32_t kBaseCommandDiscoverAgent = 0x07U;
inline constexpr std::uint32_t kBaseCommandNotifyErrors = 0x08U;
inline constexpr std::uint32_t kBaseCommandSetDevicePermissions = 0x09U;
inline constexpr std::uint32_t kBaseCommandSetProtocolPermissions = 0x0AU;
inline constexpr std::uint32_t kBaseCommandResetAgentConfiguration = 0x0BU;

inline constexpr std::uint32_t kChannelStatusFree = 1U << 0;
inline constexpr std::uint32_t kChannelStatusError = 1U << 1;
inline constexpr std::uint32_t kChannelFlagsPolling = 1U << 0;

inline constexpr std::uint32_t kTransportStatusOffset = 0x00U;
inline constexpr std::uint32_t kTransportFlagsOffset = 0x04U;
inline constexpr std::uint32_t kTransportLengthOffset = 0x08U;
inline constexpr std::uint32_t kMessageHeaderOffset = 0x0CU;
inline constexpr std::uint32_t kTransportPrefixSize = kMessageHeaderOffset;
inline constexpr std::uint32_t kMinimumMessageLength = 4U;
inline constexpr std::uint32_t kMessageHeaderSize = 4U;

inline constexpr std::uint32_t kHeaderTokenMask = 0xFFU;
inline constexpr std::uint32_t kHeaderTypeShift = 8U;
inline constexpr std::uint32_t kHeaderTypeMask = 0x7U;
inline constexpr std::uint32_t kHeaderProtocolShift = 11U;
inline constexpr std::uint32_t kHeaderProtocolMask = 0x1FFU;
inline constexpr std::uint32_t kHeaderMessageShift = 20U;
inline constexpr std::uint32_t kHeaderMessageMask = 0xFFFU;

inline constexpr std::uint32_t kPermissionFlagAllow = 1U << 0;
inline constexpr std::uint32_t kResetFlagPermissionsReset = 1U << 0;
inline constexpr std::uint32_t kAgentIdOwn = 0xFFFFFFFFU;
inline constexpr std::uint32_t kPlatformAgentId = 0U;

enum class MessageType : std::uint8_t {
    Command = 0,
    DelayedResponse = 1,
    Event = 2,
};

enum class AgentRole : std::uint8_t {
    Trusted = 0,
    Ospm = 1,
    Unprivileged = 2,
};

enum class Error : std::uint8_t {
    None = 0,
    InvalidArgument,
    MailboxTooSmall,
    LengthBelowMinimum,
    LengthExceedsCapacity,
    ChannelErrorStatus,
    ChannelBusy,
    ChannelIdle,
    InvalidMessageHeader,
    PayloadTooShort,
    InvalidPermissionFlags,
    UnknownAgent,
    UnknownDevice,
    UnknownProtocol,
    AgentInactive,
    PermissionDenied,
    ProtocolNotAllowed,
    DeviceNotAllowed,
    UnknownDoorbell,
    DoorbellOwnerMismatch,
    DoorbellRevoked,
    DanglingAccess,
    UnsupportedCommand,
    InvalidTargetAgent,
};

const char* toString(Error error);

struct MessageHeader {
    std::uint8_t token = 0;
    MessageType type = MessageType::Command;
    std::uint16_t protocol_id = 0;
    std::uint16_t message_id = 0;
    std::uint32_t raw = 0;
};

struct MailboxMessage {
    std::uint32_t channel_status = 0;
    std::uint32_t channel_flags = 0;
    std::uint32_t length = 0;
    MessageHeader header{};
    std::vector<std::uint8_t> payload;

    bool channel_free() const noexcept {
        return (channel_status & kChannelStatusFree) != 0;
    }
    bool channel_error() const noexcept {
        return (channel_status & kChannelStatusError) != 0;
    }
};

struct MailboxView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::uint32_t capacity_bytes = 0;
};

struct ParseResult {
    Error error = Error::None;
    MailboxMessage message;
};

std::uint32_t encodeMessageHeader(std::uint8_t token, MessageType type,
                                   std::uint32_t protocol_id,
                                   std::uint32_t message_id);
MessageHeader decodeMessageHeader(std::uint32_t header);
std::uint32_t readLe32(const std::uint8_t* data);
void writeLe32(std::uint8_t* data, std::uint32_t value);
ParseResult decodeMailbox(const MailboxView& mailbox);

struct AgentConfig {
    std::uint32_t id = 0;
    AgentRole role = AgentRole::Unprivileged;
    bool active = true;
    std::vector<std::uint32_t> protocols;
    std::vector<std::uint32_t> devices;
};

struct DeviceDescriptor {
    std::uint32_t id = 0;
    std::uint32_t protocol_id = 0;
    std::string name;
};

struct FastChannelDescriptor {
    std::uint64_t doorbell_address = 0;
    std::uint32_t agent_id = 0;
    std::uint32_t protocol_id = 0;
    std::uint32_t device_id = 0;
};

struct PermissionSnapshot {
    std::uint32_t agent_id = 0;
    AgentRole role = AgentRole::Unprivileged;
    bool active = false;
    std::vector<std::uint32_t> protocols;
    std::vector<std::uint32_t> devices;
    std::vector<std::uint64_t> doorbells;
};

struct Decision {
    Error error = Error::None;
    bool allowed = false;
    std::uint32_t scmi_status = 0;
    std::vector<std::uint8_t> response;
};

struct AgentRequest {
    std::uint32_t agent_id = 0;
    std::uint64_t doorbell_address = 0;
    MailboxMessage mailbox;
};

class MailboxChannel {
public:
    explicit MailboxChannel(std::uint32_t capacity_bytes = 256);

    std::uint32_t capacity() const noexcept;
    std::vector<std::uint8_t> snapshot() const;
    std::uint32_t status() const;
    bool isFree() const;

    Error publish(const MailboxMessage& message,
                  std::uint32_t channel_flags = kChannelFlagsPolling);
    ParseResult consume() const;
    void release(bool channel_error = false);

private:
    mutable std::mutex mutex_;
    std::vector<std::uint8_t> memory_;
    std::uint32_t capacity_;
};

class Arbitrator {
public:
    Arbitrator();

    bool registerAgent(const AgentConfig& config);
    bool registerDevice(const DeviceDescriptor& device);
    Error registerFastChannel(const FastChannelDescriptor& channel);
    Error revokeFastChannel(std::uint64_t doorbell_address);

    Decision handle(const AgentRequest& request);
    Decision handleRawMailbox(std::uint32_t agent_id,
                               std::uint64_t doorbell_address,
                               const MailboxView& mailbox);

    Error setDevicePermissions(std::uint32_t actor_agent_id,
                               std::uint32_t target_agent_id,
                               std::uint32_t device_id, bool allow);
    Error setProtocolPermissions(std::uint32_t actor_agent_id,
                                 std::uint32_t target_agent_id,
                                 std::uint32_t protocol_id, bool allow);
    Error resetAgentConfiguration(std::uint32_t actor_agent_id,
                                  std::uint32_t target_agent_id,
                                  std::uint32_t flags = kResetFlagPermissionsReset);

    bool agentExists(std::uint32_t agent_id) const;
    bool isProtocolAllowed(std::uint32_t agent_id, std::uint32_t protocol_id) const;
    bool isDeviceAllowed(std::uint32_t agent_id, std::uint32_t device_id) const;
    Error checkDoorbell(std::uint32_t agent_id, std::uint64_t doorbell_address) const;
    PermissionSnapshot snapshotAgent(std::uint32_t agent_id) const;

private:
    struct AgentState {
        AgentConfig config;
        std::unordered_set<std::uint32_t> protocols;
        std::unordered_set<std::uint32_t> devices;
    };

    struct DoorbellState {
        FastChannelDescriptor descriptor;
        bool revoked = false;
        bool dangling = false;
    };

    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, AgentState> agents_;
    std::unordered_map<std::uint32_t, DeviceDescriptor> devices_;
    std::unordered_map<std::uint64_t, DoorbellState> doorbells_;

    const AgentState* findAgentLocked(std::uint32_t id) const;
    AgentState* findAgentLocked(std::uint32_t id);
    Error resolveTargetLocked(const AgentState& actor, std::uint32_t requested,
                              const AgentState*& target) const;
    Error authorizeConfigurationChangeLocked(const AgentState& actor,
                                              const AgentState& target) const;
    Error authorizeResetLocked(const AgentState& actor,
                               const AgentState& target) const;
    Error applyDevicePermissionLocked(AgentState& target, std::uint32_t device_id,
                                      bool allow);
    Error applyProtocolPermissionLocked(AgentState& target,
                                         std::uint32_t protocol_id, bool allow);
    void invalidateAgentDoorbellsLocked(std::uint32_t agent_id);
    Error checkDoorbellLocked(std::uint32_t agent_id,
                               std::uint64_t doorbell_address) const;
    Decision dispatchBaseLocked(const AgentRequest& request,
                                const AgentState& actor);
    Decision handleOrdinaryCommandLocked(const AgentRequest& request,
                                         const AgentState& actor) const;
    static std::vector<std::uint8_t> encodeStatusResponse(std::int32_t scmi_status);
};

} // namespace scmi::arbitration
