#include "ospfv3_security.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace ospfv3 {
namespace {

std::uint16_t read_u16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(data[0]) << 8U) |
        static_cast<std::uint32_t>(data[1]));
}

std::uint32_t read_u32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_u64(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint64_t>(read_u32(data)) << 32U) |
           static_cast<std::uint64_t>(read_u32(data + 4));
}

std::uint32_t read_u24(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16U) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           static_cast<std::uint32_t>(data[2]);
}

Status failure(
    ErrorCode code,
    std::size_t offset,
    const char* detail) {
    Status status;
    status.code = code;
    status.offset = offset;
    status.detail = detail;
    return status;
}

bool constant_time_equal(
    const std::uint8_t* first,
    const std::uint8_t* second,
    std::size_t length) noexcept {
    std::uint32_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<std::uint32_t>(first[i] ^ second[i]);
    }
    return difference == 0U;
}

std::size_t prefix_storage_length(std::uint8_t prefix_length) noexcept {
    if (prefix_length == 0U) {
        return 0U;
    }
    return ((static_cast<std::size_t>(prefix_length) + 31U) / 32U) * 4U;
}

Status validate_supported_lsa_body(
    const std::uint8_t* body,
    std::size_t body_length,
    std::uint16_t lsa_type,
    LsaRecord& record) {
    if (lsa_type == static_cast<std::uint16_t>(LsaType::Router)) {
        if (body_length < 4U) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Router-LSA body is shorter than its fixed header");
        }

        const std::uint16_t link_count = read_u16(body + 2);
        const std::size_t available = body_length - 4U;
        if (static_cast<std::size_t>(link_count) > available / 16U ||
            body_length != 4U + static_cast<std::size_t>(link_count) * 16U) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Router-LSA link count does not match its body length");
        }

        record.element_count = link_count;
        record.recognized_type = true;
        return Status{};
    }

    if (lsa_type == static_cast<std::uint16_t>(LsaType::Network)) {
        if (body_length < 4U) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Network-LSA body is shorter than its fixed header");
        }

        const std::uint32_t router_count = read_u32(body);
        const std::size_t available = body_length - 4U;
        if (static_cast<std::size_t>(router_count) > available / 4U ||
            body_length != 4U + static_cast<std::size_t>(router_count) * 4U) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Network-LSA router count does not match its body length");
        }

        record.element_count = router_count;
        record.recognized_type = true;
        return Status{};
    }

    if (lsa_type == static_cast<std::uint16_t>(LsaType::IntraAreaPrefix)) {
        if (body_length < 12U) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Intra-Area-Prefix-LSA body is shorter than its fixed header");
        }

        const std::uint16_t prefix_count = read_u16(body);
        std::size_t cursor = 12U;
        for (std::size_t index = 0; index < prefix_count; ++index) {
            if (body_length - cursor < 4U) {
                return failure(
                    ErrorCode::InvalidLsaLength,
                    record.offset,
                    "Intra-Area-Prefix-LSA prefix header is truncated");
            }

            const std::uint8_t prefix_length = body[cursor];
            if (prefix_length > 128U) {
                return failure(
                    ErrorCode::InvalidLsaLength,
                    record.offset,
                    "Intra-Area-Prefix-LSA contains an invalid prefix length");
            }

            const std::size_t address_length =
                prefix_storage_length(prefix_length);
            if (body_length - cursor < 4U + address_length) {
                return failure(
                    ErrorCode::InvalidLsaLength,
                    record.offset,
                    "Intra-Area-Prefix-LSA prefix address is truncated");
            }
            cursor += 4U + address_length;
        }

        if (cursor != body_length) {
            return failure(
                ErrorCode::InvalidLsaLength,
                record.offset,
                "Intra-Area-Prefix-LSA prefix count does not consume its body");
        }

        record.element_count = prefix_count;
        record.recognized_type = true;
    }

    return Status{};
}

Status parse_link_state_update(
    const std::uint8_t* payload,
    ParsedOspfv3Packet& packet) {
    const std::size_t body_end = packet.header.packet_length;
    if (body_end < kOspfv3HeaderLength + 4U) {
        return failure(
            ErrorCode::MalformedLinkStateUpdate,
            kOspfv3HeaderLength,
            "Link State Update has no Number of LSAs field");
    }

    const std::uint32_t lsa_count = read_u32(payload + kOspfv3HeaderLength);
    const std::size_t available = body_end - (kOspfv3HeaderLength + 4U);
    if (lsa_count > available / kLsaHeaderLength) {
        return failure(
            ErrorCode::MalformedLinkStateUpdate,
            kOspfv3HeaderLength,
            "Link State Update LSA count exceeds the packet body");
    }

    packet.lsas.clear();
    packet.lsas.reserve(static_cast<std::size_t>(lsa_count));

    std::size_t cursor = kOspfv3HeaderLength + 4U;
    for (std::size_t index = 0; index < lsa_count; ++index) {
        if (body_end - cursor < kLsaHeaderLength) {
            return failure(
                ErrorCode::InvalidLsaLength,
                cursor,
                "LSA header is truncated");
        }

        const std::uint16_t lsa_length = read_u16(payload + cursor + 18U);
        if (lsa_length < kLsaHeaderLength || lsa_length % 4U != 0U ||
            static_cast<std::size_t>(lsa_length) > body_end - cursor) {
            return failure(
                ErrorCode::InvalidLsaLength,
                cursor + 18U,
                "LSA length is invalid or exceeds the Link State Update body");
        }

        LsaRecord record;
        record.ls_age = read_u16(payload + cursor);
        record.ls_type = read_u16(payload + cursor + 2U);
        record.link_state_id = read_u32(payload + cursor + 4U);
        record.advertising_router = read_u32(payload + cursor + 8U);
        record.ls_sequence_number = read_u32(payload + cursor + 12U);
        record.ls_checksum = read_u16(payload + cursor + 16U);
        record.length = lsa_length;
        record.offset = cursor;
        record.body_length =
            static_cast<std::size_t>(lsa_length) - kLsaHeaderLength;
        record.max_age = record.ls_age == kLsaMaxAge;

        if (record.ls_age > kLsaMaxAge) {
            return failure(
                ErrorCode::InvalidLsaAge,
                cursor,
                "LSA age exceeds the RFC 5340 maximum");
        }

        if (record.ls_sequence_number == kLsaInitialSequenceNumber) {
            return failure(
                ErrorCode::InvalidLsaSequence,
                cursor + 12U,
                "LSA uses the reserved sequence number 0x80000000");
        }

        if (!verify_lsa_checksum(
                payload + cursor,
                static_cast<std::size_t>(lsa_length))) {
            return failure(
                ErrorCode::LsaChecksumMismatch,
                cursor + 16U,
                "LSA Fletcher-16 checksum verification failed");
        }

        Status body_status = validate_supported_lsa_body(
            payload + cursor + kLsaHeaderLength,
            record.body_length,
            record.ls_type,
            record);
        if (!body_status.ok()) {
            return body_status;
        }

        packet.lsas.push_back(record);
        cursor += static_cast<std::size_t>(lsa_length);
    }

    if (cursor != body_end) {
        return failure(
            ErrorCode::MalformedLinkStateUpdate,
            cursor,
            "LSA payload length does not match the Link State Update body");
    }

    return Status{};
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "None";
        case ErrorCode::TruncatedPacket:
            return "TruncatedPacket";
        case ErrorCode::InvalidVersion:
            return "InvalidVersion";
        case ErrorCode::InvalidPacketType:
            return "InvalidPacketType";
        case ErrorCode::InvalidPacketLength:
            return "InvalidPacketLength";
        case ErrorCode::InvalidReservedField:
            return "InvalidReservedField";
        case ErrorCode::MissingAuthenticationTrailer:
            return "MissingAuthenticationTrailer";
        case ErrorCode::InvalidAuthenticationType:
            return "InvalidAuthenticationType";
        case ErrorCode::InvalidAuthenticationDataLength:
            return "InvalidAuthenticationDataLength";
        case ErrorCode::AuthenticationLengthMismatch:
            return "AuthenticationLengthMismatch";
        case ErrorCode::AuthenticationBitMismatch:
            return "AuthenticationBitMismatch";
        case ErrorCode::LlsBitMismatch:
            return "LlsBitMismatch";
        case ErrorCode::MalformedLls:
            return "MalformedLls";
        case ErrorCode::UnknownSaId:
            return "UnknownSaId";
        case ErrorCode::ExpiredSaId:
            return "ExpiredSaId";
        case ErrorCode::AuthenticationFailed:
            return "AuthenticationFailed";
        case ErrorCode::ReplayDetected:
            return "ReplayDetected";
        case ErrorCode::UnknownAdjacency:
            return "UnknownAdjacency";
        case ErrorCode::MalformedLinkStateUpdate:
            return "MalformedLinkStateUpdate";
        case ErrorCode::InvalidLsaLength:
            return "InvalidLsaLength";
        case ErrorCode::InvalidLsaAge:
            return "InvalidLsaAge";
        case ErrorCode::InvalidLsaSequence:
            return "InvalidLsaSequence";
        case ErrorCode::LsaChecksumMismatch:
            return "LsaChecksumMismatch";
        case ErrorCode::UnsupportedLsaPayload:
            return "UnsupportedLsaPayload";
        case ErrorCode::TooManyLsas:
            return "TooManyLsas";
        case ErrorCode::SelfOriginatedLsa:
            return "SelfOriginatedLsa";
        case ErrorCode::ExcessiveMaxAgeLsa:
            return "ExcessiveMaxAgeLsa";
    }
    return "UnknownError";
}

Status parse_packet(
    const std::uint8_t* payload,
    std::size_t total_length,
    ParsedOspfv3Packet& packet) {
    packet = ParsedOspfv3Packet{};

    if (payload == nullptr || total_length < kOspfv3HeaderLength) {
        return failure(
            ErrorCode::TruncatedPacket,
            0U,
            "OSPFv3 packet is shorter than the 16-octet header");
    }

    packet.header.version = payload[0];
    const std::uint8_t packet_type = payload[1];
    packet.header.type = static_cast<PacketType>(packet_type);
    packet.header.packet_length = read_u16(payload + 2U);
    packet.header.router_id = read_u32(payload + 4U);
    packet.header.area_id = read_u32(payload + 8U);
    packet.header.checksum = read_u16(payload + 12U);
    packet.header.instance_id = payload[14];
    packet.header.reserved = payload[15];

    if (packet.header.version != kOspfv3Version) {
        return failure(
            ErrorCode::InvalidVersion,
            0U,
            "OSPFv3 Version field must be 3");
    }

    if (packet_type < static_cast<std::uint8_t>(PacketType::Hello) ||
        packet_type > static_cast<std::uint8_t>(
                         PacketType::LinkStateAcknowledgment)) {
        return failure(
            ErrorCode::InvalidPacketType,
            1U,
            "OSPFv3 Type must be in the range 1 through 5");
    }

    if (packet.header.packet_length < kOspfv3HeaderLength) {
        return failure(
            ErrorCode::InvalidPacketLength,
            2U,
            "OSPFv3 Packet Length is smaller than the header");
    }

    if (static_cast<std::size_t>(packet.header.packet_length) > total_length) {
        return failure(
            ErrorCode::InvalidPacketLength,
            2U,
            "OSPFv3 Packet Length exceeds the supplied payload");
    }

    if (packet.header.reserved != 0U) {
        return failure(
            ErrorCode::InvalidReservedField,
            15U,
            "OSPFv3 reserved header octet must be zero");
    }

    if (packet.header.type == PacketType::Hello ||
        packet.header.type == PacketType::DatabaseDescription) {
        if (packet.header.packet_length < 24U) {
            return failure(
                ErrorCode::InvalidPacketLength,
                2U,
                "Hello/Database Description packet cannot contain Options");
        }
        packet.has_options = true;
        packet.options = read_u24(payload + 21U);
    }

    std::size_t trailer_offset =
        static_cast<std::size_t>(packet.header.packet_length);
    if (packet.has_options &&
        (packet.options & kOspfv3OptionLls) != 0U) {
        if (trailer_offset + 4U > total_length) {
            return failure(
                ErrorCode::LlsBitMismatch,
                trailer_offset,
                "L-bit is set but no complete LLS header follows");
        }

        // A packet with L-bit set must carry an LLS block. If an RFC 7166
        // trailer begins immediately at Packet Length, the L-bit is a
        // downgrade/consistency violation rather than an LLS block.
        if (read_u16(payload + trailer_offset) ==
                kAuthenticationTypeHmacSha256 &&
            read_u16(payload + trailer_offset + 2U) ==
                static_cast<std::uint16_t>(kAuthenticationTrailerLengthSha256)) {
            return failure(
                ErrorCode::LlsBitMismatch,
                trailer_offset,
                "L-bit is set but the Authentication Trailer directly follows");
        }

        // RFC 5613 LLS Data Length is measured in 32-bit words, including
        // the four-octet LLS header.
        const std::uint16_t lls_words = read_u16(payload + trailer_offset);
        if (lls_words == 0U) {
            return failure(
                ErrorCode::LlsBitMismatch,
                trailer_offset,
                "L-bit is set but the LLS block length is invalid");
        }
        const std::size_t lls_bytes =
            static_cast<std::size_t>(lls_words) * 4U;
        if (lls_bytes >
            total_length - trailer_offset) {
            return failure(
                ErrorCode::MalformedLls,
                trailer_offset,
                "LLS block extends beyond the supplied payload");
        }

        packet.lls_present = true;
        packet.lls_offset = trailer_offset;
        packet.lls_length = lls_bytes;
        trailer_offset += lls_bytes;
    }

    if (trailer_offset == total_length ||
        trailer_offset + kAuthenticationTrailerFixedLength > total_length) {
        return failure(
            ErrorCode::MissingAuthenticationTrailer,
            trailer_offset,
            "RFC 7166 Authentication Trailer is missing");
    }

    AuthenticationTrailer trailer;
    trailer.offset = trailer_offset;
    trailer.auth_type = read_u16(payload + trailer_offset);
    trailer.auth_data_length = read_u16(payload + trailer_offset + 2U);
    trailer.sa_id = read_u32(payload + trailer_offset + 4U);
    trailer.sequence_number = read_u64(payload + trailer_offset + 8U);

    if (trailer.auth_type != kAuthenticationTypeHmacSha256) {
        return failure(
            ErrorCode::InvalidAuthenticationType,
            trailer_offset,
            "Authentication Type is not HMAC-SHA-256");
    }

    if (trailer.auth_data_length !=
        static_cast<std::uint16_t>(kAuthenticationTrailerLengthSha256)) {
        return failure(
            ErrorCode::InvalidAuthenticationDataLength,
            trailer_offset + 2U,
            "Auth Data Len must be 48 for HMAC-SHA-256");
    }

    if (static_cast<std::size_t>(trailer.auth_data_length) >
        total_length - trailer_offset) {
        return failure(
            ErrorCode::AuthenticationLengthMismatch,
            trailer_offset + 2U,
            "Authentication Trailer extends beyond the supplied payload");
    }

    if (trailer_offset + static_cast<std::size_t>(trailer.auth_data_length) !=
        total_length) {
        return failure(
            ErrorCode::AuthenticationLengthMismatch,
            trailer_offset + 2U,
            "Packet Length + Auth Data Len does not equal total length");
    }

    if (packet.has_options &&
        (packet.options & kOspfv3OptionAuthenticationTrailer) == 0U) {
        return failure(
            ErrorCode::AuthenticationBitMismatch,
            21U,
            "Authentication Trailer is present but the AT-bit is clear");
    }

    if (packet.has_options &&
        (packet.options & kOspfv3OptionLls) != 0U &&
        !packet.lls_present) {
        return failure(
            ErrorCode::LlsBitMismatch,
            21U,
            "L-bit is set without a valid LLS block");
    }

    std::copy_n(
        payload + trailer_offset + kAuthenticationTrailerFixedLength,
        kSha256DigestLength,
        trailer.digest.begin());
    packet.auth = trailer;

    if (packet.header.type == PacketType::LinkStateUpdate) {
        Status status = parse_link_state_update(payload, packet);
        if (!status.ok()) {
            return status;
        }
    }

    return Status{};
}

std::uint16_t compute_lsa_checksum(
    const std::uint8_t* lsa,
    std::size_t length) {
    if (lsa == nullptr || length < kLsaHeaderLength) {
        return 0U;
    }

    std::uint32_t c0 = 0U;
    std::uint32_t c1 = 0U;
    for (std::size_t i = 0; i < length; ++i) {
        const bool excluded =
            i < 2U || i == 16U || i == 17U;
        const std::uint32_t octet =
            excluded ? 0U : static_cast<std::uint32_t>(lsa[i]);
        c0 += octet;
        if (c0 >= 255U) {
            c0 -= 255U;
        }
        c1 += c0;
        if (c1 >= 255U) {
            c1 -= 255U;
        }
    }

    const std::int64_t length_factor =
        static_cast<std::int64_t>(length) - 17;
    std::int64_t x =
        length_factor * static_cast<std::int64_t>(c0) -
        static_cast<std::int64_t>(c1);
    x %= 255;
    if (x <= 0) {
        x += 255;
    }

    std::int64_t y =
        510 - static_cast<std::int64_t>(c0) - x;
    if (y > 255) {
        y -= 255;
    }

    const std::uint32_t high = static_cast<std::uint32_t>(x);
    const std::uint32_t low = static_cast<std::uint32_t>(y);
    return static_cast<std::uint16_t>((high << 8U) | low);
}

bool verify_lsa_checksum(
    const std::uint8_t* lsa,
    std::size_t length) {
    if (lsa == nullptr || length < kLsaHeaderLength) {
        return false;
    }
    return read_u16(lsa + 16U) == compute_lsa_checksum(lsa, length);
}

Status compute_authentication_digest(
    const std::uint8_t* packet,
    std::size_t total_length,
    std::size_t authentication_trailer_offset,
    const Ipv6Address& source_address,
    const std::vector<std::uint8_t>& key,
    Digest256& digest) {
    if (packet == nullptr || total_length < kOspfv3HeaderLength) {
        return failure(
            ErrorCode::TruncatedPacket,
            0U,
            "Cannot authenticate a truncated OSPFv3 packet");
    }

    if (authentication_trailer_offset < kOspfv3HeaderLength ||
        authentication_trailer_offset > total_length ||
        total_length - authentication_trailer_offset <
            kAuthenticationTrailerLengthSha256) {
        return failure(
            ErrorCode::InvalidAuthenticationDataLength,
            authentication_trailer_offset,
            "Authentication Trailer does not fit in the packet");
    }

    std::vector<std::uint8_t> input(packet, packet + total_length);

    // RFC 7166 uses the source address, not a standard IPv6 pseudo-header.
    input[12U] = 0U;
    input[13U] = 0U;

    static constexpr std::array<std::uint8_t, 4> kApadTail = {
        0x87U, 0x8fU, 0xe1U, 0xf3U,
    };
    Digest256 apad{};
    std::copy(
        source_address.begin(),
        source_address.end(),
        apad.begin());
    for (std::size_t i = source_address.size();
         i < apad.size();
         ++i) {
        apad[i] = kApadTail[
            (i - source_address.size()) % kApadTail.size()];
    }

    std::copy(
        apad.begin(),
        apad.end(),
        input.begin() +
            static_cast<std::ptrdiff_t>(
                authentication_trailer_offset +
                kAuthenticationTrailerFixedLength));

    HmacSha256 hmac(key);
    hmac.update(input.data(), input.size());
    digest = hmac.finish();
    return Status{};
}

bool ReplayWindow::acceptable(
    const Key& key,
    std::uint64_t sequence_number) const {
    const auto found = highest_sequence_.find(key);
    if (found == highest_sequence_.end()) {
        return true;
    }
    return sequence_number > found->second;
}

void ReplayWindow::commit(
    const Key& key,
    std::uint64_t sequence_number) {
    const auto found = highest_sequence_.find(key);
    if (found == highest_sequence_.end() ||
        sequence_number > found->second) {
        highest_sequence_[key] = sequence_number;
    }
}

void ReplayWindow::clear() noexcept {
    highest_sequence_.clear();
}

Ospfv3Verifier::Ospfv3Verifier(VerificationPolicy policy)
    : policy_(std::move(policy)), replay_window_() {}

VerificationResult Ospfv3Verifier::verify(
    const std::uint8_t* payload,
    std::size_t total_length,
    const Ipv6Address& source_address) {
    VerificationResult result;
    Status status = parse_packet(payload, total_length, result.packet);
    if (!status.ok()) {
        result.status = std::move(status);
        return result;
    }

    const auto association =
        policy_.security_associations.find(result.packet.auth.sa_id);
    if (association == policy_.security_associations.end()) {
        result.status = failure(
            ErrorCode::UnknownSaId,
            result.packet.auth.offset + 4U,
            "Authentication Trailer references an unknown SA ID");
        return result;
    }

    if (association->second.expired) {
        result.status = failure(
            ErrorCode::ExpiredSaId,
            result.packet.auth.offset + 4U,
            "Authentication Trailer references an expired SA ID");
        return result;
    }

    Digest256 expected{};
    status = compute_authentication_digest(
        payload,
        total_length,
        result.packet.auth.offset,
        source_address,
        association->second.key,
        expected);
    if (!status.ok()) {
        result.status = std::move(status);
        return result;
    }

    if (!constant_time_equal(
            expected.data(),
            result.packet.auth.digest.data(),
            expected.size())) {
        result.status = failure(
            ErrorCode::AuthenticationFailed,
            result.packet.auth.offset + kAuthenticationTrailerFixedLength,
            "HMAC-SHA-256 authentication digest mismatch");
        return result;
    }

    if (policy_.require_known_adjacency &&
        policy_.adjacent_router_ids.find(result.packet.header.router_id) ==
            policy_.adjacent_router_ids.end()) {
        result.status = failure(
            ErrorCode::UnknownAdjacency,
            4U,
            "OSPFv3 Router ID is not a configured adjacency");
        return result;
    }

    const ReplayWindow::Key replay_key{
        result.packet.header.router_id,
        result.packet.header.instance_id,
        result.packet.header.type,
    };
    if (!replay_window_.acceptable(
            replay_key,
            result.packet.auth.sequence_number)) {
        result.status = failure(
            ErrorCode::ReplayDetected,
            result.packet.auth.offset + 8U,
            "Cryptographic Sequence Number is equal to or lower than the window");
        return result;
    }

    if (result.packet.header.type == PacketType::LinkStateUpdate) {
        if (result.packet.lsas.size() > policy_.max_lsas_per_update) {
            result.status = failure(
                ErrorCode::TooManyLsas,
                16U,
                "Link State Update exceeds the configured LSA batch limit");
            return result;
        }

        size_t max_age_count = 0U;
        for (const LsaRecord& lsa : result.packet.lsas) {
            if (policy_.local_router_id != 0U &&
                lsa.advertising_router == policy_.local_router_id &&
                result.packet.header.router_id != policy_.local_router_id) {
                result.status = failure(
                    ErrorCode::SelfOriginatedLsa,
                    lsa.offset + 8U,
                    "Remote neighbor supplied a self-originated local LSA");
                return result;
            }

            if (lsa.max_age) {
                ++max_age_count;
            }
        }

        if (max_age_count > policy_.max_max_age_lsas_per_update) {
            result.status = failure(
                ErrorCode::ExcessiveMaxAgeLsa,
                16U,
                "Link State Update contains an excessive MaxAge LSA batch");
            return result;
        }
    }

    replay_window_.commit(
        replay_key,
        result.packet.auth.sequence_number);
    result.accepted = true;
    result.status = Status{};
    return result;
}

void Ospfv3Verifier::reset_replay_state() noexcept {
    replay_window_.clear();
}

}  // namespace ospfv3
