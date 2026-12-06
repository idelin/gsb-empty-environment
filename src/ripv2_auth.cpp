#include "ripv2_auth/ripv2_auth.hpp"

#include "ripv2_auth/byte_order.hpp"
#include "ripv2_auth/hmac_sha256.hpp"

#include <cstring>
#include <stdexcept>

namespace ripauth {
namespace {

void append_bytes(std::vector<uint8_t>& output, const uint8_t* data, size_t length) {
    output.insert(output.end(), data, data + length);
}

void append_u16(std::vector<uint8_t>& output, uint16_t value) {
    uint8_t bytes[2];
    store_be16(bytes, value);
    append_bytes(output, bytes, sizeof(bytes));
}

ParseResult make_parse_error(FrameStatus status, std::string message) {
    ParseResult result;
    result.status = status;
    result.message = std::move(message);
    return result;
}

}  // namespace

const char* frame_status_name(FrameStatus status) {
    switch (status) {
        case FrameStatus::Ok: return "Ok";
        case FrameStatus::FrameTooShort: return "FrameTooShort";
        case FrameStatus::UnsupportedRipVersion: return "UnsupportedRipVersion";
        case FrameStatus::InvalidRipHeaderZero: return "InvalidRipHeaderZero";
        case FrameStatus::MissingAuthenticationDescriptor:
            return "MissingAuthenticationDescriptor";
        case FrameStatus::CleartextPasswordRejected: return "CleartextPasswordRejected";
        case FrameStatus::UnsupportedAuthenticationType:
            return "UnsupportedAuthenticationType";
        case FrameStatus::InvalidPacketLength: return "InvalidPacketLength";
        case FrameStatus::InvalidAuthDataLength: return "InvalidAuthDataLength";
        case FrameStatus::ReservedAuthenticationBitsSet:
            return "ReservedAuthenticationBitsSet";
        case FrameStatus::InvalidAuthTrailerMarker: return "InvalidAuthTrailerMarker";
        case FrameStatus::FrameLengthMismatch: return "FrameLengthMismatch";
        case FrameStatus::UnexpectedTrailingBytes: return "UnexpectedTrailingBytes";
        case FrameStatus::UnexpectedAuthenticationFamily:
            return "UnexpectedAuthenticationFamily";
        case FrameStatus::UnknownKeyId: return "UnknownKeyId";
        case FrameStatus::KeyWindowClosed: return "KeyWindowClosed";
        case FrameStatus::SignatureMismatch: return "SignatureMismatch";
        case FrameStatus::SequenceDuplicate: return "SequenceDuplicate";
        case FrameStatus::SequenceRollback: return "SequenceRollback";
        case FrameStatus::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

RouteEntry RouteEntry::decode(const uint8_t* bytes) {
    RouteEntry entry;
    entry.address_family = load_be16(bytes + 0);
    entry.route_tag = load_be16(bytes + 2);
    entry.address = load_be32(bytes + 4);
    entry.subnet_mask = load_be32(bytes + 8);
    entry.next_hop = load_be32(bytes + 12);
    entry.metric = load_be32(bytes + 16);
    return entry;
}

void RouteEntry::encode(uint8_t* output) const {
    store_be16(output + 0, address_family);
    store_be16(output + 2, route_tag);
    store_be32(output + 4, address);
    store_be32(output + 8, subnet_mask);
    store_be32(output + 12, next_hop);
    store_be32(output + 16, metric);
}

ParseResult parse_ripv2_authenticated_frame(const std::vector<uint8_t>& wire) {
    if (wire.size() < kRipHeaderSize + kRipAuthDescriptorSize) {
        return make_parse_error(FrameStatus::FrameTooShort,
                                "RIPv2 frame is shorter than header plus authentication descriptor");
    }

    const uint8_t* bytes = wire.data();
    ParseResult result;
    ParsedRipFrame& frame = result.frame;

    frame.command = bytes[0];
    frame.version = bytes[1];
    frame.header_reserved = load_be16(bytes + 2);

    if (frame.version != kRipVersion2) {
        return make_parse_error(FrameStatus::UnsupportedRipVersion,
                                "only RIPv2 authentication frames are accepted");
    }
    if (frame.header_reserved != 0) {
        return make_parse_error(FrameStatus::InvalidRipHeaderZero,
                                "RIPv2 header reserved field is nonzero");
    }

    const size_t descriptor_offset = kRipHeaderSize;
    if (load_be16(bytes + descriptor_offset + 0) != kRipAuthenticationFamily) {
        return make_parse_error(FrameStatus::MissingAuthenticationDescriptor,
                                 "first RTE does not have Address Family 0xFFFF");
    }

    const uint16_t authentication_type = load_be16(bytes + descriptor_offset + 2);
    if (authentication_type == kRipAuthTypeSimplePassword) {
        return make_parse_error(FrameStatus::CleartextPasswordRejected,
                                "plaintext RIPv2 authentication (type 2) is forbidden");
    }
    if (authentication_type != kRipAuthTypeCryptographic) {
        return make_parse_error(FrameStatus::UnsupportedAuthenticationType,
                                "only RFC 4822 cryptographic authentication type 3 is supported");
    }

    AuthenticationDescriptor& auth = frame.authentication;
    auth.rip_packet_length = load_be16(bytes + descriptor_offset + 4);
    auth.key_id = bytes[descriptor_offset + 6];
    auth.auth_data_length = bytes[descriptor_offset + 7];
    auth.sequence_number = load_be32(bytes + descriptor_offset + 8);
    std::memcpy(auth.reserved.data(), bytes + descriptor_offset + 12, auth.reserved.size());

    for (uint8_t reserved_byte : auth.reserved) {
        if (reserved_byte != 0) {
            return make_parse_error(FrameStatus::ReservedAuthenticationBitsSet,
                                    "authentication descriptor reserved bytes must be zero");
        }
    }

    const uint16_t declared_length = auth.rip_packet_length;
    if (declared_length < kRipHeaderSize + kRipAuthDescriptorSize ||
        ((static_cast<size_t>(declared_length) - kRipHeaderSize) % kRipRouteEntrySize) != 0) {
        return make_parse_error(FrameStatus::InvalidPacketLength,
                                 "RIPv2 Packet Length is not a valid multiple of 20-byte RTEs");
    }

    if (auth.auth_data_length != kRipHmacSha256Length) {
        return make_parse_error(FrameStatus::InvalidAuthDataLength,
                                "HMAC-SHA-256 Authentication Data Length must be 32");
    }

    const size_t trailer_size = kRipAuthTrailerMarkerSize + auth.auth_data_length;
    const size_t expected_wire_length = static_cast<size_t>(declared_length) + trailer_size;
    if (wire.size() < expected_wire_length) {
        return make_parse_error(FrameStatus::FrameLengthMismatch,
                                 "frame is truncated relative to RIPv2 Packet Length and Auth Data Len");
    }
    if (wire.size() > expected_wire_length) {
        return make_parse_error(FrameStatus::UnexpectedTrailingBytes,
                                 "bytes follow the authentication trailer; an unprotected route may be appended");
    }

    frame.trailer_marker_offset = declared_length;
    if (load_be16(bytes + frame.trailer_marker_offset + 0) != kRipAuthenticationFamily ||
        load_be16(bytes + frame.trailer_marker_offset + 2) != kRipAuthSummaryRouteTag) {
        return make_parse_error(FrameStatus::InvalidAuthTrailerMarker,
                                 "authentication trailer must start with 0xFFFF and Route Tag 0x0001");
    }

    frame.regular_packet_length = declared_length;
    frame.digest_offset = frame.trailer_marker_offset + kRipAuthTrailerMarkerSize;
    std::memcpy(frame.digest.data(), bytes + frame.digest_offset, frame.digest.size());

    const size_t route_area_length =
        static_cast<size_t>(declared_length) - kRipHeaderSize - kRipAuthDescriptorSize;
    const size_t route_count = route_area_length / kRipRouteEntrySize;
    for (size_t route_index = 0; route_index < route_count; ++route_index) {
        const size_t route_offset = kRipHeaderSize + kRipAuthDescriptorSize +
                                    route_index * kRipRouteEntrySize;
        RouteEntry route = RouteEntry::decode(bytes + route_offset);
        if (route.address_family == kRipAuthenticationFamily) {
            return make_parse_error(FrameStatus::UnexpectedAuthenticationFamily,
                                    "0xFFFF entries are permitted only as the first descriptor and trailer marker");
        }
        frame.routes.push_back(route);
    }

    result.status = FrameStatus::Ok;
    result.message = "parsed";
    return result;
}

std::vector<uint8_t> build_authenticated_frame(const KeyRecord& key,
                                               uint32_t sequence_number,
                                               const std::vector<RouteEntry>& routes,
                                               uint8_t command) {
    const size_t route_bytes = routes.size() * kRipRouteEntrySize;
    if (route_bytes > 65535U - kRipHeaderSize - kRipAuthDescriptorSize) {
        throw std::invalid_argument("RIPv2 route array exceeds the 16-bit Packet Length field");
    }

    const uint16_t packet_length =
        static_cast<uint16_t>(kRipHeaderSize + kRipAuthDescriptorSize + route_bytes);

    std::vector<uint8_t> wire;
    wire.reserve(static_cast<size_t>(packet_length) + kRipAuthTrailerMarkerSize +
                 kRipHmacSha256Length);

    wire.push_back(command);
    wire.push_back(kRipVersion2);
    append_u16(wire, 0);

    uint8_t descriptor[kRipAuthDescriptorSize] = {};
    store_be16(descriptor + 0, kRipAuthenticationFamily);
    store_be16(descriptor + 2, kRipAuthTypeCryptographic);
    store_be16(descriptor + 4, packet_length);
    descriptor[6] = key.key_id;
    descriptor[7] = static_cast<uint8_t>(kRipHmacSha256Length);
    store_be32(descriptor + 8, sequence_number);
    std::memset(descriptor + 12, 0, 8);
    append_bytes(wire, descriptor, sizeof(descriptor));

    for (const RouteEntry& route : routes) {
        uint8_t route_bytes_on_wire[kRipRouteEntrySize];
        route.encode(route_bytes_on_wire);
        append_bytes(wire, route_bytes_on_wire, sizeof(route_bytes_on_wire));
    }

    append_u16(wire, kRipAuthenticationFamily);
    append_u16(wire, kRipAuthSummaryRouteTag);

    std::vector<uint8_t> signed_material;
    signed_material.reserve(wire.size() + kRipHmacSha256Length);
    signed_material.insert(signed_material.end(), wire.begin(), wire.end());
    const std::vector<uint8_t> apad = rfc4822_apad_sha256();
    append_bytes(signed_material, apad.data(), apad.size());

    const Sha256Digest digest = hmac_sha256(key.secret, signed_material);
    append_bytes(wire, digest.data(), digest.size());
    return wire;
}

VerificationResult RipAuthService::verify_frame(const std::string& interface_name,
                                                const Ipv4Address& source_address,
                                                const std::vector<uint8_t>& wire,
                                                const VerificationOptions& options) {
    VerificationResult result;

    ParseResult parsed = parse_ripv2_authenticated_frame(wire);
    result.status = parsed.status;
    result.message = parsed.message;
    result.frame = std::move(parsed.frame);
    if (!parsed.ok()) {
        return result;
    }

    const uint8_t key_id = result.frame.authentication.key_id;
    const KeyRecord* key = key_ring_.find(interface_name, key_id);
    result.key = key;
    if (key == nullptr) {
        result.status = FrameStatus::UnknownKeyId;
        result.message = "no configured RFC 4822 key for interface and Key ID";
        return result;
    }

    if (options.enforce_key_window && !key->acceptable_at(options.now_seconds)) {
        result.status = FrameStatus::KeyWindowClosed;
        result.message = "Key ID is outside its AcceptStart/AcceptEnd window";
        return result;
    }

    std::vector<uint8_t> signed_material;
    signed_material.reserve(result.frame.regular_packet_length +
                            kRipAuthTrailerMarkerSize + kRipHmacSha256Length);
    signed_material.insert(signed_material.end(), wire.begin(),
                           wire.begin() + static_cast<std::ptrdiff_t>(
                                                result.frame.regular_packet_length));
    signed_material.insert(signed_material.end(),
                            wire.begin() + static_cast<std::ptrdiff_t>(
                                                result.frame.trailer_marker_offset),
                            wire.begin() + static_cast<std::ptrdiff_t>(
                                                result.frame.trailer_marker_offset +
                                                kRipAuthTrailerMarkerSize));
    const std::vector<uint8_t> apad = rfc4822_apad_sha256();
    append_bytes(signed_material, apad.data(), apad.size());

    const Sha256Digest expected_digest = hmac_sha256(key->secret, signed_material);
    if (!constant_time_equal(expected_digest, result.frame.digest)) {
        result.status = FrameStatus::SignatureMismatch;
        result.message = "HMAC-SHA-256 verification failed";
        return result;
    }

    if (options.enforce_replay) {
        const NeighborKey neighbor{interface_name, source_address};
        result.replay_decision = replay_state_.check_and_update(
            neighbor, result.frame.authentication.sequence_number,
            options.now_seconds, options.replay_policy);
        if (result.replay_decision == ReplayDecision::Duplicate) {
            result.status = FrameStatus::SequenceDuplicate;
            result.message = "duplicate RIPv2 sequence number";
            return result;
        }
        if (result.replay_decision == ReplayDecision::Rollback) {
            result.status = FrameStatus::SequenceRollback;
            result.message = "RIPv2 sequence number moved backwards";
            return result;
        }
    }

    result.status = FrameStatus::Ok;
    result.message = "authenticated and accepted";
    return result;
}

std::vector<uint8_t> RipAuthService::sign_frame(const std::string& interface_name,
                                                uint8_t key_id,
                                                uint32_t sequence_number,
                                                const std::vector<RouteEntry>& routes) const {
    const KeyRecord* key = key_ring_.find(interface_name, key_id);
    if (key == nullptr) {
        throw std::invalid_argument("cannot sign with unknown interface/key");
    }
    return build_authenticated_frame(*key, sequence_number, routes);
}

}  // namespace ripauth
