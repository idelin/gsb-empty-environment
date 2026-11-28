#include "srv6/router.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace srv6 {
namespace {

constexpr std::size_t kIpv6HeaderLength = 40;
constexpr std::size_t kIpv4HeaderLength = 20;

Outcome dropWith(ErrorCode code, std::string detail) {
    Outcome outcome;
    outcome.kind = Outcome::Kind::Drop;
    outcome.error = code;
    outcome.detail = std::move(detail);
    return outcome;
}

Outcome deliverWith(std::uint8_t protocol) {
    Outcome outcome;
    outcome.kind = Outcome::Kind::Deliver;
    outcome.upper_layer_protocol = protocol;
    return outcome;
}

Outcome forwardV6(const Ipv6Address& next_hop, std::uint32_t interface_id) {
    Outcome outcome;
    outcome.kind = Outcome::Kind::Forward;
    outcome.next_hop = next_hop;
    outcome.out_interface = interface_id;
    return outcome;
}

Outcome forwardV4(const Ipv4Address& next_hop, std::uint32_t interface_id) {
    Outcome outcome;
    outcome.kind = Outcome::Kind::Forward;
    outcome.next_hop4 = next_hop;
    outcome.next_hop_is_ipv4 = true;
    outcome.out_interface = interface_id;
    return outcome;
}

Outcome timeExceeded(std::uint8_t version, std::uint8_t type, std::string detail) {
    Outcome outcome;
    outcome.kind = Outcome::Kind::Drop;
    outcome.time_exceeded = true;
    outcome.icmp_version = version;
    outcome.icmp_type = type;
    outcome.icmp_code = 0;
    outcome.error = ErrorCode::HopLimitExpired;
    outcome.detail = std::move(detail);
    return outcome;
}

bool consumeHopLimit(Packet& packet) {
    const std::uint8_t current = ipv6HopLimit(packet);
    if (current <= 1u) {
        setIpv6HopLimit(packet, 0u);
        return false;
    }
    setIpv6HopLimit(packet, static_cast<std::uint8_t>(current - 1u));
    return true;
}

bool bitAt(const Ipv6Address& address, unsigned bit_index) noexcept {
    const unsigned shift = 7u - (bit_index % 8u);
    return ((address.data[bit_index / 8u] >> shift) & 1u) != 0u;
}

void setBit(Ipv6Address& address, unsigned bit_index, bool value) noexcept {
    const unsigned shift = 7u - (bit_index % 8u);
    const std::uint8_t mask = static_cast<std::uint8_t>(1u << shift);
    if (value) {
        address.data[bit_index / 8u] =
            static_cast<std::uint8_t>(address.data[bit_index / 8u] | mask);
    } else {
        address.data[bit_index / 8u] = static_cast<std::uint8_t>(
            address.data[bit_index / 8u] & static_cast<std::uint8_t>(~mask));
    }
}

std::uint16_t readMicroSegment(const Ipv6Address& address, unsigned bit_offset) noexcept {
    std::uint16_t value = 0;
    for (unsigned i = 0; i < 16u; ++i) {
        value = static_cast<std::uint16_t>(
            (value << 1) | (bitAt(address, bit_offset + i) ? 1u : 0u));
    }
    return value;
}

Ipv6Address shiftMicroSegments(const Ipv6Address& address, unsigned locator_bits) noexcept {
    Ipv6Address shifted = address;
    for (unsigned i = locator_bits; i < 112u; ++i) {
        setBit(shifted, i, bitAt(address, i + 16u));
    }
    for (unsigned i = 112u; i < 128u; ++i) {
        setBit(shifted, i, false);
    }
    return shifted;
}

void updateIpv4HeaderChecksum(Bytes& packet) noexcept {
    if (packet.size() < kIpv4HeaderLength) {
        return;
    }
    const std::size_t header_length =
        static_cast<std::size_t>(packet[0] & 0x0Fu) * 4u;
    if (header_length < kIpv4HeaderLength || header_length > packet.size()) {
        return;
    }
    packet[10] = 0u;
    packet[11] = 0u;
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < header_length; i += 2u) {
        sum += readBe16(packet.data() + i);
    }
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    writeBe16(packet.data() + 10u,
              static_cast<std::uint16_t>(~sum & 0xFFFFu));
}

}  // namespace

void Router::addLocalAddress(const Ipv6Address& address) {
    local_addresses_.push_back(address);
}

Outcome Router::process(Packet& packet) const {
    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    const ParseResult parsed_result = parse(packet, options);
    if (!parsed_result.ok) {
        std::string detail = parsed_result.detail;
        if (!detail.empty()) {
            detail += " (offset ";
            detail += std::to_string(parsed_result.error_offset);
            detail += ")";
        }
        return dropWith(parsed_result.error, std::move(detail));
    }

    const ParsedPacket& parsed = parsed_result.packet;
    const SidEntry* entry = sids_.lookup(parsed.destination);
    if (entry != nullptr) {
        return execute(*entry, packet, parsed);
    }

    const bool transit = parsed.has_srh && parsed.srh.segments_left != 0u;
    if (!transit) {
        for (const Ipv6Address& local : local_addresses_) {
            if (local == parsed.destination) {
                return deliverWith(parsed.upper_layer_protocol);
            }
        }
    }

    if (!consumeHopLimit(packet)) {
        return timeExceeded(6u, 3u, "Hop Limit exceeded in transit");
    }
    return forwardTo(parsed.destination);
}

Outcome Router::encapsulate(Packet& inner, const Behavior& behavior) const {
    if (!behavior.isHeadend()) {
        return dropWith(ErrorCode::InvalidBehavior,
                        "encapsulate() requires H.Encaps or H.Encaps.Red");
    }
    return doEncapsulate(behavior, inner);
}

Outcome Router::execute(const SidEntry& entry, Packet& packet,
                        const ParsedPacket& parsed) const {
    switch (entry.behavior.kind) {
        case BehaviorKind::End:
        case BehaviorKind::EndX:
            return doEnd(entry.behavior, packet, parsed);
        case BehaviorKind::EndDt4:
        case BehaviorKind::EndDt6:
            return doDecapsulate(entry.behavior, packet, parsed);
        case BehaviorKind::UN:
            return doUN(entry.behavior, packet, parsed);
        case BehaviorKind::HEncaps:
        case BehaviorKind::HEncapsRed:
            return doEncapsulate(entry.behavior, packet);
    }
    return dropWith(ErrorCode::UnsupportedBehavior, "unknown behavior");
}

Outcome Router::doEnd(const Behavior& behavior, Packet& packet,
                      const ParsedPacket& parsed) const {
    if (!parsed.has_srh) {
        return deliverWith(parsed.upper_layer_protocol);
    }

    const SrhView& srh = parsed.srh;
    if (srh.segments_left == 0u) {
        if (behavior.usp) {
            const std::uint8_t next_header = srh.next_header;
            if (!stripSrh(packet, parsed)) {
                return dropWith(ErrorCode::InvalidArgument, "cannot pop SRH");
            }
            return deliverWith(next_header);
        }
        return deliverWith(parsed.upper_layer_protocol);
    }

    const std::uint8_t new_segments_left =
        static_cast<std::uint8_t>(srh.segments_left - 1u);
    const Ipv6Address next_segment = readSegment(packet, srh, new_segments_left);

    if (behavior.psp && srh.segments_left == 1u) {
        if (!setByte(packet, srh.offset + 3u, 0u) ||
            !setIpv6Destination(packet, next_segment) || !stripSrh(packet, parsed)) {
            return dropWith(ErrorCode::InvalidArgument, "cannot execute PSP");
        }
        if (!consumeHopLimit(packet)) {
            return timeExceeded(6u, 3u, "Hop Limit exceeded in transit");
        }
        return forwardAfterEnd(behavior, next_segment);
    }

    if (!setByte(packet, srh.offset + 3u, new_segments_left) ||
        !setIpv6Destination(packet, next_segment)) {
        return dropWith(ErrorCode::InvalidArgument, "cannot advance segment");
    }
    if (!consumeHopLimit(packet)) {
        return timeExceeded(6u, 3u, "Hop Limit exceeded in transit");
    }
    return forwardAfterEnd(behavior, next_segment);
}

Outcome Router::doUN(const Behavior& behavior, Packet& packet,
                     const ParsedPacket& parsed) const {
    if (behavior.locator_bits >= 128u ||
        ((128u - behavior.locator_bits) % 16u) != 0u) {
        return dropWith(ErrorCode::InvalidBehavior,
                        "uN locator_bits must leave whole 16-bit micro-segments");
    }

    const Ipv6Address current = Ipv6Address::fromBytes(packet.bytes().data() + 24u);
    const unsigned locator_bits = behavior.locator_bits;
    const std::uint16_t next_micro =
        (locator_bits + 32u <= 128u) ? readMicroSegment(current, locator_bits + 16u) : 0u;

    if (next_micro != 0u) {
        if (!setIpv6Destination(packet, shiftMicroSegments(current, locator_bits))) {
            return dropWith(ErrorCode::InvalidArgument, "cannot shift uSID carrier");
        }
    } else if (parsed.has_srh && parsed.srh.segments_left > 0u) {
        const SrhView& srh = parsed.srh;
        const std::uint8_t new_segments_left =
            static_cast<std::uint8_t>(srh.segments_left - 1u);
        const Ipv6Address container = readSegment(packet, srh, new_segments_left);
        if (!setByte(packet, srh.offset + 3u, new_segments_left) ||
            !setIpv6Destination(packet, container)) {
            return dropWith(ErrorCode::InvalidArgument, "cannot load next uSID container");
        }
        if (behavior.psp && srh.segments_left == 1u) {
            if (!stripSrh(packet, parsed)) {
                return dropWith(ErrorCode::InvalidArgument, "cannot execute uN PSP");
            }
        }
    } else {
        if (behavior.usp && parsed.has_srh) {
            const std::uint8_t next_header = parsed.srh.next_header;
            if (!stripSrh(packet, parsed)) {
                return dropWith(ErrorCode::InvalidArgument, "cannot execute uN USP");
            }
            return deliverWith(next_header);
        }
        return dropWith(ErrorCode::NoNextSegment, "uN carrier has no next micro-segment");
    }

    if (!consumeHopLimit(packet)) {
        return timeExceeded(6u, 3u, "Hop Limit exceeded in transit");
    }
    const Ipv6Address next_hop = Ipv6Address::fromBytes(packet.bytes().data() + 24u);
    return forwardTo(next_hop);
}

Outcome Router::doDecapsulate(const Behavior& behavior, Packet& packet,
                              const ParsedPacket& parsed) const {
    if (parsed.has_srh && parsed.srh.segments_left != 0u) {
        return dropWith(ErrorCode::UnexpectedSegmentsLeft,
                        "decapsulation SID requires Segments Left == 0");
    }
    if (!decapsulateOuter(packet, parsed)) {
        return dropWith(ErrorCode::BadInnerPacket, "no inner packet after outer headers");
    }

    Bytes& inner = packet.bytes();
    if (inner.empty()) {
        return dropWith(ErrorCode::BadInnerPacket, "empty inner packet");
    }

    const std::uint8_t version = static_cast<std::uint8_t>(inner[0] >> 4);
    if (behavior.kind == BehaviorKind::EndDt4) {
        if (version != 4u || inner.size() < kIpv4HeaderLength) {
            return dropWith(ErrorCode::BadInnerPacket, "inner packet is not IPv4");
        }
        if (inner[8] <= 1u) {
            inner[8] = 0u;
            return timeExceeded(4u, 11u, "inner IPv4 TTL expired");
        }
        inner[8] = static_cast<std::uint8_t>(inner[8] - 1u);
        updateIpv4HeaderChecksum(inner);

        const Ipv4Address destination = Ipv4Address::fromBytes(inner.data() + 16u);
        const Vrf* vrf = vrfs_.find(behavior.vrf);
        if (vrf == nullptr) {
            return dropWith(ErrorCode::NoRoute, "VRF is not configured");
        }
        const Ipv4Route* route = vrf->ipv4.lookup(destination.data);
        if (route == nullptr) {
            return dropWith(ErrorCode::NoRoute,
                            "no IPv4 route for " + destination.toString());
        }
        return forwardV4(route->next_hop, route->interface_id);
    }

    if (version != 6u || inner.size() < kIpv6HeaderLength) {
        return dropWith(ErrorCode::BadInnerPacket, "inner packet is not IPv6");
    }
    if (inner[7] <= 1u) {
        inner[7] = 0u;
        return timeExceeded(6u, 3u, "inner IPv6 Hop Limit expired");
    }
    inner[7] = static_cast<std::uint8_t>(inner[7] - 1u);

    const Ipv6Address destination = Ipv6Address::fromBytes(inner.data() + 24u);
    const Vrf* vrf = vrfs_.find(behavior.vrf);
    if (vrf == nullptr) {
        return dropWith(ErrorCode::NoRoute, "VRF is not configured");
    }
    const Ipv6Route* route = vrf->ipv6.lookup(destination.data);
    if (route == nullptr) {
        return dropWith(ErrorCode::NoRoute,
                        "no IPv6 route for " + destination.toString());
    }
    return forwardV6(route->next_hop, route->interface_id);
}

Outcome Router::doEncapsulate(const Behavior& behavior, Packet& packet) const {
    const Bytes& inner = packet.bytes();
    if (inner.empty()) {
        return dropWith(ErrorCode::BadInnerPacket, "empty inner packet");
    }
    const std::uint8_t version = static_cast<std::uint8_t>(inner[0] >> 4);
    std::uint8_t inner_next_header = 0;
    if (version == 4u) {
        inner_next_header = 4u;
    } else if (version == 6u) {
        inner_next_header = 41u;
    } else {
        return dropWith(ErrorCode::BadInnerPacket, "inner packet is not IPv4 or IPv6");
    }

    if (behavior.segments.empty()) {
        return dropWith(ErrorCode::InvalidArgument, "encapsulation path is empty");
    }

    const std::size_t segment_count = behavior.segments.size();
    const bool reduced = behavior.kind == BehaviorKind::HEncapsRed;
    const bool push_srh = !(reduced && segment_count == 1u);
    const std::size_t list_count = reduced ? segment_count - 1u : segment_count;
    const std::size_t srh_length = push_srh ? 8u + 16u * list_count : 0u;

    if (list_count > 127u) {
        return dropWith(ErrorCode::EncapsulationFailed,
                        "segment list does not fit in Hdr Ext Len");
    }
    const std::size_t payload_length = srh_length + inner.size();
    if (payload_length > 65535u) {
        return dropWith(ErrorCode::EncapsulationFailed,
                        "outer payload exceeds 65535 octets");
    }

    Bytes outer(kIpv6HeaderLength + srh_length + inner.size(), 0u);
    const std::uint32_t first_word =
        (6u << 28) | (static_cast<std::uint32_t>(behavior.traffic_class) << 20) |
        (behavior.flow_label & 0xFFFFFu);
    writeBe32(outer.data(), first_word);
    writeBe16(outer.data() + 4u, static_cast<std::uint16_t>(payload_length));
    outer[6] = push_srh ? 43u : inner_next_header;
    outer[7] = behavior.hop_limit;
    behavior.outer_source.writeTo(outer.data() + 8u);
    behavior.segments[0].writeTo(outer.data() + 24u);

    if (push_srh) {
        const std::size_t offset = kIpv6HeaderLength;
        outer[offset] = inner_next_header;
        outer[offset + 1u] = static_cast<std::uint8_t>(srh_length / 8u - 1u);
        outer[offset + 2u] = 4u;
        outer[offset + 3u] = static_cast<std::uint8_t>(segment_count - 1u);
        outer[offset + 4u] = static_cast<std::uint8_t>(list_count - 1u);
        outer[offset + 5u] = 0u;
        writeBe16(outer.data() + offset + 6u, behavior.tag);
        for (std::size_t i = 0; i < list_count; ++i) {
            behavior.segments[segment_count - 1u - i].writeTo(
                outer.data() + offset + 8u + 16u * i);
        }
    }

    std::copy(inner.begin(), inner.end(),
              outer.begin() + static_cast<Bytes::difference_type>(
                                  kIpv6HeaderLength + srh_length));
    packet = Packet(std::move(outer));
    return forwardTo(behavior.segments[0]);
}

Outcome Router::forwardTo(const Ipv6Address& destination) const {
    const Ipv6Route* route = global_fib_.lookup(destination.data);
    if (route != nullptr) {
        return forwardV6(route->next_hop, route->interface_id);
    }
    if (direct_forwarding_) {
        return forwardV6(destination, 0u);
    }
    return dropWith(ErrorCode::NoRoute, "no IPv6 route for " + destination.toString());
}

Outcome Router::forwardAfterEnd(const Behavior& behavior,
                                const Ipv6Address& destination) const {
    if (behavior.kind == BehaviorKind::EndX) {
        return forwardV6(behavior.nexthop, behavior.out_interface);
    }
    return forwardTo(destination);
}

}  // namespace srv6
