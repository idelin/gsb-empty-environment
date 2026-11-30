#ifndef DNSSEC_NSEC3_HASH_HPP
#define DNSSEC_NSEC3_HASH_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "dnssec/common.hpp"
#include "dnssec/nsec3.hpp"
#include "dnssec/wire_name.hpp"

namespace dnssec {

// Compute the raw 20-byte NSEC3 hash IH(salt, x, k) from RFC 5155 section 5,
// where x is the lower-case wire encoding of qname.  Iteration counts above
// the RFC 9276 ceiling are refused before any hashing begins.
Result<Nsec3Hash> nsec3_hash(const WireName& qname,
                            std::uint16_t iterations,
                            const std::vector<std::uint8_t>& salt);

// Same computation, returned as the lower-case Base32Hex owner-label string.
Result<std::string> nsec3_hash_encoded(const WireName& qname,
                                       std::uint16_t iterations,
                                       const std::vector<std::uint8_t>& salt);

// Strict ring-coverage test.  Returns true exactly when target lies strictly
// between owner and next in the NSEC3 hash-order space, handling the wrap
// case (owner > next) and a single-owner interval (owner == next).
bool nsec3_covers(const Nsec3Hash& owner,
                  const Nsec3Hash& next,
                  const Nsec3Hash& target);

// Convenience overload using a parsed record's Next Hashed Owner Name.
bool nsec3_record_covers(const Nsec3Record& record, const Nsec3Hash& target);

}  // namespace dnssec

#endif  // DNSSEC_NSEC3_HASH_HPP
