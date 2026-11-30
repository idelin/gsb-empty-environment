#ifndef DNSSEC_VERIFY_HPP
#define DNSSEC_VERIFY_HPP

#include <cstdint>
#include <vector>

#include "dnssec/common.hpp"
#include "dnssec/nsec3.hpp"
#include "dnssec/wire_name.hpp"

namespace dnssec {

// High-level outcome of a negative-proof verification.
enum class ProofStatus {
    // A valid, signed proof establishes the requested negative conclusion.
    kSecure,
    // An Opt-Out NSEC3 proves the name sits under an unsigned delegation;
    // the resolver must treat the zone as insecure rather than bogus.
    kInsecureDelegation,
    // The supplied records cannot establish the proof (forgery or omission).
    kBogus
};

// Fine-grained classification returned alongside ProofStatus.
enum class ProofKind {
    kNone,
    kNxdomain,
    kNodata,
    kNodataEmptyNonTerminal,
    kNodataWildcard,
    kWildcardExpansion,
    kUnsignedDelegation
};

struct ProofResult {
    ProofStatus status = ProofStatus::kBogus;
    ProofKind kind = ProofKind::kNone;
    ErrorCode error = ErrorCode::kNoProof;

    bool secure() const noexcept { return status == ProofStatus::kSecure; }
    bool insecure() const noexcept {
        return status == ProofStatus::kInsecureDelegation;
    }
};

// Every NSEC3 record that participates in a proof must share hash
// algorithm, iterations and salt (they originate from one zone).  Mismatched
// parameters cannot describe a coherent name space and are rejected.
Result<std::vector<std::uint8_t>> validate_nsec3_parameters(
    const std::vector<Nsec3Record>& records);

// RFC 5155 section 8.4 / appendix B.1: prove QNAME does not exist.  Requires
// (1) an NSEC3 whose owner is the hash of the closest encloser,
// (2) an NSEC3 covering the next closer name, and
// (3) an NSEC3 covering "*.<closest encloser>".
ProofResult verify_nxdomain(const std::vector<Nsec3Record>& records,
                            const WireName& qname);

// RFC 5155 section 8.5: prove QNAME exists but QTYPE does not.  Handles the
// exact-match case (including empty non-terminals) and the wildcard NODATA
// case, plus Opt-Out unsigned delegations.
ProofResult verify_nodata(const std::vector<Nsec3Record>& records,
                          const WireName& qname,
                          std::uint16_t qtype);

// RFC 5155 section 8.3: an Opt-Out NSEC3 covering QNAME proves the name is
// beneath an unsigned (insecure) delegation.
ProofResult verify_unsigned_delegation(
    const std::vector<Nsec3Record>& records,
    const WireName& qname);

// RFC 5155 section 8.6 / appendix B.3: a positive answer was synthesized from
// a wildcard.  The closest encloser must exist, the next closer name must be
// covered, and the wildcard itself must exist.
ProofResult verify_wildcard_expansion(
    const std::vector<Nsec3Record>& records,
    const WireName& qname);

}  // namespace dnssec

#endif  // DNSSEC_VERIFY_HPP
