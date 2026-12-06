#include "shim6/codec.hpp"

#include <algorithm>
#include <cstring>

namespace shim6 {

Bytes Option::wire() const {
    return encodeOption(type, data);
}

std::uint16_t internetChecksum(const std::uint8_t* data, std::size_t length) {
    std::uint32_t sum = 0;
    std::size_t index = 0;
    for (; index + 2 <= length; index += 2) {
        sum += loadBe16(data + index);
    }
    if (index < length) {
        sum += static_cast<std::uint32_t>(data[index]) << 8;
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum & 0xffffU);
}

Bytes encodeOption(std::uint8_t type, const Bytes& data) {
    if (data.size() > 255U) {
        return {};
    }
    Bytes option;
    option.reserve(data.size() + 2);
    option.push_back(type);
    option.push_back(static_cast<std::uint8_t>(data.size()));
    appendBytes(option, data);
    return option;
}

Result<std::vector<Option>> parseOptionBlock(const std::uint8_t* data, std::size_t length) {
    std::vector<Option> options;
    std::size_t position = 0;
    while (position < length) {
        if (data[position] == static_cast<std::uint8_t>(OptionType::Reserved)) {
            for (std::size_t padding = position; padding < length; ++padding) {
                if (data[padding] != 0) {
                    return Result<std::vector<Option>>(
                        ProtocolError::NonCanonicalOptionLength, "non-zero option padding");
                }
            }
            break;
        }
        if (position + 2 > length) {
            return Result<std::vector<Option>>(ProtocolError::TruncatedMessage,
                                               "truncated option header");
        }
        std::uint8_t type = data[position];
        std::uint8_t option_length = data[position + 1];
        std::size_t option_total = static_cast<std::size_t>(option_length) + 2U;
        if (option_total > length - position) {
            return Result<std::vector<Option>>(ProtocolError::NonCanonicalOptionLength,
                                               "option extends past header");
        }
        Option option;
        option.type = type;
        option.data.assign(data + position + 2,
                           data + position + option_total);
        options.push_back(std::move(option));
        position += option_total;
    }
    return options;
}

Bytes encodeUlidPairData(const UlidPair& pair) {
    Bytes data;
    data.reserve(32);
    appendRaw(data, pair.initiator.bytes.data(), pair.initiator.bytes.size());
    appendRaw(data, pair.responder.bytes.data(), pair.responder.bytes.size());
    return data;
}

Result<UlidPair> decodeUlidPairData(const Bytes& data) {
    if (data.size() != 32) {
        return Result<UlidPair>(ProtocolError::InvalidLength, "ULID Pair must contain 32 bytes");
    }
    UlidPair pair;
    std::memcpy(pair.initiator.bytes.data(), data.data(), 16);
    std::memcpy(pair.responder.bytes.data(), data.data() + 16, 16);
    if (pair.initiator.isUnspecified() || pair.responder.isUnspecified()) {
        return Result<UlidPair>(ProtocolError::InvalidAddress, "unspecified ULID");
    }
    return pair;
}

Bytes encodeLocatorListData(const LocatorListOption& list) {
    Bytes data;
    data.reserve(8 + list.locators.size() * 16);
    appendBe32(data, list.generation);
    data.push_back(static_cast<std::uint8_t>(list.locators.size()));
    data.push_back(16);
    appendBe16(data, 0);
    for (const Ipv6Address& address : list.locators) {
        appendRaw(data, address.bytes.data(), address.bytes.size());
    }
    return data;
}

Result<LocatorListOption> decodeLocatorListData(const Bytes& data) {
    if (data.size() < 8) {
        return Result<LocatorListOption>(ProtocolError::InvalidLocatorList,
                                         "Locator List is too short");
    }
    std::uint8_t count = data[4];
    std::uint8_t address_length = data[5];
    std::uint16_t reserved = loadBe16(data.data() + 6);
    if (address_length != 16 || reserved != 0) {
        return Result<LocatorListOption>(ProtocolError::NonCanonicalOptionLength,
                                         "unsupported or non-canonical locator encoding");
    }
    std::size_t expected_size = 8 + static_cast<std::size_t>(count) * 16U;
    if (data.size() != expected_size) {
        return Result<LocatorListOption>(ProtocolError::NonCanonicalOptionLength,
                                         "Locator List length does not match locator count");
    }
    LocatorListOption list;
    list.generation = loadBe32(data.data());
    list.locators.reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        Ipv6Address address;
        std::memcpy(address.bytes.data(), data.data() + 8 + static_cast<std::size_t>(i) * 16,
                    16);
        list.locators.push_back(address);
    }
    return list;
}

bool isValidContextTag(std::uint64_t tag) {
    return tag != 0 && tag <= kMaxContextTag;
}

const char* messageTypeName(MessageType type) {
    switch (type) {
    case MessageType::I1: return "I1";
    case MessageType::R1: return "R1";
    case MessageType::I2: return "I2";
    case MessageType::R2: return "R2";
    case MessageType::R1bis: return "R1bis";
    case MessageType::I2bis: return "I2bis";
    case MessageType::UpdateRequest: return "UpdateRequest";
    case MessageType::UpdateAcknowledgement: return "UpdateAcknowledgement";
    case MessageType::Keepalive: return "Keepalive";
    case MessageType::Probe: return "Probe";
    case MessageType::Error: return "Error";
    }
    return "Unknown";
}

const char* reapStateName(ReapState state) {
    switch (state) {
    case ReapState::Operational: return "Operational";
    case ReapState::Exploring: return "Exploring";
    case ReapState::InboundOk: return "InboundOk";
    }
    return "Unknown";
}

const Option* findOption(const ShimMessage& message, OptionType type) {
    for (const Option& option : message.options) {
        if (static_cast<OptionType>(option.type) == type) {
            return &option;
        }
    }
    return nullptr;
}

Option* findOption(ShimMessage& message, OptionType type) {
    for (Option& option : message.options) {
        if (static_cast<OptionType>(option.type) == type) {
            return &option;
        }
    }
    return nullptr;
}

namespace {

bool isKnownMessageType(std::uint8_t type) {
    return type == 1 || type == 2 || type == 3 || type == 4 || type == 5 || type == 6 ||
           type == 64 || type == 65 || type == 66 || type == 67 || type == 68;
}

Result<ProbeEntry> decodeProbeEntry(const std::uint8_t* data) {
    ProbeEntry entry;
    std::memcpy(entry.source.bytes.data(), data, 16);
    std::memcpy(entry.destination.bytes.data(), data + 16, 16);
    entry.nonce = loadBe32(data + 32);
    entry.data = loadBe32(data + 36);
    if (entry.source.isUnspecified() || entry.destination.isUnspecified()) {
        return Result<ProbeEntry>(ProtocolError::InvalidAddress, "probe addresses are unspecified");
    }
    return entry;
}

void encodeProbeEntry(Bytes& output, const ProbeEntry& entry) {
    appendRaw(output, entry.source.bytes.data(), 16);
    appendRaw(output, entry.destination.bytes.data(), 16);
    appendBe32(output, entry.nonce);
    appendBe32(output, entry.data);
}

} // namespace

Result<Bytes> encodeMessage(const ShimMessage& message) {
    if (message.payload_flag) {
        return Result<Bytes>(ProtocolError::UnsupportedPFlag, "use encodePayloadHeader for P=1");
    }
    if (!isKnownMessageType(static_cast<std::uint8_t>(message.type))) {
        return Result<Bytes>(ProtocolError::UnknownMessageType, "unknown SHIM6 message type");
    }
    if (message.reserved1 > 0x7fU) {
        return Result<Bytes>(ProtocolError::InvalidLength, "Reserved1 exceeds 7 bits");
    }
    if (!isValidContextTag(message.context_tag)) {
        return Result<Bytes>(ProtocolError::BadContextTag, "context tag is zero or exceeds 47 bits");
    }

    if (message.type == MessageType::Probe) {
        if (message.probe.probes_sent != message.probe.sent.size() ||
            message.probe.probes_received != message.probe.received.size()) {
            return Result<Bytes>(ProtocolError::ProbeStateInvalid, "probe counts do not match entries");
        }
        if (static_cast<std::uint8_t>(message.probe.state) > 2U) {
            return Result<Bytes>(ProtocolError::ProbeStateInvalid, "invalid REAP state");
        }
    }

    Bytes wire(12, 0);
    wire[0] = message.next_header;
    wire[1] = 0;
    wire[2] = static_cast<std::uint8_t>((static_cast<std::uint8_t>(message.type) & 0x7fU));
    wire[3] = static_cast<std::uint8_t>(((message.reserved1 & 0x7fU) << 1) |
                                       (message.r_bit ? 1U : 0U));
    storeBe48(wire.data() + 6, message.context_tag);

    Bytes body;
    switch (message.type) {
    case MessageType::I1:
        appendBe32(body, message.initiator_nonce);
        break;
    case MessageType::R1:
    case MessageType::I2:
    case MessageType::R2:
        appendBe32(body, message.initiator_nonce);
        appendBe32(body, message.responder_nonce);
        appendBe32(body, message.reserved2);
        break;
    case MessageType::UpdateRequest:
    case MessageType::UpdateAcknowledgement:
        appendBe32(body, message.request_nonce);
        break;
    case MessageType::Keepalive:
        appendBe32(body, message.reserved2);
        break;
    case MessageType::Probe:
        body.push_back(message.probe.probes_received);
        body.push_back(message.probe.probes_sent);
        body.push_back(static_cast<std::uint8_t>(message.probe.state));
        body.push_back(0);
        for (const ProbeEntry& entry : message.probe.sent) {
            encodeProbeEntry(body, entry);
        }
        for (const ProbeEntry& entry : message.probe.received) {
            encodeProbeEntry(body, entry);
        }
        break;
    case MessageType::R1bis:
    case MessageType::I2bis:
    case MessageType::Error:
        appendBe32(body, message.request_nonce);
        break;
    }

    appendBytes(wire, body);
    for (const Option& option : message.options) {
        Bytes encoded = encodeOption(option.type, option.data);
        if (encoded.empty() && !option.data.empty()) {
            return Result<Bytes>(ProtocolError::InvalidLength, "option data exceeds 255 bytes");
        }
        appendBytes(wire, encoded);
    }

    while (wire.size() % 8U != 0) {
        wire.push_back(0);
    }
    if (wire.size() < 8U || wire.size() % 8U != 0) {
        return Result<Bytes>(ProtocolError::InvalidHeaderLength, "header is not 8-byte aligned");
    }
    std::size_t header_units = wire.size() / 8U - 1U;
    if (header_units > 255U) {
        return Result<Bytes>(ProtocolError::InvalidHeaderLength, "Hdr Ext Len overflow");
    }
    wire[1] = static_cast<std::uint8_t>(header_units);

    std::uint16_t checksum = internetChecksum(wire.data(), wire.size());
    storeBe16(wire.data() + 4, checksum);
    return wire;
}

Result<ShimMessage> decodeMessage(const Bytes& wire, bool verify_checksum) {
    if (wire.size() < 8) {
        return Result<ShimMessage>(ProtocolError::TruncatedMessage, "SHIM6 header is too short");
    }
    std::uint8_t header_length_units = wire[1];
    std::size_t declared_length = static_cast<std::size_t>(header_length_units + 1U) * 8U;
    if (declared_length != wire.size()) {
        return Result<ShimMessage>(ProtocolError::InvalidHeaderLength,
                                   "Hdr Ext Len does not match supplied SHIM6 bytes");
    }

    std::uint8_t flags_and_type = wire[2];
    bool payload_flag = (flags_and_type & 0x80U) != 0;
    std::uint8_t type_value = static_cast<std::uint8_t>(flags_and_type & 0x7fU);
    if (payload_flag) {
        return Result<ShimMessage>(ProtocolError::UnsupportedPFlag,
                                   "control decoder received a payload header");
    }
    if (!isKnownMessageType(type_value)) {
        return Result<ShimMessage>(ProtocolError::UnknownMessageType, "unknown SHIM6 type");
    }

    std::uint16_t received_checksum = loadBe16(wire.data() + 4);
    if (verify_checksum) {
        Bytes checksummed = wire;
        storeBe16(checksummed.data() + 4, 0);
        std::uint16_t expected_checksum = internetChecksum(checksummed.data(), checksummed.size());
        if (expected_checksum != received_checksum) {
            return Result<ShimMessage>(ProtocolError::BadChecksum, "SHIM6 checksum mismatch");
        }
    }

    ShimMessage message;
    message.next_header = wire[0];
    message.type = static_cast<MessageType>(type_value);
    message.payload_flag = false;
    message.reserved1 = static_cast<std::uint8_t>((wire[3] >> 1) & 0x7fU);
    message.r_bit = (wire[3] & 0x01U) != 0;
    message.checksum = received_checksum;
    message.context_tag = loadBe48(wire.data() + 6);
    if (!isValidContextTag(message.context_tag)) {
        return Result<ShimMessage>(ProtocolError::BadContextTag, "Context Tag exceeds 47 bits or is zero");
    }

    std::size_t options_start = 0;
    switch (message.type) {
    case MessageType::I1:
    case MessageType::UpdateRequest:
    case MessageType::UpdateAcknowledgement:
    case MessageType::R1bis:
    case MessageType::I2bis:
    case MessageType::Error:
        if (declared_length < 16) {
            return Result<ShimMessage>(ProtocolError::TruncatedMessage, "fixed message body truncated");
        }
        message.initiator_nonce = loadBe32(wire.data() + 12);
        message.request_nonce = message.initiator_nonce;
        options_start = 16;
        break;
    case MessageType::R1:
    case MessageType::I2:
    case MessageType::R2:
        if (declared_length < 24) {
            return Result<ShimMessage>(ProtocolError::TruncatedMessage, "handshake body truncated");
        }
        message.initiator_nonce = loadBe32(wire.data() + 12);
        message.responder_nonce = loadBe32(wire.data() + 16);
        message.reserved2 = loadBe32(wire.data() + 20);
        options_start = 24;
        break;
    case MessageType::Keepalive:
        if (declared_length < 16) {
            return Result<ShimMessage>(ProtocolError::TruncatedMessage, "Keepalive body truncated");
        }
        message.reserved2 = loadBe32(wire.data() + 12);
        options_start = 16;
        break;
    case MessageType::Probe: {
        if (declared_length < 16) {
            return Result<ShimMessage>(ProtocolError::TruncatedMessage, "Probe control word truncated");
        }
        message.has_probe = true;
        message.probe.probes_received = wire[12];
        message.probe.probes_sent = wire[13];
        message.probe.state = static_cast<ReapState>(wire[14]);
        if (static_cast<std::uint8_t>(message.probe.state) > 2U) {
            return Result<ShimMessage>(ProtocolError::ProbeStateInvalid, "invalid REAP state value");
        }
        std::size_t position = 16;
        for (std::uint8_t i = 0; i < message.probe.probes_sent; ++i) {
            if (position + kProbeEntryWireSize > declared_length) {
                return Result<ShimMessage>(ProtocolError::TruncatedMessage, "sent Probe entry truncated");
            }
            Result<ProbeEntry> entry = decodeProbeEntry(wire.data() + position);
            if (!entry.ok()) {
                return Result<ShimMessage>(entry.error(), entry.message());
            }
            message.probe.sent.push_back(entry.take());
            position += kProbeEntryWireSize;
        }
        for (std::uint8_t i = 0; i < message.probe.probes_received; ++i) {
            if (position + kProbeEntryWireSize > declared_length) {
                return Result<ShimMessage>(ProtocolError::TruncatedMessage, "received Probe entry truncated");
            }
            Result<ProbeEntry> entry = decodeProbeEntry(wire.data() + position);
            if (!entry.ok()) {
                return Result<ShimMessage>(entry.error(), entry.message());
            }
            message.probe.received.push_back(entry.take());
            position += kProbeEntryWireSize;
        }
        options_start = position;
        break;
    }
    }

    if (options_start > declared_length) {
        return Result<ShimMessage>(ProtocolError::TruncatedMessage, "option region starts past header");
    }
    Result<std::vector<Option>> options =
        parseOptionBlock(wire.data() + options_start, declared_length - options_start);
    if (!options.ok()) {
        return Result<ShimMessage>(options.error(), options.message());
    }
    message.options = options.take();

    std::size_t validator_count = 0;
    std::size_t locator_count = 0;
    std::size_t ulid_count = 0;
    for (const Option& option : message.options) {
        if (option.type == static_cast<std::uint8_t>(OptionType::ResponderValidator)) ++validator_count;
        if (option.type == static_cast<std::uint8_t>(OptionType::LocatorList)) ++locator_count;
        if (option.type == static_cast<std::uint8_t>(OptionType::UlidPair)) ++ulid_count;
    }
    if (validator_count > 1 || locator_count > 1 || ulid_count > 1) {
        return Result<ShimMessage>(ProtocolError::DuplicateOption, "duplicate core SHIM6 option");
    }

    const Option* ulid_option = findOption(message, OptionType::UlidPair);
    if (ulid_option != nullptr) {
        Result<UlidPair> pair = decodeUlidPairData(ulid_option->data);
        if (!pair.ok()) {
            return Result<ShimMessage>(pair.error(), pair.message());
        }
        message.has_ulid_pair = true;
        message.ulid_pair = pair.take();
    }

    const Option* locator_option = findOption(message, OptionType::LocatorList);
    if (locator_option != nullptr) {
        Result<LocatorListOption> list = decodeLocatorListData(locator_option->data);
        if (!list.ok()) {
            return Result<ShimMessage>(list.error(), list.message());
        }
        message.has_locator_list = true;
        message.locator_list = list.take();
    }

    return message;
}

Result<Bytes> encodePayloadHeader(std::uint64_t context_tag, std::uint8_t next_header) {
    if (!isValidContextTag(context_tag)) {
        return Result<Bytes>(ProtocolError::BadContextTag, "Context Tag must be 1..2^47-1");
    }
    Bytes wire(8, 0);
    wire[0] = next_header;
    wire[1] = 0;
    storeBe48(wire.data() + 2, context_tag);
    wire[2] |= 0x80U;
    return wire;
}

Result<std::uint64_t> decodePayloadHeader(const Bytes& wire) {
    if (wire.size() != 8 || wire[1] != 0 || (wire[2] & 0x80U) == 0) {
        return Result<std::uint64_t>(ProtocolError::InvalidHeaderLength,
                                     "invalid SHIM6 payload extension header");
    }
    std::uint64_t tag = static_cast<std::uint64_t>(wire[2] & 0x7fU) << 40;
    std::uint64_t low_tag = 0;
    for (std::size_t i = 3; i < 8; ++i) {
        low_tag = (low_tag << 8) | wire[i];
    }
    tag |= low_tag;
    if (!isValidContextTag(tag)) {
        return Result<std::uint64_t>(ProtocolError::BadContextTag, "invalid payload Context Tag");
    }
    return tag;
}

} // namespace shim6
