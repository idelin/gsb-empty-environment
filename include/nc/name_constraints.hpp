// name_constraints.hpp
//
// Zero-dependency C++17 RFC 5280 Name Constraints verification library.
//
// Parses raw DER encodings of the Name Constraints extension
// (RFC 5280 4.2.1.10) and the Subject Alternative Name extension
// (RFC 5280 4.2.1.6), accumulates permitted/excluded subtrees across a
// multi-level CA path (RFC 5280 6.1.3) and verifies leaf certificate names
// with strict, fail-closed matching semantics.
//
// Supported GeneralName forms: dNSName (2), iPAddress (7), rfc822Name (1),
// uniformResourceIdentifier (6) and directoryName (4, implicit tag [4]).

#ifndef NC_NAME_CONSTRAINTS_HPP
#define NC_NAME_CONSTRAINTS_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace nc {

// General name forms understood by this library.
enum class NameType : int {
    kDns = 0,          // GeneralName [2] dNSName (IA5String)
    kIp = 1,           // GeneralName [7] iPAddress (OCTET STRING)
    kRfc822 = 2,       // GeneralName [1] rfc822Name (IA5String)
    kUri = 3,          // GeneralName [6] uniformResourceIdentifier (IA5String)
    kDirectory = 4,    // GeneralName [4] directoryName (Name)
};

struct RdnAttribute {
    std::vector<uint8_t> oid;                       // OBJECT IDENTIFIER content
    std::string value;                              // decoded string value
    std::vector<uint8_t> raw_value;                 // raw value octets
    bool is_string = false;                         // DirectoryString family
};

struct RelativeDistinguishedName {
    std::vector<RdnAttribute> attributes;           // SET OF AttributeTypeAndValue
};

// A distinguished name stored as a sequence of relative distinguished names,
// ordered from the outermost RDN (RFC 5280 sequence order) to the innermost.
struct DistinguishedName {
    std::vector<RelativeDistinguishedName> rdns;
};

struct IpAddressValue {
    bool is_ipv6 = false;                   // false => 4 bytes, true => 16 bytes
    std::vector<uint8_t> address;           // 4 (SAN) / 16 (SAN) bytes
    std::vector<uint8_t> mask;              // empty for SAN, 4/16 for constraints
};

struct GeneralName {
    NameType type = NameType::kDns;

    // Textual, already-normalized value used by dNSName, rfc822Name and URI.
    // DNS/URI hosts and mailbox addresses are folded to lowercase ASCII.
    std::string text;

    // Set for dNSName/rfc822Name/URI constraint subtrees that carry a
    // leading dot (".example.com"), meaning sub-domains only.
    bool leading_dot = false;

    // Set for leaf dNSName SAN entries that use the leftmost-label wildcard
    // form ("*.example.com"); text then holds the wildcard base.
    bool is_wildcard = false;

    // Set for rfc822Name/URI constraints supplied in their full form (a
    // complete mailbox or URI) rather than a host/domain subtree.
    bool full_form = false;

    // Used by iPName.
    IpAddressValue ip;

    // Used by directoryName.
    DistinguishedName dn;
};

struct GeneralSubtree {
    GeneralName base;
    // RFC 5280: minimum must be absent or zero; maximum must be absent.
    int minimum = 0;
    bool has_minimum = false;
    bool has_maximum = false;
};

struct NameConstraints {
    std::vector<GeneralSubtree> permitted;
    std::vector<GeneralSubtree> excluded;
};

struct Error {
    int code = 0;                   // 0 means success; non-zero values below.
    std::string message;

    explicit operator bool() const noexcept { return code != 0; }
};

// Error codes.
constexpr int kOk = 0;
constexpr int kErrDer = 1;                // malformed / non-DER encoding
constexpr int kErrUnsupported = 2;        // unsupported name form or feature
constexpr int kErrName = 3;               // syntactically invalid name
constexpr int kErrConstraint = 4;         // name violates path constraints

// Decode the DER content octets of a Name Constraints extension. The input is
// the extension value *after* the outer OCTET STRING wrapper (i.e. the
// SEQUENCE { permittedSubtrees, excludedSubtrees } body).
//
// Fails (returns a non-zero Error) on:
//   - non-DER encodings, including BER indefinite length,
//   - non-zero minimum or any present maximum,
//   - unsupported GeneralName types or duplicated/unknown sequence fields,
//   - malformed subtree names (e.g. non-contiguous IP masks).
Error DecodeNameConstraints(const uint8_t* der, std::size_t length,
                            NameConstraints& out);

// Decode the DER content octets of a Subject Alternative Name extension
// (the SEQUENCE OF GeneralName body, after the outer OCTET STRING wrapper).
// Unsupported GeneralName tags are ignored per RFC 5280 4.2.1.6; malformed
// entries of a supported type fail the whole parse (fail-closed).
Error DecodeSubjectAltName(const uint8_t* der, std::size_t length,
                           std::vector<GeneralName>& out);

// Extract the value of the most specific (last) commonName attribute from a
// DER-encoded Name (the subject field of a certificate, i.e. SEQUENCE OF RDN
// content). Returns an empty string with no error when no CN is present.
Error ExtractCommonName(const uint8_t* der, std::size_t length,
                        std::string& out);

// Accumulated, path-wide constraint state. Build one instance per verified
// path and feed each CA certificate's Name Constraints extension in
// top-to-bottom order (trust anchor first, leaf excluded).
class ConstraintState {
public:
    // Merge one CA's Name Constraints into the running path state.
    // Excluded subtrees accumulate (union); permitted subtrees converge
    // (intersection per name type).
    Error Add(const NameConstraints& nc);

    // Verify all names carried in a leaf certificate.
    //
    //   san              - parsed SAN extension (empty when absent)
    //   subject_der/len  - DER content of the leaf subject Name
    //   subject_cn       - pre-extracted CN (may be empty); used by the
    //                      dNSName CN fallback only when the SAN has no DNS
    //                      entries and a DNS permitted/excluded subtree exists
    Error VerifyLeaf(const std::vector<GeneralName>& san,
                     const uint8_t* subject_der, std::size_t subject_len,
                     const std::string& subject_cn) const;

    // Convenience overload for callers that have no raw subject bytes.
    Error VerifyLeaf(const std::vector<GeneralName>& san,
                     const std::string& subject_cn) const;

    bool has_permitted(NameType t) const;
    bool has_excluded(NameType t) const;

private:
    // One entry per CA that defined permittedSubtrees: a name is accepted
    // only when it matches at least one subtree inside *every* group
    // (intersection across the path). Each group holds a single name type.
    std::vector<std::vector<GeneralSubtree>> permitted_groups_[5];
    std::vector<GeneralSubtree> excluded_[5];

    bool any_permitted_[5] = {false, false, false, false, false};
    bool any_excluded_[5] = {false, false, false, false, false};
};

}  // namespace nc

#endif  // NC_NAME_CONSTRAINTS_HPP
