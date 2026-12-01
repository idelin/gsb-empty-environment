#ifndef MPGRE_PROTOCOL_HPP
#define MPGRE_PROTOCOL_HPP

#include <cstdint>

// Wire constants for the outer IPv4 / GRE (RFC 2784 + RFC 2890) / MPLS
// (RFC 3032) parse path. All GRE flag masks operate on the big-endian
// 16-bit flags word read with loadBe16().
namespace mpgre {

constexpr std::uint16_t kGreFlagChecksum = 0x8000U; // C, wire bit 0
constexpr std::uint16_t kGreFlagLegacyRouting = 0x4000U; // RFC 1701 R bit
constexpr std::uint16_t kGreFlagKey = 0x2000U; // K, wire bit 2
constexpr std::uint16_t kGreFlagSequence = 0x1000U; // S, wire bit 3

// Reserved0 is the 9-bit field at wire bits 4..12 (value mask 0x0FF8).
constexpr std::uint16_t kGreReserved0Mask = 0x0FF8U;
constexpr std::uint16_t kGreVersionMask = 0x0007U;

// Every bit outside C/K/S/Version is reserved under RFC 2784/2890.
constexpr std::uint16_t kGreKnownFlagsMask =
    static_cast<std::uint16_t>(kGreFlagChecksum | kGreFlagKey |
                                kGreFlagSequence | kGreVersionMask); // 0xB007

constexpr std::uint16_t kGreProtocolMplsUnicast = 0x8847U;

constexpr std::uint8_t kIpProtoIpInIp = 4U;       // RFC 2003
constexpr std::uint8_t kIpProtoIpv6InIp = 41U;    // RFC 2473
constexpr std::uint8_t kIpProtoGre = 47U;         // RFC 2784
constexpr std::uint8_t kIpProtoMplsInIp = 137U;   // RFC 4023

constexpr std::uint32_t kMplsLabelMask = 0x000FFFFFU; // 20-bit Label
constexpr std::uint32_t kMplsReservedLabelMax = 15U;  // RFC 3032 reserved range
constexpr std::uint8_t kDefaultMaxLabelDepth = 8U;

// Sentinel used when no VRF/tenant is associated with a label.
constexpr std::uint32_t kNoVrf = 0xFFFFFFFFU;

} // namespace mpgre

#endif // MPGRE_PROTOCOL_HPP
