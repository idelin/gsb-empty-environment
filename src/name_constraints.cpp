#include "name_constraints/name_constraints.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

namespace ncv {

namespace {

constexpr std::uint8_t TAG_SEQUENCE = 0x30;
constexpr std::uint8_t TAG_SET = 0x31;
constexpr std::uint8_t TAG_INTEGER = 0x02;
constexpr std::uint8_t TAG_OID = 0x06;
constexpr std::uint8_t TAG_OCTET_STRING = 0x04;
constexpr std::uint8_t TAG_BOOLEAN = 0x01;
constexpr std::uint8_t TAG_UTF8_STRING = 0x0C;
constexpr std::uint8_t TAG_PRINTABLE_STRING = 0x13;
constexpr std::uint8_t TAG_IA5_STRING = 0x16;
constexpr std::uint8_t TAG_T61_STRING = 0x14;
constexpr std::uint8_t TAG_BMP_STRING = 0x1E;
constexpr std::uint8_t TAG_UNIVERSAL_STRING = 0x1C;

constexpr std::uint8_t CTX_RFC822 = 0x81;
constexpr std::uint8_t CTX_DNS = 0x82;
constexpr std::uint8_t CTX_DIRECTORY = 0xA4;
constexpr std::uint8_t CTX_URI = 0x86;
constexpr std::uint8_t CTX_IP = 0x87;
constexpr std::uint8_t CTX_PERMITTED = 0xA0;
constexpr std::uint8_t CTX_EXCLUDED = 0xA1;
constexpr std::uint8_t CTX_MINIMUM = 0x80;
constexpr std::uint8_t CTX_MAXIMUM = 0x81;
constexpr std::uint8_t CTX_EXTENSIONS = 0xA3;

const char* const OID_NAME_CONSTRAINTS = "2.5.29.30";
const char* const OID_SUBJECT_ALT_NAME = "2.5.29.17";
const char* const OID_COMMON_NAME = "2.5.4.3";

std::string hex_tag(std::uint8_t tag) {
    return der::hex_byte(tag);
}

void append_utf8(std::string& output, std::uint32_t codepoint) {
    if (codepoint <= 0x7FU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFU) {
        output.push_back(static_cast<char>(0xC0U | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        output.push_back(static_cast<char>(0xE0U | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0x10FFFFU) {
        output.push_back(static_cast<char>(0xF0U | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        throw ConstraintParseError("DN string: Unicode codepoint out of range");
    }
}

std::string decode_bmp_string(const std::uint8_t* data, std::size_t length) {
    if (length % 2U != 0) {
        throw ConstraintParseError("DN BMPString: odd length");
    }
    std::string result;
    for (std::size_t i = 0; i + 1 < length; i += 2) {
        std::uint32_t unit = (static_cast<std::uint32_t>(data[i]) << 8) |
                             static_cast<std::uint32_t>(data[i + 1]);
        if (unit >= 0xD800U && unit <= 0xDBFFU) {
            if (i + 3 >= length) {
                throw ConstraintParseError("DN BMPString: truncated surrogate pair");
            }
            std::uint32_t low = (static_cast<std::uint32_t>(data[i + 2]) << 8) |
                                static_cast<std::uint32_t>(data[i + 3]);
            if (low < 0xDC00U || low > 0xDFFFU) {
                throw ConstraintParseError("DN BMPString: invalid low surrogate");
            }
            std::uint32_t codepoint = 0x10000U + ((unit - 0xD800U) << 10) +
                                      (low - 0xDC00U);
            append_utf8(result, codepoint);
            i += 2;
        } else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
            throw ConstraintParseError("DN BMPString: unexpected low surrogate");
        } else {
            append_utf8(result, unit);
        }
    }
    return result;
}

std::string decode_universal_string(const std::uint8_t* data, std::size_t length) {
    if (length % 4U != 0) {
        throw ConstraintParseError("DN UniversalString: length not multiple of 4");
    }
    std::string result;
    for (std::size_t i = 0; i + 3 < length; i += 4) {
        std::uint32_t codepoint =
            (static_cast<std::uint32_t>(data[i]) << 24) |
            (static_cast<std::uint32_t>(data[i + 1]) << 16) |
            (static_cast<std::uint32_t>(data[i + 2]) << 8) |
            static_cast<std::uint32_t>(data[i + 3]);
        append_utf8(result, codepoint);
    }
    return result;
}

std::string decode_attribute_value(std::uint8_t tag,
                                    const std::uint8_t* data,
                                    std::size_t length) {
    switch (tag) {
        case TAG_UTF8_STRING:
        case TAG_PRINTABLE_STRING:
        case TAG_IA5_STRING:
        case TAG_T61_STRING:
            return der::bytes_to_string(data, length);
        case TAG_BMP_STRING:
            return decode_bmp_string(data, length);
        case TAG_UNIVERSAL_STRING:
            return decode_universal_string(data, length);
        default:
            // Unknown value encoding: preserve raw bytes so comparison still
            // works for identical encodings instead of rejecting the cert.
            return der::bytes_to_string(data, length);
    }
}

X500Name parse_rdn_sequence(der::Reader& reader) {
    X500Name name;
    while (!reader.eof()) {
        der::Tlv rdn_tlv = reader.expect_tag(TAG_SET);
        der::Reader rdn_reader(rdn_tlv.content, rdn_tlv.length);
        Rdn rdn;
        while (!rdn_reader.eof()) {
            der::Tlv atv_tlv = rdn_reader.expect_tag(TAG_SEQUENCE);
            der::Reader atv_reader(atv_tlv.content, atv_tlv.length);
            der::Tlv oid_tlv = atv_reader.expect_tag(TAG_OID);
            X500Attribute attribute;
            attribute.oid = der::decode_oid(oid_tlv.content, oid_tlv.length);
            der::Tlv value_tlv = atv_reader.read_tlv();
            attribute.value_tag = value_tlv.tag;
            attribute.value = decode_attribute_value(
                value_tlv.tag, value_tlv.content, value_tlv.length);
            if (!atv_reader.eof()) {
                throw ConstraintParseError("directoryName: trailing bytes in AttributeTypeAndValue");
            }
            rdn.attributes.push_back(std::move(attribute));
        }
        name.rdns.push_back(std::move(rdn));
    }
    return name;
}

std::int64_t decode_integer_content(const std::uint8_t* data, std::size_t length) {
    if (length == 0) {
        throw ConstraintParseError("INTEGER: empty content");
    }
    if (length > 8U) {
        throw ConstraintParseError("INTEGER: value too large for constraint field");
    }
    std::uint64_t magnitude = 0;
    for (std::size_t i = 0; i < length; ++i) {
        magnitude = (magnitude << 8) | static_cast<std::uint64_t>(data[i]);
    }
    if ((data[0] & 0x80U) != 0) {
        return static_cast<std::int64_t>(~magnitude + 1ULL);
    }
    if (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw ConstraintParseError("INTEGER: positive value out of range");
    }
    return static_cast<std::int64_t>(magnitude);
}

void validate_ip_mask(const IpConstraint& ip) {
    const int prefix = contiguous_prefix_length(ip.mask, ip.address.size());
    if (prefix < 0) {
        throw ConstraintParseError(
            "iPAddress: non-contiguous netmask (illegal CIDR mask)");
    }
    const_cast<IpConstraint&>(ip).prefix_length = prefix;
}

Subtree parse_general_subtree_base(const der::Tlv& base) {
    Subtree subtree;
    switch (base.tag) {
        case CTX_DNS:
            subtree.kind = NameKind::Dns;
            subtree.text = der::bytes_to_string(base.content, base.length);
            if (!subtree.text.empty() && subtree.text[0] == '.') {
                subtree.leading_dot = true;
            }
            break;
        case CTX_RFC822:
            subtree.kind = NameKind::Rfc822;
            subtree.text = der::bytes_to_string(base.content, base.length);
            subtree.mailbox = subtree.text.find('@') != std::string::npos;
            break;
        case CTX_URI:
            subtree.kind = NameKind::Uri;
            subtree.text = der::bytes_to_string(base.content, base.length);
            break;
        case CTX_IP: {
            subtree.kind = NameKind::Ip;
            if (base.length == 8U) {
                subtree.ip.address.assign(base.content, base.content + 4);
                subtree.ip.mask.assign(base.content + 4, base.content + 8);
            } else if (base.length == 32U) {
                subtree.ip.address.assign(base.content, base.content + 16);
                subtree.ip.mask.assign(base.content + 16, base.content + 32);
            } else {
                throw ConstraintParseError(
                    "iPAddress constraint must be 8 octets (IPv4 addr+mask) or "
                    "32 octets (IPv6 addr+mask)");
            }
            validate_ip_mask(subtree.ip);
            break;
        }
        case CTX_DIRECTORY: {
            subtree.kind = NameKind::Directory;
            der::Reader inner(base.content, base.length);
            if (!inner.eof() && inner.peek_tag() == TAG_SEQUENCE) {
                der::Tlv name_sequence = inner.expect_tag(TAG_SEQUENCE);
                der::Reader rdn_reader(name_sequence.content, name_sequence.length);
                subtree.dn = parse_rdn_sequence(rdn_reader);
            } else {
                subtree.dn = parse_rdn_sequence(inner);
            }
            if (!inner.eof()) {
                throw ConstraintParseError("directoryName: trailing bytes after Name");
            }
            break;
        }
        default:
            throw ConstraintParseError(
                "NameConstraints: unsupported GeneralName tag 0x" + hex_tag(base.tag) +
                " (supported: dNSName, iPAddress, rfc822Name, "
                "uniformResourceIdentifier, directoryName)");
    }
    return subtree;
}

void parse_general_subtrees(const std::uint8_t* content,
                            std::size_t length,
                            std::vector<Subtree>& output) {
    der::Reader reader(content, length);
    while (!reader.eof()) {
        der::Tlv subtree_tlv = reader.expect_tag(TAG_SEQUENCE);
        der::Reader body(subtree_tlv.content, subtree_tlv.length);
        der::Tlv base_tlv = body.read_tlv();
        Subtree subtree = parse_general_subtree_base(base_tlv);

        while (!body.eof()) {
            der::Tlv field = body.read_tlv();
            if (field.tag == CTX_MINIMUM) {
                const std::int64_t minimum =
                    decode_integer_content(field.content, field.length);
                if (minimum != 0) {
                    throw ConstraintParseError(
                        "NameConstraints: non-zero minimum is not permitted "
                        "(RFC 5280 requires minimum to be absent or zero)");
                }
            } else if (field.tag == CTX_MAXIMUM) {
                throw ConstraintParseError(
                    "NameConstraints: maximum field is present but RFC 5280 "
                    "does not permit maximum in name constraints");
            } else if (field.tag == 0xA0U) {
                // Defensive: explicitly wrapped [0] INTEGER minimum.
                der::Reader wrapped(field.content, field.length);
                der::Tlv integer_tlv = wrapped.expect_tag(TAG_INTEGER);
                const std::int64_t minimum =
                    decode_integer_content(integer_tlv.content, integer_tlv.length);
                if (!wrapped.eof()) {
                    throw ConstraintParseError("NameConstraints: trailing bytes in minimum");
                }
                if (minimum != 0) {
                    throw ConstraintParseError(
                        "NameConstraints: non-zero minimum is not permitted (RFC 5280)");
                }
            } else if (field.tag == 0xA1U) {
                throw ConstraintParseError(
                    "NameConstraints: maximum field is present but RFC 5280 "
                    "does not permit maximum in name constraints");
            } else {
                throw ConstraintParseError(
                    "NameConstraints: unexpected GeneralSubtree field tag 0x" +
                    hex_tag(field.tag));
            }
        }
        output.push_back(std::move(subtree));
    }
}

std::optional<SanName> parse_san_name(const der::Tlv& name_tlv) {
    SanName name;
    switch (name_tlv.tag) {
        case CTX_DNS:
            name.kind = NameKind::Dns;
            name.text = der::bytes_to_string(name_tlv.content, name_tlv.length);
            return name;
        case CTX_RFC822:
            name.kind = NameKind::Rfc822;
            name.text = der::bytes_to_string(name_tlv.content, name_tlv.length);
            return name;
        case CTX_URI:
            name.kind = NameKind::Uri;
            name.text = der::bytes_to_string(name_tlv.content, name_tlv.length);
            return name;
        case CTX_IP:
            if (name_tlv.length != 4U && name_tlv.length != 16U) {
                throw ConstraintParseError(
                    "SubjectAltName iPAddress must be 4 (IPv4) or 16 (IPv6) octets");
            }
            name.kind = NameKind::Ip;
            name.ip.assign(name_tlv.content, name_tlv.content + name_tlv.length);
            return name;
        case CTX_DIRECTORY: {
            name.kind = NameKind::Directory;
            der::Reader inner(name_tlv.content, name_tlv.length);
            if (!inner.eof() && inner.peek_tag() == TAG_SEQUENCE) {
                der::Tlv name_sequence = inner.expect_tag(TAG_SEQUENCE);
                der::Reader rdn_reader(name_sequence.content, name_sequence.length);
                name.dn = parse_rdn_sequence(rdn_reader);
            } else {
                name.dn = parse_rdn_sequence(inner);
            }
            return name;
        }
        default:
            // otherName/x400Address/ediPartyName/registeredID are outside the
            // supported name forms; ignore them for SAN extraction.
            return std::nullopt;
    }
}

std::vector<SanName> parse_general_names(const Bytes& extension_value) {
    der::Reader outer(extension_value);
    der::Tlv sequence = outer.expect_tag(TAG_SEQUENCE);
    if (!outer.eof()) {
        throw ConstraintParseError("SubjectAltName: trailing bytes after GeneralNames");
    }
    der::Reader names_reader(sequence.content, sequence.length);
    std::vector<SanName> names;
    while (!names_reader.eof()) {
        der::Tlv name_tlv = names_reader.read_tlv();
        std::optional<SanName> parsed = parse_san_name(name_tlv);
        if (parsed.has_value()) {
            names.push_back(std::move(*parsed));
        }
    }
    return names;
}

std::optional<std::string> extract_common_name(const X500Name& subject) {
    for (const Rdn& rdn : subject.rdns) {
        for (const X500Attribute& attribute : rdn.attributes) {
            if (attribute.oid == OID_COMMON_NAME) {
                return attribute.value;
            }
        }
    }
    return std::nullopt;
}

std::string canonical_domain_base(const std::string& text) {
    std::string domain = normalize_domain(text);
    if (!domain.empty() && domain[0] == '.') {
        domain.erase(domain.begin());
    }
    return domain;
}

bool contains_subtree(const std::vector<Subtree>& set, const Subtree& candidate) {
    return std::any_of(set.begin(), set.end(), [&](const Subtree& existing) {
        return existing.semantic_equal(candidate);
    });
}

// Ordered RDN prefix test: true when every RDN of the constraint DN equals
// the corresponding leading RDN of the presented DN.
bool dn_is_prefix(const X500Name& constraint, const X500Name& candidate) {
    if (constraint.rdns.size() > candidate.rdns.size()) {
        return false;
    }
    for (std::size_t i = 0; i < constraint.rdns.size(); ++i) {
        if (!constraint.rdns[i].semantic_equal(candidate.rdns[i])) {
            return false;
        }
    }
    return true;
}

std::vector<Subtree> dedupe_subtrees(std::vector<Subtree> subtrees) {
    std::vector<Subtree> result;
    result.reserve(subtrees.size());
    for (Subtree& subtree : subtrees) {
        if (!contains_subtree(result, subtree)) {
            result.push_back(std::move(subtree));
        }
    }
    return result;
}

std::string format_ip(const Bytes& address) {
    std::ostringstream out;
    if (address.size() == 4U) {
        for (std::size_t i = 0; i < address.size(); ++i) {
            if (i != 0) {
                out << '.';
            }
            out << static_cast<unsigned>(address[i]);
        }
    } else if (address.size() == 16U) {
        for (std::size_t i = 0; i < address.size(); i += 2) {
            if (i != 0) {
                out << ':';
            }
            const unsigned group =
                (static_cast<unsigned>(address[i]) << 8) |
                static_cast<unsigned>(address[i + 1]);
            char buffer[5];
            std::snprintf(buffer, sizeof(buffer), "%x", group);
            out << buffer;
        }
    } else {
        out << der::bytes_to_hex(address);
    }
    return out.str();
}

std::string presented_name(const SanName& name) {
    switch (name.kind) {
        case NameKind::Dns:
        case NameKind::Rfc822:
        case NameKind::Uri:
            return name.text;
        case NameKind::Ip:
            return format_ip(name.ip);
        case NameKind::Directory:
            return name.dn.to_string();
    }
    return name.text;
}

// Wildcard coverage reasoning for a pattern "*.<fixed-suffix>".  The wildcard
// matches exactly one arbitrary left-most label, so the covered concrete
// names are "<label>.<fixed-suffix>".  Returns true when at least one such
// name matches the excluded base.
bool wildcard_could_cover_excluded(const std::string& fixed_suffix,
                                   const std::string& excluded_base) {
    // Excluded base is at or above the fixed suffix: every wildcard instance
    // is inside the excluded subtree.
    if (dns_label_subtree_match(fixed_suffix, excluded_base)) {
        return true;
    }
    // Excluded base is exactly one label deeper than the fixed suffix
    // ("admin.example.com" vs suffix "example.com"): choosing that label as
    // the wildcard substitution yields the excluded name itself.
    if (excluded_base.size() > fixed_suffix.size() + 1U) {
        const std::size_t dot_position =
            excluded_base.size() - fixed_suffix.size() - 1U;
        if (excluded_base[dot_position] == '.' &&
            excluded_base.compare(dot_position + 1U, fixed_suffix.size(),
                                  fixed_suffix) == 0 &&
            excluded_base.find('.') == dot_position) {
            return true;
        }
    }
    return false;
}

bool check_dns_wildcard(const std::string& raw,
                        const TypeState& state,
                        Violation& violation) {
    const bool well_formed = raw.size() >= 3U && raw[0] == '*' && raw[1] == '.' &&
                              raw.find('*', 1U) == std::string::npos;
    if (!well_formed) {
        violation.reason = Violation::Reason::InvalidWildcard;
        violation.detail =
            "wildcard DNS name must be a single '*' as the entire left-most "
            "label followed by a domain (e.g. '*.example.com')";
        return false;
    }
    const std::string fixed_suffix = canonical_domain_base(raw.substr(2));
    if (fixed_suffix.empty() || fixed_suffix.find('*') != std::string::npos) {
        violation.reason = Violation::Reason::InvalidWildcard;
        violation.detail = "wildcard DNS name has an empty or invalid suffix";
        return false;
    }

    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind != NameKind::Dns) {
            continue;
        }
        const std::string excluded_base = canonical_domain_base(excluded.text);
        if (wildcard_could_cover_excluded(fixed_suffix, excluded_base)) {
            violation.reason = Violation::Reason::WildcardCoversExcluded;
            violation.detail =
                "wildcard '" + raw + "' can be instantiated to a one-label "
                "child covered by the excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }

    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted DNS intersection is empty; all DNS names "
            "including wildcard names are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        bool universally_permitted = false;
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind != NameKind::Dns) {
                continue;
            }
            const std::string permitted_base = canonical_domain_base(permitted.text);
            // A permitted base at or above the fixed suffix covers every
            // possible one-label wildcard instantiation.
            if (dns_label_subtree_match(fixed_suffix, permitted_base)) {
                universally_permitted = true;
                break;
            }
        }
        if (!universally_permitted) {
            violation.reason = Violation::Reason::WildcardOutsidePermitted;
            violation.detail =
                "wildcard namespace '*." + fixed_suffix +
                "' is not fully contained in any effective permitted DNS subtree";
            return false;
        }
    }
    return true;
}

bool check_dns(const std::string& raw, const TypeState& state, Violation& violation) {
    if (raw.find('*') != std::string::npos) {
        return check_dns_wildcard(raw, state, violation);
    }
    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind == NameKind::Dns && dns_matches_subtree(raw, excluded)) {
            violation.reason = Violation::Reason::Excluded;
            violation.detail = "DNS name matches an excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }
    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted DNS intersection is empty; all DNS names are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind == NameKind::Dns &&
                dns_matches_subtree(raw, permitted)) {
                return true;
            }
        }
        violation.reason = Violation::Reason::NotPermitted;
        violation.detail = "DNS name does not match any effective permitted subtree";
        return false;
    }
    return true;
}

bool check_ip(const Bytes& raw, const TypeState& state, Violation& violation) {
    if (raw.size() != 4U && raw.size() != 16U) {
        violation.reason = Violation::Reason::UnparseableName;
        violation.detail = "iPAddress SAN must be 4 or 16 bytes";
        return false;
    }
    Bytes effective = raw;
    if (raw.size() == 16U && is_ipv4_mapped_ipv6(raw)) {
        effective = unwrap_ipv4_mapped(raw);
    }
    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind == NameKind::Ip &&
            ip_matches_constraint(effective, excluded.ip)) {
            violation.reason = Violation::Reason::Excluded;
            violation.detail =
                (raw.size() == 16U && is_ipv4_mapped_ipv6(raw))
                    ? "IPv4-mapped IPv6 address maps into an excluded IPv4 subtree"
                    : "IP address matches an excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }
    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted IP intersection is empty; all IP addresses are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind == NameKind::Ip &&
                ip_matches_constraint(effective, permitted.ip)) {
                return true;
            }
        }
        violation.reason = Violation::Reason::NotPermitted;
        violation.detail = "IP address does not match any effective permitted subtree";
        return false;
    }
    return true;
}

bool check_rfc822(const std::string& raw, const TypeState& state, Violation& violation) {
    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind == NameKind::Rfc822 &&
            rfc822_matches_subtree(raw, excluded)) {
            violation.reason = Violation::Reason::Excluded;
            violation.detail = "rfc822Name matches an excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }
    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted rfc822 intersection is empty; all mailboxes are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind == NameKind::Rfc822 &&
                rfc822_matches_subtree(raw, permitted)) {
                return true;
            }
        }
        violation.reason = Violation::Reason::NotPermitted;
        violation.detail = "rfc822Name does not match any effective permitted subtree";
        return false;
    }
    return true;
}

bool check_uri(const std::string& raw, const TypeState& state, Violation& violation) {
    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind == NameKind::Uri && uri_matches_subtree(raw, excluded)) {
            violation.reason = Violation::Reason::Excluded;
            violation.detail = "URI host matches an excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }
    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted URI intersection is empty; all URIs are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind == NameKind::Uri &&
                uri_matches_subtree(raw, permitted)) {
                return true;
            }
        }
        violation.reason = Violation::Reason::NotPermitted;
        violation.detail = "URI host does not match any effective permitted subtree";
        return false;
    }
    return true;
}

bool check_directory(const X500Name& candidate,
                     const TypeState& state,
                     Violation& violation) {
    for (const Subtree& excluded : state.excluded) {
        if (excluded.kind == NameKind::Directory &&
            directory_matches_subtree(candidate, excluded.dn)) {
            violation.reason = Violation::Reason::Excluded;
            violation.detail = "directoryName matches an excluded subtree";
            violation.constraint = excluded.describe();
            return false;
        }
    }
    if (state.permit == PermitMode::DenyAll) {
        violation.reason = Violation::Reason::DenyAllType;
        violation.detail =
            "effective permitted directoryName intersection is empty; all DNs are forbidden";
        return false;
    }
    if (state.permit == PermitMode::AllowedList) {
        for (const Subtree& permitted : state.permitted) {
            if (permitted.kind == NameKind::Directory &&
                directory_matches_subtree(candidate, permitted.dn)) {
                return true;
            }
        }
        violation.reason = Violation::Reason::NotPermitted;
        violation.detail = "directoryName does not match any effective permitted subtree";
        return false;
    }
    return true;
}

bool cidr_contains(const IpConstraint& outer, const IpConstraint& inner) {
    if (outer.address.size() != inner.address.size()) {
        return false;
    }
    if (inner.prefix_length < outer.prefix_length) {
        return false;
    }
    for (std::size_t i = 0; i < outer.address.size(); ++i) {
        const std::uint8_t outer_network =
            static_cast<std::uint8_t>(outer.address[i] & outer.mask[i]);
        const std::uint8_t inner_network =
            static_cast<std::uint8_t>(inner.address[i] & outer.mask[i]);
        if (outer_network != inner_network) {
            return false;
        }
    }
    return true;
}

std::optional<Subtree> intersect_one(const Subtree& a, const Subtree& b) {
    if (a.kind != b.kind) {
        return std::nullopt;
    }
    switch (a.kind) {
        case NameKind::Dns:
        case NameKind::Uri: {
            const std::string base_a = canonical_domain_base(a.text);
            const std::string base_b = canonical_domain_base(b.text);
            if (dns_label_subtree_match(base_a, base_b)) {
                Subtree result = a;
                result.text = base_a;
                result.leading_dot = false;
                return result;
            }
            if (dns_label_subtree_match(base_b, base_a)) {
                Subtree result = b;
                result.text = base_b;
                result.leading_dot = false;
                return result;
            }
            return std::nullopt;
        }
        case NameKind::Rfc822: {
            const bool a_is_mailbox = a.mailbox || a.text.find('@') != std::string::npos;
            const bool b_is_mailbox = b.mailbox || b.text.find('@') != std::string::npos;
            if (!a_is_mailbox && !b_is_mailbox) {
                const std::string base_a = canonical_domain_base(a.text);
                const std::string base_b = canonical_domain_base(b.text);
                if (dns_label_subtree_match(base_a, base_b)) {
                    Subtree result = a;
                    result.text = base_a;
                    result.mailbox = false;
                    return result;
                }
                if (dns_label_subtree_match(base_b, base_a)) {
                    Subtree result = b;
                    result.text = base_b;
                    result.mailbox = false;
                    return result;
                }
                return std::nullopt;
            }
            const Subtree& mailbox = a_is_mailbox ? a : b;
            const Subtree& domain_constraint = a_is_mailbox ? b : a;
            if (rfc822_matches_subtree(mailbox.text, domain_constraint)) {
                return mailbox;
            }
            if (a_is_mailbox && b_is_mailbox && a.text == b.text) {
                return a;
            }
            return std::nullopt;
        }
        case NameKind::Ip: {
            if (a.ip.address.size() != b.ip.address.size()) {
                return std::nullopt;
            }
            if (cidr_contains(a.ip, b.ip)) {
                return b;
            }
            if (cidr_contains(b.ip, a.ip)) {
                return a;
            }
            return std::nullopt;
        }
        case NameKind::Directory: {
            if (dn_is_prefix(a.dn, b.dn)) {
                return b;
            }
            if (dn_is_prefix(b.dn, a.dn)) {
                return a;
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::vector<Subtree> intersect_sets(const std::vector<Subtree>& current,
                                    const std::vector<Subtree>& incoming) {
    std::vector<Subtree> result;
    for (const Subtree& left : current) {
        for (const Subtree& right : incoming) {
            std::optional<Subtree> intersection = intersect_one(left, right);
            if (intersection.has_value() &&
                !contains_subtree(result, *intersection)) {
                result.push_back(std::move(*intersection));
            }
        }
    }
    return result;
}

} // namespace

// ---------------------------------------------------------------------------
// Public type helpers
// ---------------------------------------------------------------------------

const char* name_kind_string(NameKind kind) {
    switch (kind) {
        case NameKind::Dns: return "dNSName";
        case NameKind::Ip: return "iPAddress";
        case NameKind::Rfc822: return "rfc822Name";
        case NameKind::Uri: return "uniformResourceIdentifier";
        case NameKind::Directory: return "directoryName";
    }
    return "unknown";
}

bool X500Attribute::semantic_equal(const X500Attribute& other) const {
    return oid == other.oid && value == other.value;
}

bool Rdn::semantic_equal(const Rdn& other) const {
    if (attributes.size() != other.attributes.size()) {
        return false;
    }
    for (const X500Attribute& attribute : attributes) {
        const bool found = std::any_of(
            other.attributes.begin(), other.attributes.end(),
            [&](const X500Attribute& candidate) {
                return attribute.semantic_equal(candidate);
            });
        if (!found) {
            return false;
        }
    }
    return true;
}

bool X500Name::semantic_equal(const X500Name& other) const {
    if (rdns.size() != other.rdns.size()) {
        return false;
    }
    for (std::size_t i = 0; i < rdns.size(); ++i) {
        if (!rdns[i].semantic_equal(other.rdns[i])) {
            return false;
        }
    }
    return true;
}

std::string X500Name::to_string() const {
    std::string result;
    for (std::size_t i = 0; i < rdns.size(); ++i) {
        if (i != 0) {
            result += ',';
        }
        for (std::size_t j = 0; j < rdns[i].attributes.size(); ++j) {
            if (j != 0) {
                result += '+';
            }
            result += rdns[i].attributes[j].oid;
            result += '=';
            result += rdns[i].attributes[j].value;
        }
    }
    return result;
}

std::string Subtree::describe() const {
    switch (kind) {
        case NameKind::Dns:
            return std::string("DNS:") + text;
        case NameKind::Rfc822:
            return std::string("RFC822:") + text;
        case NameKind::Uri:
            return std::string("URI:") + text;
        case NameKind::Ip:
            return std::string("IP:") + format_ip(ip.address) + "/" +
                   std::to_string(ip.prefix_length);
        case NameKind::Directory:
            return std::string("DN:") + dn.to_string();
    }
    return "Subtree";
}

bool Subtree::semantic_equal(const Subtree& other) const {
    if (kind != other.kind) {
        return false;
    }
    switch (kind) {
        case NameKind::Dns:
        case NameKind::Uri:
            return canonical_domain_base(text) == canonical_domain_base(other.text);
        case NameKind::Rfc822:
            return text == other.text && mailbox == other.mailbox;
        case NameKind::Ip:
            return ip.address == other.ip.address && ip.mask == other.ip.mask;
        case NameKind::Directory:
            return dn.semantic_equal(other.dn);
    }
    return false;
}

const char* Violation::reason_string() const {
    switch (reason) {
        case Reason::Excluded: return "excluded-subtree";
        case Reason::NotPermitted: return "not-permitted";
        case Reason::DenyAllType: return "type-denied-all";
        case Reason::InvalidWildcard: return "invalid-wildcard";
        case Reason::WildcardCoversExcluded: return "wildcard-covers-excluded";
        case Reason::WildcardOutsidePermitted: return "wildcard-outside-permitted";
        case Reason::UnparseableName: return "unparseable-name";
    }
    return "unknown";
}

std::string ValidationReport::summary() const {
    std::ostringstream out;
    for (const Violation& violation : violations) {
        out << '[' << violation.reason_string() << "] "
            << name_kind_string(violation.kind) << " '" << violation.presented
            << "': " << violation.detail;
        if (!violation.constraint.empty()) {
            out << " (constraint " << violation.constraint << ')';
        }
        out << '\n';
    }
    return out.str();
}

bool LeafCertificate::has_dns_san() const {
    return std::any_of(san.begin(), san.end(), [](const SanName& name) {
        return name.kind == NameKind::Dns;
    });
}

// ---------------------------------------------------------------------------
// Parsing entry points
// ---------------------------------------------------------------------------

NameConstraints parse_name_constraints(const Bytes& der) {
    der::Reader root(der);
    der::Tlv constraints_tlv = root.expect_tag(TAG_SEQUENCE);
    NameConstraints constraints;
    der::Reader body(constraints_tlv.content, constraints_tlv.length);

    while (!body.eof()) {
        der::Tlv container = body.read_tlv();
        if (container.tag == CTX_PERMITTED) {
            constraints.has_permitted_subtrees = true;
            parse_general_subtrees(container.content, container.length,
                                   constraints.permitted);
        } else if (container.tag == CTX_EXCLUDED) {
            constraints.has_excluded_subtrees = true;
            parse_general_subtrees(container.content, container.length,
                                   constraints.excluded);
        } else {
            throw ConstraintParseError(
                "NameConstraints: unexpected top-level tag 0x" + hex_tag(container.tag));
        }
    }
    if (!root.eof()) {
        throw ConstraintParseError("NameConstraints: trailing bytes after SEQUENCE");
    }
    if (!constraints.has_permitted_subtrees && !constraints.has_excluded_subtrees) {
        throw ConstraintParseError("NameConstraints: extension contains no subtrees");
    }

    constraints.permitted = dedupe_subtrees(std::move(constraints.permitted));
    constraints.excluded = dedupe_subtrees(std::move(constraints.excluded));
    return constraints;
}

bool try_parse_name_constraints(const Bytes& der,
                                NameConstraints& output,
                                std::string& error) {
    try {
        output = parse_name_constraints(der);
        error.clear();
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

ParsedCertificate parse_certificate(const Bytes& certificate_der) {
    der::Reader root(certificate_der);
    der::Tlv certificate_tlv = root.expect_tag(TAG_SEQUENCE);
    der::Reader certificate_body(certificate_tlv.content, certificate_tlv.length);

    der::Tlv tbs_tlv = certificate_body.expect_tag(TAG_SEQUENCE);
    der::Reader tbs(tbs_tlv.content, tbs_tlv.length);

    // version [0] EXPLICIT (optional)
    if (!tbs.eof() && tbs.peek_tag() == 0xA0U) {
        tbs.read_tlv();
    }
    // serialNumber INTEGER
    tbs.expect_tag(TAG_INTEGER);
    // signature AlgorithmIdentifier SEQUENCE
    tbs.expect_tag(TAG_SEQUENCE);
    // issuer Name SEQUENCE
    tbs.expect_tag(TAG_SEQUENCE);
    // validity SEQUENCE
    tbs.expect_tag(TAG_SEQUENCE);
    // subject Name SEQUENCE
    der::Tlv subject_tlv = tbs.expect_tag(TAG_SEQUENCE);

    ParsedCertificate certificate;
    der::Reader subject_reader(subject_tlv.content, subject_tlv.length);
    certificate.subject = parse_rdn_sequence(subject_reader);
    certificate.subject_cn = extract_common_name(certificate.subject);

    // subjectPublicKeyInfo SEQUENCE
    tbs.expect_tag(TAG_SEQUENCE);

    // issuerUniqueID [1] / subjectUniqueID [2] (optional primitive bit strings)
    while (!tbs.eof() && (tbs.peek_tag() == 0x81U || tbs.peek_tag() == 0x82U)) {
        tbs.read_tlv();
    }

    // extensions [3] EXPLICIT Extensions
    if (!tbs.eof() && tbs.peek_tag() == CTX_EXTENSIONS) {
        der::Tlv extensions_wrapper = tbs.read_tlv();
        der::Reader extensions_outer(extensions_wrapper.content,
                                     extensions_wrapper.length);
        der::Tlv extensions_sequence = extensions_outer.expect_tag(TAG_SEQUENCE);
        der::Reader extensions_reader(extensions_sequence.content,
                                      extensions_sequence.length);
        while (!extensions_reader.eof()) {
            der::Tlv extension_tlv = extensions_reader.expect_tag(TAG_SEQUENCE);
            der::Reader extension_reader(extension_tlv.content, extension_tlv.length);
            der::Tlv oid_tlv = extension_reader.expect_tag(TAG_OID);
            const std::string oid = der::decode_oid(oid_tlv.content, oid_tlv.length);
            if (!extension_reader.eof() &&
                extension_reader.peek_tag() == TAG_BOOLEAN) {
                extension_reader.read_tlv(); // critical BOOLEAN
            }
            der::Tlv value_tlv = extension_reader.expect_tag(TAG_OCTET_STRING);
            Bytes extension_value(value_tlv.content,
                                  value_tlv.content + value_tlv.length);
            if (!extension_reader.eof()) {
                throw ConstraintParseError("X.509 Extension: trailing bytes");
            }
            if (oid == OID_NAME_CONSTRAINTS) {
                certificate.has_name_constraints = true;
                certificate.name_constraints = parse_name_constraints(extension_value);
            } else if (oid == OID_SUBJECT_ALT_NAME) {
                certificate.san = parse_general_names(extension_value);
            }
        }
        if (!extensions_outer.eof()) {
            throw ConstraintParseError("Extensions: trailing bytes");
        }
    }
    return certificate;
}

// ---------------------------------------------------------------------------
// Matching primitives
// ---------------------------------------------------------------------------

std::string normalize_domain(std::string domain) {
    for (char& character : domain) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
    if (domain.size() > 1U && domain.back() == '.') {
        domain.pop_back();
    }
    return domain;
}

bool dns_label_subtree_match(const std::string& candidate_normalized,
                             const std::string& base_normalized) {
    if (base_normalized.empty() || candidate_normalized.empty()) {
        return false;
    }
    if (candidate_normalized == base_normalized) {
        return true;
    }
    if (candidate_normalized.size() <= base_normalized.size()) {
        return false;
    }
    const std::size_t dot_index =
        candidate_normalized.size() - base_normalized.size() - 1U;
    if (candidate_normalized[dot_index] != '.') {
        return false;
    }
    return candidate_normalized.compare(dot_index + 1U,
                                        base_normalized.size(),
                                        base_normalized) == 0;
}

bool dns_matches_subtree(const std::string& candidate, const Subtree& constraint) {
    if (constraint.kind != NameKind::Dns) {
        return false;
    }
    const std::string candidate_domain = normalize_domain(candidate);
    const std::string base = canonical_domain_base(constraint.text);
    return dns_label_subtree_match(candidate_domain, base);
}

int contiguous_prefix_length(const Bytes& mask, std::size_t address_length) {
    if (mask.size() != address_length) {
        return -1;
    }
    int prefix = 0;
    bool zero_seen = false;
    for (std::uint8_t octet : mask) {
        for (int bit = 7; bit >= 0; --bit) {
            const bool is_one = ((octet >> bit) & 0x1U) != 0;
            if (is_one) {
                if (zero_seen) {
                    return -1;
                }
                ++prefix;
            } else {
                zero_seen = true;
            }
        }
    }
    return prefix;
}

bool ip_matches_constraint(const Bytes& candidate_ip, const IpConstraint& constraint) {
    if (constraint.address.size() != constraint.mask.size() ||
        candidate_ip.size() != constraint.address.size()) {
        return false;
    }
    for (std::size_t i = 0; i < constraint.address.size(); ++i) {
        const std::uint8_t masked_base =
            static_cast<std::uint8_t>(constraint.address[i] & constraint.mask[i]);
        const std::uint8_t masked_candidate =
            static_cast<std::uint8_t>(candidate_ip[i] & constraint.mask[i]);
        if (masked_base != masked_candidate) {
            return false;
        }
    }
    return true;
}

bool is_ipv4_mapped_ipv6(const Bytes& address16) {
    if (address16.size() != 16U) {
        return false;
    }
    for (std::size_t i = 0; i < 10U; ++i) {
        if (address16[i] != 0U) {
            return false;
        }
    }
    return address16[10] == 0xFFU && address16[11] == 0xFFU;
}

Bytes unwrap_ipv4_mapped(const Bytes& address16) {
    if (!is_ipv4_mapped_ipv6(address16)) {
        return {};
    }
    return Bytes(address16.begin() + 12, address16.end());
}

bool rfc822_matches_subtree(const std::string& candidate_mailbox,
                            const Subtree& constraint) {
    if (constraint.kind != NameKind::Rfc822) {
        return false;
    }
    if (constraint.mailbox || constraint.text.find('@') != std::string::npos) {
        // Complete mailbox constraint: exact identity match.
        return candidate_mailbox == constraint.text;
    }
    const std::size_t at = candidate_mailbox.find('@');
    if (at == std::string::npos || at + 1U >= candidate_mailbox.size()) {
        return false;
    }
    const std::string candidate_domain =
        normalize_domain(candidate_mailbox.substr(at + 1U));
    const std::string base = canonical_domain_base(constraint.text);
    return dns_label_subtree_match(candidate_domain, base);
}

std::optional<std::string> uri_dns_host(const std::string& uri) {
    const std::string separator = "://";
    const std::size_t scheme_pos = uri.find(separator);
    if (scheme_pos == std::string::npos) {
        return std::nullopt;
    }
    const std::size_t authority_start = scheme_pos + separator.size();
    std::size_t authority_end = authority_start;
    while (authority_end < uri.size()) {
        const char character = uri[authority_end];
        if (character == '/' || character == '?' || character == '#') {
            break;
        }
        ++authority_end;
    }
    std::string authority = uri.substr(authority_start, authority_end - authority_start);
    if (authority.empty()) {
        return std::nullopt;
    }
    const std::size_t userinfo = authority.rfind('@');
    if (userinfo != std::string::npos) {
        authority = authority.substr(userinfo + 1U);
    }
    if (authority.empty()) {
        return std::nullopt;
    }
    if (authority[0] == '[') {
        // IP-literal (IPv6) host: not a DNS domain for this matching rule.
        return std::nullopt;
    }
    const std::size_t port = authority.find(':');
    if (port != std::string::npos) {
        authority = authority.substr(0, port);
    }
    if (authority.empty()) {
        return std::nullopt;
    }
    return normalize_domain(authority);
}

bool uri_matches_subtree(const std::string& candidate_uri,
                         const Subtree& constraint) {
    if (constraint.kind != NameKind::Uri) {
        return false;
    }
    std::optional<std::string> host = uri_dns_host(candidate_uri);
    if (!host.has_value()) {
        return false;
    }
    std::string base;
    if (constraint.text.find("://") != std::string::npos) {
        std::optional<std::string> constraint_host = uri_dns_host(constraint.text);
        if (!constraint_host.has_value()) {
            return false;
        }
        base = *constraint_host;
    } else {
        base = canonical_domain_base(constraint.text);
    }
    return dns_label_subtree_match(*host, base);
}

bool directory_matches_subtree(const X500Name& candidate,
                                const X500Name& constraint) {
    return dn_is_prefix(constraint, candidate);
}

// ---------------------------------------------------------------------------
// ChainPolicy
// ---------------------------------------------------------------------------

ChainPolicy::ChainPolicy(const std::vector<NameConstraints>& ca_constraints) {
    for (const NameConstraints& constraints : ca_constraints) {
        add_ca_constraints(constraints);
    }
}

TypeState ChainPolicy::combine_level(const TypeState& current,
                                    const NameConstraints& constraints,
                                    NameKind kind) {
    TypeState next = current;

    std::vector<Subtree> ca_permitted;
    for (const Subtree& subtree : constraints.permitted) {
        if (subtree.kind == kind) {
            ca_permitted.push_back(subtree);
        }
    }
    for (const Subtree& subtree : constraints.excluded) {
        if (subtree.kind == kind && !contains_subtree(next.excluded, subtree)) {
            next.excluded.push_back(subtree);
        }
    }

    if (ca_permitted.empty()) {
        // This CA adds no permitted restriction for the name type; the
        // ancestor state is inherited unchanged.
        return next;
    }
    ca_permitted = dedupe_subtrees(std::move(ca_permitted));

    switch (current.permit) {
        case PermitMode::Unrestricted:
            next.permit = PermitMode::AllowedList;
            next.permitted = std::move(ca_permitted);
            break;
        case PermitMode::DenyAll:
            next.permit = PermitMode::DenyAll;
            next.permitted.clear();
            break;
        case PermitMode::AllowedList: {
            std::vector<Subtree> intersection =
                intersect_sets(current.permitted, ca_permitted);
            if (intersection.empty()) {
                next.permit = PermitMode::DenyAll;
                next.permitted.clear();
            } else {
                next.permit = PermitMode::AllowedList;
                next.permitted = std::move(intersection);
            }
            break;
        }
    }
    return next;
}

void ChainPolicy::add_ca_constraints(const NameConstraints& constraints) {
    for (std::size_t kind_index = 0; kind_index < effective_.types.size();
         ++kind_index) {
        const NameKind kind = static_cast<NameKind>(kind_index);
        effective_.types[kind_index] =
            combine_level(effective_.types[kind_index], constraints, kind);
    }
}

bool ChainPolicy::evaluate(const SanName& name, Violation* violation) const {
    Violation local;
    Violation& target = violation != nullptr ? *violation : local;
    target = Violation{};
    target.kind = name.kind;
    target.presented = presented_name(name);

    const TypeState& state = effective_.state(name.kind);
    bool allowed = false;
    switch (name.kind) {
        case NameKind::Dns:
            allowed = check_dns(name.text, state, target);
            break;
        case NameKind::Ip:
            allowed = check_ip(name.ip, state, target);
            break;
        case NameKind::Rfc822:
            allowed = check_rfc822(name.text, state, target);
            break;
        case NameKind::Uri:
            allowed = check_uri(name.text, state, target);
            break;
        case NameKind::Directory:
            allowed = check_directory(name.dn, state, target);
            break;
    }
    return allowed;
}

bool ChainPolicy::evaluate_cn_dns(const std::string& common_name,
                                   Violation* violation) const {
    Violation local;
    Violation& target = violation != nullptr ? *violation : local;
    target = Violation{};
    target.kind = NameKind::Dns;
    target.presented = common_name;
    return check_dns(common_name, effective_.state(NameKind::Dns), target);
}

ValidationReport ChainPolicy::validate_leaf(const LeafCertificate& leaf) const {
    ValidationReport report;
    for (const SanName& name : leaf.san) {
        Violation violation;
        if (!evaluate(name, &violation)) {
            report.add(std::move(violation));
        }
    }
    if (!leaf.has_dns_san() && leaf.subject_cn.has_value() &&
        !leaf.subject_cn->empty()) {
        Violation violation;
        if (!evaluate_cn_dns(*leaf.subject_cn, &violation)) {
            report.add(std::move(violation));
        }
    }
    return report;
}

ValidationReport ChainPolicy::validate_parsed_certificate(
    const ParsedCertificate& certificate) const {
    LeafCertificate leaf;
    leaf.subject_cn = certificate.subject_cn;
    leaf.san = certificate.san;
    return validate_leaf(leaf);
}

ValidationReport validate_cert_chain_der(const std::vector<Bytes>& cert_ders) {
    ValidationReport report;
    if (cert_ders.empty()) {
        Violation violation;
        violation.reason = Violation::Reason::UnparseableName;
        violation.detail = "certificate chain is empty";
        report.add(std::move(violation));
        return report;
    }
    try {
        ChainPolicy policy;
        for (std::size_t i = 0; i + 1U < cert_ders.size(); ++i) {
            ParsedCertificate ca = parse_certificate(cert_ders[i]);
            if (ca.has_name_constraints) {
                policy.add_ca_constraints(ca.name_constraints);
            }
        }
        ParsedCertificate leaf_cert = parse_certificate(cert_ders.back());
        LeafCertificate leaf;
        leaf.subject_cn = leaf_cert.subject_cn;
        leaf.san = leaf_cert.san;
        return policy.validate_leaf(leaf);
    } catch (const std::exception& exception) {
        Violation violation;
        violation.reason = Violation::Reason::UnparseableName;
        violation.detail = std::string("chain DER processing failed: ") +
                           exception.what();
        report.add(std::move(violation));
        return report;
    }
}

// ---------------------------------------------------------------------------
// Structured construction helpers
// ---------------------------------------------------------------------------

Subtree make_dns_subtree(std::string domain, bool leading_dot) {
    Subtree subtree;
    subtree.kind = NameKind::Dns;
    subtree.text = std::move(domain);
    if (!subtree.text.empty() && subtree.text[0] == '.') {
        subtree.leading_dot = true;
    }
    if (leading_dot && !subtree.text.empty() && subtree.text[0] != '.') {
        subtree.text.insert(subtree.text.begin(), '.');
        subtree.leading_dot = true;
    }
    return subtree;
}

Subtree make_rfc822_subtree(std::string value) {
    Subtree subtree;
    subtree.kind = NameKind::Rfc822;
    subtree.text = std::move(value);
    subtree.mailbox = subtree.text.find('@') != std::string::npos;
    return subtree;
}

Subtree make_uri_subtree(std::string host) {
    Subtree subtree;
    subtree.kind = NameKind::Uri;
    subtree.text = std::move(host);
    return subtree;
}

Subtree make_ipv4_subtree(std::array<std::uint8_t, 4> address,
                          std::array<std::uint8_t, 4> mask) {
    Subtree subtree;
    subtree.kind = NameKind::Ip;
    subtree.ip.address.assign(address.begin(), address.end());
    subtree.ip.mask.assign(mask.begin(), mask.end());
    validate_ip_mask(subtree.ip);
    return subtree;
}

Subtree make_ipv6_subtree(std::array<std::uint8_t, 16> address,
                          std::array<std::uint8_t, 16> mask) {
    Subtree subtree;
    subtree.kind = NameKind::Ip;
    subtree.ip.address.assign(address.begin(), address.end());
    subtree.ip.mask.assign(mask.begin(), mask.end());
    validate_ip_mask(subtree.ip);
    return subtree;
}

Subtree make_directory_subtree(X500Name dn) {
    Subtree subtree;
    subtree.kind = NameKind::Directory;
    subtree.dn = std::move(dn);
    return subtree;
}

X500Name make_x500_name(
    std::initializer_list<std::pair<std::string, std::string>> attributes) {
    X500Name name;
    for (const auto& entry : attributes) {
        Rdn rdn;
        X500Attribute attribute;
        attribute.oid = entry.first;
        attribute.value = entry.second;
        attribute.value_tag = TAG_UTF8_STRING;
        rdn.attributes.push_back(std::move(attribute));
        name.rdns.push_back(std::move(rdn));
    }
    return name;
}

} // namespace ncv
