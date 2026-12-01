// RFC 5280 Section 4.2.1.10 Name Constraints verification library.
//
// Pure C++17, no external dependencies.  The library parses the
// NameConstraints extension (permittedSubtrees / excludedSubtrees) for the
// dNSName, iPAddress, rfc822Name, uniformResourceIdentifier and
// directoryName GeneralName forms, propagates constraints along a full
// certificate chain using permitted-set intersection and excluded-set union,
// and evaluates every SubjectAlternativeName entry plus the Subject CN
// fallback against the resulting effective state.
//
// Build with: -std=c++17 -Wall -Wextra -Wconversion -Werror
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "name_constraints/der.hpp"

namespace ncv {

using Bytes = der::Bytes;

// The five GeneralName forms supported by this library.
enum class NameKind : std::uint8_t {
    Dns = 0,        // dNSName [2]
    Ip = 1,         // iPAddress [7]
    Rfc822 = 2,     // rfc822Name [1]
    Uri = 3,        // uniformResourceIdentifier [6]
    Directory = 4,  // directoryName [4]
};

const char* name_kind_string(NameKind kind);

// ---------------------------------------------------------------------------
// Distinguished Name (directoryName) model
// ---------------------------------------------------------------------------

struct X500Attribute {
    std::string oid;                    // Dotted attribute OID, e.g. "2.5.4.3"
    std::string value;                  // Decoded textual value (UTF-8)
    std::uint8_t value_tag = 0;         // Original ASN.1 value tag

    bool semantic_equal(const X500Attribute& other) const;
};

struct Rdn {
    std::vector<X500Attribute> attributes;  // SET OF AttributeTypeAndValue

    bool semantic_equal(const Rdn& other) const;
};

// An ordered RDNSequence.  DER order runs from the broadest RDN (typically C)
// to the most specific (typically CN); name-constraint subtree matching treats
// the constraint DN as an ordered prefix of the presented DN.
struct X500Name {
    std::vector<Rdn> rdns;

    bool semantic_equal(const X500Name& other) const;
    std::string to_string() const;
};

// ---------------------------------------------------------------------------
// iPAddress subtree (RFC 5280 encodes IPv4 constraints as 8 octets and IPv6
// constraints as 32 octets: address followed by contiguous netmask).
// ---------------------------------------------------------------------------

struct IpConstraint {
    std::vector<std::uint8_t> address;  // 4 (IPv4) or 16 (IPv6) bytes
    std::vector<std::uint8_t> mask;    // Same length as address
    int prefix_length = 0;             // Leading one bits of the mask
};

// One GeneralSubtree base value together with its decoded form.
struct Subtree {
    NameKind kind = NameKind::Dns;

    // Dns / Uri host / Rfc822 value exactly as decoded.  Domain comparison is
    // case-insensitive and label-boundary aware; a leading '.' is accepted
    // and treated as a domain boundary marker.
    std::string text;
    bool leading_dot = false;

    // Rfc822 only: true when text is a complete mailbox ("local@domain"),
    // which is an exact singleton constraint rather than a domain suffix.
    bool mailbox = false;

    IpConstraint ip;          // kind == NameKind::Ip
    X500Name dn;              // kind == NameKind::Directory

    std::string describe() const;
    bool semantic_equal(const Subtree& other) const;
};

// Decoded NameConstraints extension.  An empty vector means that the extension
// carries no subtree of the corresponding form (the CA imposes no restriction
// of that name type at this level).
struct NameConstraints {
    std::vector<Subtree> permitted;
    std::vector<Subtree> excluded;
    bool has_permitted_subtrees = false;
    bool has_excluded_subtrees = false;
};

// One SubjectAlternativeName entry (or a CN value fed as DNS fallback).
struct SanName {
    NameKind kind = NameKind::Dns;
    std::string text;                 // Dns / Rfc822 / Uri raw value
    Bytes ip;                         // Ip: 4 (IPv4) or 16 (IPv6) bytes
    X500Name dn;                      // Directory
};

// End-entity certificate identity relevant to name constraints.
struct LeafCertificate {
    std::optional<std::string> subject_cn;  // Decoded Subject CN
    std::vector<SanName> san;                // All SAN entries in DER order

    bool has_dns_san() const;
};

// ---------------------------------------------------------------------------
// Validation results
// ---------------------------------------------------------------------------

struct Violation {
    enum class Reason : std::uint8_t {
        Excluded,                  // Name matches an excluded subtree
        NotPermitted,              // Name matches no permitted subtree
        DenyAllType,               // Permitted intersection collapsed to empty
        InvalidWildcard,           // Unsupported/malformed wildcard syntax
        WildcardCoversExcluded,    // Wildcard namespace can hit an excluded name
        WildcardOutsidePermitted,  // Wildcard namespace is not fully permitted
        UnparseableName,           // Name form could not be interpreted
    };

    Reason reason = Reason::NotPermitted;
    NameKind kind = NameKind::Dns;
    std::string presented;
    std::string detail;
    std::string constraint;

    const char* reason_string() const;
};

struct ValidationReport {
    bool ok = true;
    std::vector<Violation> violations;

    void add(Violation violation) {
        violations.push_back(std::move(violation));
        ok = false;
    }

    std::string summary() const;
};

// Per-name-type effective state after chain propagation.
enum class PermitMode : std::uint8_t {
    Unrestricted,  // No permitted constraint has been imposed for this type
    AllowedList,   // permitted[] is the intersected allowed subtree set
    DenyAll,       // Intersection collapsed to empty: the type is forbidden
};

struct TypeState {
    PermitMode permit = PermitMode::Unrestricted;
    std::vector<Subtree> permitted;  // Valid when permit == AllowedList
    std::vector<Subtree> excluded;   // Union of every excluded subtree
};

struct EffectiveConstraints {
    std::array<TypeState, 5> types{};

    const TypeState& state(NameKind kind) const {
        return types[static_cast<std::size_t>(kind)];
    }
    TypeState& state(NameKind kind) {
        return types[static_cast<std::size_t>(kind)];
    }
};

class ConstraintParseError : public std::runtime_error {
public:
    explicit ConstraintParseError(const std::string& message)
        : std::runtime_error(message) {}
};

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

// Parse the DER encoding of the NameConstraints value (the SEQUENCE carried
// inside the extension's extnValue OCTET STRING).  Throws
// ConstraintParseError on malformed DER, non-zero minimum, present maximum or
// a non-contiguous IP mask.
NameConstraints parse_name_constraints(const Bytes& der);

// Non-throwing variant.
bool try_parse_name_constraints(const Bytes& der,
                                NameConstraints& output,
                                std::string& error);

// Extracted fields of an X.509 Certificate DER needed for name-constraint
// evaluation: Subject CN, every SAN entry and the NameConstraints extension.
struct ParsedCertificate {
    X500Name subject;
    std::optional<std::string> subject_cn;
    std::vector<SanName> san;
    bool has_name_constraints = false;
    NameConstraints name_constraints;
};

// Parse a complete DER Certificate (Certificate ::= SEQUENCE ...).
ParsedCertificate parse_certificate(const Bytes& certificate_der);

// ---------------------------------------------------------------------------
// Chain policy: propagation + leaf evaluation
// ---------------------------------------------------------------------------

// Accumulates CA NameConstraints in chain order (trust anchor / root first,
// last intermediate CA last).  For every name type each addition intersects
// permitted subtrees with the current effective set and unions excluded
// subtrees, so a subordinate CA can never relax an ancestor restriction.
class ChainPolicy {
public:
    ChainPolicy() = default;
    explicit ChainPolicy(const std::vector<NameConstraints>& ca_constraints);

    void add_ca_constraints(const NameConstraints& constraints);

    const EffectiveConstraints& effective() const noexcept { return effective_; }

    // Evaluate a leaf identity: all SAN entries plus Subject CN as DNS when
    // the leaf has no dNSName SAN.
    ValidationReport validate_leaf(const LeafCertificate& leaf) const;
    ValidationReport validate_parsed_certificate(const ParsedCertificate& cert) const;

    // Evaluate one SAN entry against the accumulated effective state.
    bool evaluate(const SanName& name, Violation* violation = nullptr) const;

    // Evaluate a Subject CN value as a DNS name (CN fallback).
    bool evaluate_cn_dns(const std::string& common_name,
                         Violation* violation = nullptr) const;

    // Propagate one CA level for a single name type (exposed for tests and
    // for embedders that build state incrementally).
    static TypeState combine_level(const TypeState& current,
                                   const NameConstraints& constraints,
                                   NameKind kind);

private:
    EffectiveConstraints effective_;
};

// End-to-end helper: certificate DERs ordered Root, Intermediate(s), Leaf.
// NameConstraints are read from every certificate except the final one
// (treated as the end-entity leaf).
ValidationReport validate_cert_chain_der(const std::vector<Bytes>& cert_ders);

// ---------------------------------------------------------------------------
// Direct matching primitives
// ---------------------------------------------------------------------------

// Lowercase ASCII and remove a single trailing root dot.
std::string normalize_domain(std::string domain);

// Label-boundary subtree test on already-normalized domains: true when
// candidate equals base or is one or more whole labels below base
// (candidate ends with "." + base).  "notexample.com" does NOT match
// "example.com".
bool dns_label_subtree_match(const std::string& candidate_normalized,
                             const std::string& base_normalized);

// Match a concrete (non-wildcard) DNS candidate against a DNS Subtree.
bool dns_matches_subtree(const std::string& candidate, const Subtree& constraint);

// Match a candidate IP (4 or 16 bytes; IPv4-mapped IPv6 is unwrapped by the
// caller-independent helper below) against an IP constraint.
bool ip_matches_constraint(const Bytes& candidate_ip, const IpConstraint& constraint);

// True when a 16-byte IPv6 address is an IPv4-mapped address (::ffff:a.b.c.d).
bool is_ipv4_mapped_ipv6(const Bytes& address16);
// Return the embedded 4-byte IPv4 address for a mapped IPv6 address.
Bytes unwrap_ipv4_mapped(const Bytes& address16);

// rfc822Name matching: complete-mailbox constraints require exact equality;
// domain constraints use case-insensitive label-boundary suffix matching on
// the mailbox domain.
bool rfc822_matches_subtree(const std::string& candidate_mailbox,
                            const Subtree& constraint);

// uniformResourceIdentifier matching: extract the authority host and apply
// the DNS label-boundary rule.
bool uri_matches_subtree(const std::string& candidate_uri,
                         const Subtree& constraint);
// Extract and normalize the DNS host of a URI; returns nullopt when the URI
// has no DNS host authority (no scheme/authority or IP-literal host).
std::optional<std::string> uri_dns_host(const std::string& uri);

// directoryName matching: constraint DN must be an ordered RDN prefix of the
// presented DN.
bool directory_matches_subtree(const X500Name& candidate, const X500Name& constraint);

// Validate a netmask: all 1 bits precede all 0 bits (contiguous CIDR mask).
// Returns the prefix length, or -1 when the mask is non-contiguous or the
// address/mask lengths are inconsistent.
int contiguous_prefix_length(const Bytes& mask, std::size_t address_length);

// ---------------------------------------------------------------------------
// Structured construction helpers (also used by tests)
// ---------------------------------------------------------------------------

Subtree make_dns_subtree(std::string domain, bool leading_dot = false);
Subtree make_rfc822_subtree(std::string value);
Subtree make_uri_subtree(std::string host);
Subtree make_ipv4_subtree(std::array<std::uint8_t, 4> address,
                          std::array<std::uint8_t, 4> mask);
Subtree make_ipv6_subtree(std::array<std::uint8_t, 16> address,
                          std::array<std::uint8_t, 16> mask);
Subtree make_directory_subtree(X500Name dn);

X500Name make_x500_name(std::initializer_list<std::pair<std::string, std::string>> attributes);

} // namespace ncv
