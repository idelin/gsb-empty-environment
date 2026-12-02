#pragma once

#include <cstddef>
#include <cstdint>

#include "trillsec/result.hpp"

namespace trillsec {

// Pure frame decoder: strips the outer Ethernet header and an optional 802.1Q
// outer tag, validates the 0x22F3 EtherType, parses the 6-byte TRILL header
// and the RFC 7179 options area, then decodes the inner Ethernet label
// (12-bit VLAN or RFC 7172 double-0x893B FGL) and detects nested TRILL.
//
// This layer only enforces frame-intrinsic protocol rules; trust/policy checks
// (adjacency, RPF, tenant authorization, node capability role) live in
// VerificationEngine.  Never throws on malformed input.
VerifyResult decodeFrame(const uint8_t* frame, size_t length);

VerifyResult decodeFrame(const std::vector<uint8_t>& frame);

} // namespace trillsec
