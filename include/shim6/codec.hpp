#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "shim6/address.hpp"
#include "shim6/error.hpp"

namespace shim6 {

inline constexpr std::uint8_t kShim6NextHeaderNone = 59;
inline constexpr std::uint8_t kShim6ProtocolNumber = 140;
inline constexpr std::uint64_t kMaxContextTag = (1ULL << 47) - 1;

enum class MessageType : std::uint8_t {
    I1 = 1,
    R1 = 2,
    I2 = 3,
    R2 = 4,
    R1bis = 5,
    I2bis = 6,
    UpdateRequest = 64,
    UpdateAcknowledgement = 65,
    Keepalive = 66,
    Probe = 67,
    Error = 68
};

enum class OptionType : std::uint8_t {
    Reserved = 0,
    ResponderValidator = 1,
    LocatorList = 2,
    LocatorPreferences = 3,
    CgaParameterData = 4,
    CgaSignature = 5,
    UlidPair = 6,
    ForkedInstanceIdentifier = 7,
    KeepaliveTimeout = 10
};

enum class ReapState : std::uint8_t {
    Operational = 0,
    Exploring = 1,
    InboundOk = 2
};

struct Option {
    std::uint8_t type = 0;
    Bytes data;

    Bytes wire() const;
};

struct LocatorListOption {
    std::uint32_t generation = 0;
    std::vector<Ipv6Address> locators;

    bool operator==(const LocatorListOption& other) const {
        return generation == other.generation && locators == other.locators;
    }
    bool operator!=(const LocatorListOption& other) const { return !(*this == other); }
};

struct ProbeEntry {
    Ipv6Address source;
    Ipv6Address destination;
    std::uint32_t nonce = 0;
    std::uint32_t data = 0;

    bool operator==(const ProbeEntry& other) const {
        return source == other.source && destination == other.destination &&
               nonce == other.nonce && data == other.data;
    }
    bool operator!=(const ProbeEntry& other) const { return !(*this == other); }
};

inline constexpr std::size_t kProbeEntryWireSize = 40;

struct ProbeContent {
    std::uint8_t probes_received = 0;
    std::uint8_t probes_sent = 0;
    ReapState state = ReapState::Operational;
    std::vector<ProbeEntry> sent;
    std::vector<ProbeEntry> received;
};

struct ShimMessage {
    std::uint8_t next_header = kShim6NextHeaderNone;
    MessageType type = MessageType::I1;
    bool payload_flag = false;
    std::uint8_t reserved1 = 0;
    bool r_bit = false;
    std::uint16_t checksum = 0;

    std::uint64_t context_tag = 0;

    std::uint32_t initiator_nonce = 0;
    std::uint32_t responder_nonce = 0;
    std::uint32_t request_nonce = 0;
    std::uint32_t reserved2 = 0;

    bool has_ulid_pair = false;
    UlidPair ulid_pair{};

    bool has_locator_list = false;
    LocatorListOption locator_list{};

    bool has_probe = false;
    ProbeContent probe{};

    std::vector<Option> options;
};

struct PacketEnvelope {
    Ipv6Address source;
    Ipv6Address destination;
    Bytes shim;
};

std::uint16_t internetChecksum(const std::uint8_t* data, std::size_t length);

Bytes encodeOption(std::uint8_t type, const Bytes& data);
Result<std::vector<Option>> parseOptionBlock(const std::uint8_t* data, std::size_t length);

Bytes encodeUlidPairData(const UlidPair& pair);
Result<UlidPair> decodeUlidPairData(const Bytes& data);

Bytes encodeLocatorListData(const LocatorListOption& list);
Result<LocatorListOption> decodeLocatorListData(const Bytes& data);

Result<Bytes> encodeMessage(const ShimMessage& message);
Result<ShimMessage> decodeMessage(const Bytes& wire, bool verify_checksum = true);

Result<Bytes> encodePayloadHeader(std::uint64_t context_tag,
                                  std::uint8_t next_header = kShim6NextHeaderNone);
Result<std::uint64_t> decodePayloadHeader(const Bytes& wire);

const Option* findOption(const ShimMessage& message, OptionType type);
Option* findOption(ShimMessage& message, OptionType type);

bool isValidContextTag(std::uint64_t tag);
const char* messageTypeName(MessageType type);
const char* reapStateName(ReapState state);

} // namespace shim6
