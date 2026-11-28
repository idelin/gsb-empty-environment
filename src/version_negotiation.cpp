#include "quic_gateway/version_negotiation.hpp"

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace quic_gateway {
namespace {

constexpr std::size_t kMaxConnectionIdLength = 20;
constexpr std::size_t kVersionFieldSize = 4;

std::uint32_t read_u32(ByteView bytes, std::size_t offset) noexcept {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3U]);
}

void append_u32(std::vector<Byte>& bytes, std::uint32_t value) noexcept {
    bytes.push_back(static_cast<Byte>((value >> 24U) & 0xffU));
    bytes.push_back(static_cast<Byte>((value >> 16U) & 0xffU));
    bytes.push_back(static_cast<Byte>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<Byte>(value & 0xffU));
}

bool range_available(ByteView bytes, std::size_t offset,
                     std::size_t length) noexcept {
    if (offset > bytes.size()) {
        return false;
    }
    return length <= bytes.size() - offset;
}

Byte random_byte() {
    std::random_device device;
    return static_cast<Byte>(device() & 0xffU);
}

}  // namespace

std::vector<Byte> make_version_negotiation(
    const ConnectionId& dcid, const ConnectionId& scid,
    const std::vector<std::uint32_t>& versions,
    const RandomByteSource& random_byte_source) {
    if (!dcid.valid() || !scid.valid() || versions.empty()) {
        return {};
    }
    for (const std::uint32_t version : versions) {
        if (version == 0U) {
            return {};
        }
    }

    Byte random_value = 0;
    if (random_byte_source) {
        random_value = random_byte_source();
    } else {
        random_value = random_byte();
    }

    std::vector<Byte> packet;
    const std::size_t total_size = 1U + kVersionFieldSize + 1U + dcid.size() +
                                   1U + scid.size() +
                                   versions.size() * kVersionFieldSize;
    packet.reserve(total_size);

    packet.push_back(static_cast<Byte>(0x80U |
                                       (random_value & 0x3fU)));
    append_u32(packet, 0U);
    packet.push_back(static_cast<Byte>(dcid.size()));
    packet.insert(packet.end(), dcid.data(),
                  dcid.data() + static_cast<std::ptrdiff_t>(dcid.size()));
    packet.push_back(static_cast<Byte>(scid.size()));
    packet.insert(packet.end(), scid.data(),
                  scid.data() + static_cast<std::ptrdiff_t>(scid.size()));
    for (const std::uint32_t version : versions) {
        append_u32(packet, version);
    }
    return packet;
}

VersionNegotiationResult parse_version_negotiation(ByteView packet) {
    VersionNegotiationResult result;
    if (packet.size() < 6U) {
        result.status = VersionNegotiationStatus::Malformed;
        result.error_offset = packet.size();
        return result;
    }
    if ((packet[0] & 0x80U) == 0) {
        result.status = VersionNegotiationStatus::Malformed;
        return result;
    }
    if ((packet[0] & 0x40U) != 0) {
        result.status = VersionNegotiationStatus::FixedBitSet;
        return result;
    }

    result.info.unused_bits = static_cast<Byte>(packet[0] & 0x3fU);
    if (read_u32(packet, 1U) != 0U) {
        result.status = VersionNegotiationStatus::NonZeroVersion;
        result.error_offset = 1U;
        return result;
    }

    std::size_t offset = 5U;
    const std::size_t dcid_length = packet[offset];
    ++offset;
    if (dcid_length > kMaxConnectionIdLength) {
        result.status = VersionNegotiationStatus::InvalidConnectionId;
        result.error_offset = offset - 1U;
        return result;
    }
    if (!range_available(packet, offset, dcid_length)) {
        result.status = VersionNegotiationStatus::Malformed;
        result.error_offset = offset;
        return result;
    }
    const auto dcid =
        ConnectionId::from_bytes(packet.subspan(offset, dcid_length));
    if (!dcid.has_value()) {
        result.status = VersionNegotiationStatus::InvalidConnectionId;
        result.error_offset = offset;
        return result;
    }
    result.info.dcid = *dcid;
    offset += dcid_length;

    if (!range_available(packet, offset, 1U)) {
        result.status = VersionNegotiationStatus::Malformed;
        result.error_offset = offset;
        return result;
    }
    const std::size_t scid_length = packet[offset];
    ++offset;
    if (scid_length > kMaxConnectionIdLength) {
        result.status = VersionNegotiationStatus::InvalidConnectionId;
        result.error_offset = offset - 1U;
        return result;
    }
    if (!range_available(packet, offset, scid_length)) {
        result.status = VersionNegotiationStatus::Malformed;
        result.error_offset = offset;
        return result;
    }
    const auto scid =
        ConnectionId::from_bytes(packet.subspan(offset, scid_length));
    if (!scid.has_value()) {
        result.status = VersionNegotiationStatus::InvalidConnectionId;
        result.error_offset = offset;
        return result;
    }
    result.info.scid = *scid;
    offset += scid_length;

    const std::size_t versions_size = packet.size() - offset;
    if (versions_size == 0U) {
        result.status = VersionNegotiationStatus::EmptyVersionList;
        result.error_offset = offset;
        return result;
    }
    if (versions_size % kVersionFieldSize != 0U) {
        result.status = VersionNegotiationStatus::Malformed;
        result.error_offset = offset;
        return result;
    }

    while (offset < packet.size()) {
        const std::uint32_t version = read_u32(packet, offset);
        if (version == 0U) {
            result.status = VersionNegotiationStatus::VersionZeroOffered;
            result.error_offset = offset;
            return result;
        }
        result.info.offered_versions.push_back(version);
        offset += kVersionFieldSize;
    }

    result.status = VersionNegotiationStatus::Ok;
    return result;
}

VersionNegotiationResult validate_client_version_negotiation(
    ByteView packet, const std::vector<std::uint32_t>& supported_versions,
    std::optional<ConnectionId> expected_dcid,
    std::optional<ConnectionId> expected_scid) {
    VersionNegotiationResult result = parse_version_negotiation(packet);
    if (!result.ok()) {
        return result;
    }

    if (expected_dcid.has_value() &&
        result.info.dcid != *expected_dcid) {
        result.status = VersionNegotiationStatus::UnexpectedDcid;
        return result;
    }
    if (expected_scid.has_value() &&
        result.info.scid != *expected_scid) {
        result.status = VersionNegotiationStatus::UnexpectedScid;
        return result;
    }

    for (const std::uint32_t version : result.info.offered_versions) {
        for (const std::uint32_t supported : supported_versions) {
            if (version == supported) {
                result.status =
                    VersionNegotiationStatus::ContainsSupportedVersion;
                return result;
            }
        }
    }

    return result;
}

const char* to_string(VersionNegotiationStatus status) noexcept {
    switch (status) {
        case VersionNegotiationStatus::Ok:
            return "ok";
        case VersionNegotiationStatus::Malformed:
            return "malformed Version Negotiation packet";
        case VersionNegotiationStatus::FixedBitSet:
            return "Version Negotiation Fixed Bit is set";
        case VersionNegotiationStatus::NonZeroVersion:
            return "Version Negotiation version field is non-zero";
        case VersionNegotiationStatus::InvalidConnectionId:
            return "invalid Version Negotiation connection ID";
        case VersionNegotiationStatus::EmptyVersionList:
            return "Version Negotiation version list is empty";
        case VersionNegotiationStatus::VersionZeroOffered:
            return "Version Negotiation offers version zero";
        case VersionNegotiationStatus::ContainsSupportedVersion:
            return "forged Version Negotiation contains a supported version";
        case VersionNegotiationStatus::UnexpectedDcid:
            return "unexpected Version Negotiation DCID";
        case VersionNegotiationStatus::UnexpectedScid:
            return "unexpected Version Negotiation SCID";
    }
    return "unknown Version Negotiation status";
}

}  // namespace quic_gateway
