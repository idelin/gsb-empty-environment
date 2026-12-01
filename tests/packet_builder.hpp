#ifndef MPGRE_TEST_PACKET_BUILDER_HPP
#define MPGRE_TEST_PACKET_BUILDER_HPP

#include "mpgre/byteio.hpp"
#include "mpgre/checksum.hpp"
#include "mpgre/protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Test-only deterministic packet generator for MPLS-over-GRE frames.
// Every length/checksum is derived from the final bytes so "compliant"
// packets genuinely satisfy the RFC checks; negative tests flip knobs.
namespace mpgre_test {

inline std::uint32_t ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                          std::uint8_t d) {
    return (static_cast<std::uint32_t>(a) << 24) |
           (static_cast<std::uint32_t>(b) << 16) |
           (static_cast<std::uint32_t>(c) << 8) |
           static_cast<std::uint32_t>(d);
}

inline void appendBe16(std::vector<std::uint8_t>& buffer, std::uint16_t value) {
    buffer.push_back(static_cast<std::uint8_t>(value >> 8));
    buffer.push_back(static_cast<std::uint8_t>(value & 0x00FFU));
}

inline void appendBe32(std::vector<std::uint8_t>& buffer, std::uint32_t value) {
    buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    buffer.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

struct LabelSpec {
    std::uint32_t label = 1001U;
    std::uint8_t tc = 0U;
    std::uint8_t ttl = 64U;
    bool bottom = true;
};

struct InnerSpec {
    std::uint8_t version = 4U; // 4 or 6

    std::uint32_t sourceV4 = ipv4(10, 0, 0, 7);
    std::uint32_t destinationV4 = ipv4(10, 0, 0, 9);
    std::uint8_t protocolV4 = 17U; // UDP
    std::vector<std::uint8_t> payloadV4 = {0xDEU, 0xADU, 0xBEU, 0xEFU};
    std::uint16_t totalLengthOverrideV4 = 0U; // 0 => IHL + payload
    std::uint8_t ihlNibble = 5U;
    bool badHeaderChecksumV4 = false;
    std::uint16_t fragmentFlagsOffsetV4 = 0U;

    std::array<std::uint8_t, 16> sourceV6{{0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0,
                                           0, 0, 0, 0, 0, 0, 0, 0x01U}};
    std::array<std::uint8_t, 16> destinationV6{{0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0,
                                                0, 0, 0, 0, 0, 0, 0, 0x02U}};
    std::uint8_t nextHeaderV6 = 17U;
    std::vector<std::uint8_t> payloadV6 = {0x01U, 0x02U, 0x03U, 0x04U};
    std::uint16_t payloadLengthOverrideV6 = 0U; // 0 => payload size
};

struct GreSpec {
    bool cPresent = true;
    bool kPresent = true;
    bool sPresent = true;
    std::uint16_t extraFlags = 0U; // raw bits OR-ed into the flags word
    std::uint8_t version = 0U;
    std::uint16_t protocol = mpgre::kGreProtocolMplsUnicast;
    std::uint16_t reserved1 = 0U;
    bool corruptChecksum = false;
    std::uint32_t key = 0x11223344U;
    std::uint32_t sequence = 1U;
};

struct OuterSpec {
    std::uint32_t source = ipv4(198, 51, 100, 1);
    std::uint32_t destination = ipv4(10, 0, 0, 1);
    std::uint8_t protocol = mpgre::kIpProtoGre;
    bool badHeaderChecksum = false;
    std::uint16_t fragmentFlagsOffset = 0U;
    std::uint8_t versionIhl = 0x45U;
    std::uint16_t identification = 0x4242U;
};

struct PacketSpec {
    OuterSpec outer;
    GreSpec gre;
    std::vector<LabelSpec> labels = {LabelSpec{1001U, 0U, 64U, true}};
    bool includeInner = true;
    InnerSpec inner;

    // When non-empty, used verbatim as the bytes after the MPLS stack
    // (lets tests craft exotic inner / extension-chain packets).
    std::vector<std::uint8_t> rawInner;

    // Removes N trailing bytes after assembly and rewrites the outer IPv4
    // total length (GRE checksum is intentionally not recomputed).
    std::size_t cutTailBytes = 0U;
};

struct PacketLayout {
    std::size_t outerIpOffset = 0;
    std::size_t greOffset = 0;
    std::size_t greHeaderLength = 0;
    std::size_t mplsOffset = 0;
    std::size_t mplsLength = 0;
    std::size_t innerOffset = 0;
    std::size_t innerLength = 0;
};

inline std::vector<std::uint8_t> buildInnerV4(const InnerSpec& spec) {
    const std::size_t ihlBytes = static_cast<std::size_t>(spec.ihlNibble) * 4U;
    const std::uint16_t totalLength =
        spec.totalLengthOverrideV4 != 0U
            ? spec.totalLengthOverrideV4
            : static_cast<std::uint16_t>(ihlBytes + spec.payloadV4.size());

    std::vector<std::uint8_t> packet(ihlBytes, 0U);
    packet[0] = static_cast<std::uint8_t>((4U << 4) | (spec.ihlNibble & 0x0FU));
    mpgre::storeBe16(packet.data() + 2U, totalLength);
    mpgre::storeBe16(packet.data() + 4U, 0x1234U);
    mpgre::storeBe16(packet.data() + 6U, spec.fragmentFlagsOffsetV4);
    packet[8] = 64U;
    packet[9] = spec.protocolV4;
    mpgre::storeBe32(packet.data() + 12U, spec.sourceV4);
    mpgre::storeBe32(packet.data() + 16U, spec.destinationV4);
    packet.insert(packet.end(), spec.payloadV4.begin(), spec.payloadV4.end());

    if (spec.badHeaderChecksumV4) {
        mpgre::storeBe16(packet.data() + 10U, 0xFFFFU);
    } else {
        mpgre::storeBe16(packet.data() + 10U,
                         mpgre::internetChecksum(packet.data(), ihlBytes));
    }
    return packet;
}

inline std::vector<std::uint8_t> buildInnerV6(const InnerSpec& spec) {
    const std::uint16_t payloadLength =
        spec.payloadLengthOverrideV6 != 0U
            ? spec.payloadLengthOverrideV6
            : static_cast<std::uint16_t>(spec.payloadV6.size());

    std::vector<std::uint8_t> packet(40U, 0U);
    packet[0] = 0x60U; // version 6, traffic class 0
    mpgre::storeBe16(packet.data() + 4U, payloadLength);
    packet[6] = spec.nextHeaderV6;
    packet[7] = 64U; // hop limit
    for (std::size_t i = 0; i < 16U; ++i) {
        packet[8U + i] = spec.sourceV6[i];
        packet[24U + i] = spec.destinationV6[i];
    }
    packet.insert(packet.end(), spec.payloadV6.begin(), spec.payloadV6.end());
    return packet;
}

inline std::vector<std::uint8_t> buildPacket(const PacketSpec& spec,
                                             PacketLayout* layout = nullptr) {
    std::vector<std::uint8_t> inner =
        spec.rawInner.empty()
            ? (spec.inner.version == 6U ? buildInnerV6(spec.inner)
                                        : buildInnerV4(spec.inner))
            : spec.rawInner;

    std::vector<std::uint8_t> mpls;
    for (const LabelSpec& label : spec.labels) {
        const std::uint32_t word =
            ((label.label & mpgre::kMplsLabelMask) << 12) |
            (static_cast<std::uint32_t>(label.tc & 0x07U) << 9) |
            (static_cast<std::uint32_t>(label.bottom ? 1U : 0U) << 8) |
            static_cast<std::uint32_t>(label.ttl & 0xFFU);
        appendBe32(mpls, word);
    }

    std::vector<std::uint8_t> gre;
    std::uint16_t flags = 0U;
    if (spec.gre.cPresent) {
        flags |= mpgre::kGreFlagChecksum;
    }
    if (spec.gre.kPresent) {
        flags |= mpgre::kGreFlagKey;
    }
    if (spec.gre.sPresent) {
        flags |= mpgre::kGreFlagSequence;
    }
    flags |= static_cast<std::uint16_t>(spec.gre.extraFlags);
    flags |= static_cast<std::uint16_t>(spec.gre.version &
                                         mpgre::kGreVersionMask);
    appendBe16(gre, flags);
    appendBe16(gre, spec.gre.protocol);

    const std::size_t checksumOffset = gre.size();
    if (spec.gre.cPresent) {
        appendBe16(gre, 0U); // checksum placeholder, zero for computation
        appendBe16(gre, spec.gre.reserved1);
    }
    if (spec.gre.kPresent) {
        appendBe32(gre, spec.gre.key);
    }
    if (spec.gre.sPresent) {
        appendBe32(gre, spec.gre.sequence);
    }
    const std::size_t greHeaderLength = gre.size();

    const std::size_t mplsOffsetInGre = gre.size();
    gre.insert(gre.end(), mpls.begin(), mpls.end());
    const std::size_t innerOffsetInGre = gre.size();
    if (spec.includeInner) {
        gre.insert(gre.end(), inner.begin(), inner.end());
    }

    if (spec.gre.cPresent) {
        std::uint16_t checksum =
            mpgre::internetChecksum(gre.data(), gre.size());
        if (spec.gre.corruptChecksum) {
            checksum = static_cast<std::uint16_t>(checksum ^ 0xFFFFU);
        }
        mpgre::storeBe16(gre.data() + checksumOffset, checksum);
    }

    std::vector<std::uint8_t> packet(20U, 0U);
    packet[0] = spec.outer.versionIhl;
    mpgre::storeBe16(packet.data() + 2U,
                     static_cast<std::uint16_t>(20U + gre.size()));
    mpgre::storeBe16(packet.data() + 4U, spec.outer.identification);
    mpgre::storeBe16(packet.data() + 6U, spec.outer.fragmentFlagsOffset);
    packet[8] = 64U;
    packet[9] = spec.outer.protocol;
    mpgre::storeBe32(packet.data() + 12U, spec.outer.source);
    mpgre::storeBe32(packet.data() + 16U, spec.outer.destination);
    packet.insert(packet.end(), gre.begin(), gre.end());

    if (spec.outer.badHeaderChecksum) {
        mpgre::storeBe16(packet.data() + 10U, 0xDEADU);
    } else {
        mpgre::storeBe16(packet.data() + 10U,
                         mpgre::internetChecksum(packet.data(), 20U));
    }

    if (spec.cutTailBytes > 0U && spec.cutTailBytes <= packet.size()) {
        packet.resize(packet.size() - spec.cutTailBytes);
        mpgre::storeBe16(packet.data() + 2U,
                         static_cast<std::uint16_t>(packet.size()));
        // The total-length field is covered by the outer IPv4 header
        // checksum, so recompute it after the length rewrite.
        mpgre::storeBe16(packet.data() + 10U, 0U);
        mpgre::storeBe16(packet.data() + 10U,
                         mpgre::internetChecksum(packet.data(), 20U));
    }

    if (layout != nullptr) {
        layout->outerIpOffset = 0;
        layout->greOffset = 20U;
        layout->greHeaderLength = greHeaderLength;
        layout->mplsOffset = 20U + mplsOffsetInGre;
        layout->mplsLength = mpls.size();
        layout->innerOffset = 20U + innerOffsetInGre;
        layout->innerLength = spec.includeInner ? inner.size() : 0U;
    }
    return packet;
}

// Builds a standalone IPv6 packet with an optional concatenated extension
// chain. extensionChain bytes are well-formed headers whose first byte is the
// next-header value; firstExtensionType is the IPv6 Next Header value.
inline std::vector<std::uint8_t> buildIpv6WithExtensions(
    std::uint8_t firstExtensionType,
    const std::vector<std::uint8_t>& extensionChain,
    const std::vector<std::uint8_t>& trailingPayload,
    const std::array<std::uint8_t, 16>& source,
    const std::array<std::uint8_t, 16>& destination) {
    std::vector<std::uint8_t> packet(40U, 0U);
    packet[0] = 0x60U;
    mpgre::storeBe16(packet.data() + 4U,
                     static_cast<std::uint16_t>(extensionChain.size() +
                                                trailingPayload.size()));
    packet[6] = firstExtensionType;
    packet[7] = 64U;
    for (std::size_t i = 0; i < 16U; ++i) {
        packet[8U + i] = source[i];
        packet[24U + i] = destination[i];
    }
    packet.insert(packet.end(), extensionChain.begin(), extensionChain.end());
    packet.insert(packet.end(), trailingPayload.begin(), trailingPayload.end());
    return packet;
}

} // namespace mpgre_test

#endif // MPGRE_TEST_PACKET_BUILDER_HPP
