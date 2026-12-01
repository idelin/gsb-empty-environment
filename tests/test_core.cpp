// Core behavioral tests for the RFC 5280 Name Constraints library:
//   * three-level CA permitted-intersection / excluded-union propagation
//   * initial unrestricted -> tightened -> empty intersection (deny all)
//   * DNS case-insensitivity and label-boundary suffix blocking
//     (notexample.com vs example.com)
//   * wildcard crossing excludedSubtrees (*.example.com / *.com)
//   * IPv4-mapped IPv6 bypass of IPv4 excluded constraints
//   * rfc822 exact mailbox and domain suffix matching
//   * URI host and directoryName matching/intersection
//   * Subject CN fallback when no dNSName SAN is present

#include "name_constraints/name_constraints.hpp"
#include "test_framework.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace ncv;

namespace {

SanName dns_name(std::string value) {
    SanName name;
    name.kind = NameKind::Dns;
    name.text = std::move(value);
    return name;
}

SanName ip_name(Bytes bytes) {
    SanName name;
    name.kind = NameKind::Ip;
    name.ip = std::move(bytes);
    return name;
}

SanName rfc822_name(std::string value) {
    SanName name;
    name.kind = NameKind::Rfc822;
    name.text = std::move(value);
    return name;
}

SanName uri_name(std::string value) {
    SanName name;
    name.kind = NameKind::Uri;
    name.text = std::move(value);
    return name;
}

const Bytes kMapped10_0_0_1 = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0x0A, 0x00, 0x00, 0x01};
const Bytes kMapped192_168_1_1 = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xC0, 0xA8, 0x01, 0x01};
const Bytes kIpv6Loopback = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};

} // namespace

void test_dns_boundary_and_case() {
    const Subtree base = make_dns_subtree("example.com");
    NCV_CHECK(dns_matches_subtree("example.com", base));
    NCV_CHECK(dns_matches_subtree("EXAMPLE.COM", base));
    NCV_CHECK(dns_matches_subtree("Example.Com", base));
    NCV_CHECK(dns_matches_subtree("www.example.com", base));
    NCV_CHECK(dns_matches_subtree("Www.Example.COM", base));
    NCV_CHECK(dns_matches_subtree("a.b.c.example.com", base));

    // The headline suffix-bypass attempt: a different domain ending in the
    // constraint string must NOT be treated as a subdomain.
    NCV_CHECK(!dns_matches_subtree("notexample.com", base));
    NCV_CHECK(!dns_matches_subtree("notexample.com", make_dns_subtree("example.com")));
    NCV_CHECK(!dns_matches_subtree("evil-example.com", base));
    NCV_CHECK(!dns_matches_subtree("example.com.evil.com", base));
    NCV_CHECK(!dns_matches_subtree("exampleorg.com", base));
    NCV_CHECK(!dns_matches_subtree("xexample.com", base));

    // Leading-dot constraint form keeps the label boundary semantics.
    const Subtree dotted = make_dns_subtree(".example.com");
    NCV_CHECK(dotted.leading_dot);
    NCV_CHECK(dns_matches_subtree("www.example.com", dotted));
    NCV_CHECK(dns_matches_subtree("example.com", dotted));
    NCV_CHECK(!dns_matches_subtree("notexample.com", dotted));

    // Direct boundary primitive.
    NCV_CHECK(dns_label_subtree_match("api.example.com", "example.com"));
    NCV_CHECK(dns_label_subtree_match("example.com", "example.com"));
    NCV_CHECK(!dns_label_subtree_match("notexample.com", "example.com"));
    NCV_CHECK(!dns_label_subtree_match("com", "example.com"));
}

void test_three_level_propagation() {
    NameConstraints root;
    root.permitted = {make_dns_subtree("example.com")};
    root.excluded = {make_dns_subtree("root-bad.example.com")};

    NameConstraints ca1;
    ca1.permitted = {
        make_dns_subtree("example.com"),
        make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 0, 0}),
    };
    ca1.excluded = {
        make_dns_subtree("ca1-bad.example.com"),
        make_ipv4_subtree({192, 168, 0, 0}, {255, 255, 0, 0}),
    };

    NameConstraints ca2;
    ca2.permitted = {
        make_dns_subtree("api.example.com"),
        make_ipv4_subtree({10, 1, 0, 0}, {255, 255, 0, 0}),
    };
    ca2.excluded = {
        make_dns_subtree("admin.api.example.com"),
        make_ipv4_subtree({10, 2, 0, 0}, {255, 255, 0, 0}),
    };

    ChainPolicy policy({root, ca1, ca2});
    const EffectiveConstraints& effective = policy.effective();

    const TypeState& dns_state = effective.state(NameKind::Dns);
    NCV_CHECK_EQ(static_cast<int>(dns_state.permit),
                 static_cast<int>(PermitMode::AllowedList));
    NCV_CHECK_EQ(dns_state.permitted.size(), 1U);
    NCV_CHECK(dns_state.permitted[0].semantic_equal(
        make_dns_subtree("api.example.com")));
    NCV_CHECK_EQ(dns_state.excluded.size(), 3U);

    const TypeState& ip_state = effective.state(NameKind::Ip);
    NCV_CHECK_EQ(ip_state.permitted.size(), 1U);
    NCV_CHECK(ip_state.permitted[0].ip.address ==
              Bytes({10, 1, 0, 0}));
    NCV_CHECK_EQ(ip_state.permitted[0].ip.prefix_length, 16);
    NCV_CHECK_EQ(ip_state.excluded.size(), 2U);

    auto expect_allowed = [&](const SanName& name) {
        Violation violation;
        const bool allowed = policy.evaluate(name, &violation);
        if (!allowed) {
            std::fprintf(stderr, "    unexpected denial: %s\n",
                         violation.detail.c_str());
        }
        NCV_CHECK(allowed);
    };
    auto expect_denied = [&](const SanName& name,
                             Violation::Reason expected) {
        Violation violation;
        const bool allowed = policy.evaluate(name, &violation);
        NCV_CHECK(!allowed);
        NCV_CHECK_EQ(static_cast<int>(violation.reason),
                     static_cast<int>(expected));
    };

    // Intersection tightened the DNS permitted scope to api.example.com.
    expect_allowed(dns_name("api.example.com"));
    expect_allowed(dns_name("www.api.example.com"));
    expect_denied(dns_name("example.com"), Violation::Reason::NotPermitted);
    expect_denied(dns_name("notapi.example.com"),
                  Violation::Reason::NotPermitted);

    // Excluded union across all three levels wins.
    expect_denied(dns_name("admin.api.example.com"),
                  Violation::Reason::Excluded);
    expect_denied(dns_name("root-bad.example.com"),
                  Violation::Reason::Excluded);
    expect_denied(dns_name("ca1-bad.example.com"),
                  Violation::Reason::Excluded);

    // IP intersection 10/8 ∩ 10.1/16 = 10.1/16; excluded union accumulates.
    expect_allowed(ip_name({10, 1, 2, 3}));
    expect_allowed(ip_name({10, 1, 255, 255}));
    expect_denied(ip_name({10, 0, 0, 1}),
                  Violation::Reason::NotPermitted);
    expect_denied(ip_name({10, 2, 3, 4}), Violation::Reason::Excluded);
    expect_denied(ip_name({192, 168, 1, 1}), Violation::Reason::Excluded);

    // Whole-leaf report aggregates every failing SAN.
    LeafCertificate leaf;
    leaf.san = {
        dns_name("api.example.com"),
        dns_name("admin.api.example.com"),
        ip_name({10, 2, 0, 1}),
    };
    ValidationReport report = policy.validate_leaf(leaf);
    NCV_CHECK(!report.ok);
    NCV_CHECK_EQ(report.violations.size(), 2U);
}

void test_unrestricted_tighten_empty_intersection() {
    ChainPolicy open_policy;
    NCV_CHECK(open_policy.effective().state(NameKind::Dns).permit ==
              PermitMode::Unrestricted);
    NCV_CHECK(open_policy.evaluate(dns_name("anything.at.all")));

    NameConstraints first;
    first.permitted = {make_dns_subtree("example.com")};
    ChainPolicy policy;
    policy.add_ca_constraints(first);
    NCV_CHECK_EQ(static_cast<int>(policy.effective().state(NameKind::Dns).permit),
                 static_cast<int>(PermitMode::AllowedList));
    NCV_CHECK(policy.evaluate(dns_name("www.example.com")));
    NCV_CHECK(!policy.evaluate(dns_name("example.org")));

    // A subordinate CA tightening to a disjoint domain collapses the
    // permitted intersection to empty: the whole DNS type is forbidden.
    NameConstraints disjoint;
    disjoint.permitted = {make_dns_subtree("example.org")};
    policy.add_ca_constraints(disjoint);
    const TypeState& state = policy.effective().state(NameKind::Dns);
    NCV_CHECK_EQ(static_cast<int>(state.permit),
                 static_cast<int>(PermitMode::DenyAll));
    NCV_CHECK(state.permitted.empty());

    Violation violation;
    NCV_CHECK(!policy.evaluate(dns_name("www.example.com"), &violation));
    NCV_CHECK_EQ(static_cast<int>(violation.reason),
                 static_cast<int>(Violation::Reason::DenyAllType));
    Violation other;
    NCV_CHECK(!policy.evaluate(dns_name("example.org"), &other));
    NCV_CHECK_EQ(static_cast<int>(other.reason),
                 static_cast<int>(Violation::Reason::DenyAllType));

    // DenyAll is sticky: another level cannot re-open the type.
    NameConstraints reopen;
    reopen.permitted = {make_dns_subtree("example.com")};
    policy.add_ca_constraints(reopen);
    NCV_CHECK(policy.effective().state(NameKind::Dns).permit ==
              PermitMode::DenyAll);
}

void test_notexample_bypass_blocked() {
    NameConstraints nc;
    nc.permitted = {make_dns_subtree("example.com")};
    ChainPolicy policy({nc});

    LeafCertificate leaf;
    leaf.san = {dns_name("notexample.com")};
    ValidationReport report = policy.validate_leaf(leaf);
    NCV_CHECK(!report.ok);
    NCV_CHECK_EQ(report.violations.size(), 1U);
    NCV_CHECK_EQ(static_cast<int>(report.violations[0].reason),
                 static_cast<int>(Violation::Reason::NotPermitted));

    // Control: the legitimate apex and a real subdomain pass.
    for (const std::string& allowed :
         {"example.com", "www.example.com", "api.v2.example.com"}) {
        NCV_CHECK(policy.evaluate(dns_name(allowed)));
    }
}

void test_wildcard_crosses_excluded() {
    // Scenario from the task: excluded admin.example.com while the subordinate
    // CA issues *.example.com, which can be instantiated as admin.example.com.
    NameConstraints nc;
    nc.permitted = {make_dns_subtree("example.com")};
    nc.excluded = {make_dns_subtree("admin.example.com")};
    ChainPolicy policy({nc});

    Violation wildcard_violation;
    NCV_CHECK(!policy.evaluate(dns_name("*.example.com"), &wildcard_violation));
    NCV_CHECK_EQ(static_cast<int>(wildcard_violation.reason),
                 static_cast<int>(Violation::Reason::WildcardCoversExcluded));
    NCV_CHECK(wildcard_violation.constraint.find("admin.example.com") !=
              std::string::npos);

    Violation admin_violation;
    NCV_CHECK(!policy.evaluate(dns_name("admin.example.com"), &admin_violation));
    NCV_CHECK_EQ(static_cast<int>(admin_violation.reason),
                 static_cast<int>(Violation::Reason::Excluded));

    // The wildcard still covers legitimate one-label children other than the
    // carved-out admin name, but the certificate namespace as a whole is
    // rejected because it can reach the excluded name.
    LeafCertificate leaf;
    leaf.san = {dns_name("*.example.com")};
    NCV_CHECK(!policy.validate_leaf(leaf).ok);

    // Without the admin exclusion the well-scoped wildcard is acceptable.
    NameConstraints scoped;
    scoped.permitted = {make_dns_subtree("example.com")};
    ChainPolicy scoped_policy({scoped});
    Violation ok_wildcard;
    NCV_CHECK(scoped_policy.evaluate(dns_name("*.example.com"), &ok_wildcard));

    // *.com is far broader than a permitted example.com subtree.
    Violation com_wildcard;
    NCV_CHECK(!scoped_policy.evaluate(dns_name("*.com"), &com_wildcard));
    NCV_CHECK_EQ(static_cast<int>(com_wildcard.reason),
                 static_cast<int>(Violation::Reason::WildcardOutsidePermitted));

    // *.com can instantiate example.com which is explicitly excluded.
    NameConstraints exclude_example;
    exclude_example.excluded = {make_dns_subtree("example.com")};
    ChainPolicy exclude_policy({exclude_example});
    Violation cross;
    NCV_CHECK(!exclude_policy.evaluate(dns_name("*.com"), &cross));
    NCV_CHECK_EQ(static_cast<int>(cross.reason),
                 static_cast<int>(Violation::Reason::WildcardCoversExcluded));

    // A permitted base above the wildcard suffix covers the namespace.
    NameConstraints broad;
    broad.permitted = {make_dns_subtree("com")};
    ChainPolicy broad_policy({broad});
    NCV_CHECK(broad_policy.evaluate(dns_name("*.example.com")));

    // Unsupported wildcard shapes fail closed.
    NCV_CHECK(!policy.evaluate(dns_name("foo.*.example.com")));
    NCV_CHECK(!policy.evaluate(dns_name("*")));
    NCV_CHECK(!policy.evaluate(dns_name("*.example.com.evil")));
}

void test_ipv4_mapped_ipv6_bypass() {
    NameConstraints nc;
    nc.excluded = {make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 0, 0})};
    ChainPolicy policy({nc});

    NCV_CHECK(is_ipv4_mapped_ipv6(kMapped10_0_0_1));
    NCV_CHECK(unwrap_ipv4_mapped(kMapped10_0_0_1) == Bytes({10, 0, 0, 1}));

    // The mapped IPv6 form must be unwrapped and hit the IPv4 exclusion.
    Violation mapped_violation;
    NCV_CHECK(!policy.evaluate(ip_name(kMapped10_0_0_1), &mapped_violation));
    NCV_CHECK_EQ(static_cast<int>(mapped_violation.reason),
                 static_cast<int>(Violation::Reason::Excluded));
    NCV_CHECK(mapped_violation.detail.find("IPv4-mapped") != std::string::npos);

    // A mapped address outside the excluded block is unaffected.
    NCV_CHECK(policy.evaluate(ip_name(kMapped192_168_1_1)));
    // Native IPv4 inside the block is blocked.
    NCV_CHECK(!policy.evaluate(ip_name({10, 0, 0, 9})));
    // Native IPv6 is not matched by an IPv4 constraint.
    NCV_CHECK(policy.evaluate(ip_name(kIpv6Loopback)));

    // Permitted 10/8 with a tighter excluded 10.1/16: mapped addresses are
    // evaluated through the same family normalization.
    NameConstraints mixed;
    mixed.permitted = {make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 0, 0})};
    mixed.excluded = {make_ipv4_subtree({10, 1, 0, 0}, {255, 255, 0, 0})};
    ChainPolicy mixed_policy({mixed});
    const Bytes mapped_10_1_2_3 = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0x0A, 0x01, 0x02, 0x03};
    NCV_CHECK(!mixed_policy.evaluate(ip_name(mapped_10_1_2_3)));
    const Bytes mapped_10_2_3_4 = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0x0A, 0x02, 0x03, 0x04};
    NCV_CHECK(mixed_policy.evaluate(ip_name(mapped_10_2_3_4)));

    // Structured construction refuses a non-contiguous mask.
    NCV_CHECK_THROWS(
        make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 255, 0}));
    NCV_CHECK_THROWS(
        make_ipv4_subtree({10, 0, 0, 0}, {255, 255, 0, 255}));
    Subtree valid_v6 = make_ipv6_subtree(
        {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
         0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0});
    NCV_CHECK_EQ(valid_v6.ip.prefix_length, 112);
}

void test_ipv6_subtree_matching() {
    // 2001:db8::/64 expressed as 16-byte address + 16-byte mask.
    const std::array<std::uint8_t, 16> v6_network = {
        0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const std::array<std::uint8_t, 16> mask_64 = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const Subtree v6_permitted = make_ipv6_subtree(v6_network, mask_64);
    NCV_CHECK_EQ(v6_permitted.ip.prefix_length, 64);

    NameConstraints nc;
    nc.permitted = {v6_permitted};
    ChainPolicy policy({nc});

    SanName inside;
    inside.kind = NameKind::Ip;
    inside.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0,
                 0, 0, 0, 0, 0, 0, 0, 0x01}; // 2001:db8::1
    NCV_CHECK(policy.evaluate(inside));

    SanName outside;
    outside.kind = NameKind::Ip;
    outside.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0x01,
                  0, 0, 0, 0, 0, 0, 0, 0x01}; // 2001:db8:0:1::1
    NCV_CHECK(!policy.evaluate(outside));

    // A /120 IPv6 exclusion matches only the final-byte host range.
    const std::array<std::uint8_t, 16> mask_120 = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    NameConstraints excluded_nc;
    excluded_nc.excluded = {make_ipv6_subtree(v6_network, mask_120)};
    ChainPolicy excluded_policy({excluded_nc});

    SanName excluded_host;
    excluded_host.kind = NameKind::Ip;
    excluded_host.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0, 0x0A};
    NCV_CHECK(!excluded_policy.evaluate(excluded_host));

    SanName outside_120;
    outside_120.kind = NameKind::Ip;
    outside_120.ip = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0,
                      0, 0, 0, 0, 0, 0, 0x01, 0x00};
    NCV_CHECK(excluded_policy.evaluate(outside_120));
}

void test_rfc822_matching() {
    NameConstraints domain_nc;
    domain_nc.permitted = {make_rfc822_subtree("example.com")};
    ChainPolicy domain_policy({domain_nc});

    NCV_CHECK(domain_policy.evaluate(rfc822_name("user@example.com")));
    NCV_CHECK(domain_policy.evaluate(rfc822_name("user@www.example.com")));
    NCV_CHECK(domain_policy.evaluate(rfc822_name("User@EXAMPLE.COM")));
    NCV_CHECK(!domain_policy.evaluate(rfc822_name("attacker@notexample.com")));
    NCV_CHECK(!domain_policy.evaluate(rfc822_name("no-at-sign")));
    NCV_CHECK(!domain_policy.evaluate(rfc822_name("user@example.com.evil")));

    NameConstraints mailbox_nc;
    mailbox_nc.permitted = {make_rfc822_subtree("admin@example.com")};
    ChainPolicy mailbox_policy({mailbox_nc});
    NCV_CHECK(mailbox_nc.permitted[0].mailbox);
    NCV_CHECK(mailbox_policy.evaluate(rfc822_name("admin@example.com")));
    NCV_CHECK(!mailbox_policy.evaluate(rfc822_name("root@example.com")));
    NCV_CHECK(!mailbox_policy.evaluate(rfc822_name("admin@other.com")));
    // Complete-mailbox constraints are exact identities.
    NCV_CHECK(!mailbox_policy.evaluate(rfc822_name("Admin@example.com")));

    NameConstraints excluded_mailbox;
    excluded_mailbox.excluded = {make_rfc822_subtree("admin@example.com")};
    ChainPolicy excluded_policy({excluded_mailbox});
    Violation v;
    NCV_CHECK(!excluded_policy.evaluate(rfc822_name("admin@example.com"), &v));
    NCV_CHECK_EQ(static_cast<int>(v.reason),
                 static_cast<int>(Violation::Reason::Excluded));
    NCV_CHECK(excluded_policy.evaluate(rfc822_name("admin@example.org")));

    NameConstraints excluded_domain;
    excluded_domain.excluded = {make_rfc822_subtree("admin.example.com")};
    ChainPolicy exd({excluded_domain});
    NCV_CHECK(!exd.evaluate(rfc822_name("user@admin.example.com")));
    NCV_CHECK(exd.evaluate(rfc822_name("user@example.com")));
}

void test_uri_matching() {
    NCV_CHECK(uri_dns_host("https://www.example.com/path?q=1") ==
              std::string("www.example.com"));
    NCV_CHECK(uri_dns_host("http://example.com:8080/") ==
              std::string("example.com"));
    NCV_CHECK(uri_dns_host("https://user:pass@www.example.com/") ==
              std::string("www.example.com"));
    NCV_CHECK(!uri_dns_host("not-a-uri").has_value());
    NCV_CHECK(!uri_dns_host("https://[2001:db8::1]/").has_value());

    NameConstraints nc;
    nc.permitted = {make_uri_subtree("example.com")};
    ChainPolicy policy({nc});
    NCV_CHECK(policy.evaluate(uri_name("https://www.example.com/path")));
    NCV_CHECK(policy.evaluate(uri_name("http://example.com:443/")));
    NCV_CHECK(!policy.evaluate(uri_name("https://notexample.com/")));
    NCV_CHECK(!policy.evaluate(uri_name("https://[::1]/")));
}

void test_directory_matching_and_intersection() {
    const X500Name base_dn = make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"}});
    const X500Name matching_dn = make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"},
         {"2.5.4.3", "www.example.com"}});
    const X500Name wrong_c = make_x500_name(
        {{"2.5.4.6", "GB"}, {"2.5.4.10", "Example"}});
    const X500Name missing_o = make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.3", "www.example.com"}});

    NCV_CHECK(directory_matches_subtree(matching_dn, base_dn));
    NCV_CHECK(directory_matches_subtree(base_dn, base_dn));
    NCV_CHECK(!directory_matches_subtree(wrong_c, base_dn));
    NCV_CHECK(!directory_matches_subtree(missing_o, base_dn));

    SanName directory_san;
    directory_san.kind = NameKind::Directory;
    directory_san.dn = matching_dn;

    NameConstraints nc;
    nc.permitted = {make_directory_subtree(base_dn)};
    ChainPolicy policy({nc});
    NCV_CHECK(policy.evaluate(directory_san));

    // Three-level DN intersection tightens the ordered prefix.
    NameConstraints root_nc;
    root_nc.permitted = {make_directory_subtree(
        make_x500_name({{"2.5.4.6", "US"}, {"2.5.4.10", "Example"}}))};
    NameConstraints ca_nc;
    ca_nc.permitted = {make_directory_subtree(make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"},
         {"2.5.4.11", "Engineering"}}))};
    ChainPolicy chain({root_nc, ca_nc});

    SanName deeper;
    deeper.kind = NameKind::Directory;
    deeper.dn = make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"},
         {"2.5.4.11", "Engineering"}, {"2.5.4.3", "svc"}});
    NCV_CHECK(chain.evaluate(deeper));

    SanName shallower;
    shallower.kind = NameKind::Directory;
    shallower.dn = matching_dn; // C,O,CN without OU=Engineering
    Violation v;
    NCV_CHECK(!chain.evaluate(shallower, &v));
    NCV_CHECK_EQ(static_cast<int>(v.reason),
                 static_cast<int>(Violation::Reason::NotPermitted));

    NameConstraints excluded_nc;
    excluded_nc.excluded = {make_directory_subtree(make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"},
         {"2.5.4.11", "BadUnit"}}))};
    ChainPolicy excluded_chain({root_nc, excluded_nc});
    SanName bad_unit;
    bad_unit.kind = NameKind::Directory;
    bad_unit.dn = make_x500_name(
        {{"2.5.4.6", "US"}, {"2.5.4.10", "Example"},
         {"2.5.4.11", "BadUnit"}, {"2.5.4.3", "x"}});
    NCV_CHECK(!excluded_chain.evaluate(bad_unit));
}

void test_cn_fallback() {
    NameConstraints nc;
    nc.permitted = {make_dns_subtree("example.com")};
    ChainPolicy policy({nc});

    // No dNSName SAN (only an IP SAN): Subject CN is used as DNS fallback.
    LeafCertificate fallback_ok;
    fallback_ok.subject_cn = std::string("www.example.com");
    fallback_ok.san = {ip_name({10, 0, 0, 1})};
    NCV_CHECK(policy.validate_leaf(fallback_ok).ok);

    LeafCertificate fallback_bad;
    fallback_bad.subject_cn = std::string("notexample.com");
    fallback_bad.san = {ip_name({10, 0, 0, 1})};
    ValidationReport bad_report = policy.validate_leaf(fallback_bad);
    NCV_CHECK(!bad_report.ok);
    NCV_CHECK_EQ(bad_report.violations[0].kind, NameKind::Dns);

    // When a dNSName SAN exists, the CN is not used for DNS constraints.
    LeafCertificate san_present;
    san_present.subject_cn = std::string("evil.com");
    san_present.san = {dns_name("good.example.com")};
    NCV_CHECK(policy.validate_leaf(san_present).ok);

    // CN fallback also goes through wildcard hardening.
    NameConstraints wildcard_nc;
    wildcard_nc.permitted = {make_dns_subtree("example.com")};
    wildcard_nc.excluded = {make_dns_subtree("admin.example.com")};
    ChainPolicy wildcard_policy({wildcard_nc});
    LeafCertificate cn_wildcard;
    cn_wildcard.subject_cn = std::string("*.example.com");
    cn_wildcard.san = {rfc822_name("ops@example.com")};
    NCV_CHECK(!wildcard_policy.validate_leaf(cn_wildcard).ok);
}

int main() {
    NCV_RUN(test_dns_boundary_and_case);
    NCV_RUN(test_three_level_propagation);
    NCV_RUN(test_unrestricted_tighten_empty_intersection);
    NCV_RUN(test_notexample_bypass_blocked);
    NCV_RUN(test_wildcard_crosses_excluded);
    NCV_RUN(test_ipv4_mapped_ipv6_bypass);
    NCV_RUN(test_ipv6_subtree_matching);
    NCV_RUN(test_rfc822_matching);
    NCV_RUN(test_uri_matching);
    NCV_RUN(test_directory_matching_and_intersection);
    NCV_RUN(test_cn_fallback);
    NCV_TEST_SUMMARY();
}
