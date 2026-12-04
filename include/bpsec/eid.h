#pragma once

#include "bpsec/cbor.h"

#include <cstdint>
#include <string>

namespace bpsec {

// BPv7 endpoint identifier (RFC 9171 section 4.2.5): [scheme-id, ssp].
// Scheme 1 is "dtn" with a text SSP; scheme 2 is "ipn" with [node, service].
struct EID {
  std::uint64_t scheme = 0;
  std::string dtnSsp;
  std::uint64_t ipnNode = 0;
  std::uint64_t ipnService = 0;

  static EID ipn(std::uint64_t node, std::uint64_t service);
  static EID dtn(std::string schemeSpecificPart);
  static EID none();

  bool isIpn() const { return scheme == 2; }
  bool isDtn() const { return scheme == 1; }

  std::string toString() const;

  Bytes encodeCbor() const;
  static EID decode(const CborValue& value);

  bool operator==(const EID& other) const;
  bool operator!=(const EID& other) const { return !(*this == other); }
};

}  // namespace bpsec
