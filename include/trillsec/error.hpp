#pragma once

#include <string>

namespace trillsec {

// Stable verification result codes.  Every rejection path in the decoder and
// the policy engine maps to one of these so embedders can branch on the
// exact security decision.
enum class TrillError : int {
  Ok = 0,

  // Outer Ethernet / link layer
  FrameTooShort,                 // buffer smaller than the minimum outer header
  OuterEtherTypeMismatch,        // EtherType after optional outer VLAN != 0x22F3
  OuterVlanTagMalformed,         // outer 802.1Q tag truncated / stacked
  UnknownIngressInterface,       // request names an unconfigured ingress interface
  SourceMacUnauthenticated,      // outer source MAC is not an authenticated peer

  // Base TRILL header (RFC 6325 section 3)
  TrillHeaderTooShort,
  BadVersion,                    // Version field != 0
  BadReservedBits,               // Reserved field != 0
  HopCountZero,                  // Hop Count == 0, frame must be dropped immediately
  ReservedNickname,              // 0x0000 or 0xFFC0..0xFFFF used illegally
  UnicastIngressEgressEqual,     // M=0 with Ingress == Egress nickname

  // RFC 7179 options area
  OptionsAreaTruncated,          // Op-Length*4 extends past the supplied frame
  OptionTlvTruncated,            // TLV header/value overruns the options area
  OptionLengthReserved,          // TLV Length units is 0 or the reserved value 31
  OptionsAlignmentViolation,     // options walk leaves non-4-byte-aligned residue
  UnsupportedCriticalHopByHop,  // CHbH set and an unknown critical HbH option present
  UnsupportedCriticalIngressToEgress, // CItE set at egress with unknown critical I2E option

  // Isolation / anti-loop policy engine
  UnicastDestMacMismatch,        // M=0 outer DA is not the ingress interface MAC
  UnicastIngressPathMismatch,    // Ingress nickname not reachable via ingress interface
  MulticastRootNotAuthorized,   // M=1 Egress nickname is not an authorized tree root
  MulticastRpfFailed,           // (Tree Root, Ingress, interface) not in RPF table

  // Inner frame / tenant isolation (RFC 6325 + RFC 7172)
  InnerHeaderTooShort,
  InnerTagMalformed,             // inner VLAN/FGL tag structure invalid
  InnerTenantNotAuthorized,     // inner label not in the Ingress nickname tenant set
  TrillNestedEncapsulation,      // inner EtherType is 0x22F3 (TRILL-in-TRILL)
};

const char* errorToString(TrillError error);

// Human readable one-line description suitable for logs / CLI output.
std::string errorDescription(TrillError error);

} // namespace trillsec
