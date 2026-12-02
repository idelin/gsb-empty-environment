// Command-line inspection/verification front-end for the GSB PKINIT library.
//
// Usage:
//   pkinit_inspect <certificate.der|certificate.pem> <account.txt>
//
// account.txt is a simple key=value file:
//   object_sid=S-1-5-21-...-500
//   upn=administrator@corp.example
//   sam_account_name=administrator
//   created_epoch=1577836800
//   label=CORP\administrator
//
// Exit codes: 0 = ALLOW (or --expect-code matched), 1 = DENY (policy violation)
// or --expect-code mismatch, 2 = usage/parse/IO error.
#include "gsb/pkinit/certificate.hpp"
#include "gsb/pkinit/policy.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>

using namespace gsb::pkinit;
using gsb::pkinit::der::Bytes;

namespace {

std::string readFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open file: " + path);
    }
    return std::string((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
}

std::string trimCopy(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

int base64Value(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

Bytes base64Decode(const std::string& input) {
    Bytes output;
    int accumulator = 0;
    int bits = 0;
    for (char ch : input) {
        if (ch == '=') break;
        if (std::isspace(static_cast<unsigned char>(ch))) continue;
        const int value = base64Value(ch);
        if (value < 0) {
            throw std::runtime_error("invalid Base64 character in PEM data");
        }
        accumulator = (accumulator << 6) | value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            output.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xFF));
            accumulator &= (1 << bits) - 1;
        }
    }
    return output;
}

Bytes loadCertificateBytes(const std::string& path) {
    const std::string content = readFile(path);
    const std::string beginMarker = "-----BEGIN CERTIFICATE-----";
    const std::string endMarker = "-----END CERTIFICATE-----";
    const std::size_t begin = content.find(beginMarker);
    if (begin == std::string::npos) {
        return Bytes(content.begin(), content.end());  // Raw DER.
    }
    const std::size_t base64Start = begin + beginMarker.size();
    const std::size_t end = content.find(endMarker, base64Start);
    if (end == std::string::npos) {
        throw std::runtime_error("PEM certificate is missing END marker");
    }
    return base64Decode(content.substr(base64Start, end - base64Start));
}

DirectoryAccount parseAccountFile(const std::string& path) {
    const std::string content = readFile(path);
    DirectoryAccount account;
    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string trimmed = trimCopy(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') continue;
        const std::size_t equals = trimmed.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = trimCopy(trimmed.substr(0, equals));
        const std::string value = trimCopy(trimmed.substr(equals + 1));
        if (key == "object_sid" || key == "objectSid") {
            account.object_sid = value;
        } else if (key == "upn" || key == "userPrincipalName") {
            account.upn = value;
        } else if (key == "sam_account_name" || key == "sam" ||
                   key == "sAMAccountName") {
            account.sam_account_name = value;
        } else if (key == "label" || key == "account_label") {
            account.account_label = value;
        } else if (key == "created_epoch" || key == "whenCreated") {
            try {
                account.created_epoch =
                    static_cast<std::int64_t>(std::stoll(value));
                account.has_created_time = true;
            } catch (const std::exception&) {
                throw std::runtime_error("invalid created_epoch value: " + value);
            }
        }
    }
    if (account.object_sid.empty()) {
        throw std::runtime_error("account file must define object_sid");
    }
    return account;
}

void writeStdout(const std::string& text) {
    std::cout << text;
}

}  // namespace

int main(int argc, char** argv) {
    std::string expectCode;
    if (argc < 3) {
        std::cerr << "Usage: " << (argc > 0 ? argv[0] : "pkinit_inspect")
                  << " <certificate.der|.pem> <account.txt> [--expect-code CODE]\n";
        return 2;
    }
    for (int i = 3; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--expect-code") {
            expectCode = argv[i + 1];
        }
    }
    try {
        const Bytes der = loadCertificateBytes(argv[1]);
        const DirectoryAccount account = parseAccountFile(argv[2]);
        const CertificateInfo cert = parseCertificate(der);

        writeStdout(formatCertificateSummary(cert));
        std::cout << "Account: label='" << account.account_label << "' objectSid="
                  << account.object_sid << " upn=" << account.upn
                  << " sam=" << account.sam_account_name;
        if (account.has_created_time) {
            std::cout << " created_epoch=" << account.created_epoch;
        }
        std::cout << "\n------------------------------------------------------------\n";

        const VerifyResult result =
            verifyPkinitCertificate(cert, account, PolicyOptions{});
        if (result.allowed) {
            std::cout << "VERDICT: ALLOW [" << result.code_name << "]\n";
            if (!expectCode.empty()) {
                return result.code_name == expectCode ? 0 : 1;
            }
            return 0;
        }
        std::cout << "VERDICT: DENY [" << result.code_name << "] " << result.detail << '\n';
        if (!expectCode.empty()) {
            return result.code_name == expectCode ? 0 : 1;
        }
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 2;
    }
}
