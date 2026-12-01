#include "peauth/authenticode.hpp"
#include "peauth/sha256.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> readFileBytes(const std::string& path, bool& ok) {
    ok = false;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(bytes.data()), length);
        if (!file) {
            return {};
        }
    }
    ok = true;
    return bytes;
}

void printHuman(const std::string& path, const peauth::AuthenticodeReport& report) {
    std::cout << path << '\n';
    std::cout << "  status            : " << peauth::errorCodeToString(report.error)
              << '\n';
    std::cout << "  signed           : " << (report.signed_pe ? "yes" : "no") << '\n';
    std::cout << "  digest verified  : " << (report.digest_verified ? "yes" : "no")
              << '\n';
    if (!report.digest_algorithm_oid.empty()) {
        std::cout << "  digest algorithm : " << report.digest_algorithm_oid << '\n';
    }
    std::cout << "  computed sha256  : " << peauth::digestToHex(report.computed_digest)
              << '\n';
    if (report.signed_pe) {
        std::cout << "  declared sha256  : "
                  << peauth::digestToHex(report.declared_digest) << '\n';
        std::cout << "  cert offset/size : " << report.certificate_offset << " / "
                  << report.certificate_table_length << '\n';
        std::cout << "  pkcs7 der length : " << report.pkcs7_der_length << '\n';
        std::cout << "  cert padding     : " << report.cert_padding_bytes << '\n';
    }
}

void printJson(const std::string& path, const peauth::AuthenticodeReport& report) {
    std::cout << "{"
              << "\"file\":\"" << path << "\","
              << "\"ok\":" << (report.error == peauth::ErrorCode::Ok ? "true" : "false")
              << ","
              << "\"error\":\"" << peauth::errorCodeToString(report.error) << "\","
              << "\"signed\":" << (report.signed_pe ? "true" : "false") << ","
              << "\"digestVerified\":" << (report.digest_verified ? "true" : "false")
              << ","
              << "\"algorithm\":\"" << report.digest_algorithm_oid << "\","
              << "\"computed\":\"" << peauth::digestToHex(report.computed_digest)
              << "\","
              << "\"declared\":\"" << peauth::digestToHex(report.declared_digest)
              << "\","
              << "\"certOffset\":" << report.certificate_offset << ","
              << "\"certTableLength\":" << report.certificate_table_length << ","
              << "\"derLength\":" << report.pkcs7_der_length << ","
              << "\"paddingBytes\":" << report.cert_padding_bytes << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    bool json_output = false;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: pe_verify [--json] <pe-file> [pe-file ...]\n";
            std::cout << "Offline Authenticode PE32/PE32+ SHA-256 integrity "
                         "verification with CVE-2013-3900 hardening.\n";
            return 0;
        } else {
            paths.push_back(argument);
        }
    }

    if (paths.empty()) {
        std::cerr << "pe_verify: no input files (use --help for usage)\n";
        return 2;
    }

    int exit_code = 0;
    for (const std::string& path : paths) {
        bool read_ok = false;
        const std::vector<std::uint8_t> bytes = readFileBytes(path, read_ok);
        if (!read_ok) {
            std::cerr << "pe_verify: cannot read file: " << path << '\n';
            exit_code = 2;
            continue;
        }
        const peauth::AuthenticodeReport report = peauth::verifyAuthenticode(bytes);
        if (json_output) {
            printJson(path, report);
        } else {
            printHuman(path, report);
        }
        if (report.error != peauth::ErrorCode::Ok) {
            exit_code = 1;
        }
    }
    return exit_code;
}
