#ifndef QUIC_GATEWAY_VERSION_NEGOTIATION_HPP
#define QUIC_GATEWAY_VERSION_NEGOTIATION_HPP

#include "quic_gateway/common.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace quic_gateway {

struct VersionNegotiationInfo {
    Byte unused_bits = 0;
    ConnectionId dcid;
    ConnectionId scid;
    std::vector<std::uint32_t> offered_versions;
};

enum class VersionNegotiationStatus {
    Ok,
    Malformed,
    FixedBitSet,
    NonZeroVersion,
    InvalidConnectionId,
    EmptyVersionList,
    VersionZeroOffered,
    ContainsSupportedVersion,
    UnexpectedDcid,
    UnexpectedScid
};

struct VersionNegotiationResult {
    VersionNegotiationStatus status = VersionNegotiationStatus::Malformed;
    VersionNegotiationInfo info{};
    std::size_t error_offset = 0;

    bool ok() const noexcept { return status == VersionNegotiationStatus::Ok; }
};

using RandomByteSource = std::function<Byte()>;

std::vector<Byte> make_version_negotiation(
    const ConnectionId& dcid, const ConnectionId& scid,
    const std::vector<std::uint32_t>& versions,
    const RandomByteSource& random_byte = {});

VersionNegotiationResult parse_version_negotiation(ByteView packet);

VersionNegotiationResult validate_client_version_negotiation(
    ByteView packet, const std::vector<std::uint32_t>& supported_versions,
    std::optional<ConnectionId> expected_dcid = std::nullopt,
    std::optional<ConnectionId> expected_scid = std::nullopt);

const char* to_string(VersionNegotiationStatus status) noexcept;

}  // namespace quic_gateway

#endif
