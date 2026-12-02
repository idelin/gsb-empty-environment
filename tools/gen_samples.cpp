// Generates the five canonical attack/allow fixtures as files so that
// pkinit_inspect (and external graders) can exercise the library end-to-end.
//
// Usage: pkinit_gen_samples <output-directory>
#include "cert_builder.hpp"

#include "gsb/pkinit/oid.hpp"

#include <cerrno>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

using namespace gsb::pkinit;
using namespace gsb::pkinit::testutil;
using gsb::pkinit::der::Bytes;

namespace {

constexpr const char* kAdminSid = "S-1-5-21-1111111111-2222222222-3333333333-500";
constexpr const char* kLowPrivSid = "S-1-5-21-1111111111-2222222222-3333333333-1107";
constexpr const char* kAdminUpn = "administrator@corp.example";

void writeFile(const std::string& path, const Bytes& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot write " + path);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
}

void writeText(const std::string& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot write " + path);
    output << text;
}

std::string base64Encode(const Bytes& data) {
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const std::uint32_t chunk =
            static_cast<std::uint32_t>(data[i]) << 16 |
            (i + 1 < data.size() ? static_cast<std::uint32_t>(data[i + 1]) << 8 : 0) |
            (i + 2 < data.size() ? static_cast<std::uint32_t>(data[i + 2]) : 0);
        result.push_back(table[(chunk >> 18) & 0x3F]);
        result.push_back(table[(chunk >> 12) & 0x3F]);
        result.push_back(i + 1 < data.size() ? table[(chunk >> 6) & 0x3F] : '=');
        result.push_back(i + 2 < data.size() ? table[chunk & 0x3F] : '=');
    }
    return result;
}

void writePem(const std::string& path, const Bytes& der) {
    const std::string b64 = base64Encode(der);
    std::string pem = "-----BEGIN CERTIFICATE-----\n";
    for (std::size_t i = 0; i < b64.size(); i += 64) {
        pem += b64.substr(i, 64);
        pem += '\n';
    }
    pem += "-----END CERTIFICATE-----\n";
    writeText(path, pem);
}

CertSpec compliantSpec() {
    CertSpec spec;
    spec.subject_cn = "administrator";
    spec.domain_components = {"corp", "example"};
    spec.not_before_epoch = 1704067200;  // 2024-01-01
    spec.not_after_epoch = 1893456000;   // 2030-01-01
    spec.eku_oids = {kOidClientAuth.dotted(), kOidPkinitClientAuthMs.dotted()};
    spec.ms_upns = {kAdminUpn};
    PkinitSpec pkinit;
    pkinit.components = {"administrator"};
    pkinit.realm = "CORP.EXAMPLE";
    spec.pkinit_sans = {pkinit};
    spec.strong_sids = {kAdminSid};
    return spec;
}

const char* kAdminAccountFile =
    "# Directory account metadata (from LDAP at login time)\n"
    "label=CORP\\administrator\n"
    "object_sid=S-1-5-21-1111111111-2222222222-3333333333-500\n"
    "upn=administrator@corp.example\n"
    "sam_account_name=administrator\n"
    "created_epoch=1577836800\n";  // 2020-01-01

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: " << (argc > 0 ? argv[0] : "pkinit_gen_samples")
                  << " <output-directory>\n";
        return 2;
    }
    const std::string dir = argv[1];
    try {
        if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
            throw std::runtime_error("cannot create output directory: " + dir);
        }
        writeText(dir + "/account_admin.txt", kAdminAccountFile);

        // 1. Compliant strong-SID PKINIT certificate -> ALLOW.
        {
            const Bytes der = buildCertificateDer(compliantSpec());
            writeFile(dir + "/sample_ok.der", der);
            writePem(dir + "/sample_ok.pem", der);
        }

        // 2. ESC9: no szOID_NTDS_CA_SECURITY_EXT (CT_FLAG_NO_SECURITY_EXTENSION).
        {
            CertSpec spec = compliantSpec();
            spec.include_strong_sid = false;
            writeFile(dir + "/sample_esc9_no_sid.der", buildCertificateDer(spec));
        }

        // 3. ESC10: admin UPN matches but the embedded SID is a low-priv account.
        {
            CertSpec spec = compliantSpec();
            spec.strong_sids = {kLowPrivSid};
            writeFile(dir + "/sample_esc10_sid_mismatch.der", buildCertificateDer(spec));
        }

        // 4. Missing Client Authentication EKU (PKINIT EKU only).
        {
            CertSpec spec = compliantSpec();
            spec.eku_oids = {kOidPkinitClientAuthMs.dotted()};
            writeFile(dir + "/sample_no_clientauth_eku.der", buildCertificateDer(spec));
        }

        // 5. Conflicting multi-value msUPN confusion.
        {
            CertSpec spec = compliantSpec();
            spec.ms_upns.push_back("root@corp.example");
            writeFile(dir + "/sample_multi_upn.der", buildCertificateDer(spec));
        }

        // 6. Code-signing-only certificate.
        {
            CertSpec spec = compliantSpec();
            spec.eku_oids = {kOidCodeSigning.dotted()};
            writeFile(dir + "/sample_codesigning_only.der", buildCertificateDer(spec));
        }

        std::cout << "Wrote sample fixtures to " << dir << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 2;
    }
}
