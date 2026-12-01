// DER parsing and end-to-end certificate-chain tests:
//   * real OpenSSL-generated NameConstraints / SAN fixtures
//   * all five GeneralName forms round-tripped through DER
//   * non-contiguous CIDR mask rejection at the DER layer
//   * non-zero minimum / present maximum rejection
//   * malformed DER handling
//   * full built certificate DER chain propagation and leaf validation

#include "name_constraints/name_constraints.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace ncv;
using namespace ncv_test;

namespace {

const Bytes kMapped10_0_0_1 = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0x0A, 0x00, 0x00, 0x01};

constexpr std::uint8_t kCtxPermitted = 0xA0;
constexpr std::uint8_t kCtxExcluded = 0xA1;

Bytes encode_nc_with_single_subtree(const Bytes& subtree_tlv,
                                   std::uint8_t container_tag) {
    Writer concatenated;
    concatenated.write_bytes(subtree_tlv);
    Writer body;
    body.write_tlv(container_tag, concatenated.take());
    Writer outer;
    outer.write_sequence(body.take());
    return outer.take();
}

} // namespace

void test_openssl_dns_fixture() {
    std::optional<Bytes> fixture = read_fixture("tests/fixtures/openssl_nc_dns.der");
    if (!fixture.has_value()) {
        std::printf("  SKIP openssl_nc_dns.der (fixture unavailable)\n");
        return;
    }

    ParsedCertificate cert = parse_certificate(*fixture);
    NCV_CHECK(cert.has_name_constraints);
    NCV_CHECK(cert.subject_cn.has_value());
    NCV_CHECK_EQ(*cert.subject_cn, std::string("leaf.example.com"));

    NCV_CHECK_EQ(cert.name_constraints.permitted.size(), 1U);
    NCV_CHECK(cert.name_constraints.permitted[0].kind == NameKind::Dns);
    NCV_CHECK_EQ(cert.name_constraints.permitted[0].text,
                 std::string("example.com"));
    NCV_CHECK_EQ(cert.name_constraints.excluded.size(), 1U);
    NCV_CHECK_EQ(cert.name_constraints.excluded[0].text,
                 std::string("admin.example.com"));

    bool found_leaf_dns = false;
    bool found_www_dns = false;
    bool found_email = false;
    bool found_uri = false;
    bool found_ipv4 = false;
    for (const SanName& san : cert.san) {
        if (san.kind == NameKind::Dns && san.text == "leaf.example.com") {
            found_leaf_dns = true;
        }
        if (san.kind == NameKind::Dns && san.text == "www.example.com") {
            found_www_dns = true;
        }
        if (san.kind == NameKind::Rfc822 && san.text == "user@example.com") {
            found_email = true;
        }
        if (san.kind == NameKind::Uri &&
            san.text == "https://www.example.com/path") {
            found_uri = true;
        }
        if (san.kind == NameKind::Ip && san.ip == Bytes({10, 0, 0, 1})) {
            found_ipv4 = true;
        }
    }
    NCV_CHECK(found_leaf_dns);
    NCV_CHECK(found_www_dns);
    NCV_CHECK(found_email);
    NCV_CHECK(found_uri);
    NCV_CHECK(found_ipv4);

    // The fixture leaf's names all stay inside the permitted example.com tree.
    ChainPolicy policy({cert.name_constraints});
    ValidationReport report = policy.validate_parsed_certificate(cert);
    if (!report.ok) {
        std::printf("%s", report.summary().c_str());
    }
    NCV_CHECK(report.ok);
}

void test_openssl_ip_dn_fixture() {
    std::optional<Bytes> fixture = read_fixture("tests/fixtures/openssl_nc_ip_dn.der");
    if (!fixture.has_value()) {
        std::printf("  SKIP openssl_nc_ip_dn.der (fixture unavailable)\n");
        return;
    }

    ParsedCertificate cert = parse_certificate(*fixture);
    NCV_CHECK(cert.has_name_constraints);

    unsigned int permitted_ip_count = 0;
    unsigned int permitted_dn_count = 0;
    for (const Subtree& subtree : cert.name_constraints.permitted) {
        if (subtree.kind == NameKind::Ip) {
            ++permitted_ip_count;
            NCV_CHECK(subtree.ip.address == Bytes({10, 0, 0, 0}));
            NCV_CHECK(subtree.ip.mask == Bytes({255, 0, 0, 0}));
            NCV_CHECK_EQ(subtree.ip.prefix_length, 8);
        }
        if (subtree.kind == NameKind::Directory) {
            ++permitted_dn_count;
            NCV_CHECK_EQ(subtree.dn.rdns.size(), 2U);
            NCV_CHECK_EQ(subtree.dn.rdns[0].attributes[0].oid,
                         std::string("2.5.4.6"));
            NCV_CHECK_EQ(subtree.dn.rdns[0].attributes[0].value,
                         std::string("US"));
            NCV_CHECK_EQ(subtree.dn.rdns[1].attributes[0].oid,
                         std::string("2.5.4.10"));
            NCV_CHECK_EQ(subtree.dn.rdns[1].attributes[0].value,
                         std::string("Example Org"));
        }
    }
    NCV_CHECK_EQ(permitted_ip_count, 1U);
    NCV_CHECK_EQ(permitted_dn_count, 1U);

    NCV_CHECK_EQ(cert.name_constraints.excluded.size(), 1U);
    const Subtree& excluded_ip = cert.name_constraints.excluded[0];
    NCV_CHECK(excluded_ip.kind == NameKind::Ip);
    NCV_CHECK_EQ(excluded_ip.ip.prefix_length, 16);
    NCV_CHECK(excluded_ip.ip.address == Bytes({192, 168, 0, 0}));

    bool found_v4_san = false;
    bool found_v6_san = false;
    bool found_dn_san = false;
    for (const SanName& san : cert.san) {
        if (san.kind == NameKind::Ip && san.ip == Bytes({10, 1, 2, 3})) {
            found_v4_san = true;
        }
        if (san.kind == NameKind::Ip && san.ip.size() == 16U &&
            san.ip[15] == 0x01) {
            found_v6_san = true;
        }
        if (san.kind == NameKind::Directory && san.dn.rdns.size() == 3U) {
            found_dn_san = true;
        }
    }
    NCV_CHECK(found_v4_san);
    NCV_CHECK(found_v6_san);
    NCV_CHECK(found_dn_san);

    ChainPolicy policy({cert.name_constraints});
    SanName v4_san;
    v4_san.kind = NameKind::Ip;
    v4_san.ip = Bytes({10, 1, 2, 3});
    NCV_CHECK(policy.evaluate(v4_san));

    // The IPv6 loopback SAN is not covered by an IPv4-only permitted subtree.
    SanName v6_san;
    v6_san.kind = NameKind::Ip;
    v6_san.ip = Bytes(16, 0);
    v6_san.ip[15] = 0x01;
    Violation violation;
    NCV_CHECK(!policy.evaluate(v6_san, &violation));
    NCV_CHECK_EQ(static_cast<int>(violation.reason),
                 static_cast<int>(Violation::Reason::NotPermitted));
}

void test_roundtrip_all_name_forms() {
    NameConstraints nc;
    nc.has_permitted_subtrees = true;
    nc.has_excluded_subtrees = true;
    nc.permitted = {
        make_dns_subtree("example.com", true),
        make_rfc822_subtree("ops@example.com"),
        make_rfc822_subtree("example.org"),
        make_uri_subtree("https://host.example.net"),
        make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 0, 0}),
        make_ipv6_subtree(
            {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01},
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
             0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
        make_directory_subtree(
            make_x500_name({{"2.5.4.6", "US"}, {"2.5.4.10", "Example"}})),
    };
    nc.excluded = {
        make_dns_subtree("bad.example.com"),
        make_ipv4_subtree({192, 168, 0, 0}, {255, 255, 0, 0}),
    };

    const Bytes der = encode_name_constraints_der(nc);
    const NameConstraints parsed = parse_name_constraints(der);

    NCV_CHECK_EQ(parsed.permitted.size(), nc.permitted.size());
    NCV_CHECK_EQ(parsed.excluded.size(), nc.excluded.size());
    for (std::size_t i = 0; i < nc.permitted.size(); ++i) {
        NCV_CHECK(parsed.permitted[i].semantic_equal(nc.permitted[i]));
    }
    for (std::size_t i = 0; i < nc.excluded.size(); ++i) {
        NCV_CHECK(parsed.excluded[i].semantic_equal(nc.excluded[i]));
    }

    const Subtree* parsed_v6 = nullptr;
    const Subtree* parsed_mailbox = nullptr;
    for (const Subtree& subtree : parsed.permitted) {
        if (subtree.kind == NameKind::Ip && subtree.ip.address.size() == 16U) {
            parsed_v6 = &subtree;
        }
        if (subtree.kind == NameKind::Rfc822 && subtree.mailbox) {
            parsed_mailbox = &subtree;
        }
    }
    NCV_CHECK(parsed_v6 != nullptr);
    NCV_CHECK(parsed_v6 != nullptr && parsed_v6->ip.prefix_length == 64);
    NCV_CHECK(parsed_mailbox != nullptr);
    NCV_CHECK(parsed_mailbox != nullptr &&
              parsed_mailbox->text == "ops@example.com");
}

void test_noncontiguous_cidr_rejected_at_der_layer() {
    // Illegal mask 255.0.255.0 inside an 8-octet IPv4 constraint.
    Writer bad_mask_base;
    bad_mask_base.write_context_primitive(
        7, Bytes{0x0A, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00});
    const Bytes bad_der = encode_nc_with_single_subtree(
        general_subtree_tlv(bad_mask_base.take()), kCtxPermitted);
    NCV_CHECK_THROWS(parse_name_constraints(bad_der));

    // Another non-contiguous mask 255.255.0.255.
    Writer bad_mask_base_2;
    bad_mask_base_2.write_context_primitive(
        7, Bytes{0x0A, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0xFF});
    const Bytes bad_der_2 = encode_nc_with_single_subtree(
        general_subtree_tlv(bad_mask_base_2.take()), kCtxPermitted);
    NCV_CHECK_THROWS(parse_name_constraints(bad_der_2));

    // Non-contiguous IPv6 mask (ones, then zero, then one).
    Bytes bad_v6_mask(32, 0);
    for (std::size_t i = 0; i < 16U; ++i) {
        bad_v6_mask[i] = 0xFF;
    }
    bad_v6_mask[16] = 0xFF; // address first byte
    bad_v6_mask[24] = 0x00; // mask byte 8 (after 8 full FF mask bytes)
    bad_v6_mask[25] = 0xFF; // non-contiguous mask bit
    Writer bad_v6_base;
    bad_v6_base.write_context_primitive(7, bad_v6_mask);
    const Bytes bad_v6_der = encode_nc_with_single_subtree(
        general_subtree_tlv(bad_v6_base.take()), kCtxPermitted);
    NCV_CHECK_THROWS(parse_name_constraints(bad_v6_der));

    // A contiguous /24 mask is accepted and reports the right prefix.
    Writer good_base;
    good_base.write_context_primitive(
        7, Bytes{0x0A, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x00});
    const Bytes good_der = encode_nc_with_single_subtree(
        general_subtree_tlv(good_base.take()), kCtxPermitted);
    NameConstraints good = parse_name_constraints(good_der);
    NCV_CHECK_EQ(good.permitted.size(), 1U);
    NCV_CHECK_EQ(good.permitted[0].ip.prefix_length, 24);
}

void test_minimum_maximum_enforcement() {
    const Bytes dns_base = general_name_tlv(make_dns_subtree("example.com"));

    // minimum present with value 1 -> rejected.
    const Bytes nonzero_min =
        general_subtree_tlv(dns_base, /*minimum_value=*/1);
    const Bytes nonzero_min_der =
        encode_nc_with_single_subtree(nonzero_min, kCtxPermitted);
    NCV_CHECK_THROWS(parse_name_constraints(nonzero_min_der));

    // minimum explicitly encoded as zero -> accepted (default semantics).
    const Bytes zero_min =
        general_subtree_tlv(dns_base, /*minimum_value=*/0);
    const Bytes zero_min_der =
        encode_nc_with_single_subtree(zero_min, kCtxPermitted);
    NameConstraints zero_min_nc = parse_name_constraints(zero_min_der);
    NCV_CHECK_EQ(zero_min_nc.permitted.size(), 1U);
    ChainPolicy policy({zero_min_nc});
    SanName www_dns;
    www_dns.kind = NameKind::Dns;
    www_dns.text = "www.example.com";
    SanName bad_dns;
    bad_dns.kind = NameKind::Dns;
    bad_dns.text = "notexample.com";
    NCV_CHECK(policy.evaluate(www_dns));
    NCV_CHECK(!policy.evaluate(bad_dns));

    // maximum present -> rejected regardless of value.
    const Bytes with_max = general_subtree_tlv(dns_base, -1, true);
    const Bytes max_der = encode_nc_with_single_subtree(with_max, kCtxExcluded);
    NCV_CHECK_THROWS(parse_name_constraints(max_der));
}

void test_malformed_der_handling() {
    NCV_CHECK_THROWS(parse_name_constraints(Bytes{}));

    // SEQUENCE containing an INTEGER instead of [0]/[1] subtrees.
    const Bytes wrong_content = {0x30, 0x03, 0x02, 0x01, 0x02};
    NCV_CHECK_THROWS(parse_name_constraints(wrong_content));

    // Declared length runs past the buffer.
    const Bytes truncated = {0x30, 0x20, 0xA0, 0x0F};
    NCV_CHECK_THROWS(parse_name_constraints(truncated));

    // Unknown top-level context tag.
    Writer unknown_body;
    unknown_body.write_tlv(0xAA, Bytes{0x01});
    Writer unknown_outer;
    unknown_outer.write_sequence(unknown_body.take());
    NCV_CHECK_THROWS(parse_name_constraints(unknown_outer.take()));

    NameConstraints output;
    std::string error;
    NCV_CHECK(!try_parse_name_constraints(wrong_content, output, error));
    NCV_CHECK(!error.empty());
}

void test_end_to_end_chain_der() {
    NameConstraints root_nc;
    root_nc.has_permitted_subtrees = true;
    root_nc.permitted = {make_dns_subtree("example.com")};

    NameConstraints ca1_nc;
    ca1_nc.has_permitted_subtrees = true;
    ca1_nc.has_excluded_subtrees = true;
    ca1_nc.permitted = {make_dns_subtree("example.com")};
    ca1_nc.excluded = {make_dns_subtree("ca1-bad.example.com")};

    NameConstraints ca2_nc;
    ca2_nc.has_permitted_subtrees = true;
    ca2_nc.has_excluded_subtrees = true;
    ca2_nc.permitted = {make_dns_subtree("api.example.com")};
    ca2_nc.excluded = {make_dns_subtree("admin.api.example.com")};

    const auto nc_extension = [](const NameConstraints& nc) {
        return build_extension_der(kOidNameConstraints,
                                    encode_name_constraints_der(nc),
                                    /*critical=*/true);
    };

    const Bytes root_cert = build_certificate_der(
        build_cn_name_der("Root Example CA"), {nc_extension(root_nc)});
    const Bytes ca1_cert = build_certificate_der(
        build_cn_name_der("Intermediate CA 1"), {nc_extension(ca1_nc)});
    const Bytes ca2_cert = build_certificate_der(
        build_cn_name_der("Intermediate CA 2"), {nc_extension(ca2_nc)});

    // Legitimate leaf with a DNS SAN inside the final intersected scope.
    const Bytes good_san = build_general_names_der(
        {general_name_tlv(make_dns_subtree("leaf.api.example.com"))});
    const Bytes good_leaf = build_certificate_der(
        build_cn_name_der("leaf.api.example.com"),
        {build_extension_der(kOidSubjectAltName, good_san)});

    ValidationReport good_report =
        validate_cert_chain_der({root_cert, ca1_cert, ca2_cert, good_leaf});
    if (!good_report.ok) {
        std::printf("%s", good_report.summary().c_str());
    }
    NCV_CHECK(good_report.ok);

    // Attack leaf carrying the excluded admin name.
    const Bytes attack_san = build_general_names_der(
        {general_name_tlv(make_dns_subtree("admin.api.example.com"))});
    const Bytes attack_leaf = build_certificate_der(
        build_cn_name_der("admin.api.example.com"),
        {build_extension_der(kOidSubjectAltName, attack_san)});
    ValidationReport attack_report =
        validate_cert_chain_der({root_cert, ca1_cert, ca2_cert, attack_leaf});
    NCV_CHECK(!attack_report.ok);
    NCV_CHECK_EQ(attack_report.violations.size(), 1U);
    NCV_CHECK_EQ(static_cast<int>(attack_report.violations[0].reason),
                 static_cast<int>(Violation::Reason::Excluded));

    // CN fallback leaf without any SAN extension.
    const Bytes cn_ok_leaf = build_certificate_der(
        build_cn_name_der("www.api.example.com"), {});
    ValidationReport cn_ok_report =
        validate_cert_chain_der({root_cert, ca1_cert, ca2_cert, cn_ok_leaf});
    NCV_CHECK(cn_ok_report.ok);

    const Bytes cn_bad_leaf = build_certificate_der(
        build_cn_name_der("notapi.example.com"), {});
    ValidationReport cn_bad_report =
        validate_cert_chain_der({root_cert, ca1_cert, ca2_cert, cn_bad_leaf});
    NCV_CHECK(!cn_bad_report.ok);
    NCV_CHECK_EQ(static_cast<int>(cn_bad_report.violations[0].reason),
                 static_cast<int>(Violation::Reason::NotPermitted));

    // IPv4-mapped IPv6 attack through a DER-built chain with IPv4 exclusion.
    NameConstraints ip_nc;
    ip_nc.has_excluded_subtrees = true;
    ip_nc.excluded = {make_ipv4_subtree({10, 0, 0, 0}, {255, 0, 0, 0})};
    const Bytes ip_ca = build_certificate_der(
        build_cn_name_der("IP Constrained CA"), {nc_extension(ip_nc)});
    Writer mapped_san_base;
    mapped_san_base.write_context_primitive(7, kMapped10_0_0_1);
    const Bytes mapped_san =
        build_general_names_der({mapped_san_base.take()});
    const Bytes mapped_leaf = build_certificate_der(
        build_cn_name_der("mapped.example"),
        {build_extension_der(kOidSubjectAltName, mapped_san)});
    ValidationReport ip_report =
        validate_cert_chain_der({ip_ca, mapped_leaf});
    NCV_CHECK(!ip_report.ok);
    NCV_CHECK_EQ(static_cast<int>(ip_report.violations[0].reason),
                 static_cast<int>(Violation::Reason::Excluded));
}

int main() {
    NCV_RUN(test_openssl_dns_fixture);
    NCV_RUN(test_openssl_ip_dn_fixture);
    NCV_RUN(test_roundtrip_all_name_forms);
    NCV_RUN(test_noncontiguous_cidr_rejected_at_der_layer);
    NCV_RUN(test_minimum_maximum_enforcement);
    NCV_RUN(test_malformed_der_handling);
    NCV_RUN(test_end_to_end_chain_der);
    NCV_TEST_SUMMARY();
}
