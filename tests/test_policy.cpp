#include "cert_builder.hpp"
#include "mini_test.hpp"

#include "gsb/pkinit/oid.hpp"
#include "gsb/pkinit/policy.hpp"
#include "gsb/pkinit/sid.hpp"

#include <string>

using namespace gsb::pkinit;
using namespace gsb::pkinit::testutil;

namespace {

constexpr const char* kDomainSid = "S-1-5-21-1111111111-2222222222-3333333333";
const std::string kAdminSid = std::string(kDomainSid) + "-500";
const std::string kLowPrivSid = std::string(kDomainSid) + "-1107";
const std::string kAdminUpn = "administrator@corp.example";
const std::string kLowPrivUpn = "svc_audit@corp.example";

constexpr std::int64_t kAdminCreatedEpoch = 1577836800;  // 2020-01-01
constexpr std::int64_t kLowCreatedEpoch = 1685577600;    // 2023-06-01
constexpr std::int64_t kCertIssueEpoch = 1704067200;      // 2024-01-01

DirectoryAccount adminAccount() {
    DirectoryAccount account;
    account.account_label = "CORP\\administrator";
    account.object_sid = kAdminSid;
    account.upn = kAdminUpn;
    account.sam_account_name = "administrator";
    account.has_created_time = true;
    account.created_epoch = kAdminCreatedEpoch;
    return account;
}

DirectoryAccount lowPrivAccount() {
    DirectoryAccount account;
    account.account_label = "CORP\\svc_audit";
    account.object_sid = kLowPrivSid;
    account.upn = kLowPrivUpn;
    account.sam_account_name = "svc_audit";
    account.has_created_time = true;
    account.created_epoch = kLowCreatedEpoch;
    return account;
}

// The canonical compliant PKINIT smart-card certificate: both login EKUs,
// consistent msUPN + id-pkinit-san, and the strong SID extension matching
// the directory admin account.
CertSpec compliantAdminCertSpec() {
    CertSpec spec;
    spec.subject_cn = "administrator";
    spec.domain_components = {"corp", "example"};
    spec.not_before_epoch = kCertIssueEpoch;
    spec.not_after_epoch = 1893456000;
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {kAdminUpn};
    PkinitSpec pkinit;
    pkinit.name_type = 1;
    pkinit.components = {"administrator"};
    pkinit.realm = "CORP.EXAMPLE";
    spec.pkinit_sans = {pkinit};
    spec.strong_sids = {kAdminSid};
    spec.sid_form = CertSpec::SidForm::SequenceOctetBinary;
    return spec;
}

VerifyResult verifySpec(const CertSpec& spec, const DirectoryAccount& account,
                        const PolicyOptions& options = {}) {
    der::Bytes der = buildCertificateDer(spec);
    CertificateInfo cert = parseCertificate(der);
    return verifyPkinitCertificate(cert, account, options);
}

}  // namespace

// Required scenario 1: compliant strong-SID PKINIT mapping is allowed.
GSB_TEST(policy_compliant_strong_sid_pkinit_allows) {
    VerifyResult result = verifySpec(compliantAdminCertSpec(), adminAccount());
    GSB_CHECK(result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::Ok);
    GSB_CHECK_EQ(std::string(result.code_name), std::string("Ok"));
}

// Required scenario 2: ESC9 — template sets CT_FLAG_NO_SECURITY_EXTENSION,
// so the issued certificate carries the UPN but no strong SID extension.
GSB_TEST(policy_esc9_missing_strong_sid_extension_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.include_strong_sid = false;
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::StrongSidExtensionMissing);
    GSB_CHECK(result.detail.find("ESC9") != std::string::npos);
}

// Required scenario 3: ESC10 — the attacker-controlled certificate presents
// the admin UPN (and matching PKINIT name) but the embedded strong SID is
// the low-privilege requester's SID, which does not equal the directory
// admin objectSid.
GSB_TEST(policy_esc10_upn_matches_but_sid_mismatch_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.strong_sids = {kLowPrivSid};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::SidMismatch);
    GSB_CHECK(result.detail.find(kLowPrivSid) != std::string::npos);
    GSB_CHECK(result.detail.find(kAdminSid) != std::string::npos);
}

// Required scenario 4: a certificate without Client Authentication EKU is
// rejected (here it only carries the PKINIT EKU under RequireBoth).
GSB_TEST(policy_missing_client_auth_eku_rejected) {
    CertSpec spec = compliantAdminCertSpec();
    spec.eku_oids = {kOidPkinitClientAuthMs.dotted()};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::MissingClientAuthEku);
}

// Code-signing-only certificates (the stated misuse class) are rejected by
// the EKU gate as well.
GSB_TEST(policy_code_signing_only_eku_rejected) {
    CertSpec spec = compliantAdminCertSpec();
    spec.eku_oids = {kOidCodeSigning.dotted()};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::MissingClientAuthEku);
}

// Email-protection-only certificates are rejected too.
GSB_TEST(policy_email_only_eku_rejected) {
    CertSpec spec = compliantAdminCertSpec();
    spec.eku_oids = {kOidEmailProtection.dotted()};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK(result.code == VerifyCode::MissingClientAuthEku ||
             result.code == VerifyCode::EkuExtensionMissing);
}

// Required scenario 5: two conflicting msUPN values (multi-value confusion)
// are rejected even when the strong SID itself is correct.
GSB_TEST(policy_multiple_msupn_confusion_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.ms_upns.push_back("root@corp.example");
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::MultipleUpnConflict);
    GSB_CHECK(result.detail.find("administrator@corp.example") != std::string::npos);
    GSB_CHECK(result.detail.find("root@corp.example") != std::string::npos);
}

// Extra: certificate notBefore earlier than account whenCreated is rejected
// (historical account reuse / inherited certificate).
GSB_TEST(policy_cert_before_account_creation_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.not_before_epoch = 1546300800;  // 2019-01-01, before admin created 2020
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::CertIssuedBeforeAccountCreated);
}

// Extra: conflicting id-pkinit-san principals are rejected.
GSB_TEST(policy_multiple_pkinit_principals_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    PkinitSpec second;
    second.components = {"root"};
    second.realm = "CORP.EXAMPLE";
    spec.pkinit_sans.push_back(second);
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::MultiplePkinitPrincipalConflict);
}

// Extra: msUPN and id-pkinit-san that name different accounts conflict.
GSB_TEST(policy_upn_pkinit_mismatch_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.pkinit_sans.front().components = {"root"};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::UpnPkinitMismatch);
}

// Extra: certificate UPN must bind to the resolved directory account UPN.
GSB_TEST(policy_upn_account_binding_mismatch_blocked) {
    CertSpec spec = compliantAdminCertSpec();
    spec.ms_upns = {"admin2@corp.example"};
    spec.pkinit_sans.front().components = {"admin2"};
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::UpnAccountMismatch);
}

// Extra: a SID extension present but unparseable fails closed.
GSB_TEST(policy_malformed_strong_sid_extension_fails_closed) {
    CertSpec spec;
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {kAdminUpn};
    spec.include_strong_sid = false;
    CertSpec::RawExtension raw;
    raw.oid_dotted = kOidNtdsCaSecurityExt.dotted();
    raw.value_der = der::encodeSequence({der::encodeInteger(1U)});
    spec.raw_extensions.push_back(raw);
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::StrongSidExtensionMalformed);
}

// Extra: two distinct SIDs inside the strong extension are ambiguous.
GSB_TEST(policy_multiple_strong_sids_blocked) {
    CertSpec spec;
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {kAdminUpn};
    spec.include_strong_sid = false;
    std::optional<der::Bytes> adminBinary = gsb::pkinit::sidStringToBinary(kAdminSid);
    std::optional<der::Bytes> lowBinary = gsb::pkinit::sidStringToBinary(kLowPrivSid);
    CertSpec::RawExtension raw;
    raw.oid_dotted = kOidNtdsCaSecurityExt.dotted();
    raw.value_der = der::encodeSequence(
        {der::encodeOctetString(*adminBinary), der::encodeOctetString(*lowBinary)});
    spec.raw_extensions.push_back(raw);
    VerifyResult result = verifySpec(spec, adminAccount());
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::MultipleStrongSidsConflict);
}

// Extra: invalid directory account SID is a configuration error, not an allow.
GSB_TEST(policy_invalid_account_sid_rejected) {
    DirectoryAccount account = adminAccount();
    account.object_sid = "not-a-sid";
    VerifyResult result = verifySpec(compliantAdminCertSpec(), account);
    GSB_CHECK(!result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::AccountSidInvalid);
}

// Interoperable EKU mode accepts ClientAuth + SmartCardLogon style certs that
// lack the PKINIT OID, while still enforcing the SID gate.
GSB_TEST(policy_any_login_eku_mode_accepts_smartcard_style) {
    CertSpec spec = compliantAdminCertSpec();
    spec.eku_oids = {kOidClientAuth.dotted(), kOidSmartCardLogon.dotted()};
    PolicyOptions options;
    options.eku_mode = EkuMode::RequireAnyLoginPurpose;
    VerifyResult result = verifySpec(spec, adminAccount(), options);
    GSB_CHECK(result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::Ok);

    CertSpec codeSigning = compliantAdminCertSpec();
    codeSigning.eku_oids = {kOidCodeSigning.dotted()};
    VerifyResult denied = verifySpec(codeSigning, adminAccount(), options);
    GSB_CHECK(!denied.allowed);
    GSB_CHECK_EQ(denied.code, VerifyCode::NoLoginEku);
}

// The one-call DER entry point maps parse failures to CertificateParseError
// and still verifies valid bytes.
GSB_TEST(policy_verify_der_entrypoint) {
    CertSpec spec = compliantAdminCertSpec();
    der::Bytes der = buildCertificateDer(spec);
    VerifyResult ok = verifyDerCertificate(der::ByteView(der), adminAccount());
    GSB_CHECK(ok.allowed);

    der::Bytes garbage = {0x30U, 0x02U, 0x01U};
    VerifyResult bad = verifyDerCertificate(der::ByteView(garbage), adminAccount());
    GSB_CHECK(!bad.allowed);
    GSB_CHECK_EQ(bad.code, VerifyCode::CertificateParseError);
}

// A genuinely compliant certificate for the low-privilege account is allowed
// when the gateway targets that same account (positive control for the SID
// comparison direction).
GSB_TEST(policy_compliant_low_priv_account_also_allowed) {
    CertSpec spec = compliantAdminCertSpec();
    spec.subject_cn = "svc_audit";
    spec.ms_upns = {kLowPrivUpn};
    spec.pkinit_sans.front().components = {"svc_audit"};
    spec.pkinit_sans.front().realm = "CORP.EXAMPLE";
    spec.strong_sids = {kLowPrivSid};
    VerifyResult result = verifySpec(spec, lowPrivAccount());
    GSB_CHECK(result.allowed);
    GSB_CHECK_EQ(result.code, VerifyCode::Ok);
}
