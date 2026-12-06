#pragma once

#include "cmc_verify/common.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cmc_verify {

// A dotted OBJECT IDENTIFIER (e.g. 1.3.6.1.5.5.7.7.34). Encoding/decoding
// implements the DER/OID base-128 rules strictly.
class Oid {
 public:
  Oid() = default;
  explicit Oid(std::vector<std::uint32_t> arcs) : arcs_(std::move(arcs)) {}

  static Oid fromDotted(const std::string& dotted);
  static Result<Oid> parseContent(ByteSpan content);

  const std::vector<std::uint32_t>& arcs() const { return arcs_; }
  bool empty() const { return arcs_.empty(); }

  std::string dotted() const;
  Bytes encodeContent() const;

  bool operator==(const Oid& other) const { return arcs_ == other.arcs_; }
  bool operator!=(const Oid& other) const { return !(*this == other); }
  bool operator<(const Oid& other) const { return arcs_ < other.arcs_; }

 private:
  std::vector<std::uint32_t> arcs_;
};

// RFC 5272 / RFC 6402 CMC control and algorithm OIDs.
namespace oids {

const Oid& cmcBase();                       // 1.3.6.1.5.5.7.7
const Oid& transactionId();                // id-cmc 5   (INTEGER)
const Oid& senderNonce();                  // id-cmc 6   (OCTET STRING)
const Oid& recipientNonce();                // id-cmc 7   (OCTET STRING)
const Oid& regInfo();                       // id-cmc 18
const Oid& popLinkRandom();                 // id-cmc 22  (OCTET STRING)
const Oid& popLinkWitness();                // id-cmc 23  (v1 OCTET STRING)
const Oid& popLinkWitnessV2();               // id-cmc 33  (PopLinkWitnessV2)
const Oid& identityProofV2();               // id-cmc 34  (IdentityProofV2)

const Oid& sha256();                        // 2.16.840.1.101.3.4.2.1
const Oid& sha1();                          // 1.3.14.3.2.26
const Oid& hmacSha256();                    // 1.2.840.113549.2.9
const Oid& hmacSha1();                      // 1.2.840.113549.2.7

const Oid& idCctPkIData();                  // 1.3.6.1.5.5.7.12.2
const Oid& idCctPkIResponse();              // 1.3.6.1.5.5.7.12.3
const Oid& idSignedData();                  // 1.2.840.113549.1.7.2
const Oid& idData();                        // 1.2.840.113549.1.7.1

}  // namespace oids

}  // namespace cmc_verify
