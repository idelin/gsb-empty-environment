#include "teap/packet.hpp"

#include <stdexcept>

namespace teap {

namespace {

constexpr std::size_t kMinimumTeapFrame = 8;
constexpr std::size_t kFixedTeapHeaderAfterEapType = 3;

} // namespace

Status parse_teap_packet(ByteView wire, TeapPacket& packet,
                         const PacketParseOptions& options) {
    packet = TeapPacket{};
    if (wire.size() < kMinimumTeapFrame) {
        return Status::failure(ErrorCode::InvalidEapHeader,
                               "EAP-TEAP frame is shorter than fixed header");
    }
    if (wire.size() > options.max_wire_bytes) {
        return Status::failure(ErrorCode::LengthOverflow,
                               "EAP-TEAP frame exceeds maximum wire size");
    }

    const Byte* p = wire.data();
    const std::uint8_t code = p[0];
    const std::uint8_t identifier = p[1];
    const std::uint16_t eap_length = load_be16(p + 2);

    if (code != EAP_CODE_REQUEST && code != EAP_CODE_RESPONSE) {
        return Status::failure(ErrorCode::InvalidEapHeader,
                               "TEAP carrier requires EAP Request or Response code");
    }
    if (eap_length < static_cast<std::uint16_t>(4 + 1 + kFixedTeapHeaderAfterEapType)) {
        return Status::failure(ErrorCode::InvalidEapHeader,
                               "EAP length is smaller than EAP-TEAP fixed header");
    }
    if (eap_length > wire.size()) {
        return Status::failure(ErrorCode::Truncated,
                               "EAP Length exceeds received frame length");
    }
    if (options.require_exact_eap_length && wire.size() != eap_length) {
        return Status::failure(ErrorCode::TrailingBytes,
                               "bytes follow the declared EAP packet");
    }
    if (p[4] != EAP_TYPE_TEAP) {
        return Status::failure(ErrorCode::UnsupportedEapType,
                               "EAP type is not TEAP (55)");
    }

    const std::uint8_t flags = p[5];
    const std::uint8_t version = p[6];
    const std::uint8_t reserved = p[7];

    if (version != TEAP_VERSION_1) {
        return Status::failure(ErrorCode::InvalidTeapVersion,
                               "unsupported TEAP version " + std::to_string(version));
    }
    if (options.strict_flag_reserved_bits && (flags & ~TEAP_FLAG_KNOWN_MASK) != 0) {
        return Status::failure(ErrorCode::InvalidTeapFlags,
                               "reserved TEAP flag bits are set");
    }
    if (options.strict_header_reserved_byte && reserved != 0) {
        return Status::failure(ErrorCode::InvalidTeapHeader,
                               "TEAP reserved header byte is nonzero");
    }

    const bool length_included = (flags & TEAP_FLAG_LENGTH_INCLUDED) != 0;
    const bool more_fragments = (flags & TEAP_FLAG_MORE_FRAGMENTS) != 0;
    const bool start = (flags & TEAP_FLAG_START) != 0;

    std::size_t offset = 8;
    std::uint32_t message_length = 0;
    if (length_included) {
        if (static_cast<std::size_t>(eap_length) - offset < 4) {
            return Status::failure(ErrorCode::Truncated,
                                   "Message Length field is truncated");
        }
        message_length = load_be32(p + offset);
        offset += 4;
        if (options.enforce_l_only_on_first_fragment && !more_fragments) {
            return Status::failure(ErrorCode::UnexpectedLengthBit,
                                   "L bit is set on a non-fragment packet");
        }
    }

    if (offset >= eap_length) {
        packet.wire.assign(wire.data(), wire.data() + eap_length);
        packet.eap = EapHeader{code, identifier, eap_length};
        packet.teap = TeapHeader{flags, version, reserved, length_included,
                                 more_fragments, start, message_length};
        packet.payload = ByteView(packet.wire.data() + offset, 0);
        return Status::success();
    }

    packet.wire.assign(wire.data(), wire.data() + eap_length);
    packet.eap = EapHeader{code, identifier, eap_length};
    packet.teap = TeapHeader{flags, version, reserved, length_included,
                             more_fragments, start, message_length};
    packet.payload = ByteView(packet.wire.data() + offset, eap_length - offset);
    return Status::success();
}

Bytes build_teap_packet(std::uint8_t code, std::uint8_t identifier, ByteView payload,
                        std::uint8_t flags, std::uint32_t message_length,
                        std::uint8_t version) {
    const bool length_included = (flags & TEAP_FLAG_LENGTH_INCLUDED) != 0;
    const std::size_t total_length = 4 + 1 + kFixedTeapHeaderAfterEapType +
                                     (length_included ? 4 : 0) + payload.size();
    if (total_length > 0xFFFFu) {
        throw std::invalid_argument("TEAP packet exceeds EAP length field");
    }

    Bytes packet(total_length, 0);
    packet[0] = code;
    packet[1] = identifier;
    store_be16(packet.data() + 2, static_cast<std::uint16_t>(total_length));
    packet[4] = EAP_TYPE_TEAP;
    packet[5] = flags;
    packet[6] = version;
    packet[7] = 0;

    std::size_t offset = 8;
    if (length_included) {
        store_be32(packet.data() + offset, message_length);
        offset += 4;
    }
    if (!payload.empty()) {
        std::memcpy(packet.data() + offset, payload.data(), payload.size());
    }
    return packet;
}

} // namespace teap
