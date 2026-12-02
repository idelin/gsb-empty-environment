#include "gsb/pkinit/oid.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <limits>
#include <sstream>

namespace gsb::pkinit {

namespace {

std::vector<std::uint32_t> parseDottedArcs(const std::string& dotted) {
    if (dotted.empty()) {
        throw der::DerError("empty OID dotted string");
    }
    std::vector<std::uint32_t> arcs;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = dotted.find('.', start);
        const std::string token =
            dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (token.empty() ||
            !std::all_of(token.begin(), token.end(),
                        [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)); })) {
            throw der::DerError("invalid OID dotted component: " + token);
        }
        unsigned long long value = 0;
        for (char ch : token) {
            value = value * 10ULL + static_cast<unsigned long long>(ch - '0');
            if (value > static_cast<unsigned long long>(std::numeric_limits<std::uint32_t>::max())) {
                throw der::DerError("OID arc overflow");
            }
        }
        arcs.push_back(static_cast<std::uint32_t>(value));
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    if (arcs.size() < 2 || arcs[0] > 2) {
        throw der::DerError("OID must start with arcs 0/1/2 and have at least two arcs");
    }
    if (arcs[0] < 2 && arcs[1] > 39) {
        throw der::DerError("invalid OID second arc for first arc 0/1");
    }
    if (arcs[0] * 40U + arcs[1] > 0xFFU) {
        throw der::DerError("OID first arcs cannot be encoded in one byte");
    }
    return arcs;
}

std::string joinArcs(const std::vector<std::uint32_t>& arcs) {
    std::ostringstream out;
    for (std::size_t i = 0; i < arcs.size(); ++i) {
        if (i != 0) {
            out << '.';
        }
        out << arcs[i];
    }
    return out.str();
}

}  // namespace

Oid Oid::fromDotted(const std::string& dotted) {
    Oid oid;
    oid.arcs_ = parseDottedArcs(dotted);
    oid.dotted_ = joinArcs(oid.arcs_);
    oid.content_ = der::encodeOidContent(oid.arcs_);
    return oid;
}

Oid Oid::fromContent(der::ByteView content) {
    if (content.empty()) {
        throw der::DerError("OID content is empty");
    }
    Oid oid;
    const std::uint32_t firstByte = content[0];
    oid.arcs_.push_back(firstByte / 40U);
    oid.arcs_.push_back(firstByte % 40U);
    if (oid.arcs_[0] > 2U) {
        throw der::DerError("invalid OID first arc");
    }
    if (oid.arcs_[0] < 2U && oid.arcs_[1] > 39U) {
        throw der::DerError("invalid OID second arc");
    }
    std::size_t index = 1;
    while (index < content.size()) {
        std::uint64_t value = 0;
        int groups = 0;
        std::uint8_t firstPayload = 0;
        std::uint8_t byte = 0;
        do {
            if (index >= content.size()) {
                throw der::DerError("truncated OID arc");
            }
            byte = content[index++];
            if (groups == 0) {
                firstPayload = static_cast<std::uint8_t>(byte & 0x7FU);
            }
            value = (value << 7) | static_cast<std::uint64_t>(byte & 0x7FU);
            if (value > std::numeric_limits<std::uint32_t>::max()) {
                throw der::DerError("OID arc overflow");
            }
            ++groups;
        } while ((byte & 0x80U) != 0);
        if (groups > 1 && firstPayload == 0) {
            throw der::DerError("OID arc is not minimally encoded");
        }
        oid.arcs_.push_back(static_cast<std::uint32_t>(value));
    }
    oid.dotted_ = joinArcs(oid.arcs_);
    oid.content_ = der::Bytes(content.begin(), content.end());
    return oid;
}

bool Oid::hasPrefix(const Oid& prefix) const {
    if (prefix.arcs_.size() >= arcs_.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.arcs_.size(); ++i) {
        if (arcs_[i] != prefix.arcs_[i]) {
            return false;
        }
    }
    return true;
}

std::string oidDisplayName(const std::string& dotted) {
    if (dotted == kOidExtKeyUsage.dotted()) return "id-ce-extKeyUsage";
    if (dotted == kOidSubjectAltName.dotted()) return "id-ce-subjectAltName";
    if (dotted == kOidMsUpn.dotted()) return "msUPN (szOID_NT_PRINCIPAL_NAME)";
    if (dotted == kOidPkinitSan.dotted()) return "id-pkinit-san";
    if (dotted == kOidNtdsCaSecurityExt.dotted()) return "szOID_NTDS_CA_SECURITY_EXT";
    if (dotted == kOidNtdsObjectSid.dotted()) return "szOID_NTDS_OBJECTSID";
    if (dotted == kOidClientAuth.dotted()) return "Client Authentication";
    if (dotted == kOidPkinitClientAuthShort.dotted()) return "id-pkinit-kp-clientAuth";
    if (dotted == kOidPkinitClientAuthMs.dotted()) return "id-pkinit-KPClientAuth (MS-PKCA)";
    if (dotted == kOidSmartCardLogon.dotted()) return "Smart Card Logon";
    if (dotted == kOidCodeSigning.dotted()) return "Code Signing";
    if (dotted == kOidEmailProtection.dotted()) return "Email Protection";
    return dotted;
}

}  // namespace gsb::pkinit
