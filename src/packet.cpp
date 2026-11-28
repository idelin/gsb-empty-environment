#include "srv6/packet.hpp"

#include <algorithm>
#include <cstring>

namespace srv6 {
namespace {

constexpr std::uint8_t kNextHopByHop = 0;
constexpr std::uint8_t kRouting = 43;
constexpr std::uint8_t kFragment = 44;
constexpr std::uint8_t kAuthentication = 51;
constexpr std::uint8_t kDestinationOptions = 60;
constexpr std::uint8_t kMobility = 135;
constexpr std::uint8_t kHip = 139;
constexpr std::uint8_t kShim6 = 140;

constexpr std::size_t kIpv6HeaderLength = 40;
constexpr std::size_t kMaxExtensionHeaders = 64;

bool isExtensionHeader(std::uint8_t next_header) noexcept {
    switch (next_header) {
        case kNextHopByHop:
        case kRouting:
        case kFragment:
        case kAuthentication:
        case kDestinationOptions:
        case kMobility:
        case kHip:
        case kShim6:
            return true;
        default:
            return false;
    }
}

bool extensionLength(const Bytes& bytes, std::size_t offset, std::uint8_t protocol,
                     std::size_t& length) noexcept {
    if (offset + 2u > bytes.size()) {
        return false;
    }
    const std::uint8_t raw = bytes[offset + 1u];
    if (protocol == kFragment) {
        length = 8u;
        return true;
    }
    if (protocol == kAuthentication) {
        length = (static_cast<std::size_t>(raw) + 2u) * 4u;
        return true;
    }
    length = (static_cast<std::size_t>(raw) + 1u) * 8u;
    return true;
}

void setError(ParseResult& result, ErrorCode code, std::size_t offset, std::string detail) {
    result.ok = false;
    result.error = code;
    result.error_offset = offset;
    result.detail = std::move(detail);
}

bool parseSrh(const Bytes& bytes, std::size_t offset, std::size_t length,
              std::size_t prev_next_header_offset, const ParseOptions& options,
              ParsedPacket& parsed, ParseResult& result) {
    if (length < 8u) {
        setError(result, ErrorCode::SrhTooShort, offset, "SRH is shorter than 8 bytes");
        return false;
    }

    SrhView srh;
    srh.offset = offset;
    srh.total_length = length;
    srh.prev_next_header_offset = prev_next_header_offset;
    srh.next_header = bytes[offset];
    srh.hdr_ext_len = bytes[offset + 1u];
    srh.routing_type = bytes[offset + 2u];
    srh.segments_left = bytes[offset + 3u];
    srh.last_entry = bytes[offset + 4u];
    srh.flags = bytes[offset + 5u];
    srh.tag = readBe16(bytes.data() + offset + 6u);
    srh.segment_list_offset = offset + 8u;

    const std::size_t segment_count = static_cast<std::size_t>(srh.last_entry) + 1u;
    const std::size_t required = 8u + 16u * segment_count;
    if (required > length) {
        setError(result, ErrorCode::SrhSegmentListTruncated, offset,
                 "SRH Hdr Ext Len does not cover Last Entry segment list");
        return false;
    }

    if (srh.segments_left > srh.last_entry) {
        if (options.srh_mode == SrhValidationMode::AllowReducedFirstHop &&
            static_cast<unsigned>(srh.segments_left) ==
                static_cast<unsigned>(srh.last_entry) + 1u) {
            srh.reduced_first_hop = true;
        } else {
            setError(result, ErrorCode::SegmentsLeftExceedsLastEntry, offset + 3u,
                     "Segments Left exceeds Last Entry");
            return false;
        }
    }

    srh.tlv_offset = offset + required;
    srh.tlv_length = length - required;

    std::size_t position = 0;
    while (position < srh.tlv_length) {
        const std::size_t tlv_offset = srh.tlv_offset + position;
        const std::uint8_t type = bytes[tlv_offset];
        if (type == 0u) {  // Pad1: one octet, no length field.
            SrhTlvView tlv;
            tlv.type = type;
            tlv.length = 0;
            tlv.offset = tlv_offset;
            tlv.total_length = 1u;
            tlv.aligned = true;
            parsed.tlvs.push_back(tlv);
            position += 1u;
            continue;
        }

        if (position + 2u > srh.tlv_length) {
            setError(result, ErrorCode::MalformedSrhTlv, tlv_offset,
                     "SRH TLV is missing its length octet");
            return false;
        }
        const std::uint8_t tlv_length = bytes[tlv_offset + 1u];
        const std::size_t total = 2u + static_cast<std::size_t>(tlv_length);
        if (position + total > srh.tlv_length) {
            setError(result, ErrorCode::MalformedSrhTlv, tlv_offset,
                     "SRH TLV length runs past the SRH");
            return false;
        }

        const std::size_t relative = required + position;
        const bool aligned = (relative % 8u) == 0u;
        if (type == 5u && options.enforce_tlv_alignment && !aligned) {
            setError(result, ErrorCode::TlvAlignmentError, tlv_offset,
                     "SRH HMAC TLV is not 8n aligned from the start of the SRH");
            return false;
        }

        SrhTlvView tlv;
        tlv.type = type;
        tlv.length = tlv_length;
        tlv.offset = tlv_offset;
        tlv.total_length = total;
        tlv.aligned = aligned;
        parsed.tlvs.push_back(tlv);
        position += total;
    }

    parsed.has_srh = true;
    parsed.srh = srh;
    return true;
}

}  // namespace

const char* toString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "none";
        case ErrorCode::PacketTooShort:
            return "packet too short";
        case ErrorCode::BadIpv6Version:
            return "not an IPv6 packet";
        case ErrorCode::PayloadLengthTruncated:
            return "IPv6 Payload Length exceeds captured bytes";
        case ErrorCode::MalformedExtensionHeader:
            return "malformed IPv6 extension header chain";
        case ErrorCode::UnsupportedRoutingType:
            return "unsupported IPv6 routing type with non-zero Segments Left";
        case ErrorCode::SrhTooShort:
            return "SRH shorter than 8 bytes";
        case ErrorCode::SrhSegmentListTruncated:
            return "SRH segment list does not fit Hdr Ext Len";
        case ErrorCode::SegmentsLeftExceedsLastEntry:
            return "Segments Left exceeds Last Entry";
        case ErrorCode::MalformedSrhTlv:
            return "malformed SRH TLV";
        case ErrorCode::TlvAlignmentError:
            return "SRH TLV alignment error";
        case ErrorCode::DuplicateSrh:
            return "multiple SRHs in one packet";
        case ErrorCode::NotSrv6Packet:
            return "packet has no SRH";
        case ErrorCode::BadInnerPacket:
            return "inner packet is not IPv4 or IPv6";
        case ErrorCode::HopLimitExpired:
            return "Hop Limit expired";
        case ErrorCode::NoLocalSid:
            return "no local SID matched";
        case ErrorCode::NoRoute:
            return "no route";
        case ErrorCode::UnsupportedBehavior:
            return "unsupported SRv6 behavior";
        case ErrorCode::NoNextSegment:
            return "no next segment";
        case ErrorCode::EncapsulationFailed:
            return "encapsulation failed";
        case ErrorCode::InvalidBehavior:
            return "invalid behavior";
        case ErrorCode::InvalidArgument:
            return "invalid argument";
        case ErrorCode::UnexpectedSegmentsLeft:
            return "Segments Left must be zero for this behavior";
    }
    return "unknown error";
}

Packet Packet::fromBytes(const std::uint8_t* data, std::size_t length) {
    if (length == 0u) {
        return Packet();
    }
    return Packet(Bytes(data, data + length));
}

ParseResult parse(const Packet& packet, const ParseOptions& options) {
    ParseResult result;
    const Bytes& bytes = packet.bytes();

    if (bytes.size() < kIpv6HeaderLength) {
        setError(result, ErrorCode::PacketTooShort, bytes.size(), "shorter than IPv6 header");
        return result;
    }
    if ((bytes[0] >> 4) != 6u) {
        setError(result, ErrorCode::BadIpv6Version, 0, "version field is not 6");
        return result;
    }

    ParsedPacket parsed;
    parsed.payload_length = readBe16(bytes.data() + 4u);
    parsed.hop_limit = bytes[7u];
    parsed.source = Ipv6Address::fromBytes(bytes.data() + 8u);
    parsed.destination = Ipv6Address::fromBytes(bytes.data() + 24u);
    parsed.first_next_header = bytes[6u];
    parsed.packet_length = kIpv6HeaderLength + static_cast<std::size_t>(parsed.payload_length);

    if (parsed.packet_length > bytes.size()) {
        setError(result, ErrorCode::PayloadLengthTruncated, 4u,
                 "captured bytes are shorter than IPv6 Payload Length");
        return result;
    }
    if (!options.allow_trailing_bytes && parsed.packet_length != bytes.size()) {
        setError(result, ErrorCode::PayloadLengthTruncated, 4u,
                 "trailing bytes after IPv6 packet");
        return result;
    }

    std::size_t offset = kIpv6HeaderLength;
    std::size_t prev_next_header_offset = 6u;  // IPv6 header Next Header field
    std::uint8_t next_header = parsed.first_next_header;

    for (std::size_t count = 0; count < kMaxExtensionHeaders; ++count) {
        if (!isExtensionHeader(next_header)) {
            break;
        }
        if (offset + 2u > parsed.packet_length) {
            setError(result, ErrorCode::MalformedExtensionHeader, offset,
                     "extension header starts past the IPv6 payload");
            return result;
        }

        std::size_t length = 0;
        if (!extensionLength(bytes, offset, next_header, length) || length < 8u) {
            setError(result, ErrorCode::MalformedExtensionHeader, offset,
                     "invalid extension header length");
            return result;
        }
        if (offset + length > parsed.packet_length) {
            setError(result, ErrorCode::MalformedExtensionHeader, offset,
                     "extension header runs past the IPv6 payload");
            return result;
        }

        ExtHeaderView view;
        view.protocol = next_header;
        view.offset = offset;
        view.length = length;
        view.next_header = bytes[offset];
        view.prev_next_header_offset = prev_next_header_offset;

        if (next_header == kRouting) {
            if (length < 8u) {
                setError(result, ErrorCode::MalformedExtensionHeader, offset,
                         "routing header shorter than 8 bytes");
                return result;
            }
            view.routing_type = bytes[offset + 2u];
            if (view.routing_type == 4u) {
                if (parsed.has_srh) {
                    setError(result, ErrorCode::DuplicateSrh, offset,
                             "multiple SRHs are not supported");
                    return result;
                }
                view.is_srh = true;
                if (!parseSrh(bytes, offset, length, prev_next_header_offset, options, parsed,
                              result)) {
                    return result;
                }
            } else {
                const std::uint8_t routing_segments_left = bytes[offset + 3u];
                if (routing_segments_left != 0u) {
                    setError(result, ErrorCode::UnsupportedRoutingType, offset + 2u,
                             "non-SRH routing type with non-zero Segments Left");
                    return result;
                }
            }
        }

        parsed.ext_headers.push_back(view);
        prev_next_header_offset = offset;
        next_header = view.next_header;
        offset += length;
    }

    parsed.upper_layer_offset = offset;
    parsed.upper_layer_protocol = next_header;
    result.ok = true;
    result.error = ErrorCode::None;
    result.error_offset = 0;
    result.packet = std::move(parsed);
    return result;
}

std::size_t upperLayerEnd(const ParsedPacket& parsed) noexcept {
    return parsed.packet_length;
}

Ipv6Address readSegment(const Packet& packet, const SrhView& srh, std::uint8_t index) {
    if (index > srh.last_entry) {
        return Ipv6Address{};
    }
    const std::size_t offset =
        srh.segment_list_offset + 16u * static_cast<std::size_t>(index);
    if (offset + 16u > packet.size()) {
        return Ipv6Address{};
    }
    return Ipv6Address::fromBytes(packet.bytes().data() + offset);
}

bool setByte(Packet& packet, std::size_t offset, std::uint8_t value) {
    if (offset >= packet.size()) {
        return false;
    }
    packet.bytes()[offset] = value;
    return true;
}

bool setIpv6Destination(Packet& packet, const Ipv6Address& address) {
    if (packet.size() < kIpv6HeaderLength) {
        return false;
    }
    address.writeTo(packet.bytes().data() + 24u);
    return true;
}

bool setIpv6HopLimit(Packet& packet, std::uint8_t hop_limit) {
    if (packet.size() < kIpv6HeaderLength) {
        return false;
    }
    packet.bytes()[7u] = hop_limit;
    return true;
}

bool setIpv6PayloadLength(Packet& packet, std::uint16_t payload_length) {
    if (packet.size() < kIpv6HeaderLength) {
        return false;
    }
    writeBe16(packet.bytes().data() + 4u, payload_length);
    return true;
}

bool setIpv6NextHeader(Packet& packet, std::uint8_t next_header) {
    if (packet.size() < kIpv6HeaderLength) {
        return false;
    }
    packet.bytes()[6u] = next_header;
    return true;
}

std::uint8_t ipv6HopLimit(const Packet& packet) {
    if (packet.size() < kIpv6HeaderLength) {
        return 0;
    }
    return packet.bytes()[7u];
}

bool eraseRange(Packet& packet, std::size_t offset, std::size_t length) {
    Bytes& bytes = packet.bytes();
    if (bytes.size() < kIpv6HeaderLength || offset > bytes.size() ||
        length > bytes.size() - offset) {
        return false;
    }
    const std::uint16_t payload_length = readBe16(bytes.data() + 4u);
    if (offset < kIpv6HeaderLength ||
        offset + length > kIpv6HeaderLength + static_cast<std::size_t>(payload_length)) {
        return false;
    }
    const auto first = bytes.begin() + static_cast<Bytes::difference_type>(offset);
    const auto last = first + static_cast<Bytes::difference_type>(length);
    bytes.erase(first, last);
    writeBe16(bytes.data() + 4u,
              static_cast<std::uint16_t>(static_cast<std::size_t>(payload_length) - length));
    return true;
}

bool stripSrh(Packet& packet, const ParsedPacket& parsed) {
    if (!parsed.has_srh) {
        return false;
    }
    const SrhView& srh = parsed.srh;
    const std::size_t previous = srh.prev_next_header_offset;
    const std::uint8_t next_header = srh.next_header;
    if (!eraseRange(packet, srh.offset, srh.total_length)) {
        return false;
    }
    if (previous >= packet.size()) {
        return false;
    }
    packet.bytes()[previous] = next_header;
    return true;
}

bool decapsulateOuter(Packet& packet, const ParsedPacket& parsed) {
    const std::size_t start = parsed.upper_layer_offset;
    const std::size_t end = parsed.packet_length;
    if (start >= end || end > packet.size()) {
        return false;
    }
    Bytes inner(packet.bytes().begin() + static_cast<Bytes::difference_type>(start),
                packet.bytes().begin() + static_cast<Bytes::difference_type>(end));
    packet = Packet(std::move(inner));
    return true;
}

}  // namespace srv6
