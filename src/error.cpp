#include "mpgre/error.hpp"

namespace mpgre {

const char* errorString(VerifyError code) {
    switch (code) {
    case VerifyError::Ok:
        return "ok";
    case VerifyError::NullPacket:
        return "null packet buffer";
    case VerifyError::OuterIpTruncated:
        return "outer IPv4 header is truncated";
    case VerifyError::OuterIpVersionMismatch:
        return "outer IP version is not IPv4";
    case VerifyError::OuterIhlInvalid:
        return "outer IPv4 IHL is invalid (< 5)";
    case VerifyError::OuterIpLengthMismatch:
        return "outer IPv4 total length does not close over the buffer";
    case VerifyError::OuterIpChecksumBad:
        return "outer IPv4 header checksum mismatch";
    case VerifyError::OuterIpFragmented:
        return "outer IPv4 packet is fragmented";
    case VerifyError::OuterProtocolNotGre:
        return "outer IPv4 protocol is not GRE (47)";
    case VerifyError::GreTruncated:
        return "GRE header is truncated";
    case VerifyError::GreVersionMismatch:
        return "GRE version is not zero";
    case VerifyError::GreReservedBitsSet:
        return "GRE reserved/unknown flag bits are non-zero";
    case VerifyError::GreReserved1NonZero:
        return "GRE Reserved1 field must be zero";
    case VerifyError::GreProtocolUnsupported:
        return "GRE protocol type is not 0x8847 (MPLS unicast)";
    case VerifyError::GreChecksumBad:
        return "GRE RFC 1071 checksum mismatch";
    case VerifyError::GreKeyMissing:
        return "GRE Key (K flag) is required by policy";
    case VerifyError::TunnelNotAuthorized:
        return "(outer source IP, GRE key) is not in the tunnel authorization table";
    case VerifyError::ReplayDuplicate:
        return "GRE sequence number is a replay duplicate";
    case VerifyError::ReplayOutsideWindow:
        return "GRE sequence number is outside the anti-replay window";
    case VerifyError::MplsTruncated:
        return "MPLS label stack is truncated";
    case VerifyError::MplsStackMissingBottom:
        return "MPLS label stack never reaches Bottom-of-Stack (S=1)";
    case VerifyError::MplsStackTooDeep:
        return "MPLS label stack exceeds the configured maximum depth";
    case VerifyError::MplsTtlZero:
        return "MPLS label TTL is zero";
    case VerifyError::MplsReservedLabel:
        return "MPLS stack carries a reserved/special label (0..15)";
    case VerifyError::MplsLabelCrossVrf:
        return "MPLS VPN label belongs to a different VRF/tenant than the tunnel";
    case VerifyError::MplsLabelNotAuthorized:
        return "bottom MPLS VPN label is not allocated to the tunnel tenant";
    case VerifyError::InnerTruncated:
        return "decapsulated inner IP packet is truncated";
    case VerifyError::InnerIhlInvalid:
        return "inner IPv4 IHL is invalid (< 5)";
    case VerifyError::InnerVersionMismatch:
        return "inner packet version is neither IPv4 nor IPv6";
    case VerifyError::InnerLengthClosure:
        return "inner IP total/payload length does not close over remaining bytes";
    case VerifyError::InnerFragmented:
        return "inner IP packet is fragmented";
    case VerifyError::InnerNestedTunnel:
        return "inner packet carries an unauthorized nested GRE/MPLS/IP-in-IP tunnel";
    case VerifyError::InnerTenantNotFound:
        return "no tenant/VRF context is bound to the VPN label or tunnel";
    case VerifyError::InnerSourcePrefixMismatch:
        return "inner source IP is outside the tenant's authorized prefixes";
    }
    return "unknown verification error";
}

} // namespace mpgre
