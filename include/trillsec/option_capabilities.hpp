#pragma once

#include <cstdint>
#include <string>
#include <set>

#include "trillsec/error.hpp"
#include "trillsec/types.hpp"

namespace trillsec {

// Capabilities of the local RBridge for RFC 7179 critical extensions.
//
// `supportedHbhCriticalTypes` lists 8-bit TLV Type codes this node fully
// understands for critical hop-by-hop options (enforced at every transit and
// egress node when CHbHS is set).  `supportedIteCriticalTypes` lists critical
// ingress-to-egress TLV types understood at this node when it is the egress
// RBridge (enforced when CItES is set).  The flag masks use the same 32-bit
// wire bit layout as DecodedFrame::flagsWord and cover the CHbH (bits 3..7)
// and CItE (bits 21..26) extended flag ranges.  Defaults are strict: no
// critical extension is supported.
struct OptionCapabilities {
  std::set<uint8_t> supportedHbhCriticalTypes;
  std::set<uint8_t> supportedIteCriticalTypes;
  uint32_t supportedChbhFlagMask = 0;
  uint32_t supportedCiteFlagMask = 0;

  void supportHbhType(uint8_t type) { supportedHbhCriticalTypes.insert(type); }
  void supportIteType(uint8_t type) { supportedIteCriticalTypes.insert(type); }

  void supportChbhFlagBit(unsigned wireBit) {
    if (wireBit <= 31U) {
      supportedChbhFlagMask |= static_cast<uint32_t>(1U) << (31U - wireBit);
    }
  }
  void supportCiteFlagBit(unsigned wireBit) {
    if (wireBit <= 31U) {
      supportedCiteFlagMask |= static_cast<uint32_t>(1U) << (31U - wireBit);
    }
  }
};

// Applies the RFC 7179 critical-option acceptance rules to a decoded frame.
// Returns Ok when every critical extension present is supported by this node
// under its processing role.  `nodeIsEgress` must be true when the local
// RBridge is the frame's egress (unicast Egress Nickname == local nickname);
// CHbH checks apply regardless of role, CItE checks apply only at egress.
inline TrillError evaluateCriticalOptions(const DecodedFrame& frame, bool nodeIsEgress,
                                         const OptionCapabilities& caps,
                                         std::string& reason) {
  if (frame.chbhSummary) {
    const uint32_t chbhFlagsPresent = frame.flagsWord & kFlagChbhRangeMask;
    if ((chbhFlagsPresent & ~caps.supportedChbhFlagMask) != 0U) {
      reason = "unsupported critical hop-by-hop extended flag bit in CHbH range";
      return TrillError::UnsupportedCriticalHopByHop;
    }
    for (const OptionTlv& option : frame.options) {
      if (!option.ingressToEgress && option.critical &&
          caps.supportedHbhCriticalTypes.find(option.type) ==
              caps.supportedHbhCriticalTypes.end()) {
        reason = "unsupported critical hop-by-hop TLV type 0x" +
                 formatHexByte(option.type);
        return TrillError::UnsupportedCriticalHopByHop;
      }
    }
  }

  if (nodeIsEgress && frame.citeSummary) {
    const uint32_t citeFlagsPresent = frame.flagsWord & kFlagCiteRangeMask;
    if ((citeFlagsPresent & ~caps.supportedCiteFlagMask) != 0U) {
      reason = "unsupported critical ingress-to-egress extended flag bit in CItE range";
      return TrillError::UnsupportedCriticalIngressToEgress;
    }
    for (const OptionTlv& option : frame.options) {
      if (option.ingressToEgress && option.critical &&
          caps.supportedIteCriticalTypes.find(option.type) ==
              caps.supportedIteCriticalTypes.end()) {
        reason = "unsupported critical ingress-to-egress TLV type 0x" +
                 formatHexByte(option.type);
        return TrillError::UnsupportedCriticalIngressToEgress;
      }
    }
  }

  reason.clear();
  return TrillError::Ok;
}

} // namespace trillsec
