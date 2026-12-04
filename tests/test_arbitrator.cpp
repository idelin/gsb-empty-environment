#include "scmi/arbitrator.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

using namespace scmi::arbitration;

namespace {

constexpr std::uint32_t kTrustedAgent = 1U;
constexpr std::uint32_t kOspmAgent = 2U;
constexpr std::uint32_t kGuestA = 10U;
constexpr std::uint32_t kGuestB = 11U;
constexpr std::uint32_t kGuestC = 12U;

constexpr std::uint32_t kClockDevice = 100U;
constexpr std::uint32_t kSensorDevice = 101U;
constexpr std::uint32_t kResetDevice = 102U;
constexpr std::uint32_t kVoltageDevice = 103U;

constexpr std::uint64_t kClockDoorbellA = 0x40001000ULL;
constexpr std::uint64_t kSensorDoorbellA = 0x40002000ULL;
constexpr std::uint64_t kClockDoorbellB = 0x40003000ULL;
constexpr std::uint64_t kSensorDoorbellC = 0x40004000ULL;

int g_check_count = 0;
int g_failure_count = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        if (!(condition)) {                                                                      \
            ++g_failure_count;                                                                   \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition       \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        auto check_actual = (actual);                                                           \
        auto check_expected = (expected);                                                       \
        if (!(check_actual == check_expected)) {                                                 \
            ++g_failure_count;                                                                   \
            std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__      \
                      << " " #actual " != " #expected << '\n';                                  \
        }                                                                                        \
    } while (0)

std::vector<std::uint8_t> le32(std::uint32_t value) {
    std::vector<std::uint8_t> bytes(sizeof(std::uint32_t));
    writeLe32(bytes.data(), value);
    return bytes;
}

void appendLe32(std::vector<std::uint8_t>& payload, std::uint32_t value) {
    const std::vector<std::uint8_t> bytes = le32(value);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
}

MailboxView viewOf(const std::vector<std::uint8_t>& frame) {
    return MailboxView{frame.data(), frame.size(),
                       static_cast<std::uint32_t>(frame.size())};
}

std::vector<std::uint8_t> buildFrame(std::uint32_t channel_status,
                                     std::uint32_t channel_flags,
                                     std::uint8_t token,
                                     MessageType message_type,
                                     std::uint32_t protocol_id,
                                     std::uint32_t message_id,
                                     const std::vector<std::uint8_t>& payload) {
    const std::uint32_t message_length =
        kMessageHeaderSize + static_cast<std::uint32_t>(payload.size());
    std::vector<std::uint8_t> frame(kMessageHeaderOffset + message_length, 0);
    writeLe32(frame.data() + kTransportStatusOffset, channel_status);
    writeLe32(frame.data() + kTransportFlagsOffset, channel_flags);
    writeLe32(frame.data() + kTransportLengthOffset, message_length);
    writeLe32(frame.data() + kMessageHeaderOffset,
              encodeMessageHeader(token, message_type, protocol_id, message_id));
    std::copy(payload.begin(), payload.end(),
              frame.begin() + kMessageHeaderOffset + kMessageHeaderSize);
    return frame;
}

MailboxMessage makeMessage(std::uint8_t token, MessageType message_type,
                            std::uint32_t protocol_id,
                            std::uint32_t message_id,
                            const std::vector<std::uint8_t>& payload) {
    MailboxMessage message;
    message.channel_status = 0;
    message.channel_flags = kChannelFlagsPolling;
    message.length = kMessageHeaderSize + static_cast<std::uint32_t>(payload.size());
    message.header = decodeMessageHeader(
        encodeMessageHeader(token, message_type, protocol_id, message_id));
    message.payload = payload;
    return message;
}

void setupArbitrator(Arbitrator& arbitrator) {
    CHECK(arbitrator.registerDevice(
        DeviceDescriptor{kClockDevice, kClockProtocolId, "clock0"}));
    CHECK(arbitrator.registerDevice(
        DeviceDescriptor{kSensorDevice, kSensorProtocolId, "sensor0"}));
    CHECK(arbitrator.registerDevice(
        DeviceDescriptor{kResetDevice, kResetProtocolId, "reset0"}));
    CHECK(arbitrator.registerDevice(
        DeviceDescriptor{kVoltageDevice, kVoltageProtocolId, "voltage0"}));

    CHECK(arbitrator.registerAgent(AgentConfig{
        kTrustedAgent, AgentRole::Trusted, true, {},
        {kClockDevice, kSensorDevice, kResetDevice, kVoltageDevice}}));
    CHECK(arbitrator.registerAgent(AgentConfig{
        kOspmAgent, AgentRole::Ospm, true, {},
        {kClockDevice, kSensorDevice, kResetDevice, kVoltageDevice}}));
    CHECK(arbitrator.registerAgent(AgentConfig{
        kGuestA, AgentRole::Unprivileged, true,
        {kBaseProtocolId, kClockProtocolId, kSensorProtocolId},
        {kClockDevice, kSensorDevice}}));
    CHECK(arbitrator.registerAgent(AgentConfig{
        kGuestB, AgentRole::Unprivileged, true,
        {kBaseProtocolId, kClockProtocolId}, {kClockDevice}}));
    CHECK(arbitrator.registerAgent(AgentConfig{
        kGuestC, AgentRole::Unprivileged, true,
        {kBaseProtocolId, kSensorProtocolId}, {kSensorDevice}}));
}

void testHeaderAndMailboxParsing() {
    const std::uint32_t raw_header =
        encodeMessageHeader(0x5AU, MessageType::Event, kSensorProtocolId, 0x123U);
    CHECK_EQ(raw_header, 0x1230AA5AU);

    const MessageHeader header = decodeMessageHeader(raw_header);
    CHECK_EQ(header.token, static_cast<std::uint8_t>(0x5AU));
    CHECK(header.type == MessageType::Event);
    CHECK_EQ(header.protocol_id, static_cast<std::uint16_t>(kSensorProtocolId));
    CHECK_EQ(header.message_id, static_cast<std::uint16_t>(0x123U));

    std::vector<std::uint8_t> bad_length =
        buildFrame(kChannelStatusFree, 0, 1, MessageType::Command,
                  kClockProtocolId, 0x03U, {});
    writeLe32(bad_length.data() + kTransportLengthOffset, 3U);
    CHECK_EQ(decodeMailbox(viewOf(bad_length)).error, Error::LengthBelowMinimum);

    const std::vector<std::uint8_t> truncated(15, 0);
    CHECK_EQ(decodeMailbox(viewOf(truncated)).error, Error::MailboxTooSmall);

    const std::vector<std::uint8_t> oversized_payload(20, 0xA5U);
    std::vector<std::uint8_t> oversized =
        buildFrame(kChannelStatusFree, 0, 2, MessageType::Command,
                  kClockProtocolId, 0x03U, oversized_payload);
    const MailboxView constrained_view{
        oversized.data(), oversized.size(), 16U};
    CHECK_EQ(decodeMailbox(constrained_view).error,
             Error::LengthExceedsCapacity);

    const std::vector<std::uint8_t> payload = le32(kClockDevice);
    const std::vector<std::uint8_t> valid =
        buildFrame(kChannelStatusFree | kChannelStatusError,
                   kChannelFlagsPolling, 0x77U, MessageType::Command,
                   kResetProtocolId, 0x04U, payload);
    const ParseResult parsed = decodeMailbox(viewOf(valid));
    CHECK_EQ(parsed.error, Error::None);
    CHECK(parsed.message.channel_free());
    CHECK(parsed.message.channel_error());
    CHECK_EQ(parsed.message.channel_flags, kChannelFlagsPolling);
    CHECK_EQ(parsed.message.length, 8U);
    CHECK_EQ(parsed.message.header.token, static_cast<std::uint8_t>(0x77U));
    CHECK_EQ(parsed.message.header.protocol_id, kResetProtocolId);
    CHECK_EQ(parsed.message.header.message_id, 0x04U);
    CHECK_EQ(parsed.message.payload.size(), sizeof(std::uint32_t));
    CHECK_EQ(readLe32(parsed.message.payload.data()), kClockDevice);
}

void testChannelContention() {
    MailboxChannel channel(128);
    CHECK(channel.isFree());

    const MailboxMessage first = makeMessage(
        0x01U, MessageType::Command, kClockProtocolId, 0x03U, le32(kClockDevice));
    CHECK_EQ(channel.publish(first), Error::None);
    CHECK(!channel.isFree());

    const MailboxMessage second = makeMessage(
        0x02U, MessageType::Command, kClockProtocolId, 0x03U, le32(kClockDevice));
    CHECK_EQ(channel.publish(second), Error::ChannelBusy);

    const ParseResult consumed = channel.consume();
    CHECK_EQ(consumed.error, Error::None);
    CHECK_EQ(consumed.message.header.token, static_cast<std::uint8_t>(0x01U));
    CHECK_EQ(readLe32(consumed.message.payload.data()), kClockDevice);

    channel.release();
    CHECK(channel.isFree());
    CHECK_EQ(channel.publish(second), Error::None);
    channel.release();

    MailboxChannel small_channel(32);
    const MailboxMessage huge = makeMessage(
        0x03U, MessageType::Command, kClockProtocolId, 0x03U,
        std::vector<std::uint8_t>(100, 0x5AU));
    CHECK_EQ(small_channel.publish(huge), Error::LengthExceedsCapacity);
    CHECK(small_channel.isFree());

    constexpr int kThreadCount = 8;
    MailboxChannel race_channel(64);
    std::atomic<int> winners{0};
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool start = false;
    int ready = 0;

    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);
    for (int index = 0; index < kThreadCount; ++index) {
        threads.emplace_back([&, index]() {
            {
                std::lock_guard<std::mutex> lock(gate_mutex);
                ++ready;
            }
            gate_cv.notify_all();

            {
                std::unique_lock<std::mutex> lock(gate_mutex);
                gate_cv.wait(lock, [&]() { return start; });
            }

            const MailboxMessage race_message = makeMessage(
                static_cast<std::uint8_t>(0x20U + index),
                MessageType::Command, kClockProtocolId, 0x03U,
                le32(kClockDevice));
            if (race_channel.publish(race_message) == Error::None) {
                winners.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        gate_cv.wait(lock, [&]() { return ready == kThreadCount; });
        start = true;
    }
    gate_cv.notify_all();

    for (std::thread& thread : threads) {
        thread.join();
    }

    CHECK_EQ(winners.load(), 1);
    CHECK_EQ(race_channel.status() & kChannelStatusFree, 0U);
    race_channel.release();
    CHECK(race_channel.isFree());
}

void testPermissionPolicy() {
    Arbitrator arbitrator;
    setupArbitrator(arbitrator);

    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kGuestA, kGuestA, kPowerProtocolId, true),
             Error::PermissionDenied);
    CHECK(!arbitrator.isProtocolAllowed(kGuestA, kPowerProtocolId));

    CHECK_EQ(arbitrator.setDevicePermissions(
                 kGuestA, kOspmAgent, kClockDevice, true),
             Error::PermissionDenied);
    CHECK_EQ(arbitrator.resetAgentConfiguration(kGuestA, kOspmAgent),
             Error::PermissionDenied);
    CHECK(arbitrator.isProtocolAllowed(kOspmAgent, kPowerProtocolId));

    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kOspmAgent, kGuestA, kPowerProtocolId, true),
             Error::None);
    CHECK(arbitrator.isProtocolAllowed(kGuestA, kPowerProtocolId));
    CHECK_EQ(arbitrator.setDevicePermissions(
                 kOspmAgent, kGuestA, kResetDevice, true),
             Error::None);
    CHECK(arbitrator.isDeviceAllowed(kGuestA, kResetDevice));

    CHECK_EQ(arbitrator.setDevicePermissions(
                 kOspmAgent, kTrustedAgent, 999U, true),
             Error::PermissionDenied);
    CHECK(!arbitrator.isDeviceAllowed(kTrustedAgent, 999U));
    CHECK_EQ(arbitrator.resetAgentConfiguration(kOspmAgent, kTrustedAgent),
             Error::PermissionDenied);
    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kOspmAgent, kOspmAgent, kVoltageProtocolId, false),
             Error::PermissionDenied);

    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kTrustedAgent, kGuestB, kSensorProtocolId, true),
             Error::None);
    CHECK(arbitrator.isProtocolAllowed(kGuestB, kSensorProtocolId));
    CHECK_EQ(arbitrator.setDevicePermissions(
                 kTrustedAgent, kGuestB, kSensorDevice, true),
             Error::None);
    CHECK(arbitrator.isDeviceAllowed(kGuestB, kSensorDevice));

    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kTrustedAgent, kGuestB, 0x99U, true),
             Error::UnknownProtocol);
    CHECK_EQ(arbitrator.resetAgentConfiguration(
                 kTrustedAgent, kGuestB, 0x2U),
             Error::InvalidPermissionFlags);

    CHECK_EQ(arbitrator.resetAgentConfiguration(kGuestC, kAgentIdOwn),
             Error::PermissionDenied);
    CHECK(arbitrator.isProtocolAllowed(kGuestC, kBaseProtocolId));
    CHECK(arbitrator.isDeviceAllowed(kGuestC, kSensorDevice));

    CHECK_EQ(arbitrator.resetAgentConfiguration(
                 kGuestC, kGuestC, kResetFlagPermissionsReset),
             Error::PermissionDenied);
    CHECK(arbitrator.isProtocolAllowed(kGuestC, kSensorProtocolId));
}

void testScmiAuthorizationCommands() {
    Arbitrator arbitrator;
    setupArbitrator(arbitrator);

    std::vector<std::uint8_t> grant_power_payload;
    appendLe32(grant_power_payload, kGuestA);
    appendLe32(grant_power_payload, kPowerProtocolId);
    appendLe32(grant_power_payload, kPermissionFlagAllow);
    const std::vector<std::uint8_t> unpriv_escalation = buildFrame(
        0, 0, 0x10U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetProtocolPermissions, grant_power_payload);

    Decision decision = arbitrator.handleRawMailbox(
        kGuestA, 0, viewOf(unpriv_escalation));
    CHECK_EQ(decision.error, Error::PermissionDenied);
    CHECK(!decision.allowed);
    CHECK_EQ(decision.scmi_status, 0xFFFFFFFDU);
    CHECK_EQ(decision.response, le32(static_cast<std::uint32_t>(-3)));
    CHECK(!arbitrator.isProtocolAllowed(kGuestA, kPowerProtocolId));

    std::vector<std::uint8_t> hijack_device_payload;
    appendLe32(hijack_device_payload, kTrustedAgent);
    appendLe32(hijack_device_payload, 999U);
    appendLe32(hijack_device_payload, kPermissionFlagAllow);
    const std::vector<std::uint8_t> unpriv_device_hijack = buildFrame(
        0, 0, 0x11U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetDevicePermissions, hijack_device_payload);
    decision = arbitrator.handleRawMailbox(kGuestA, 0,
                                           viewOf(unpriv_device_hijack));
    CHECK_EQ(decision.error, Error::PermissionDenied);
    CHECK(!arbitrator.isDeviceAllowed(kTrustedAgent, 999U));

    std::vector<std::uint8_t> reset_other_payload;
    appendLe32(reset_other_payload, kOspmAgent);
    appendLe32(reset_other_payload, kResetFlagPermissionsReset);
    const std::vector<std::uint8_t> unpriv_reset_other = buildFrame(
        0, 0, 0x12U, MessageType::Command, kBaseProtocolId,
        kBaseCommandResetAgentConfiguration, reset_other_payload);
    decision = arbitrator.handleRawMailbox(kGuestA, 0,
                                           viewOf(unpriv_reset_other));
    CHECK_EQ(decision.error, Error::PermissionDenied);
    CHECK(arbitrator.isProtocolAllowed(kOspmAgent, kBaseProtocolId));

    std::vector<std::uint8_t> ospm_grant_payload;
    appendLe32(ospm_grant_payload, kGuestB);
    appendLe32(ospm_grant_payload, kVoltageProtocolId);
    appendLe32(ospm_grant_payload, kPermissionFlagAllow);
    const std::vector<std::uint8_t> ospm_grant = buildFrame(
        0, 0, 0x21U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetProtocolPermissions, ospm_grant_payload);
    decision = arbitrator.handleRawMailbox(kOspmAgent, 0, viewOf(ospm_grant));
    CHECK_EQ(decision.error, Error::None);
    CHECK(decision.allowed);
    CHECK_EQ(decision.response.size(), sizeof(std::uint32_t));
    CHECK_EQ(readLe32(decision.response.data()), 0U);
    CHECK(arbitrator.isProtocolAllowed(kGuestB, kVoltageProtocolId));

    std::vector<std::uint8_t> ospm_device_grant;
    appendLe32(ospm_device_grant, kGuestB);
    appendLe32(ospm_device_grant, kVoltageDevice);
    appendLe32(ospm_device_grant, kPermissionFlagAllow);
    const std::vector<std::uint8_t> device_grant = buildFrame(
        0, 0, 0x22U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetDevicePermissions, ospm_device_grant);
    decision = arbitrator.handleRawMailbox(kOspmAgent, 0, viewOf(device_grant));
    CHECK_EQ(decision.error, Error::None);
    CHECK(arbitrator.isDeviceAllowed(kGuestB, kVoltageDevice));

    std::vector<std::uint8_t> bad_flags_payload;
    appendLe32(bad_flags_payload, kGuestA);
    appendLe32(bad_flags_payload, kPowerProtocolId);
    appendLe32(bad_flags_payload, 0x2U);
    const std::vector<std::uint8_t> bad_flags = buildFrame(
        0, 0, 0x30U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetProtocolPermissions, bad_flags_payload);
    decision = arbitrator.handleRawMailbox(kTrustedAgent, 0, viewOf(bad_flags));
    CHECK_EQ(decision.error, Error::InvalidPermissionFlags);

    const std::vector<std::uint8_t> short_payload = le32(kGuestA);
    const std::vector<std::uint8_t> short_command = buildFrame(
        0, 0, 0x31U, MessageType::Command, kBaseProtocolId,
        kBaseCommandSetProtocolPermissions, short_payload);
    decision = arbitrator.handleRawMailbox(kTrustedAgent, 0,
                                           viewOf(short_command));
    CHECK_EQ(decision.error, Error::PayloadTooShort);

    CHECK(arbitrator.registerAgent(AgentConfig{20U, AgentRole::Unprivileged,
                                               true, {}, {}}));
    const std::vector<std::uint8_t> base_version = buildFrame(
        0, 0, 0x40U, MessageType::Command, kBaseProtocolId,
        kBaseCommandVersion, {});
    decision = arbitrator.handleRawMailbox(20U, 0, viewOf(base_version));
    CHECK_EQ(decision.error, Error::ProtocolNotAllowed);

    const std::vector<std::uint8_t> unknown_base_command = buildFrame(
        0, 0, 0x41U, MessageType::Command, kBaseProtocolId, 0x20U, {});
    decision = arbitrator.handleRawMailbox(kTrustedAgent, 0,
                                           viewOf(unknown_base_command));
    CHECK_EQ(decision.error, Error::UnsupportedCommand);

    const std::vector<std::uint8_t> event_frame = buildFrame(
        0, 0, 0x42U, MessageType::Event, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    decision = arbitrator.handleRawMailbox(kTrustedAgent, 0,
                                           viewOf(event_frame));
    CHECK_EQ(decision.error, Error::UnsupportedCommand);
}

void testDoorbellIsolationAndDanglingAccess() {
    Arbitrator arbitrator;
    setupArbitrator(arbitrator);

    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{kClockDoorbellA, kGuestA,
                                       kClockProtocolId, kClockDevice}),
             Error::None);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{kSensorDoorbellA, kGuestA,
                                       kSensorProtocolId, kSensorDevice}),
             Error::None);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{kClockDoorbellB, kGuestB,
                                       kClockProtocolId, kClockDevice}),
             Error::None);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{kSensorDoorbellC, kGuestC,
                                       kSensorProtocolId, kSensorDevice}),
             Error::None);

    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{0, kGuestA, kClockProtocolId,
                                       kClockDevice}),
             Error::InvalidArgument);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{kClockDoorbellA, kGuestA,
                                       kClockProtocolId, kClockDevice}),
             Error::InvalidArgument);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{0x1234U, 999U, kClockProtocolId,
                                       kClockDevice}),
             Error::UnknownAgent);
    CHECK_EQ(arbitrator.registerFastChannel(
                 FastChannelDescriptor{0x5678U, kGuestA, kBaseProtocolId, 0}),
             Error::UnknownProtocol);

    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kClockDoorbellA), Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kSensorDoorbellA), Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestB, kClockDoorbellB), Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestC, kSensorDoorbellC), Error::None);

    CHECK_EQ(arbitrator.checkDoorbell(kGuestB, kClockDoorbellA),
             Error::DoorbellOwnerMismatch);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, 0xCAFEU),
             Error::UnknownDoorbell);

    const std::vector<std::uint8_t> clock_command = buildFrame(
        0, 0, 0x50U, MessageType::Command, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    Decision decision = arbitrator.handleRawMailbox(
        kGuestA, kClockDoorbellA, viewOf(clock_command));
    CHECK_EQ(decision.error, Error::None);

    decision = arbitrator.handleRawMailbox(
        kGuestB, kClockDoorbellA, viewOf(clock_command));
    CHECK_EQ(decision.error, Error::DoorbellOwnerMismatch);

    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kTrustedAgent, kGuestA, kClockProtocolId, false),
             Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kClockDoorbellA),
             Error::DanglingAccess);
    decision = arbitrator.handleRawMailbox(
        kGuestA, kClockDoorbellA, viewOf(clock_command));
    CHECK_EQ(decision.error, Error::DanglingAccess);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kSensorDoorbellA), Error::None);

    CHECK_EQ(arbitrator.setDevicePermissions(
                 kTrustedAgent, kGuestA, kSensorDevice, false),
             Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kSensorDoorbellA),
             Error::DanglingAccess);

    std::vector<std::uint8_t> reset_b_payload;
    appendLe32(reset_b_payload, kGuestB);
    appendLe32(reset_b_payload, kResetFlagPermissionsReset);
    const std::vector<std::uint8_t> reset_b_frame = buildFrame(
        0, 0, 0x51U, MessageType::Command, kBaseProtocolId,
        kBaseCommandResetAgentConfiguration, reset_b_payload);
    decision = arbitrator.handleRawMailbox(kOspmAgent, 0,
                                            viewOf(reset_b_frame));
    CHECK_EQ(decision.error, Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestB, kClockDoorbellB),
             Error::DanglingAccess);

    const PermissionSnapshot snapshot_b = arbitrator.snapshotAgent(kGuestB);
    CHECK(snapshot_b.protocols.empty());
    CHECK(snapshot_b.devices.empty());
    CHECK(snapshot_b.doorbells.empty());

    CHECK_EQ(arbitrator.revokeFastChannel(kSensorDoorbellC), Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestC, kSensorDoorbellC),
             Error::DoorbellRevoked);
    CHECK_EQ(arbitrator.revokeFastChannel(0xBAD00DULL),
             Error::UnknownDoorbell);

    CHECK_EQ(arbitrator.resetAgentConfiguration(kTrustedAgent, kGuestA),
             Error::None);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kClockDoorbellA),
             Error::DanglingAccess);
    CHECK_EQ(arbitrator.checkDoorbell(kGuestA, kSensorDoorbellA),
             Error::DanglingAccess);
}

void testOrdinaryCommandsAndMailboxIntegration() {
    Arbitrator arbitrator;
    setupArbitrator(arbitrator);

    const std::vector<std::uint8_t> clock_allowed = buildFrame(
        0, 0, 0x60U, MessageType::Command, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    Decision decision = arbitrator.handleRawMailbox(
        kGuestA, 0, viewOf(clock_allowed));
    CHECK_EQ(decision.error, Error::None);

    const std::vector<std::uint8_t> reset_denied_device = buildFrame(
        0, 0, 0x61U, MessageType::Command, kResetProtocolId, 0x04U,
        le32(kResetDevice));
    CHECK_EQ(arbitrator.setProtocolPermissions(
                 kTrustedAgent, kGuestA, kResetProtocolId, true),
             Error::None);
    decision = arbitrator.handleRawMailbox(kGuestA, 0,
                                           viewOf(reset_denied_device));
    CHECK_EQ(decision.error, Error::DeviceNotAllowed);

    const std::vector<std::uint8_t> sensor_allowed = buildFrame(
        0, 0, 0x62U, MessageType::Command, kSensorProtocolId, 0x06U,
        le32(kSensorDevice));
    decision = arbitrator.handleRawMailbox(kGuestC, 0,
                                           viewOf(sensor_allowed));
    CHECK_EQ(decision.error, Error::None);

    const std::vector<std::uint8_t> clock_protocol_denied = buildFrame(
        0, 0, 0x63U, MessageType::Command, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    decision = arbitrator.handleRawMailbox(kGuestC, 0,
                                           viewOf(clock_protocol_denied));
    CHECK_EQ(decision.error, Error::ProtocolNotAllowed);

    MailboxChannel mailbox(128);
    const MailboxMessage published = makeMessage(
        0x99U, MessageType::Command, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    CHECK_EQ(mailbox.publish(published), Error::None);

    ParseResult parsed = mailbox.consume();
    CHECK_EQ(parsed.error, Error::None);
    AgentRequest request{kGuestA, 0, std::move(parsed.message)};
    decision = arbitrator.handle(request);
    CHECK_EQ(decision.error, Error::None);
    mailbox.release();

    const std::vector<std::uint8_t> channel_error = buildFrame(
        kChannelStatusError, 0, 0x64U, MessageType::Command,
        kClockProtocolId, 0x03U, le32(kClockDevice));
    decision = arbitrator.handleRawMailbox(kGuestA, 0,
                                           viewOf(channel_error));
    CHECK_EQ(decision.error, Error::ChannelErrorStatus);

    std::vector<std::uint8_t> bad_length = buildFrame(
        0, 0, 0x65U, MessageType::Command, kClockProtocolId, 0x03U,
        le32(kClockDevice));
    writeLe32(bad_length.data() + kTransportLengthOffset, 2U);
    decision = arbitrator.handleRawMailbox(kGuestA, 0, viewOf(bad_length));
    CHECK_EQ(decision.error, Error::LengthBelowMinimum);
}

} // namespace

int main() {
    testHeaderAndMailboxParsing();
    testChannelContention();
    testPermissionPolicy();
    testScmiAuthorizationCommands();
    testDoorbellIsolationAndDanglingAccess();
    testOrdinaryCommandsAndMailboxIntegration();

    std::cout << "SCMI arbitration unit checks: " << g_check_count
              << ", failures: " << g_failure_count << '\n';
    return g_failure_count == 0 ? 0 : 1;
}
