#include "cert_builder.hpp"
#include "mini_test.hpp"

#include "gsb/pkinit/certificate.hpp"
#include "gsb/pkinit/oid.hpp"
#include "gsb/pkinit/sid.hpp"

#include <cstddef>
#include <string>

using namespace gsb::pkinit;
using namespace gsb::pkinit::testutil;

namespace {

constexpr const char* kAdminSid = "S-1-5-21-1111111111-2222222222-3333333333-500";
constexpr const char* kLowSid = "S-1-5-21-1111111111-2222222222-3333333333-1107";

CertSpec baseCompliantSpec() {
    CertSpec spec;
    spec.subject_cn = "administrator";
    spec.domain_components = {"corp", "example"};
    spec.not_before_epoch = 1704067200;
    spec.not_after_epoch = 1893456000;
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {"administrator@corp.example"};
    PkinitSpec pkinit;
    pkinit.name_type = 1;
    pkinit.components = {"administrator"};
    pkinit.realm = "CORP.EXAMPLE";
    pkinit.explicit_realm_tagging = false;
    spec.pkinit_sans = {pkinit};
    spec.strong_sids = {kAdminSid};
    spec.sid_form = CertSpec::SidForm::SequenceOctetBinary;
    return spec;
}

}  // namespace

GSB_TEST(cert_parses_full_compliant_fixture) {
    CertSpec spec = baseCompliantSpec();
    der::Bytes der = buildCertificateDer(spec);
    GSB_CHECK(der.size() > 100);

    CertificateInfo cert = parseCertificate(der);
    GSB_CHECK(cert.subject_dn.find("CN=administrator") != std::string::npos);
    GSB_CHECK(cert.subject_dn.find("DC=corp") != std::string::npos);
    GSB_CHECK(cert.issuer_dn.find("GSB Test Enterprise CA") != std::string::npos);

    GSB_CHECK(cert.has_not_before);
    GSB_CHECK_EQ(cert.not_before_epoch, INT64_C(1704067200));
    GSB_CHECK(cert.has_not_after);
    GSB_CHECK_EQ(cert.not_after_epoch, INT64_C(1893456000));

    GSB_CHECK(cert.has_eku_extension);
    GSB_CHECK_EQ(cert.eku_oids.size(), 2U);
    GSB_CHECK(cert.has_client_auth_eku);
    GSB_CHECK(cert.has_pkinit_client_auth_eku);
    GSB_CHECK(!cert.has_code_signing_eku);

    GSB_CHECK(cert.has_san_extension);
    GSB_CHECK_EQ(cert.ms_upns.size(), 1U);
    GSB_CHECK_EQ(cert.ms_upns.front(), std::string("administrator@corp.example"));
    GSB_CHECK_EQ(cert.pkinit_principals.size(), 1U);
    GSB_CHECK_EQ(cert.pkinit_principals.front().name_type, 1);
    GSB_CHECK_EQ(cert.pkinit_principals.front().components.size(), 1U);
    GSB_CHECK_EQ(cert.pkinit_principals.front().components.front(),
                 std::string("administrator"));
    GSB_CHECK_EQ(cert.pkinit_principals.front().realm, std::string("CORP.EXAMPLE"));
    GSB_CHECK_EQ(cert.pkinit_principals.front().canonical,
                 std::string("administrator@corp.example"));

    GSB_CHECK(cert.has_strong_sid_extension);
    GSB_CHECK_EQ(cert.strong_sids.size(), 1U);
    GSB_CHECK_EQ(cert.strong_sids.front().canonical, std::string(kAdminSid));
}

GSB_TEST(cert_parses_all_known_sid_extension_encodings) {
    const CertSpec::SidForm forms[] = {
        CertSpec::SidForm::SequenceOctetBinary,
        CertSpec::SidForm::RawOctetBinary,
        CertSpec::SidForm::SequenceOctetStringSddl,
        CertSpec::SidForm::OtherNameObjectSidString,
        CertSpec::SidForm::OtherNameObjectSidBinary,
    };
    for (CertSpec::SidForm form : forms) {
        CertSpec spec = baseCompliantSpec();
        spec.sid_form = form;
        der::Bytes der = buildCertificateDer(spec);
        CertificateInfo cert = parseCertificate(der);
        GSB_CHECK(cert.has_strong_sid_extension);
        GSB_CHECK_EQ(cert.strong_sids.size(), 1U);
        GSB_CHECK_EQ(cert.strong_sids.front().canonical, std::string(kAdminSid));
    }
}

GSB_TEST(cert_parses_bare_and_explicit_pkinit_shapes) {
    // Shape A: bare PrincipalName without realm.
    CertSpec bare = baseCompliantSpec();
    bare.pkinit_sans.front().realm.clear();
    CertificateInfo bareCert = parseCertificate(buildCertificateDer(bare));
    GSB_CHECK_EQ(bareCert.pkinit_principals.size(), 1U);
    GSB_CHECK_EQ(bareCert.pkinit_principals.front().canonical,
                 std::string("administrator"));

    // Shape C: explicit tagged realm + PrincipalName.
    CertSpec explicitShape = baseCompliantSpec();
    explicitShape.pkinit_sans.front().explicit_realm_tagging = true;
    CertificateInfo explicitCert = parseCertificate(buildCertificateDer(explicitShape));
    GSB_CHECK_EQ(explicitCert.pkinit_principals.size(), 1U);
    GSB_CHECK_EQ(explicitCert.pkinit_principals.front().realm,
                 std::string("CORP.EXAMPLE"));
    GSB_CHECK_EQ(explicitCert.pkinit_principals.front().canonical,
                 std::string("administrator@corp.example"));
}

GSB_TEST(cert_collects_dns_and_multiple_upns) {
    CertSpec spec = baseCompliantSpec();
    spec.dns_names = {"dc1.corp.example", "dc2.corp.example"};
    spec.ms_upns.push_back("admin@corp.example");
    der::Bytes der = buildCertificateDer(spec);
    CertificateInfo cert = parseCertificate(der);
    GSB_CHECK_EQ(cert.san_dns_names.size(), 2U);
    GSB_CHECK_EQ(cert.ms_upns.size(), 2U);
}

GSB_TEST(cert_rejects_empty_garbage_and_truncated_der) {
    GSB_CHECK_THROWS(parseCertificate(der::Bytes{}));
    der::Bytes garbage = {0x30U, 0x05U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U};
    GSB_CHECK_THROWS(parseCertificate(garbage));

    CertSpec spec = baseCompliantSpec();
    der::Bytes good = buildCertificateDer(spec);
    for (std::size_t cut : {std::size_t{1}, std::size_t{10}, good.size() / 2}) {
        der::Bytes truncated(good.begin(), good.end() - static_cast<std::ptrdiff_t>(cut));
        GSB_CHECK_THROWS(parseCertificate(truncated));
    }

    // A certificate whose outer SEQUENCE length claims more than present.
    der::Bytes badLength = good;
    badLength[1] = static_cast<std::uint8_t>(badLength[1] + 40);  // corrupt length
    GSB_CHECK_THROWS(parseCertificate(badLength));
}

GSB_TEST(cert_malformed_sid_extension_yields_empty_sids_fail_closed) {
    CertSpec spec;
    spec.include_eku = true;
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {"administrator@corp.example"};
    spec.include_strong_sid = false;
    CertSpec::RawExtension raw;
    raw.oid_dotted = kOidNtdsCaSecurityExt.dotted();
    raw.value_der = der::encodeSequence({der::encodeInteger(1U)});  // no SID inside
    spec.raw_extensions.push_back(raw);
    CertificateInfo cert = parseCertificate(buildCertificateDer(spec));
    GSB_CHECK(cert.has_strong_sid_extension);
    GSB_CHECK(cert.strong_sids.empty());
}

GSB_TEST(cert_multiple_sids_in_one_extension_collected) {
    CertSpec spec;
    spec.include_eku = true;
    spec.eku_oids = {kOidClientAuth.dotted()};
    spec.include_strong_sid = false;
    std::optional<der::Bytes> adminBinary = gsb::pkinit::sidStringToBinary(kAdminSid);
    std::optional<der::Bytes> lowBinary = gsb::pkinit::sidStringToBinary(kLowSid);
    GSB_CHECK(adminBinary.has_value() && lowBinary.has_value());
    CertSpec::RawExtension raw;
    raw.oid_dotted = kOidNtdsCaSecurityExt.dotted();
    raw.value_der = der::encodeSequence(
        {der::encodeOctetString(*adminBinary), der::encodeOctetString(*lowBinary)});
    spec.raw_extensions.push_back(raw);
    CertificateInfo cert = parseCertificate(buildCertificateDer(spec));
    GSB_CHECK_EQ(cert.strong_sids.size(), 2U);
}

GSB_TEST(cert_summary_contains_key_markers) {
    CertificateInfo cert = parseCertificate(buildCertificateDer(baseCompliantSpec()));
    std::string summary = formatCertificateSummary(cert);
    GSB_CHECK(summary.find("msUPN: administrator@corp.example") != std::string::npos);
    GSB_CHECK(summary.find(kAdminSid) != std::string::npos);
    GSB_CHECK(summary.find("Client Authentication") != std::string::npos);
}
