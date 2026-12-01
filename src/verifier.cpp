#include "mpgre/verifier.hpp"

#include "mpgre/byteio.hpp"
#include "mpgre/checksum.hpp"
#include "mpgre/protocol.hpp"

#include <cstring>
#include <string>

namespace mpgre {

namespace {

bool isTunnelProtocol(std::uint8_t protocol) {
    return protocol == kIpProtoIpInIp || protocol == kIpProtoIpv6InIp ||
           protocol == kIpProtoGre || protocol == kIpProtoMplsInIp;
}

bool isIpv6ExtensionHeader(std::uint8_t nextHeader) {
    switch (nextHeader) {
    case 0U:   // Hop-by-Hop Options
    case 43U:  // Routing
    case 44U:  // Fragment
    case 51U:  // Authentication Header
    case 60U:  // Destination Options
    case 135U: // Mobility
    case 139U: // HIP
    case 140U: // Shim6
        return true;
    default:
        return false;
    }
}

enum class ChainVerdict {
    FinalProtocol,
    TunnelFound,
    Fragmented,
    Malformed
};

// Walks the IPv6 extension-header chain starting at the IPv6 Next Header
// field (the fixed header is 40 bytes). Detects tunnel protocols hidden behind
// extension headers and non-atomic fragments. All reads are bounds checked.
ChainVerdict inspectIpv6Chain(const std::uint8_t* packet, std::size_t length,
                             std::uint8_t initialNextHeader) {
    std::uint8_t nextHeader = initialNextHeader;
    std::size_t headerOffset = 40U;

    for (int hops = 0; hops < 16; ++hops) {
        if (!isIpv6ExtensionHeader(nextHeader)) {
            return isTunnelProtocol(nextHeader) ? ChainVerdict::TunnelFound
                                                : ChainVerdict::FinalProtocol;
        }
        if (headerOffset + 2U > length) {
            return ChainVerdict::Malformed;
        }
        if (nextHeader == 44U) {
            const std::uint16_t fragmentInfo = loadBe16(packet + headerOffset + 2U);
            const std::uint16_t fragmentOffset =
                static_cast<std::uint16_t>((fragmentInfo >> 3) & 0x1FFFU);
            const bool moreFragments = (fragmentInfo & 0x0001U) != 0U;
            if (fragmentOffset != 0U || moreFragments) {
                return ChainVerdict::Fragmented;
            }
        }
        const std::uint8_t extensionNext = packet[headerOffset];
        const std::uint8_t lengthUnits = packet[headerOffset + 1U];
        const std::size_t headerLength =
            static_cast<std::size_t>(lengthUnits) * 8U + 8U;
        if (headerOffset + headerLength > length) {
            return ChainVerdict::Malformed;
        }
        nextHeader = extensionNext;
        headerOffset += headerLength;
    }
    return ChainVerdict::Malformed;
}

} // namespace

Verifier::Verifier(const Authority& authority, Policy policy)
    : authority_(authority), policy_(policy),
      replay_(policy.replayWindowSize == 0U ? 64U : policy.replayWindowSize) {
    if (policy_.maxLabelDepth == 0U) {
        policy_.maxLabelDepth = kDefaultMaxLabelDepth;
    }
}

VerificationResult Verifier::verify(const std::vector<std::uint8_t>& packet) const {
    return verify(packet.empty() ? nullptr : packet.data(), packet.size());
}

VerificationResult Verifier::verify(const std::uint8_t* packet,
                                   std::size_t length) const {
    ParsedPacket parsed;

    auto reject = [&parsed](VerifyError code, std::string message)
        -> VerificationResult {
        return VerificationResult{code, std::move(message), std::move(parsed)};
    };

    if (packet == nullptr || length == 0U) {
        return VerificationResult{VerifyError::NullPacket, "empty packet buffer",
                                  std::move(parsed)};
    }
    if (length < 20U) {
        return reject(VerifyError::OuterIpTruncated,
                      "outer IPv4 fixed header requires 20 bytes, got " +
                          std::to_string(length));
    }

    // ---- Outer IPv4 -------------------------------------------------------
    const std::uint8_t versionNibble =
        static_cast<std::uint8_t>((packet[0] >> 4) & 0x0FU);
    if (versionNibble != 4U) {
        return reject(VerifyError::OuterIpVersionMismatch,
                      "outer IP version nibble is " +
                          std::to_string(static_cast<unsigned>(versionNibble)));
    }
    const std::uint8_t ihlNibble = static_cast<std::uint8_t>(packet[0] & 0x0FU);
    if (ihlNibble < 5U) {
        return reject(VerifyError::OuterIhlInvalid,
                      "outer IPv4 IHL nibble is " +
                          std::to_string(static_cast<unsigned>(ihlNibble)));
    }
    const std::size_t ihlBytes = static_cast<std::size_t>(ihlNibble) * 4U;
    if (ihlBytes > length) {
        return reject(VerifyError::OuterIpTruncated,
                      "outer IPv4 IHL extends past end of buffer");
    }

    const std::uint16_t outerTotalLength = loadBe16(packet + 2U);
    if (static_cast<std::size_t>(outerTotalLength) < ihlBytes) {
        return reject(VerifyError::OuterIpLengthMismatch,
                       "outer IPv4 total length is smaller than IHL");
    }
    if (static_cast<std::size_t>(outerTotalLength) != length) {
        return reject(VerifyError::OuterIpLengthMismatch,
                      "outer IPv4 total length " +
                          std::to_string(static_cast<unsigned>(outerTotalLength)) +
                          " does not close over buffer length " +
                          std::to_string(length));
    }

    parsed.outerIpVersion = 4U;
    parsed.outerIhlBytes = static_cast<std::uint8_t>(ihlBytes);
    parsed.outerTotalLength = outerTotalLength;
    parsed.outerSourceIp = loadBe32(packet + 12U);
    parsed.outerDestinationIp = loadBe32(packet + 16U);
    parsed.outerProtocol = packet[9];

    if (packet[9] != kIpProtoGre) {
        return reject(VerifyError::OuterProtocolNotGre,
                      "outer IPv4 protocol is " +
                          std::to_string(static_cast<unsigned>(packet[9])) +
                          ", expected GRE (47)");
    }

    const std::uint16_t outerFragmentInfo = loadBe16(packet + 6U);
    if (policy_.rejectFragmentedOuter && (outerFragmentInfo & 0x3FFFU) != 0U) {
        return reject(VerifyError::OuterIpFragmented,
                      "fragment offset or MF flag is set on outer IPv4 packet");
    }

    if (policy_.verifyOuterIpChecksum &&
        !internetChecksumVerify(packet, ihlBytes)) {
        return reject(VerifyError::OuterIpChecksumBad,
                       "outer IPv4 header checksum verification failed");
    }

    // ---- GRE fixed header (RFC 2784/2890) --------------------------------
    const std::uint8_t* gre = packet + ihlBytes;
    const std::size_t greRegionLength = static_cast<std::size_t>(outerTotalLength) -
                                        ihlBytes;
    parsed.greOffset = ihlBytes;

    if (greRegionLength < 4U) {
        return reject(VerifyError::GreTruncated,
                      "GRE fixed header requires 4 bytes");
    }

    const std::uint16_t greFlags = loadBe16(gre);
    const std::uint16_t greProtocol = loadBe16(gre + 2U);
    parsed.greFlags = greFlags;
    parsed.greProtocol = greProtocol;

    const bool greC = (greFlags & kGreFlagChecksum) != 0U;
    const bool greK = (greFlags & kGreFlagKey) != 0U;
    const bool greS = (greFlags & kGreFlagSequence) != 0U;
    parsed.greC = greC;
    parsed.greK = greK;
    parsed.greS = greS;

    if ((greFlags & kGreVersionMask) != 0U) {
        return reject(VerifyError::GreVersionMismatch,
                      "GRE Version field is " +
                          std::to_string(static_cast<unsigned>(greFlags &
                                                             kGreVersionMask)) +
                          ", must be 0");
    }
    if ((greFlags & kGreReserved0Mask) != 0U) {
        return reject(VerifyError::GreReservedBitsSet,
                      "GRE Reserved0 9-bit field (mask 0x0FF8) is non-zero: 0x" +
                          std::to_string(static_cast<unsigned>(
                              greFlags & kGreReserved0Mask)));
    }
    if ((greFlags & kGreFlagLegacyRouting) != 0U) {
        return reject(VerifyError::GreReservedBitsSet,
                      "legacy RFC 1701 Routing (R) bit 0x4000 is set");
    }
    if ((greFlags & static_cast<std::uint16_t>(~kGreKnownFlagsMask)) != 0U) {
        return reject(VerifyError::GreReservedBitsSet,
                      "GRE flags contain unknown reserved bits: 0x" +
                          std::to_string(static_cast<unsigned>(
                              greFlags &
                              static_cast<std::uint16_t>(~kGreKnownFlagsMask))));
    }
    if (greProtocol != kGreProtocolMplsUnicast) {
        return reject(VerifyError::GreProtocolUnsupported,
                      "GRE Protocol Type is 0x" +
                          std::to_string(static_cast<unsigned>(greProtocol)) +
                          ", expected 0x8847 (MPLS unicast)");
    }

    // Optional fields are ordered: C -> Checksum(2)+Reserved1(2), K -> Key(4),
    // S -> Sequence(4).
    std::size_t greHeaderLength = 4U;
    if (greC) {
        if (greHeaderLength + 4U > greRegionLength) {
            return reject(VerifyError::GreTruncated,
                           "GRE C=1 option word (checksum + Reserved1) is truncated");
        }
        parsed.greChecksum = loadBe16(gre + greHeaderLength);
        const std::uint16_t greReserved1 =
            loadBe16(gre + greHeaderLength + 2U);
        if (greReserved1 != 0U) {
            return reject(VerifyError::GreReserved1NonZero,
                          "GRE Reserved1/Offset field is 0x" +
                              std::to_string(static_cast<unsigned>(greReserved1)));
        }
        greHeaderLength += 4U;
    }

    std::uint32_t greKey = 0;
    if (greK) {
        if (greHeaderLength + 4U > greRegionLength) {
            return reject(VerifyError::GreTruncated, "GRE Key field is truncated");
        }
        greKey = loadBe32(gre + greHeaderLength);
        parsed.greKey = greKey;
        greHeaderLength += 4U;
    }

    std::uint32_t greSequence = 0;
    if (greS) {
        if (greHeaderLength + 4U > greRegionLength) {
            return reject(VerifyError::GreTruncated,
                           "GRE Sequence Number field is truncated");
        }
        greSequence = loadBe32(gre + greHeaderLength);
        parsed.greSequence = greSequence;
        greHeaderLength += 4U;
    }
    parsed.greHeaderLength = greHeaderLength;

    // RFC 2784 checksum covers the whole GRE header (checksum field included)
    // and every payload byte up to the outer IPv4 total length.
    if (greC && !internetChecksumVerify(gre, greRegionLength)) {
        return reject(VerifyError::GreChecksumBad,
                      "RFC 1071 GRE checksum over GRE header and payload failed");
    }

    // ---- Tunnel authorization (outer source IP + GRE Key -> VRF) ----------
    const TunnelBinding* binding = nullptr;
    if (greK) {
        binding = authority_.findTunnel(parsed.outerSourceIp, greKey);
        if (binding == nullptr) {
            return reject(VerifyError::TunnelNotAuthorized,
                          "no tunnel binding for outer src " +
                              std::to_string(parsed.outerSourceIp) + " and GRE key " +
                              std::to_string(greKey));
        }
        parsed.matchedVrf = binding->vrfId;
    } else if (policy_.requireGreKey) {
        return reject(VerifyError::GreKeyMissing,
                      "GRE K=0 but policy requires an authorized Key");
    }

    // ---- MPLS label stack (RFC 3032) --------------------------------------
    const std::uint8_t* labelCursor = gre + greHeaderLength;
    std::size_t labelBytesAvailable = greRegionLength - greHeaderLength;
    std::size_t depth = 0;
    bool bottomSeen = false;
    std::uint32_t bottomLabel = 0;
    bool bottomReservedAllowed = false;

    while (true) {
        if (depth >= static_cast<std::size_t>(policy_.maxLabelDepth)) {
            return reject(VerifyError::MplsStackTooDeep,
                          "label stack depth reached " + std::to_string(depth) +
                              ", limit is " +
                              std::to_string(
                                  static_cast<unsigned>(policy_.maxLabelDepth)));
        }
        if (labelBytesAvailable < 4U) {
            if (depth == 0U) {
                return reject(VerifyError::MplsTruncated,
                              "no complete 4-byte MPLS label word");
            }
            return reject(VerifyError::MplsStackMissingBottom,
                          "label stream ended after " + std::to_string(depth) +
                              " label(s) without S=1");
        }

        const std::uint32_t labelWord = loadBe32(labelCursor);
        MplsLabel label;
        label.label = (labelWord >> 12) & kMplsLabelMask;
        label.tc = static_cast<std::uint8_t>((labelWord >> 9) & 0x00000007U);
        label.ttl = static_cast<std::uint8_t>(labelWord & 0x000000FFU);
        label.bottom = ((labelWord >> 8) & 0x00000001U) != 0U;
        label.offset = static_cast<std::size_t>(labelCursor - packet);
        parsed.labels.push_back(label);
        ++depth;
        parsed.mplsStackLength += 4U;

        if (label.ttl == 0U) {
            return reject(VerifyError::MplsTtlZero,
                          "label " + std::to_string(label.label) +
                              " at depth " + std::to_string(depth) +
                              " has TTL=0");
        }

        const bool reservedLabel = label.label <= kMplsReservedLabelMax;
        const bool trustedPeer = binding != nullptr && binding->trustedPeer;
        if (reservedLabel && policy_.rejectReservedLabels) {
            const bool trustExempts =
                trustedPeer && !policy_.rejectReservedLabelsForTrusted;
            if (!trustExempts) {
                return reject(VerifyError::MplsReservedLabel,
                              "reserved/special label " +
                                  std::to_string(label.label) +
                                  " (Router Alert=1, GACH=13, ...) at depth " +
                                  std::to_string(depth));
            }
        }

        const std::uint32_t labelOwner = authority_.labelOwner(label.label);
        if (labelOwner != kNoVrf && binding != nullptr &&
            policy_.enforceVpnLabelRegistry &&
            labelOwner != binding->vrfId) {
            return reject(VerifyError::MplsLabelCrossVrf,
                          "label " + std::to_string(label.label) +
                              " is allocated to VRF " +
                              std::to_string(labelOwner) +
                              " but the GRE tunnel is authorized for VRF " +
                              std::to_string(binding->vrfId));
        }

        labelCursor += 4;
        labelBytesAvailable -= 4U;

        if (label.bottom) {
            bottomSeen = true;
            bottomLabel = label.label;
            bottomReservedAllowed =
                reservedLabel && trustedPeer &&
                !policy_.rejectReservedLabelsForTrusted;
            break;
        }
    }

    if (!bottomSeen) {
        return reject(VerifyError::MplsStackMissingBottom,
                      "internal error: stack loop exited without S=1");
    }
    parsed.bottomVpnLabel = bottomLabel;

    const std::uint32_t bottomOwner = authority_.labelOwner(bottomLabel);
    std::uint32_t tenantVrf = kNoVrf;
    if (bottomOwner != kNoVrf) {
        tenantVrf = bottomOwner;
    } else if (binding != nullptr) {
        tenantVrf = binding->vrfId;
    }

    if (policy_.enforceVpnLabelRegistry && !bottomReservedAllowed) {
        if (bottomOwner == kNoVrf) {
            return reject(VerifyError::MplsLabelNotAuthorized,
                          "bottom label " + std::to_string(bottomLabel) +
                              " is not registered as a tenant VPN label");
        }
        if (binding != nullptr && bottomOwner != binding->vrfId) {
            return reject(VerifyError::MplsLabelCrossVrf,
                          "bottom VPN label " + std::to_string(bottomLabel) +
                              " belongs to VRF " +
                              std::to_string(bottomOwner) +
                              " while tunnel belongs to VRF " +
                              std::to_string(binding->vrfId));
        }
    }
    parsed.matchedVrf = tenantVrf;

    // ---- Decapsulated inner IP packet -------------------------------------
    const std::uint8_t* inner = labelCursor;
    const std::size_t innerLength = labelBytesAvailable;
    if (innerLength < 1U) {
        return reject(VerifyError::InnerTruncated,
                      "no inner IP byte after MPLS bottom label");
    }

    const std::uint8_t innerVersion =
        static_cast<std::uint8_t>(inner[0] >> 4);
    parsed.innerVersion = innerVersion;

    if (innerVersion == 4U) {
        if (innerLength < 20U) {
            return reject(VerifyError::InnerTruncated,
                          "inner IPv4 fixed header requires 20 bytes");
        }
        const std::uint8_t innerIhlNibble =
            static_cast<std::uint8_t>(inner[0] & 0x0FU);
        if (innerIhlNibble < 5U) {
            return reject(VerifyError::InnerIhlInvalid,
                          "inner IPv4 IHL nibble is " +
                              std::to_string(
                                  static_cast<unsigned>(innerIhlNibble)));
        }
        const std::size_t innerIhlBytes =
            static_cast<std::size_t>(innerIhlNibble) * 4U;
        if (innerIhlBytes > innerLength) {
            return reject(VerifyError::InnerTruncated,
                          "inner IPv4 IHL extends past inner packet");
        }

        const std::uint16_t innerTotalLength = loadBe16(inner + 2U);
        if (static_cast<std::size_t>(innerTotalLength) < innerIhlBytes ||
            static_cast<std::size_t>(innerTotalLength) != innerLength) {
            return reject(VerifyError::InnerLengthClosure,
                          "inner IPv4 total length " +
                              std::to_string(
                                  static_cast<unsigned>(innerTotalLength)) +
                              " does not close over " +
                              std::to_string(innerLength) + " remaining bytes");
        }
        parsed.innerTotalLength = innerTotalLength;

        const std::uint16_t innerFragmentInfo = loadBe16(inner + 6U);
        if ((innerFragmentInfo & 0x3FFFU) != 0U) {
            return reject(VerifyError::InnerFragmented,
                          "inner IPv4 packet is fragmented");
        }

        const std::uint8_t innerProtocol = inner[9];
        if (policy_.rejectNestedTunnels && isTunnelProtocol(innerProtocol)) {
            return reject(VerifyError::InnerNestedTunnel,
                          "inner IPv4 protocol " +
                              std::to_string(
                                  static_cast<unsigned>(innerProtocol)) +
                              " is an unauthorized nested tunnel");
        }

        parsed.innerSourceFamily = 4U;
        std::memcpy(parsed.innerSource.data(), inner + 12U, 4U);
        std::memcpy(parsed.innerDestination.data(), inner + 16U, 4U);

        if (policy_.verifyInnerSourcePrefix) {
            if (tenantVrf == kNoVrf ||
                authority_.findTenant(tenantVrf) == nullptr) {
                return reject(VerifyError::InnerTenantNotFound,
                              "cannot map VPN label/tunnel to a tenant VRF");
            }
            if (!authority_.sourceAllowed(tenantVrf, 4U, inner + 12U)) {
                return reject(VerifyError::InnerSourcePrefixMismatch,
                              "inner source " +
                                  std::to_string(loadBe32(inner + 12U)) +
                                  " is not in VRF " +
                                  std::to_string(tenantVrf) +
                                  "'s authorized prefixes");
            }
        }
    } else if (innerVersion == 6U) {
        if (innerLength < 40U) {
            return reject(VerifyError::InnerTruncated,
                          "inner IPv6 fixed header requires 40 bytes");
        }
        const std::uint16_t innerPayloadLength = loadBe16(inner + 4U);
        if (static_cast<std::size_t>(40U) +
                static_cast<std::size_t>(innerPayloadLength) !=
            innerLength) {
            return reject(VerifyError::InnerLengthClosure,
                          "inner IPv6 payload length " +
                              std::to_string(
                                  static_cast<unsigned>(innerPayloadLength)) +
                              " does not close over " +
                              std::to_string(innerLength) + " bytes");
        }
        parsed.innerTotalLength = static_cast<std::uint16_t>(innerLength);

        const ChainVerdict chain =
            inspectIpv6Chain(inner, innerLength, inner[6]);
        if (chain == ChainVerdict::Fragmented) {
            return reject(VerifyError::InnerFragmented,
                          "inner IPv6 extension chain carries a fragment");
        }
        if (policy_.rejectNestedTunnels &&
            (chain == ChainVerdict::TunnelFound ||
             chain == ChainVerdict::Malformed)) {
            return reject(VerifyError::InnerNestedTunnel,
                          "inner IPv6 next-header chain hides an unauthorized "
                          "nested tunnel or is malformed");
        }

        parsed.innerSourceFamily = 6U;
        std::memcpy(parsed.innerSource.data(), inner + 8U, 16U);
        std::memcpy(parsed.innerDestination.data(), inner + 24U, 16U);

        if (policy_.verifyInnerSourcePrefix) {
            if (tenantVrf == kNoVrf ||
                authority_.findTenant(tenantVrf) == nullptr) {
                return reject(VerifyError::InnerTenantNotFound,
                              "cannot map VPN label/tunnel to a tenant VRF");
            }
            if (!authority_.sourceAllowed(tenantVrf, 6U, inner + 8U)) {
                return reject(VerifyError::InnerSourcePrefixMismatch,
                              "inner IPv6 source is not in VRF " +
                                  std::to_string(tenantVrf) +
                                  "'s authorized prefixes");
            }
        }
    } else {
        return reject(VerifyError::InnerVersionMismatch,
                      "inner version nibble is " +
                          std::to_string(
                              static_cast<unsigned>(innerVersion)));
    }

    // ---- Anti-replay window (committed only after every check passed) -----
    if (policy_.enforceReplayWindow && parsed.greS) {
        const FlowKey flow{parsed.outerSourceIp, parsed.outerDestinationIp,
                           parsed.greK};
        const ReplayDecision replay =
            replay_.checkAndCommit(flow, parsed.greSequence);
        if (replay == ReplayDecision::Duplicate) {
            return reject(VerifyError::ReplayDuplicate,
                          "GRE sequence " +
                              std::to_string(parsed.greSequence) +
                              " was already accepted for this flow");
        }
        if (replay == ReplayDecision::OutsideWindow) {
            return reject(VerifyError::ReplayOutsideWindow,
                          "GRE sequence " +
                              std::to_string(parsed.greSequence) +
                              " is outside the anti-replay window");
        }
    }

    return VerificationResult{VerifyError::Ok, "packet verified",
                              std::move(parsed)};
}

void Verifier::resetReplay() {
    replay_.reset();
}

} // namespace mpgre
