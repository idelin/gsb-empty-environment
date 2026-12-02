#include "gsb/pkinit/policy.hpp"

#include "gsb/pkinit/sid.hpp"

#include <algorithm>
#include <sstream>

namespace gsb::pkinit {

const char* verifyCodeName(VerifyCode code) {
    switch (code) {
        case VerifyCode::Ok: return "Ok";
        case VerifyCode::CertificateParseError: return "CertificateParseError";
        case VerifyCode::EkuExtensionMissing: return "EkuExtensionMissing";
        case VerifyCode::MissingClientAuthEku: return "MissingClientAuthEku";
        case VerifyCode::MissingPkinitClientAuthEku: return "MissingPkinitClientAuthEku";
        case VerifyCode::NoLoginEku: return "NoLoginEku";
        case VerifyCode::StrongSidExtensionMissing: return "StrongSidExtensionMissing";
        case VerifyCode::StrongSidExtensionMalformed: return "StrongSidExtensionMalformed";
        case VerifyCode::MultipleStrongSidsConflict: return "MultipleStrongSidsConflict";
        case VerifyCode::AccountSidInvalid: return "AccountSidInvalid";
        case VerifyCode::SidMismatch: return "SidMismatch";
        case VerifyCode::MultipleUpnConflict: return "MultipleUpnConflict";
        case VerifyCode::MultiplePkinitPrincipalConflict: return "MultiplePkinitPrincipalConflict";
        case VerifyCode::UpnPkinitMismatch: return "UpnPkinitMismatch";
        case VerifyCode::UpnAccountMismatch: return "UpnAccountMismatch";
        case VerifyCode::EmptyUpn: return "EmptyUpn";
        case VerifyCode::CertIssuedBeforeAccountCreated: return "CertIssuedBeforeAccountCreated";
        case VerifyCode::CertNotYetValid: return "CertNotYetValid";
        case VerifyCode::CertExpired: return "CertExpired";
    }
    return "Unknown";
}

namespace {

VerifyResult reject(VerifyCode code, std::string detail) {
    return VerifyResult{false, code, verifyCodeName(code), std::move(detail)};
}

VerifyResult allow() {
    return VerifyResult{true, VerifyCode::Ok, "Ok",
                        "PKINIT strong mapping policy satisfied"};
}

// Splits a UPN into local-part and realm/domain at the first '@'.
bool splitUpn(const std::string& upn, std::string& local, std::string& realm) {
    const std::size_t at = upn.find('@');
    if (at == std::string::npos || at == 0 || at + 1 >= upn.size()) {
        return false;
    }
    local = upn.substr(0, at);
    realm = upn.substr(at + 1);
    return true;
}

// Unique case-insensitive UPN keys with the first observed spelling retained.
std::vector<std::pair<std::string, std::string>> uniqueUpns(const CertificateInfo& cert) {
    std::vector<std::pair<std::string, std::string>> result;
    for (const std::string& upn : cert.ms_upns) {
        const std::string key = toLowerAscii(upn);
        if (std::none_of(result.begin(), result.end(),
                         [&](const auto& entry) { return entry.second == key; })) {
            result.emplace_back(upn, key);
        }
    }
    return result;
}

std::vector<std::string> uniquePrincipalKeys(const CertificateInfo& cert) {
    std::vector<std::string> result;
    for (const PkinitPrincipal& principal : cert.pkinit_principals) {
        if (std::find(result.begin(), result.end(), principal.canonical) == result.end()) {
            result.push_back(principal.canonical);
        }
    }
    return result;
}

}  // namespace

VerifyResult verifyPkinitCertificate(const CertificateInfo& cert,
                                     const DirectoryAccount& account,
                                     const PolicyOptions& options) {
    // ---- 1. Extended Key Usage gate -------------------------------------
    if (options.eku_mode == EkuMode::RequireBoth) {
        if (!cert.has_eku_extension) {
            return reject(VerifyCode::EkuExtensionMissing,
                          "certificate has no ExtendedKeyUsage extension; a "
                          "PKINIT login certificate must declare client-auth purposes");
        }
        if (!cert.has_client_auth_eku) {
            return reject(VerifyCode::MissingClientAuthEku,
                          "certificate lacks Client Authentication EKU "
                          "(1.3.6.1.5.5.7.3.2); code-signing/email-only certificates "
                          "must not be accepted for Kerberos PKINIT logon");
        }
        if (!cert.has_pkinit_client_auth_eku) {
            return reject(VerifyCode::MissingPkinitClientAuthEku,
                          "certificate lacks id-pkinit-kp-clientAuth EKU "
                          "(1.3.6.1.5.2.3 / 1.3.6.1.5.2.3.4)");
        }
    } else {
        const bool hasLoginPurpose = cert.has_client_auth_eku ||
                                     cert.has_pkinit_client_auth_eku ||
                                     cert.has_smartcard_logon_eku;
        if (!cert.has_eku_extension) {
            return reject(VerifyCode::EkuExtensionMissing,
                          "certificate has no ExtendedKeyUsage extension");
        }
        if (!hasLoginPurpose) {
            return reject(VerifyCode::NoLoginEku,
                          "certificate EKU contains no client/PKINIT/smart-card "
                          "logon key purpose (found " +
                              std::to_string(cert.eku_oids.size()) + " EKU OID(s))");
        }
    }

    // ---- 2. Strong SID mapping gate (KB5014754 / ESC9 / ESC10) ---------
    if (options.require_strong_sid_extension || options.require_exact_sid_match) {
        if (!cert.has_strong_sid_extension) {
            return reject(VerifyCode::StrongSidExtensionMissing,
                          "certificate lacks szOID_NTDS_CA_SECURITY_EXT "
                          "(1.3.6.1.4.1.311.25.2); weak UPN/sAMAccountName-only "
                          "mapping is forbidden under KB5014754 Full Enforcement "
                          "(ESC9 CT_FLAG_NO_SECURITY_EXTENSION / ESC16)");
        }
        if (cert.strong_sids.empty()) {
            return reject(VerifyCode::StrongSidExtensionMalformed,
                          "szOID_NTDS_CA_SECURITY_EXT is present but contains no "
                          "parseable objectSid");
        }
        if (cert.strong_sids.size() > 1) {
            std::ostringstream detail;
            detail << "certificate carries multiple distinct SIDs in the strong "
                      "mapping extension:";
            for (const EmbeddedSid& sid : cert.strong_sids) {
                detail << ' ' << sid.canonical;
            }
            return reject(VerifyCode::MultipleStrongSidsConflict, detail.str());
        }

        std::optional<Sid> accountSid = parseSidString(account.object_sid);
        if (!accountSid.has_value()) {
            return reject(VerifyCode::AccountSidInvalid,
                          "directory account objectSid is not a valid SDDL SID: '" +
                              account.object_sid + "'");
        }
        const std::string certSid = cert.strong_sids.front().canonical;
        if (options.require_exact_sid_match && certSid != accountSid->canonical) {
            std::ostringstream detail;
            detail << "strong mapping SID mismatch (ESC10-style impersonation): "
                      "certificate objectSid="
                   << certSid << " but directory account "
                   << (account.account_label.empty() ? account.object_sid : account.account_label)
                   << " objectSid=" << accountSid->canonical
                   << "; mutable UPN/sAMAccountName match is not sufficient";
            return reject(VerifyCode::SidMismatch, detail.str());
        }
    }

    // ---- 3. Multi-dimensional subject consistency ------------------------
    std::vector<std::pair<std::string, std::string>> upns = uniqueUpns(cert);
    for (const auto& entry : cert.ms_upns) {
        if (entry.empty()) {
            return reject(VerifyCode::EmptyUpn,
                          "SubjectAlternativeName contains an empty msUPN value");
        }
    }
    if (options.check_subject_consistency) {
        if (upns.size() > 1) {
            std::ostringstream detail;
            detail << "multiple conflicting msUPN values in SAN otherName:";
            for (const auto& upn : upns) {
                detail << ' ' << upn.first;
            }
            return reject(VerifyCode::MultipleUpnConflict, detail.str());
        }

        std::vector<std::string> principalKeys = uniquePrincipalKeys(cert);
        if (principalKeys.size() > 1) {
            std::ostringstream detail;
            detail << "multiple conflicting id-pkinit-san principals:";
            for (const std::string& key : principalKeys) {
                detail << ' ' << key;
            }
            return reject(VerifyCode::MultiplePkinitPrincipalConflict, detail.str());
        }

        // Cross-check the single msUPN against the single PKINIT principal.
        if (!upns.empty() && !cert.pkinit_principals.empty()) {
            const PkinitPrincipal& principal = cert.pkinit_principals.front();
            std::string upnLocal;
            std::string upnRealm;
            if (!splitUpn(upns.front().second, upnLocal, upnRealm)) {
                return reject(VerifyCode::UpnPkinitMismatch,
                              "msUPN '" + upns.front().first +
                                  "' is not a valid user@domain name");
            }
            if (principal.components.empty() ||
                !equalsIgnoreCase(upnLocal, principal.components.front())) {
                return reject(VerifyCode::UpnPkinitMismatch,
                              "msUPN local part '" + upnLocal +
                                  "' does not match id-pkinit-san first component '" +
                                  (principal.components.empty() ? "<none>"
                                                                : principal.components.front()) +
                                  "'");
            }
            if (!principal.realm.empty() &&
                !equalsIgnoreCase(upnRealm, principal.realm)) {
                return reject(VerifyCode::UpnPkinitMismatch,
                              "msUPN domain '" + upnRealm +
                                  "' does not match id-pkinit-san realm '" +
                                  principal.realm + "'");
            }
        }
    }

    // Bind the certificate UPN to the directory account's current UPN. The
    // immutable SID check above is the authoritative mapping; this is a
    // defense-in-depth consistency check on the mutable name attribute.
    if (options.check_account_upn_binding && !account.upn.empty() && upns.size() == 1) {
        if (!equalsIgnoreCase(upns.front().second, account.upn)) {
            return reject(VerifyCode::UpnAccountMismatch,
                          "certificate msUPN '" + upns.front().first +
                              "' does not match directory account UPN '" + account.upn + "'");
        }
    }

    // ---- 4. Temporal checks ---------------------------------------------
    if (options.check_issue_time_after_creation && account.has_created_time &&
        cert.has_not_before) {
        if (cert.not_before_epoch < account.created_epoch) {
            std::ostringstream detail;
            detail << "certificate notBefore (" << cert.not_before_epoch
                   << ") predates directory account creation whenCreated ("
                   << account.created_epoch
                   << "); possible reuse of a certificate inherited by a "
                      "recreated/renamed account";
            return reject(VerifyCode::CertIssuedBeforeAccountCreated, detail.str());
        }
    }

    if (options.check_validity_window && options.now_epoch != 0) {
        const std::int64_t skew = options.time_tolerance_seconds;
        if (cert.has_not_before && options.now_epoch + skew < cert.not_before_epoch) {
            return reject(VerifyCode::CertNotYetValid,
                           "certificate is not yet valid (notBefore=" +
                               std::to_string(cert.not_before_epoch) + ")");
        }
        if (cert.has_not_after && options.now_epoch - skew > cert.not_after_epoch) {
            return reject(VerifyCode::CertExpired,
                          "certificate has expired (notAfter=" +
                              std::to_string(cert.not_after_epoch) + ")");
        }
    }

    return allow();
}

VerifyResult verifyDerCertificate(der::ByteView derBytes,
                                 const DirectoryAccount& account,
                                 const PolicyOptions& options) {
    CertificateInfo cert;
    try {
        cert = parseCertificate(derBytes);
    } catch (const std::exception& error) {
        return reject(VerifyCode::CertificateParseError,
                      std::string("strict DER/X.509 parsing failed: ") + error.what());
    }
    return verifyPkinitCertificate(cert, account, options);
}

}  // namespace gsb::pkinit
