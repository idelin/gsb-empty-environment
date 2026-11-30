#include "nc/name_constraints.hpp"

#include <algorithm>
#include <array>
#include <cctype>

#include "der.hpp"

namespace nc {

namespace {

using der::Cursor;

// ---------------------------------------------------------------------------
// Small text helpers
// ---------------------------------------------------------------------------

char AsciiLower(char c) noexcept {
    unsigned char uc = static_cast<unsigned char>(c);
    if (uc >= 'A' && uc <= 'Z') {
        return static_cast<char>(uc + ('a' - 'A'));
    }
    return c;
}

bool IEqual(const std::string& a, const std::string& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (AsciiLower(a[i]) != AsciiLower(b[i])) {
            return false;
        }
    }
    return true;
}

std::string ToLower(std::string s) {
    for (char& c : s) {
        c = AsciiLower(c);
    }
    return s;
}

bool HasNul(const std::string& s) noexcept {
    return s.find('\0') != std::string::npos;
}

bool AllAscii(const std::string& s) noexcept {
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 0x80U) {
            return false;
        }
    }
    return true;
}

bool IsLabelChar(char c) noexcept {
    unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') ||
           (uc >= '0' && uc <= '9') || uc == '-';
}

// Splits a DNS name into labels. Empty labels (including a trailing root dot)
// cause an empty result so callers can reject the whole name.
std::vector<std::string> SplitLabels(const std::string& name) {
    std::vector<std::string> labels;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= name.size(); ++i) {
        if (i == name.size() || name[i] == '.') {
            if (i == start) {
                return {};
            }
            labels.emplace_back(name.substr(start, i - start));
            start = i + 1;
        }
    }
    return labels;
}

bool ValidLabel(const std::string& label) noexcept {
    if (label.empty() || label.size() > 63U) {
        return false;
    }
    if (label.front() == '-' || label.back() == '-') {
        return false;
    }
    for (char c : label) {
        if (!IsLabelChar(c)) {
            return false;
        }
    }
    return true;
}

// Validates a DNS name. When allow_wildcard is true the sole form
// "*.<labels>" (wildcard as the complete leftmost label with at least two
// remaining labels) is accepted. On success wildcard_out reports a wildcard.
bool ValidateDns(const std::string& name, bool allow_wildcard,
                 bool& wildcard_out) {
    wildcard_out = false;
    if (name.empty() || HasNul(name) || !AllAscii(name)) {
        return false;
    }

    std::string body = name;
    if (body[0] == '*') {
        if (!allow_wildcard) {
            return false;
        }
        if (body.size() < 3U || body[1] != '.') {
            return false;  // partial-label wildcard such as "a*b" or bare "*"
        }
        body.erase(0, 2);
        wildcard_out = true;
    }

    if (body.size() > 253U) {
        return false;
    }
    std::vector<std::string> labels = SplitLabels(body);
    if (labels.empty()) {
        return false;
    }
    if (wildcard_out && labels.size() < 2U) {
        return false;  // "*.<tld>" is not a meaningful wildcard name
    }
    for (const std::string& label : labels) {
        if (!ValidLabel(label)) {
            return false;
        }
    }
    return true;
}

bool IsSubDomainOrSame(const std::string& name, const std::string& base) {
    if (IEqual(name, base)) {
        return true;
    }
    if (name.size() <= base.size()) {
        return false;
    }
    std::size_t base_len = base.size();
    // base is a trailing suffix of name; the byte immediately before it must
    // be the label separator, e.g. name="www.example.com", base="example.com".
    std::size_t dot_pos = name.size() - base_len - 1U;
    if (name[dot_pos] != '.') {
        return false;
    }
    return IEqual(name.substr(dot_pos + 1U), base);
}

// ---------------------------------------------------------------------------
// IP address handling
// ---------------------------------------------------------------------------

bool ContiguousMask(const std::vector<uint8_t>& mask) {
    bool saw_zero = false;
    for (uint8_t byte : mask) {
        for (int bit = 7; bit >= 0; --bit) {
            bool set = ((byte >> bit) & 0x01U) != 0U;
            if (!set) {
                saw_zero = true;
            } else if (saw_zero) {
                return false;  // a one bit after a zero bit => non-contiguous
            }
        }
    }
    return true;
}

bool MaskedEqual(const std::vector<uint8_t>& address,
                 const std::vector<uint8_t>& subnet,
                 const std::vector<uint8_t>& mask) {
    for (std::size_t i = 0; i < address.size(); ++i) {
        if ((address[i] & mask[i]) != (subnet[i] & mask[i])) {
            return false;
        }
    }
    return true;
}

// The first 12 bytes of an IPv4-mapped IPv6 address are 00..00ffff.
bool IsV4MappedV6(const std::vector<uint8_t>& addr) {
    static const std::array<uint8_t, 12> kPrefix = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    if (addr.size() != 16U) {
        return false;
    }
    for (std::size_t i = 0; i < kPrefix.size(); ++i) {
        if (addr[i] != kPrefix[i]) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> MapV6ToV4(const std::vector<uint8_t>& addr) {
    return std::vector<uint8_t>(addr.begin() + 12, addr.end());
}

std::vector<uint8_t> MapV4ToV6(const std::vector<uint8_t>& addr) {
    std::vector<uint8_t> v6(16, 0);
    v6[10] = 0xFF;
    v6[11] = 0xFF;
    v6[12] = addr[0];
    v6[13] = addr[1];
    v6[14] = addr[2];
    v6[15] = addr[3];
    return v6;
}

// ---------------------------------------------------------------------------
// rfc822Name / URI handling
// ---------------------------------------------------------------------------

bool ValidateMailbox(const std::string& mailbox) {
    if (mailbox.empty() || HasNul(mailbox) || !AllAscii(mailbox)) {
        return false;
    }
    std::size_t at = mailbox.find('@');
    if (at == std::string::npos || at == 0U ||
        at == mailbox.size() - 1U) {
        return false;
    }
    if (mailbox.find('@', at + 1U) != std::string::npos) {
        return false;  // multiple @ signs
    }
    std::string host = mailbox.substr(at + 1U);
    bool wildcard = false;
    return ValidateDns(host, false, wildcard);
}

// Extracts the host authority of an absolute hierarchical URI. Userinfo,
// port suffixes and IP literals are rejected (fail-closed against authority
// confusion). Returns false for malformed or hostless URIs.
bool ExtractUriHost(const std::string& uri, std::string& host_out) {
    if (uri.empty() || HasNul(uri) || !AllAscii(uri)) {
        return false;
    }
    std::size_t colon = uri.find(':');
    if (colon == std::string::npos || colon == 0U) {
        return false;
    }
    for (std::size_t i = 0; i < colon; ++i) {
        unsigned char c = static_cast<unsigned char>(uri[i]);
        bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (i == 0U && !alpha) {
            return false;
        }
        bool scheme_char = alpha || (c >= '0' && c <= '9') ||
                           c == '+' || c == '-' || c == '.';
        if (!scheme_char) {
            return false;
        }
    }

    static const std::string kSep = "//";
    if (uri.compare(colon + 1U, 2U, kSep) != 0) {
        return false;  // non-hierarchical URI carries no host authority
    }
    std::size_t auth_start = colon + 3U;
    std::size_t auth_end = uri.find_first_of("/?#", auth_start);
    if (auth_end == std::string::npos) {
        auth_end = uri.size();
    }
    std::string authority = uri.substr(auth_start, auth_end - auth_start);
    if (authority.empty()) {
        return false;
    }
    if (authority.find('@') != std::string::npos) {
        return false;  // userinfo present, e.g. http://user@evil.com/
    }
    if (authority.find(':') != std::string::npos) {
        return false;  // explicit port or bracketed IPv6 literal
    }
    if (authority.front() == '[' || authority.back() == ']') {
        return false;  // IP-literal confusion
    }
    bool wildcard = false;
    if (!ValidateDns(authority, false, wildcard)) {
        return false;
    }
    host_out = ToLower(authority);
    return true;
}

// ---------------------------------------------------------------------------
// Distinguished name parsing
// ---------------------------------------------------------------------------

bool IsDirectoryStringTag(uint8_t tag) noexcept {
    return tag == der::kTagUtf8String || tag == der::kTagPrintableString ||
           tag == der::kTagTeletexString || tag == der::kTagBmpString;
}

std::string DecodeBmp(const std::vector<uint8_t>& bytes) {
    std::string out;
    if ((bytes.size() % 2U) != 0U) {
        return out;
    }
    for (std::size_t i = 0; i < bytes.size(); i += 2U) {
        unsigned code =
            static_cast<unsigned>(bytes[i]) * 256U + bytes[i + 1U];
        if (code < 0x80U) {
            out.push_back(static_cast<char>(code));
        } else if (code < 0x800U) {
            out.push_back(static_cast<char>(0xC0U | (code >> 6U)));
            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xE0U | (code >> 12U)));
            out.push_back(
                static_cast<char>(0x80U | ((code >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (code & 0x3FU)));
        }
    }
    return out;
}

std::string DecodeDirectoryString(uint8_t tag,
                                  const std::vector<uint8_t>& bytes) {
    if (tag == der::kTagBmpString) {
        return DecodeBmp(bytes);
    }
    return std::string(bytes.begin(), bytes.end());
}

std::string NormalizeDnString(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool pending_space = false;
    bool started = false;
    for (char ch : in) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c == ' ' || c == '\t') {
            if (started) {
                pending_space = true;
            }
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(AsciiLower(static_cast<char>(c)));
        started = true;
    }
    return out;
}

Error ParseAttributeTypeAndValue(Cursor& c, RdnAttribute& ava) {
    Cursor seq;
    Error err = c.ReadTlv(der::kTagSequence, seq);
    if (err) {
        return err;
    }
    err = der::ReadOid(seq, ava.oid);
    if (err) {
        return err;
    }
    uint8_t tag = 0;
    err = seq.PeekTag(tag);
    if (err) {
        return err;
    }
    std::vector<uint8_t> raw;
    err = der::ReadStringBytes(seq, tag, raw);
    if (err) {
        return err;
    }
    if (!seq.empty()) {
        return Error{kErrDer, "trailing data in AttributeTypeAndValue"};
    }
    ava.raw_value = raw;
    ava.is_string = IsDirectoryStringTag(tag);
    if (ava.is_string) {
        ava.value = NormalizeDnString(DecodeDirectoryString(tag, raw));
    } else {
        ava.value.assign(raw.begin(), raw.end());
    }
    return Error{};
}

Error ParseRdn(Cursor& c, RelativeDistinguishedName& rdn) {
    Cursor set_c;
    Error err = c.ReadTlv(der::kTagSet, set_c);
    if (err) {
        return err;
    }
    while (!set_c.empty()) {
        RdnAttribute ava;
        err = ParseAttributeTypeAndValue(set_c, ava);
        if (err) {
            return err;
        }
        rdn.attributes.push_back(std::move(ava));
    }
    if (rdn.attributes.empty()) {
        return Error{kErrDer, "empty RDN set"};
    }
    return Error{};
}

// Parses Name content (SEQUENCE OF RDN) from an already-scoped cursor.
Error ParseDistinguishedName(Cursor& c, DistinguishedName& dn) {
    while (!c.empty()) {
        RelativeDistinguishedName rdn;
        Error err = ParseRdn(c, rdn);
        if (err) {
            return err;
        }
        dn.rdns.push_back(std::move(rdn));
    }
    if (dn.rdns.empty()) {
        return Error{kErrDer, "empty distinguished name"};
    }
    return Error{};
}

// ---------------------------------------------------------------------------
// GeneralName decoding
// ---------------------------------------------------------------------------

// Context-specific GeneralName tag numbers from RFC 5280 4.2.1.6.
constexpr uint8_t kGnRfc822 = 1;       // primitive IA5String
constexpr uint8_t kGnDns = 2;          // primitive IA5String
constexpr uint8_t kGnDirectory = 4;    // constructed, wraps EXPLICIT Name
constexpr uint8_t kGnUri = 6;          // primitive IA5String
constexpr uint8_t kGnIp = 7;           // primitive OCTET STRING

std::string BytesToAscii(const uint8_t* p, std::size_t n) {
    std::string out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(static_cast<char>(p[i]));
    }
    return out;
}

// Validates and normalizes an IA5-based GeneralName. is_constraint controls
// leading-dot handling and wildcard rejection.
Error ParseTextName(NameType type, const uint8_t* p, std::size_t n,
                    bool is_constraint, GeneralName& out) {
    std::string raw = BytesToAscii(p, n);
    if (HasNul(raw) || !AllAscii(raw)) {
        return Error{kErrName, "name contains NUL or non-ASCII bytes"};
    }
    if (raw.empty()) {
        return Error{kErrName, "empty GeneralName value"};
    }

    out.type = type;

    switch (type) {
        case NameType::kDns: {
            bool leading = is_constraint && raw[0] == '.';
            std::string body = leading ? raw.substr(1) : raw;
            bool wildcard = false;
            if (!ValidateDns(body, /*allow_wildcard=*/!is_constraint,
                             wildcard)) {
                return Error{kErrName, "invalid dNSName: " + raw};
            }
            if (leading && body.empty()) {
                return Error{kErrName, "dNSName constraint is only a dot"};
            }
            if (wildcard) {
                body.erase(0, 2);  // strip the validated "*." prefix
            }
            out.text = ToLower(body);
            out.leading_dot = leading;
            out.is_wildcard = wildcard;
            return Error{};
        }
        case NameType::kRfc822: {
            if (is_constraint) {
                // RFC 5280 4.2.1.10: a constraint may be a host/domain name,
                // optionally prefixed with a dot, instead of a full mailbox.
                bool leading = raw[0] == '.';
                std::string body = leading ? raw.substr(1) : raw;
                bool wildcard = false;
                if (body.find('@') == std::string::npos) {
                    if (!ValidateDns(body, false, wildcard)) {
                        return Error{kErrName,
                                     "invalid rfc822Name domain constraint"};
                    }
                    out.text = ToLower(body);
                    out.leading_dot = leading;
                    return Error{};
                }
                if (leading || !ValidateMailbox(body)) {
                    return Error{kErrName,
                                 "invalid rfc822Name constraint mailbox"};
                }
                out.text = ToLower(body);
                out.full_form = true;
                return Error{};
            }
            if (!ValidateMailbox(raw)) {
                return Error{kErrName, "invalid rfc822Name mailbox"};
            }
            out.text = ToLower(raw);
            return Error{};
        }
        case NameType::kUri: {
            if (is_constraint) {
                bool leading = raw[0] == '.';
                std::string body = leading ? raw.substr(1) : raw;
                bool wildcard = false;
                if (body.find(':') == std::string::npos) {
                    // Host/domain-only constraint form.
                    if (!ValidateDns(body, false, wildcard)) {
                        return Error{kErrName,
                                     "invalid URI host constraint"};
                    }
                    out.text = ToLower(body);
                    out.leading_dot = leading;
                    return Error{};
                }
                if (leading) {
                    return Error{kErrName,
                                 "full URI constraint must not start with dot"};
                }
            }
            std::string host;
            if (!ExtractUriHost(raw, host)) {
                return Error{kErrName,
                             "URI lacks a clean DNS host authority: " + raw};
            }
            out.text = host;
            if (is_constraint) {
                out.full_form = true;
            }
            return Error{};
        }
        default:
            return Error{kErrUnsupported, "unexpected textual name type"};
    }
}

Error ParseIpName(const uint8_t* p, std::size_t n, bool is_constraint,
                  GeneralName& out) {
    out.type = NameType::kIp;
    if (n == 4U) {
        if (is_constraint) {
            return Error{kErrName,
                         "IPv4 iPAddress constraint requires an 8-byte mask"};
        }
        out.ip.is_ipv6 = false;
        out.ip.address.assign(p, p + n);
        return Error{};
    }
    if (n == 8U) {
        if (!is_constraint) {
            return Error{kErrName,
                         "masked iPAddress is only valid in constraints"};
        }
        out.ip.is_ipv6 = false;
        out.ip.address.assign(p, p + 4U);
        out.ip.mask.assign(p + 4U, p + 8U);
        if (!ContiguousMask(out.ip.mask)) {
            return Error{kErrName, "non-contiguous IPv4 subnet mask"};
        }
        return Error{};
    }
    if (n == 16U) {
        if (is_constraint) {
            return Error{kErrName,
                         "IPv6 iPAddress constraint requires a 32-byte mask"};
        }
        out.ip.is_ipv6 = true;
        out.ip.address.assign(p, p + n);
        return Error{};
    }
    if (n == 32U) {
        if (!is_constraint) {
            return Error{kErrName,
                         "masked iPAddress is only valid in constraints"};
        }
        out.ip.is_ipv6 = true;
        out.ip.address.assign(p, p + 16U);
        out.ip.mask.assign(p + 16U, p + 32U);
        if (!ContiguousMask(out.ip.mask)) {
            return Error{kErrName, "non-contiguous IPv6 subnet mask"};
        }
        return Error{};
    }
    return Error{kErrName,
                 "iPAddress must be 4/8 (IPv4) or 16/32 (IPv6) bytes"};
}

Error ParseDirectoryName(Cursor& content, GeneralName& out) {
    out.type = NameType::kDirectory;
    Cursor name_seq;
    Error err = content.ReadTlv(der::kTagSequence, name_seq);
    if (err) {
        return err;
    }
    if (!content.empty()) {
        return Error{kErrDer, "trailing data inside directoryName"};
    }
    return ParseDistinguishedName(name_seq, out.dn);
}

// Reads one GeneralName TLV. Returns kErrUnsupported for tags this library
// does not implement; the caller decides fail-closed (constraints) or skip
// (SAN). tag_out is set in both cases.
Error ParseOneGeneralName(Cursor& c, bool is_constraint, GeneralName& out,
                          uint8_t& tag_out, bool& supported) {
    supported = true;
    uint8_t tag = 0;
    Error err = c.PeekTag(tag);
    if (err) {
        return err;
    }
    tag_out = tag & 0x1FU;

    Cursor content;
    switch (tag_out) {
        case kGnRfc822:
        case kGnDns:
        case kGnUri:
            err = c.ReadContextTlv(tag_out, /*constructed=*/false, content);
            if (err) {
                return err;
            }
            return ParseTextName(
                tag_out == kGnDns
                    ? NameType::kDns
                    : (tag_out == kGnRfc822 ? NameType::kRfc822
                                            : NameType::kUri),
                content.data(), content.remaining(), is_constraint, out);
        case kGnIp:
            err = c.ReadContextTlv(tag_out, false, content);
            if (err) {
                return err;
            }
            return ParseIpName(content.data(), content.remaining(),
                               is_constraint, out);
        case kGnDirectory:
            err = c.ReadContextTlv(tag_out, /*constructed=*/true, content);
            if (err) {
                return err;
            }
            return ParseDirectoryName(content, out);
        default:
            supported = false;
            return c.SkipTlv();
    }
}

// ---------------------------------------------------------------------------
// Subtree matching
// ---------------------------------------------------------------------------

bool MatchDns(const GeneralName& leaf, const GeneralName& subtree) {
    if (leaf.is_wildcard) {
        // The wildcard covers only one additional leftmost label over its
        // base, e.g. "*.corp.example.com" covers "a.corp.example.com".
        std::vector<std::string> base_labels = SplitLabels(leaf.text);
        std::vector<std::string> sub_labels = SplitLabels(subtree.text);
        if (sub_labels.size() > base_labels.size()) {
            return false;  // constraint is deeper than the wildcard base
        }
        if (subtree.leading_dot) {
            // ".example.com" cannot authorize the wildcard base itself, and
            // must still be a strict suffix of it.
            if (sub_labels.size() >= base_labels.size()) {
                return false;
            }
        }
        return IsSubDomainOrSame(leaf.text, subtree.text);
    }
    if (subtree.leading_dot) {
        // ".example.com" matches only proper sub-domains, never the bare host.
        return IsSubDomainOrSame(leaf.text, subtree.text) &&
               !IEqual(leaf.text, subtree.text);
    }
    return IsSubDomainOrSame(leaf.text, subtree.text);
}

bool MatchRfc822(const GeneralName& leaf, const GeneralName& subtree) {
    std::size_t at = leaf.text.find('@');
    std::string host = leaf.text.substr(at + 1U);
    if (subtree.full_form) {
        // A full mailbox constraint requires an exact match.
        return IEqual(leaf.text, subtree.text);
    }
    if (subtree.leading_dot) {
        return IsSubDomainOrSame(host, subtree.text) &&
               !IEqual(host, subtree.text);
    }
    return IsSubDomainOrSame(host, subtree.text);
}

bool MatchUri(const GeneralName& leaf, const GeneralName& subtree) {
    if (subtree.full_form) {
        return IEqual(leaf.text, subtree.text);
    }
    if (subtree.leading_dot) {
        return IsSubDomainOrSame(leaf.text, subtree.text) &&
               !IEqual(leaf.text, subtree.text);
    }
    return IsSubDomainOrSame(leaf.text, subtree.text);
}

bool MatchIpFamily(const std::vector<uint8_t>& leaf_addr,
                   const GeneralName& subtree) {
    if (leaf_addr.size() != subtree.ip.address.size()) {
        return false;
    }
    return MaskedEqual(leaf_addr, subtree.ip.address, subtree.ip.mask);
}

bool MatchIp(const GeneralName& leaf, const GeneralName& subtree) {
    if (leaf.ip.is_ipv6 == subtree.ip.is_ipv6) {
        if (MatchIpFamily(leaf.ip.address, subtree)) {
            return true;
        }
    }
    // Defeat IPv4-mapped IPv6 bypass attempts: evaluate the address in both
    // v4 and v6 encodings against every stored subtree family.
    if (leaf.ip.is_ipv6 && IsV4MappedV6(leaf.ip.address)) {
        std::vector<uint8_t> v4 = MapV6ToV4(leaf.ip.address);
        if (!subtree.ip.is_ipv6 && MatchIpFamily(v4, subtree)) {
            return true;
        }
    }
    if (!leaf.ip.is_ipv6) {
        std::vector<uint8_t> v6 = MapV4ToV6(leaf.ip.address);
        if (subtree.ip.is_ipv6 && MatchIpFamily(v6, subtree)) {
            return true;
        }
    }
    return false;
}

bool AvaEqual(const RdnAttribute& a, const RdnAttribute& b) {
    if (a.oid != b.oid) {
        return false;
    }
    if (a.is_string && b.is_string) {
        return a.value == b.value;  // values are already normalized
    }
    return a.raw_value == b.raw_value;
}

bool RdnEqual(const RelativeDistinguishedName& a,
              const RelativeDistinguishedName& b) {
    if (a.attributes.size() != b.attributes.size()) {
        return false;
    }
    // RDN membership is a set; AVA ordering is not significant.
    for (const RdnAttribute& xa : a.attributes) {
        bool found = false;
        for (const RdnAttribute& xb : b.attributes) {
            if (AvaEqual(xa, xb)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

// RFC 5280 7.5 lite: a constrained DN matches when the leaf DN starts with
// every RDN of the constraint DN (outermost RDN first).
bool MatchDirectory(const DistinguishedName& leaf,
                    const DistinguishedName& subtree) {
    if (subtree.rdns.size() > leaf.rdns.size()) {
        return false;
    }
    for (std::size_t i = 0; i < subtree.rdns.size(); ++i) {
        if (!RdnEqual(leaf.rdns[i], subtree.rdns[i])) {
            return false;
        }
    }
    return true;
}

bool MatchSubtree(const GeneralName& leaf, const GeneralName& subtree) {
    if (leaf.type != subtree.type) {
        return false;
    }
    switch (leaf.type) {
        case NameType::kDns:
            return MatchDns(leaf, subtree);
        case NameType::kRfc822:
            return MatchRfc822(leaf, subtree);
        case NameType::kUri:
            return MatchUri(leaf, subtree);
        case NameType::kIp:
            return MatchIp(leaf, subtree);
        case NameType::kDirectory:
            return MatchDirectory(leaf.dn, subtree.dn);
    }
    return false;
}

bool MatchesAny(const GeneralName& leaf,
                const std::vector<GeneralSubtree>& subs) {
    for (const GeneralSubtree& sub : subs) {
        if (MatchSubtree(leaf, sub.base)) {
            return true;
        }
    }
    return false;
}

// Intersection semantics: the name must be accepted by at least one subtree
// in every permitted group accumulated along the path.
bool MatchesAllGroups(
    const GeneralName& leaf,
    const std::vector<std::vector<GeneralSubtree>>& groups) {
    for (const auto& group : groups) {
        if (!MatchesAny(leaf, group)) {
            return false;
        }
    }
    return true;
}

// A wildcard DNS name "*.<base>" intersects an excluded subtree when some
// concrete name covered by the wildcard could fall inside that subtree.
bool WildcardIntersectsExcluded(
    const GeneralName& leaf,
    const std::vector<GeneralSubtree>& excluded_dns) {
    const std::string& base = leaf.text;  // wildcard base, e.g. "corp.ex.com"
    std::size_t base_depth = SplitLabels(base).size();

    // Concrete instance the wildcard is able to issue (any single label x).
    GeneralName instance;
    instance.type = NameType::kDns;
    instance.text = std::string("wclabel.") + base;

    for (const GeneralSubtree& sub : excluded_dns) {
        const std::string& ex = sub.base.text;
        if (sub.base.leading_dot) {
            // ".ex" covers strict sub-domains only; test a representative
            // wildcard instance against the ordinary dot-prefixed matcher.
            if (MatchDns(instance, sub.base)) {
                return true;
            }
            continue;
        }

        // Bare subtree "ex": intersects when ex is the base, an ancestor of
        // the base, or a direct single-label child of the base (a concrete
        // instance such as "admin.corp.example.com").
        if (IEqual(ex, base) || IsSubDomainOrSame(base, ex)) {
            return true;
        }
        if (IsSubDomainOrSame(ex, base) &&
            SplitLabels(ex).size() == base_depth + 1U) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Name Constraints / SAN structure parsing
// ---------------------------------------------------------------------------

Error ParseGeneralSubtree(Cursor& c, GeneralSubtree& out) {
    Cursor seq;
    Error err = c.ReadTlv(der::kTagSequence, seq);
    if (err) {
        return err;
    }

    uint8_t tag = 0;
    err = seq.PeekTag(tag);
    if (err) {
        return err;
    }
    bool supported = false;
    err = ParseOneGeneralName(seq, /*is_constraint=*/true, out.base, tag,
                              supported);
    if (err) {
        return err;
    }
    if (!supported) {
        // RFC 5280: an unsupported name form inside Name Constraints forces
        // rejection of the path (fail-closed).
        return Error{kErrUnsupported,
                     "unsupported GeneralName type in Name Constraints"};
    }

    while (!seq.empty()) {
        uint8_t next = 0;
        err = seq.PeekTag(next);
        if (err) {
            return err;
        }
        if (next == (0x80U | 0U)) {  // [0] minimumBaseDistance INTEGER
            Cursor min_c;
            err = seq.ReadContextTlv(0, false, min_c);
            if (err) {
                return err;
            }
            int value = 0;
            Cursor integer_cursor(min_c.data(), min_c.remaining());
            err = der::ReadUnsignedInteger(integer_cursor, value);
            if (err) {
                return err;
            }
            if (!integer_cursor.empty()) {
                return Error{kErrDer, "trailing data in minimum field"};
            }
            out.has_minimum = true;
            out.minimum = value;
            if (value != 0) {
                return Error{kErrUnsupported,
                             "non-zero minimumBaseDistance is not permitted"};
            }
        } else if (next == (0x80U | 1U)) {  // [1] maximumBaseDistance
            return Error{kErrUnsupported,
                         "maximumBaseDistance must be absent in DER Name "
                         "Constraints"};
        } else {
            return Error{kErrDer, "unknown field inside GeneralSubtree"};
        }
    }
    return Error{};
}

Error ParseSubtrees(Cursor& parent, uint8_t context_tag,
                    std::vector<GeneralSubtree>& out) {
    Cursor wrapper;
    Error err = parent.ReadContextTlv(context_tag, /*constructed=*/true,
                                      wrapper);
    if (err) {
        return err;
    }
    while (!wrapper.empty()) {
        GeneralSubtree sub;
        err = ParseGeneralSubtree(wrapper, sub);
        if (err) {
            return err;
        }
        out.push_back(std::move(sub));
    }
    if (out.empty()) {
        return Error{kErrDer, "empty GeneralSubtrees sequence"};
    }
    return Error{};
}

}  // namespace

// ---------------------------------------------------------------------------
// Public parsing entry points
// ---------------------------------------------------------------------------

Error DecodeNameConstraints(const uint8_t* der, std::size_t length,
                            NameConstraints& out) {
    Cursor root(der, length);
    Cursor seq;
    Error err = root.ReadTlv(der::kTagSequence, seq);
    if (err) {
        return err;
    }
    if (!root.empty()) {
        return Error{kErrDer, "trailing data after Name Constraints"};
    }

    bool saw_permitted = false;
    bool saw_excluded = false;
    while (!seq.empty()) {
        uint8_t tag = 0;
        err = seq.PeekTag(tag);
        if (err) {
            return err;
        }
        if ((tag & 0xC0U) != 0x80U) {
            return Error{kErrDer,
                         "unexpected universal tag in Name Constraints"};
        }
        uint8_t number = tag & 0x1FU;
        if (number == 0U) {
            if (saw_permitted) {
                return Error{kErrDer, "duplicate permittedSubtrees field"};
            }
            saw_permitted = true;
            err = ParseSubtrees(seq, 0U, out.permitted);
        } else if (number == 1U) {
            if (saw_excluded) {
                return Error{kErrDer, "duplicate excludedSubtrees field"};
            }
            saw_excluded = true;
            err = ParseSubtrees(seq, 1U, out.excluded);
        } else {
            return Error{kErrDer, "unknown field in Name Constraints"};
        }
        if (err) {
            return err;
        }
    }
    return Error{};
}

Error DecodeSubjectAltName(const uint8_t* der, std::size_t length,
                           std::vector<GeneralName>& out) {
    Cursor root(der, length);
    Cursor seq;
    Error err = root.ReadTlv(der::kTagSequence, seq);
    if (err) {
        return err;
    }
    if (!root.empty()) {
        return Error{kErrDer, "trailing data after SubjectAltName"};
    }

    while (!seq.empty()) {
        GeneralName name;
        uint8_t tag = 0;
        bool supported = false;
        err = ParseOneGeneralName(seq, /*is_constraint=*/false, name, tag,
                                  supported);
        if (err) {
            return err;
        }
        if (supported) {
            out.push_back(std::move(name));
        }
        // Unsupported SAN name forms are skipped per RFC 5280 4.2.1.6.
    }
    return Error{};
}

namespace {

const std::array<uint8_t, 3> kCnOid = {0x55, 0x04, 0x03};

}  // namespace

Error ExtractCommonName(const uint8_t* der, std::size_t length,
                        std::string& out) {
    out.clear();
    if (length == 0U) {
        return Error{};
    }
    Cursor root(der, length);
    Cursor seq;
    Error err = root.ReadTlv(der::kTagSequence, seq);
    if (err) {
        return err;
    }
    if (!root.empty()) {
        return Error{kErrDer, "trailing data after Name"};
    }

    while (!seq.empty()) {
        RelativeDistinguishedName rdn;
        err = ParseRdn(seq, rdn);
        if (err) {
            return err;
        }
        for (const RdnAttribute& ava : rdn.attributes) {
            if (ava.oid == std::vector<uint8_t>(kCnOid.begin(),
                                                kCnOid.end()) &&
                ava.is_string) {
                out = ava.value;  // most specific (last) CN wins
            }
        }
    }
    return Error{};
}

// ---------------------------------------------------------------------------
// Path-wide constraint engine
// ---------------------------------------------------------------------------

namespace {

int TypeIndex(NameType t) {
    return static_cast<int>(t);
}

}  // namespace

Error ConstraintState::Add(const NameConstraints& nc) {
    // Group this CA's permitted subtrees by type so each type's group forms
    // one intersection term; excluded subtrees simply accumulate.
    std::vector<GeneralSubtree> per_type[5];
    for (const GeneralSubtree& sub : nc.permitted) {
        int idx = TypeIndex(sub.base.type);
        any_permitted_[idx] = true;
        per_type[idx].push_back(sub);
    }
    for (int idx = 0; idx < 5; ++idx) {
        if (!per_type[idx].empty()) {
            permitted_groups_[idx].push_back(per_type[idx]);
        }
    }
    for (const GeneralSubtree& sub : nc.excluded) {
        int idx = TypeIndex(sub.base.type);
        any_excluded_[idx] = true;
        excluded_[idx].push_back(sub);
    }
    return Error{};
}

bool ConstraintState::has_permitted(NameType t) const {
    return any_permitted_[TypeIndex(t)];
}

bool ConstraintState::has_excluded(NameType t) const {
    return any_excluded_[TypeIndex(t)];
}

Error ConstraintState::VerifyLeaf(
    const std::vector<GeneralName>& san, const uint8_t* subject_der,
    std::size_t subject_len, const std::string& subject_cn) const {

    bool san_has_dns = false;
    for (const GeneralName& name : san) {
        int idx = TypeIndex(name.type);

        if (name.type == NameType::kDns) {
            san_has_dns = true;
        }

        if (any_excluded_[idx] && MatchesAny(name, excluded_[idx])) {
            return Error{kErrConstraint,
                         "leaf name matches an excluded subtree"};
        }
        if (any_permitted_[idx] &&
            !MatchesAllGroups(name, permitted_groups_[idx])) {
            return Error{kErrConstraint,
                         "leaf name is outside all permitted subtrees"};
        }
    }

    // Wildcard/excluded-subtree intersection pass: a wildcard such as
    // "*.corp.example.com" must be rejected whenever some concrete name it
    // could issue for falls inside an excluded subtree (partial overreach).
    for (const GeneralName& name : san) {
        if (name.type == NameType::kDns && name.is_wildcard) {
            if (WildcardIntersectsExcluded(name, excluded_[TypeIndex(
                                                       NameType::kDns)])) {
                return Error{
                    kErrConstraint,
                    "wildcard SAN intersects an excluded DNS subtree"};
            }
        }
    }

    // CN fallback: only when the SAN carries no DNS entry and a DNS
    // constraint exists anywhere on the path, a domain-like subject CN must
    // satisfy the DNS permitted/excluded subtrees.
    if (!san_has_dns &&
        (any_permitted_[TypeIndex(NameType::kDns)] ||
         any_excluded_[TypeIndex(NameType::kDns)]) &&
        !subject_cn.empty()) {
        bool wildcard = false;
        if (ValidateDns(subject_cn, /*allow_wildcard=*/false, wildcard)) {
            GeneralName cn_name;
            cn_name.type = NameType::kDns;
            cn_name.text = ToLower(subject_cn);
            if (any_excluded_[TypeIndex(NameType::kDns)] &&
                MatchesAny(cn_name, excluded_[TypeIndex(NameType::kDns)])) {
                return Error{kErrConstraint,
                             "subject CN matches an excluded DNS subtree"};
            }
            if (any_permitted_[TypeIndex(NameType::kDns)] &&
                !MatchesAllGroups(
                    cn_name,
                    permitted_groups_[TypeIndex(NameType::kDns)])) {
                return Error{kErrConstraint,
                             "subject CN is outside all permitted DNS "
                             "subtrees"};
            }
        }
    }

    // directoryName constraints apply to the leaf subject DN when present.
    if (subject_der != nullptr && subject_len > 0U &&
        (any_permitted_[TypeIndex(NameType::kDirectory)] ||
         any_excluded_[TypeIndex(NameType::kDirectory)])) {
        Cursor root(subject_der, subject_len);
        Cursor seq;
        Error err = root.ReadTlv(der::kTagSequence, seq);
        if (err) {
            return err;
        }
        DistinguishedName subject_dn;
        err = ParseDistinguishedName(seq, subject_dn);
        if (err) {
            return err;
        }
        GeneralName dn_name;
        dn_name.type = NameType::kDirectory;
        dn_name.dn = std::move(subject_dn);
        int idx = TypeIndex(NameType::kDirectory);
        if (any_excluded_[idx] && MatchesAny(dn_name, excluded_[idx])) {
            return Error{kErrConstraint,
                         "subject DN matches an excluded directoryName subtree"};
        }
        if (any_permitted_[idx] &&
            !MatchesAllGroups(dn_name, permitted_groups_[idx])) {
            return Error{kErrConstraint,
                         "subject DN is outside all permitted directoryName "
                         "subtrees"};
        }
    }

    return Error{};
}

Error ConstraintState::VerifyLeaf(const std::vector<GeneralName>& san,
                                  const std::string& subject_cn) const {
    return VerifyLeaf(san, nullptr, 0U, subject_cn);
}

}  // namespace nc
