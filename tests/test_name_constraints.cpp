// Unit tests for the RFC 5280 Name Constraints library.
// The tests build raw DER with a small local encoder, exercising the public
// header + library interface only.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "nc/name_constraints.hpp"

namespace {

using Bytes = std::vector<uint8_t>;

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << what << "\n";
    }
}

void CheckOk(const nc::Error& e, const std::string& what) {
    ++g_checks;
    if (e) {
        ++g_failures;
        std::cerr << "FAIL: " << what << " (unexpected error " << e.code
                  << ": " << e.message << ")\n";
    }
}

void CheckErr(const nc::Error& e, int code, const std::string& what) {
    ++g_checks;
    if (!e) {
        ++g_failures;
        std::cerr << "FAIL: " << what << " (expected error " << code
                  << " but succeeded)\n";
    } else if (e.code != code) {
        ++g_failures;
        std::cerr << "FAIL: " << what << " (expected code " << code
                  << " got " << e.code << ": " << e.message << ")\n";
    }
}

// ---------------------------------------------------------------------------
// Minimal DER encoder
// ---------------------------------------------------------------------------

Bytes EncodeLength(std::size_t length) {
    Bytes out;
    if (length < 0x80U) {
        out.push_back(static_cast<uint8_t>(length));
        return out;
    }
    Bytes tmp;
    while (length > 0U) {
        tmp.push_back(static_cast<uint8_t>(length & 0xFFU));
        length >>= 8U;
    }
    out.push_back(static_cast<uint8_t>(0x80U | tmp.size()));
    for (auto it = tmp.rbegin(); it != tmp.rend(); ++it) {
        out.push_back(*it);
    }
    return out;
}

Bytes Tlv(uint8_t tag, const Bytes& content) {
    Bytes out;
    out.push_back(tag);
    Bytes len = EncodeLength(content.size());
    out.insert(out.end(), len.begin(), len.end());
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

Bytes Ascii(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

Bytes Seq(const Bytes& content) {
    return Tlv(0x30U, content);
}

Bytes Set(const Bytes& content) {
    return Tlv(0x31U, content);
}

Bytes Oid(const Bytes& content) {
    return Tlv(0x06U, content);
}

Bytes Utf8(const std::string& s) {
    return Tlv(0x0CU, Ascii(s));
}

Bytes Integer(unsigned long value) {
    Bytes body;
    if (value == 0UL) {
        body.push_back(0U);
    } else {
        while (value > 0UL) {
            body.push_back(static_cast<uint8_t>(value & 0xFFU));
            value >>= 8U;
        }
        std::reverse(body.begin(), body.end());
        if ((body.front() & 0x80U) != 0U) {
            body.insert(body.begin(), 0U);
        }
    }
    return Tlv(0x02U, body);
}

Bytes Context(uint8_t tag, bool constructed, const Bytes& content) {
    uint8_t byte = static_cast<uint8_t>(
        0x80U | (constructed ? 0x20U : 0x00U) | (tag & 0x1FU));
    return Tlv(byte, content);
}

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

Bytes GnDns(const std::string& name) {
    return Context(2, false, Ascii(name));
}

Bytes GnRfc822(const std::string& name) {
    return Context(1, false, Ascii(name));
}

Bytes GnUri(const std::string& uri) {
    return Context(6, false, Ascii(uri));
}

Bytes GnIp(const Bytes& addr) {
    return Context(7, false, addr);
}

Bytes GnRegisteredId() {
    // [8] registeredID wraps an OID; unsupported by this library.
    return Context(8, false, Oid(Bytes{0x55, 0x04, 0x03}));
}

Bytes CnRdn(const std::string& cn) {
    Bytes atv = Seq(Oid(Bytes{0x55, 0x04, 0x03}) + Utf8(cn));
    return Set(atv);
}

Bytes SubjectWithCn(const std::string& cn) {
    return Seq(CnRdn(cn));
}

Bytes GnDirectory(const std::string& cn) {
    return Context(4, true, SubjectWithCn(cn));
}

Bytes Subtree(const Bytes& general_name) {
    return Seq(general_name);
}

Bytes SubtreeWithMinimum(const Bytes& general_name, unsigned long minimum) {
    return Seq(general_name + Context(0, false, Integer(minimum)));
}

Bytes SubtreeWithMaximum(const Bytes& general_name, unsigned long maximum) {
    return Seq(general_name + Context(1, false, Integer(maximum)));
}

Bytes NameConstraintsDer(const Bytes& permitted, const Bytes& excluded) {
    Bytes body;
    if (!permitted.empty()) {
        body = body + Context(0, true, permitted);
    }
    if (!excluded.empty()) {
        body = body + Context(1, true, excluded);
    }
    return Seq(body);
}

Bytes SanDer(const Bytes& names) {
    return Seq(names);
}

Bytes IpAddr(std::initializer_list<uint8_t> bytes) {
    return Bytes(bytes);
}

// Builds an iPAddress constraint body: 4+4 (v4) or 16+16 (v6) octets.
Bytes IpConstraint(const Bytes& addr, const Bytes& mask) {
    Bytes out = addr;
    out.insert(out.end(), mask.begin(), mask.end());
    return out;
}

// ---------------------------------------------------------------------------
// Test groups
// ---------------------------------------------------------------------------

void TestDerStrictness() {
    Bytes valid =
        NameConstraintsDer(Subtree(GnDns("example.com")), Bytes{});
    nc::NameConstraints nc_der;
    CheckOk(nc::DecodeNameConstraints(valid.data(), valid.size(), nc_der),
            "valid Name Constraints parse");
    Check(nc_der.permitted.size() == 1U, "one permitted subtree decoded");

    Bytes min_zero =
        NameConstraintsDer(SubtreeWithMinimum(GnDns("example.com"), 0UL),
                           Bytes{});
    nc::NameConstraints nc_min;
    CheckOk(nc::DecodeNameConstraints(min_zero.data(), min_zero.size(),
                                      nc_min),
            "minimum 0 accepted");

    Bytes min_one =
        NameConstraintsDer(SubtreeWithMinimum(GnDns("example.com"), 1UL),
                           Bytes{});
    nc::NameConstraints nc_min1;
    CheckErr(nc::DecodeNameConstraints(min_one.data(), min_one.size(),
                                       nc_min1),
             nc::kErrUnsupported, "non-zero minimum rejected");

    Bytes max_present =
        NameConstraintsDer(SubtreeWithMaximum(GnDns("example.com"), 2UL),
                           Bytes{});
    nc::NameConstraints nc_max;
    CheckErr(nc::DecodeNameConstraints(max_present.data(), max_present.size(),
                                       nc_max),
             nc::kErrUnsupported, "maximum rejected");

    // BER indefinite length: overwrite the SEQUENCE length byte (index 1).
    Bytes indefinite = valid;
    indefinite[1] = 0x80U;
    nc::NameConstraints nc_ind;
    CheckErr(nc::DecodeNameConstraints(indefinite.data(), indefinite.size(),
                                       nc_ind),
             nc::kErrDer, "BER indefinite length rejected");

    CheckErr(nc::DecodeNameConstraints(valid.data(), valid.size() - 2U,
                                       nc_ind),
             nc::kErrDer, "truncated DER rejected");

    Bytes unsupported =
        NameConstraintsDer(Subtree(GnRegisteredId()), Bytes{});
    nc::NameConstraints nc_unsup;
    CheckErr(nc::DecodeNameConstraints(unsupported.data(), unsupported.size(),
                                       nc_unsup),
             nc::kErrUnsupported,
             "unsupported GeneralName in constraints fails closed");

    Bytes unknown_field = Seq(Context(2, true, Subtree(GnDns("a.b"))));
    nc::NameConstraints nc_unknown;
    CheckErr(nc::DecodeNameConstraints(unknown_field.data(),
                                       unknown_field.size(), nc_unknown),
             nc::kErrDer, "unknown Name Constraints field rejected");
}

void TestDnsSemantics() {
    Bytes der = NameConstraintsDer(Subtree(GnDns("example.com")), Bytes{});
    nc::NameConstraints permit;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), permit),
            "parse example.com permit");

    Bytes dot_der =
        NameConstraintsDer(Subtree(GnDns(".example.com")), Bytes{});
    nc::NameConstraints dot_permit;
    CheckOk(nc::DecodeNameConstraints(dot_der.data(), dot_der.size(),
                                      dot_permit),
            "parse .example.com permit");

    auto leaf_dns = [](const std::string& name) {
        Bytes san = SanDer(GnDns(name));
        std::vector<nc::GeneralName> names;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                "SAN parse " + name);
        return names;
    };

    auto run = [&](const nc::NameConstraints& c,
                   const std::vector<nc::GeneralName>& names) {
        nc::ConstraintState state;
        CheckOk(state.Add(c), "add constraints");
        return state.VerifyLeaf(names, "");
    };

    Check(!run(permit, leaf_dns("example.com")),
          "example.com matches bare domain");
    Check(!run(permit, leaf_dns("www.example.com")),
          "example.com matches sub-domain");
    Check(!run(permit, leaf_dns("WWW.Example.COM")),
          "DNS matching is case insensitive");
    Check(!!run(permit, leaf_dns("evil.org")),
          "example.com rejects foreign domain");

    Check(!!run(dot_permit, leaf_dns("example.com")),
          ".example.com rejects bare domain");
    Check(!run(dot_permit, leaf_dns("www.example.com")),
          ".example.com accepts sub-domain");

    const std::vector<std::string> bad = {
        std::string("bad\0.example.com", 16),
        "a..example.com",
        "example.com.",
        "*.com",
        "a*b.example.com",
        "exa mple.com",
        "-bad.example.com",
    };
    for (const std::string& name : bad) {
        Bytes san = SanDer(GnDns(name));
        std::vector<nc::GeneralName> names;
        CheckErr(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                 nc::kErrName, "malformed DNS rejected: " + name);
    }
}

void TestExcludedPriority() {
    Bytes der = NameConstraintsDer(Subtree(GnDns("example.com")),
                                   Subtree(GnDns("admin.example.com")));
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse permit+exclude");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add mixed constraints");

    Bytes ok_san = SanDer(GnDns("www.example.com"));
    std::vector<nc::GeneralName> ok_names;
    CheckOk(nc::DecodeSubjectAltName(ok_san.data(), ok_san.size(), ok_names),
            "parse ok SAN");
    Check(!state.VerifyLeaf(ok_names, ""),
          "non-excluded sub-domain accepted");

    Bytes bad_san = SanDer(GnDns("admin.example.com"));
    std::vector<nc::GeneralName> bad_names;
    CheckOk(nc::DecodeSubjectAltName(bad_san.data(), bad_san.size(),
                                     bad_names),
            "parse excluded SAN");
    CheckErr(state.VerifyLeaf(bad_names, ""), nc::kErrConstraint,
             "excluded subtree wins over permitted");
}

void TestMultiLevelIntersection() {
    Bytes root_der =
        NameConstraintsDer(Subtree(GnDns("example.com")), Bytes{});
    Bytes sub_der = NameConstraintsDer(Subtree(GnDns("corp.example.com")),
                                       Bytes{});
    nc::NameConstraints root;
    nc::NameConstraints sub;
    CheckOk(nc::DecodeNameConstraints(root_der.data(), root_der.size(), root),
            "parse root constraints");
    CheckOk(nc::DecodeNameConstraints(sub_der.data(), sub_der.size(), sub),
            "parse sub constraints");

    nc::ConstraintState state;
    CheckOk(state.Add(root), "add root");
    CheckOk(state.Add(sub), "add sub (intersection)");

    auto verify_dns = [&](const std::string& name) {
        Bytes san = SanDer(GnDns(name));
        std::vector<nc::GeneralName> names;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                "parse SAN " + name);
        return state.VerifyLeaf(names, "");
    };

    Check(!verify_dns("host.corp.example.com"),
          "intersection permits corp sub-domain");
    Check(!!verify_dns("www.example.com"),
          "intersection rejects name narrowed out by sub CA permit");
    Check(!!verify_dns("sibling.corp.example.com.evil.org"),
          "suffix-confusable name rejected by sub CA permit");

    Bytes excl_der = NameConstraintsDer(
        Bytes{}, Subtree(GnDns("admin.corp.example.com")));
    nc::NameConstraints excl;
    CheckOk(nc::DecodeNameConstraints(excl_der.data(), excl_der.size(), excl),
            "parse third-level exclusion");
    CheckOk(state.Add(excl), "add exclusion (union)");

    Check(!!verify_dns("admin.corp.example.com"),
          "union of exclusions blocks forbidden host");
    Check(!verify_dns("host.corp.example.com"),
          "other hosts remain permitted after union");
}

void TestIpConstraints() {
    // Exclude 10.0.0.0/8: address 10.0.0.0 + mask 255.0.0.0.
    Bytes v4_excl =
        IpConstraint(IpAddr({10, 0, 0, 0}), IpAddr({255, 0, 0, 0}));
    Bytes der = NameConstraintsDer(Bytes{}, Subtree(GnIp(v4_excl)));
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse IPv4 /8 exclusion");

    nc::ConstraintState state;
    CheckOk(state.Add(c), "add IP exclusion");

    auto verify_ip = [&](const Bytes& addr) {
        Bytes san = SanDer(GnIp(addr));
        std::vector<nc::GeneralName> names;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                "parse IP SAN");
        return state.VerifyLeaf(names, "");
    };

    Check(!!verify_ip(IpAddr({10, 1, 2, 3})),
          "10.1.2.3 blocked by 10.0.0.0/8");
    Check(!verify_ip(IpAddr({192, 168, 1, 1})),
          "192.168.1.1 not blocked by 10.0.0.0/8");

    // Non-contiguous mask 255.0.255.0 must be rejected at parse time.
    Bytes bad_mask =
        IpConstraint(IpAddr({10, 0, 0, 0}), IpAddr({255, 0, 255, 0}));
    Bytes bad_der = NameConstraintsDer(Subtree(GnIp(bad_mask)), Bytes{});
    nc::NameConstraints c_bad;
    CheckErr(nc::DecodeNameConstraints(bad_der.data(), bad_der.size(),
                                       c_bad),
             nc::kErrName, "non-contiguous IPv4 mask rejected");

    // IPv6 non-contiguous mask (prefix bits then a zero then one bits).
    Bytes v6_addr(16, 0);
    Bytes v6_mask(32, 0);
    for (int i = 0; i < 10; ++i) {
        v6_mask[static_cast<std::size_t>(i)] = 0xFFU;
    }
    v6_mask[10] = 0x0FU;  // 1111 followed by zero/one bits lower down
    Bytes bad_v6_der = NameConstraintsDer(
        Subtree(GnIp(IpConstraint(v6_addr, v6_mask))), Bytes{});
    nc::NameConstraints c_v6_bad;
    CheckErr(nc::DecodeNameConstraints(bad_v6_der.data(), bad_v6_der.size(),
                                       c_v6_bad),
             nc::kErrName, "non-contiguous IPv6 mask rejected");

    // Wrong-length iPAddress constraint rejected.
    Bytes weird = IpAddr({1, 2, 3});
    Bytes weird_der =
        NameConstraintsDer(Subtree(GnIp(weird)), Bytes{});
    nc::NameConstraints c_weird;
    CheckErr(nc::DecodeNameConstraints(weird_der.data(), weird_der.size(),
                                       c_weird),
             nc::kErrName, "illegal iPAddress length rejected");
}

void TestIpv4MappedBypass() {
    // Exclude the IPv4 private range 192.168.0.0/16 at the v4 level.
    Bytes v4_excl = IpConstraint(IpAddr({192, 168, 0, 0}),
                                 IpAddr({255, 255, 0, 0}));
    Bytes der = NameConstraintsDer(Bytes{}, Subtree(GnIp(v4_excl)));
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse 192.168/16 exclusion");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add v4 exclusion");

    // Attacker presents ::ffff:192.168.1.1 (16 bytes).
    Bytes mapped(16, 0);
    mapped[10] = 0xFFU;
    mapped[11] = 0xFFU;
    mapped[12] = 192U;
    mapped[13] = 168U;
    mapped[14] = 1U;
    mapped[15] = 1U;

    Bytes san = SanDer(GnIp(mapped));
    std::vector<nc::GeneralName> names;
    CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
            "parse IPv4-mapped IPv6 SAN");
    CheckErr(state.VerifyLeaf(names, ""), nc::kErrConstraint,
             "IPv4-mapped IPv6 cannot bypass v4 exclusion");

    // Reverse direction: a v4-mapped v6 exclusion catches a plain v4 SAN.
    // Address ::ffff:172.16.0.0 with mask /112.
    Bytes v6_excl(32, 0);
    v6_excl[10] = 0xFFU;
    v6_excl[11] = 0xFFU;
    v6_excl[12] = 172U;
    v6_excl[13] = 16U;
    for (int i = 0; i < 14; ++i) {
        v6_excl[16U + static_cast<std::size_t>(i)] = 0xFFU;  // /112 mask
    }
    Bytes v6_der = NameConstraintsDer(Bytes{}, Subtree(GnIp(v6_excl)));
    nc::NameConstraints c6;
    CheckOk(nc::DecodeNameConstraints(v6_der.data(), v6_der.size(), c6),
            "parse v6-mapped v4 exclusion");
    nc::ConstraintState state6;
    CheckOk(state6.Add(c6), "add v6-mapped exclusion");

    Bytes v4_san = SanDer(GnIp(IpAddr({172, 16, 5, 9})));
    std::vector<nc::GeneralName> v4_names;
    CheckOk(nc::DecodeSubjectAltName(v4_san.data(), v4_san.size(),
                                     v4_names),
            "parse plain v4 SAN");
    CheckErr(state6.VerifyLeaf(v4_names, ""), nc::kErrConstraint,
             "plain IPv4 address caught by v4-mapped v6 exclusion");
}

void TestRfc822Semantics() {
    // Host-domain constraint plus a dot-prefixed sub-domain constraint.
    Bytes permitted =
        Subtree(GnRfc822("example.com")) +
        Subtree(GnRfc822(".mail.example.org"));
    Bytes der = NameConstraintsDer(permitted, Bytes{});
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse rfc822 constraints");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add mail constraints");

    auto verify_mail = [&](const std::string& mailbox) {
        Bytes san = SanDer(GnRfc822(mailbox));
        std::vector<nc::GeneralName> names;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                "parse mailbox SAN " + mailbox);
        return state.VerifyLeaf(names, "");
    };

    Check(!verify_mail("alice@example.com"),
          "bare domain constraint matches mailbox at that host");
    Check(!verify_mail("bob@sub.example.com"),
          "bare domain constraint matches sub-domain mailbox");
    Check(!verify_mail("carol@host.mail.example.org"),
          "dot constraint matches deeper sub-domain");
    Check(!!verify_mail("dave@mail.example.org"),
          "dot constraint rejects the exact host");
    Check(!!verify_mail("eve@evil.net"),
          "foreign mailbox rejected");

    // Exact mailbox exclusion.
    Bytes excl_der = NameConstraintsDer(
        Bytes{}, Subtree(GnRfc822("root@example.com")));
    nc::NameConstraints excl;
    CheckOk(nc::DecodeNameConstraints(excl_der.data(), excl_der.size(),
                                      excl),
            "parse mailbox exclusion");
    nc::ConstraintState estate;
    CheckOk(estate.Add(excl), "add mailbox exclusion");

    auto verify_excluded = [&](const std::string& mailbox) {
        Bytes san = SanDer(GnRfc822(mailbox));
        std::vector<nc::GeneralName> names;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
                "parse mailbox SAN " + mailbox);
        return estate.VerifyLeaf(names, "");
    };
    Check(!!verify_excluded("root@example.com"),
          "exact mailbox excluded");
    Check(!verify_excluded("other@example.com"),
          "other mailbox unaffected by exact exclusion");
}

void TestUriAuthorityConfusion() {
    Bytes der =
        NameConstraintsDer(Subtree(GnUri("example.com")), Bytes{});
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse URI host constraint");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add URI constraint");

    auto verify_uri = [&](const std::string& uri) {
        Bytes san = SanDer(GnUri(uri));
        std::vector<nc::GeneralName> names;
        nc::Error parse_err =
            nc::DecodeSubjectAltName(san.data(), san.size(), names);
        if (parse_err) {
            return parse_err;
        }
        return state.VerifyLeaf(names, "");
    };

    Check(!verify_uri("https://www.example.com/path"),
          "legitimate URI sub-domain accepted");
    Check(!!verify_uri("https://user@evil.com/"),
          "userinfo@ authority confusion rejected");
    Check(!!verify_uri("https://example.com:8443/"),
          "port suffix rejected");
    Check(!!verify_uri("https://[2001:db8::1]/"),
          "IPv6 literal authority rejected");
    Check(!!verify_uri("https://evil.com/"),
          "foreign URI host rejected");
}

void TestWildcardExclusionIntersection() {
    // Permit corp.example.com, exclude admin.corp.example.com.
    Bytes der = NameConstraintsDer(
        Subtree(GnDns("corp.example.com")),
        Subtree(GnDns("admin.corp.example.com")));
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse wildcard test constraints");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add constraints");

    Bytes wildcard_san = SanDer(GnDns("*.corp.example.com"));
    std::vector<nc::GeneralName> names;
    CheckOk(nc::DecodeSubjectAltName(wildcard_san.data(),
                                     wildcard_san.size(), names),
            "parse wildcard SAN");
    Check(names.size() == 1U && names[0].is_wildcard,
          "wildcard marker set on SAN entry");
    CheckErr(state.VerifyLeaf(names, ""), nc::kErrConstraint,
             "wildcard intersecting excluded subtree is blocked");

    // Without the exclusion the same wildcard is permitted.
    Bytes permit_only =
        NameConstraintsDer(Subtree(GnDns("corp.example.com")), Bytes{});
    nc::NameConstraints c2;
    CheckOk(nc::DecodeNameConstraints(permit_only.data(),
                                      permit_only.size(), c2),
            "parse permit-only constraints");
    nc::ConstraintState state2;
    CheckOk(state2.Add(c2), "add permit-only");
    Check(!state2.VerifyLeaf(names, ""),
          "wildcard accepted when no excluded subtree intersects");

    // A deeper exclusion the wildcard cannot reach must not block it.
    Bytes deep = NameConstraintsDer(
        Subtree(GnDns("corp.example.com")),
        Subtree(GnDns("host.admin.corp.example.com")));
    nc::NameConstraints c3;
    CheckOk(nc::DecodeNameConstraints(deep.data(), deep.size(), c3),
            "parse deeper exclusion");
    nc::ConstraintState state3;
    CheckOk(state3.Add(c3), "add deeper exclusion");
    Check(!state3.VerifyLeaf(names, ""),
          "exclusion two labels below base is unreachable by wildcard");

    // Leading-dot exclusion equal to the base only covers strict sub-domains
    // that a single-label wildcard cannot issue, so it does not intersect.
    Bytes dot_excl = NameConstraintsDer(
        Subtree(GnDns("corp.example.com")),
        Subtree(GnDns(".admin.corp.example.com")));
    nc::NameConstraints c4;
    CheckOk(nc::DecodeNameConstraints(dot_excl.data(), dot_excl.size(),
                                      c4),
            "parse dot exclusion");
    nc::ConstraintState state4;
    CheckOk(state4.Add(c4), "add dot exclusion");
    Check(!state4.VerifyLeaf(names, ""),
          "dot-prefixed equal-base exclusion does not intersect wildcard");

    // But a deeper dot-prefixed exclusion under the base does intersect.
    Bytes dot_deep = NameConstraintsDer(
        Subtree(GnDns("corp.example.com")),
        Subtree(GnDns(".corp.example.com")));
    nc::NameConstraints c5;
    CheckOk(nc::DecodeNameConstraints(dot_deep.data(), dot_deep.size(), c5),
            "parse deeper dot exclusion");
    nc::ConstraintState state5;
    CheckOk(state5.Add(c5), "add deeper dot exclusion");
    CheckErr(state5.VerifyLeaf(names, ""), nc::kErrConstraint,
             "dot-prefixed sub-tree of the wildcard base intersects");
}

void TestCnFallback() {
    Bytes der =
        NameConstraintsDer(Subtree(GnDns("example.com")), Bytes{});
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse CN-fallback constraints");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add DNS constraints");

    // No SAN, domain-like CN inside the permitted tree.
    Bytes subject = SubjectWithCn("www.example.com");
    std::string cn;
    CheckOk(nc::ExtractCommonName(subject.data(), subject.size(), cn),
            "extract CN");
    Check(cn == "www.example.com", "CN value decoded");
    Check(!state.VerifyLeaf(std::vector<nc::GeneralName>{}, subject.data(),
                           subject.size(), cn),
          "domain-like CN constrained when SAN absent");

    Bytes bad_subject = SubjectWithCn("www.evil.org");
    std::string bad_cn;
    CheckOk(nc::ExtractCommonName(bad_subject.data(), bad_subject.size(),
                                  bad_cn),
            "extract foreign CN");
    CheckErr(state.VerifyLeaf(std::vector<nc::GeneralName>{},
                              bad_subject.data(), bad_subject.size(),
                              bad_cn),
             nc::kErrConstraint,
             "foreign CN rejected via DNS constraints");

    // When a DNS SAN is present, the CN fallback must not run.
    Bytes san = SanDer(GnDns("host.example.com"));
    std::vector<nc::GeneralName> names;
    CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), names),
            "parse fallback SAN");
    Check(!state.VerifyLeaf(names, bad_subject.data(), bad_subject.size(),
                           bad_cn),
          "CN ignored once a DNS SAN exists");
}

void TestDirectoryName() {
    Bytes der = NameConstraintsDer(Subtree(GnDirectory("Example Corp")),
                                   Bytes{});
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse directoryName constraint");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add DN constraint");

    // Subject whose outer RDN is CN=Example Corp, with an inner CN.
    Bytes full_subject = Seq(CnRdn("Example Corp") + CnRdn("host"));
    std::string cn;
    CheckOk(nc::ExtractCommonName(full_subject.data(), full_subject.size(),
                                  cn),
            "extract most specific CN");
    Check(cn == "host", "most specific CN wins");
    Check(!state.VerifyLeaf(std::vector<nc::GeneralName>{},
                            full_subject.data(), full_subject.size(), cn),
          "subject DN within directoryName constraint");

    Bytes foreign_subject = SubjectWithCn("host.example.com");
    CheckErr(state.VerifyLeaf(std::vector<nc::GeneralName>{},
                              foreign_subject.data(), foreign_subject.size(),
                              "host.example.com"),
             nc::kErrConstraint, "foreign subject DN rejected");
}

void TestSanEdgeCases() {
    // An unsupported SAN tag ([3] x400Address) must be ignored, while the
    // supported DNS entry is still enforced.
    Bytes x400 = Context(3, true, Seq(Bytes{}));
    Bytes mixed_san = SanDer(x400 + GnDns("host.example.com"));
    std::vector<nc::GeneralName> names;
    CheckOk(nc::DecodeSubjectAltName(mixed_san.data(), mixed_san.size(),
                                     names),
            "SAN with unsupported tag still parses");
    Check(names.size() == 1U, "unsupported SAN entry skipped, DNS retained");

    Bytes der = NameConstraintsDer(Subtree(GnDns("example.com")),
                                   Subtree(GnDns("bad.example.com")));
    nc::NameConstraints c;
    CheckOk(nc::DecodeNameConstraints(der.data(), der.size(), c),
            "parse multi-SAN constraints");
    nc::ConstraintState state;
    CheckOk(state.Add(c), "add multi-SAN constraints");

    // Two DNS entries, one of which falls in an excluded subtree.
    Bytes two = SanDer(GnDns("good.example.com") +
                       GnDns("bad.example.com"));
    std::vector<nc::GeneralName> two_names;
    CheckOk(nc::DecodeSubjectAltName(two.data(), two.size(), two_names),
            "parse two-entry SAN");
    CheckErr(state.VerifyLeaf(two_names, ""), nc::kErrConstraint,
             "one excluded entry among several rejects the leaf");

    // Dot-prefixed URI host constraint matches only sub-domains.
    Bytes uri_der =
        NameConstraintsDer(Subtree(GnUri(".example.com")), Bytes{});
    nc::NameConstraints uri_c;
    CheckOk(nc::DecodeNameConstraints(uri_der.data(), uri_der.size(),
                                      uri_c),
            "parse dot URI constraint");
    nc::ConstraintState uri_state;
    CheckOk(uri_state.Add(uri_c), "add dot URI constraint");

    auto verify_uri = [&](const std::string& uri) {
        Bytes san = SanDer(GnUri(uri));
        std::vector<nc::GeneralName> gn;
        CheckOk(nc::DecodeSubjectAltName(san.data(), san.size(), gn),
                "parse URI SAN " + uri);
        return uri_state.VerifyLeaf(gn, "");
    };
    Check(!verify_uri("https://api.example.com/v1"),
          "dot URI constraint accepts sub-domain");
    Check(!!verify_uri("https://example.com/"),
          "dot URI constraint rejects bare host");

    // directoryName carried inside the SAN is matched against DN constraints.
    Bytes dn_der =
        NameConstraintsDer(Subtree(GnDirectory("Federation Root")), Bytes{});
    nc::NameConstraints dn_c;
    CheckOk(nc::DecodeNameConstraints(dn_der.data(), dn_der.size(), dn_c),
            "parse SAN directoryName constraint");
    nc::ConstraintState dn_state;
    CheckOk(dn_state.Add(dn_c), "add SAN DN constraint");

    Bytes dn_san = SanDer(GnDirectory("Federation Root"));
    std::vector<nc::GeneralName> dn_names;
    CheckOk(nc::DecodeSubjectAltName(dn_san.data(), dn_san.size(), dn_names),
            "parse directoryName SAN");
    Check(dn_names.size() == 1U &&
              dn_names[0].type == nc::NameType::kDirectory,
          "directoryName SAN decoded");
    Check(!dn_state.VerifyLeaf(dn_names, ""),
          "directoryName SAN within constraint accepted");

    Bytes foreign_dn = SanDer(GnDirectory("Other Org"));
    std::vector<nc::GeneralName> foreign_names;
    CheckOk(nc::DecodeSubjectAltName(foreign_dn.data(), foreign_dn.size(),
                                     foreign_names),
            "parse foreign directoryName SAN");
    CheckErr(dn_state.VerifyLeaf(foreign_names, ""),
             nc::kErrConstraint,
             "foreign directoryName SAN rejected");
}

}  // namespace

int main() {
    TestDerStrictness();
    TestDnsSemantics();
    TestExcludedPriority();
    TestMultiLevelIntersection();
    TestIpConstraints();
    TestIpv4MappedBypass();
    TestRfc822Semantics();
    TestUriAuthorityConfusion();
    TestWildcardExclusionIntersection();
    TestCnFallback();
    TestDirectoryName();
    TestSanEdgeCases();

    std::cout << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
