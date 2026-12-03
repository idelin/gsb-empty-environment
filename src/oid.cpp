#include "pace/pace.hpp"

namespace pace {

namespace {

const Bytes& oid_128_content() {
    // 0.4.0.127.0.7.2.2.4.2.2
    static const Bytes content = hex_decode("04007f00070202040202");
    return content;
}

const Bytes& oid_192_content() {
    // 0.4.0.127.0.7.2.2.4.2.3
    static const Bytes content = hex_decode("04007f00070202040203");
    return content;
}

const Bytes& oid_256_content() {
    // 0.4.0.127.0.7.2.2.4.2.4
    static const Bytes content = hex_decode("04007f00070202040204");
    return content;
}

const Bytes& oid_3des_ecdh_gm_content() {
    // 0.4.0.127.0.7.2.2.1.3 (id-PACE-ECDH-GM-3DES-CBC-CBC, forbidden)
    static const Bytes content = hex_decode("04007f000702020103");
    return content;
}

bool arcs_have_prefix(const std::vector<std::uint32_t>& arcs,
                      const std::vector<std::uint32_t>& prefix) {
    if (arcs.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (arcs[i] != prefix[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

namespace oids {

const Bytes& ecdh_gm_aes_cbc_cmac_128() { return oid_128_content(); }
const Bytes& ecdh_gm_aes_cbc_cmac_192() { return oid_192_content(); }
const Bytes& ecdh_gm_aes_cbc_cmac_256() { return oid_256_content(); }
const Bytes& ecdh_gm_3des_cbc_cbc() { return oid_3des_ecdh_gm_content(); }

}  // namespace oids

PaceError oid_decode_content(const Bytes& content,
                            std::vector<std::uint32_t>& arcs) {
    arcs.clear();
    if (content.empty()) {
        return PaceError::OidMalformed;
    }

    // The first content byte encodes the first two arcs as 40*arc0 + arc1.
    std::uint8_t first = content[0];
    arcs.push_back(static_cast<std::uint32_t>(first / 40));
    arcs.push_back(static_cast<std::uint32_t>(first % 40));
    if (arcs[0] > 2 || (arcs[0] == 2 && arcs[1] > 39)) {
        return PaceError::OidMalformed;
    }

    std::size_t pos = 1;
    while (pos < content.size()) {
        std::uint64_t arc = 0;
        bool first_octet = true;
        while (true) {
            if (pos >= content.size()) {
                return PaceError::OidMalformed;  // truncated base-128 group
            }
            std::uint8_t octet = content[pos++];
            if (first_octet && (octet & 0x7F) == 0x00 && (octet & 0x80) != 0) {
                return PaceError::OidMalformed;  // non-minimal encoding
            }
            first_octet = false;
            arc = (arc << 7) | static_cast<std::uint64_t>(octet & 0x7F);
            if (arc > 0xFFFFFFFFULL) {
                return PaceError::OidMalformed;
            }
            if ((octet & 0x80) == 0) {
                break;
            }
        }
        arcs.push_back(static_cast<std::uint32_t>(arc));
    }
    return PaceError::Ok;
}

Bytes oid_encode_arcs(const std::vector<std::uint32_t>& arcs) {
    if (arcs.size() < 2) {
        return Bytes();
    }
    Bytes content;
    content.push_back(static_cast<std::uint8_t>(arcs[0] * 40 + arcs[1]));
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        std::uint32_t arc = arcs[i];
        std::uint8_t stack[5];
        std::size_t count = 0;
        do {
            stack[count++] = static_cast<std::uint8_t>(arc & 0x7F);
            arc >>= 7;
        } while (arc != 0);
        for (std::size_t j = count; j > 0; --j) {
            std::uint8_t octet = stack[j - 1];
            if (j > 1) {
                octet |= 0x80;
            }
            content.push_back(octet);
        }
    }
    return content;
}

Bytes oid_der(const Bytes& content) {
    return der::encode_tlv(der::tag_object_identifier(), content);
}

std::string oid_to_string(const Bytes& content) {
    std::vector<std::uint32_t> arcs;
    if (oid_decode_content(content, arcs) != PaceError::Ok) {
        return std::string();
    }
    std::string result;
    for (std::size_t i = 0; i < arcs.size(); ++i) {
        if (i != 0) {
            result.push_back('.');
        }
        result += std::to_string(arcs[i]);
    }
    return result;
}

SuiteInfo classify_pace_oid(const Bytes& oid_content) {
    SuiteInfo info;

    if (oid_content == oid_128_content()) {
        info.cls = SuiteInfo::Class::Allowed128;
        info.aes_key_bytes = 16;
        info.name = "id-PACE-ECDH-GM-AES-CBC-CMAC-128";
        return info;
    }
    if (oid_content == oid_192_content()) {
        info.cls = SuiteInfo::Class::Allowed192;
        info.aes_key_bytes = 24;
        info.name = "id-PACE-ECDH-GM-AES-CBC-CMAC-192";
        return info;
    }
    if (oid_content == oid_256_content()) {
        info.cls = SuiteInfo::Class::Allowed256;
        info.aes_key_bytes = 32;
        info.name = "id-PACE-ECDH-GM-AES-CBC-CMAC-256";
        return info;
    }

    // Recognize the whole BSI 3DES-CBC-CBC PACE branch
    // (0.4.0.127.0.7.2.2.1.*) as an explicit downgrade target.
    std::vector<std::uint32_t> arcs;
    if (oid_decode_content(oid_content, arcs) == PaceError::Ok) {
        const std::vector<std::uint32_t> k3DesPrefix = {
            0, 4, 0, 127, 0, 7, 2, 2, 1};
        if (arcs_have_prefix(arcs, k3DesPrefix)) {
            info.cls = SuiteInfo::Class::Forbidden3Des;
            info.name = "id-PACE-*-3DES-CBC-CBC (forbidden)";
            return info;
        }
    }

    info.cls = SuiteInfo::Class::Other;
    info.name = "unknown/unsupported PACE OID";
    return info;
}

bool is_allowed_pace_oid(const Bytes& oid_content,
                         std::size_t* aes_key_bytes) {
    SuiteInfo info = classify_pace_oid(oid_content);
    if (info.cls != SuiteInfo::Class::Allowed128 &&
        info.cls != SuiteInfo::Class::Allowed192 &&
        info.cls != SuiteInfo::Class::Allowed256) {
        return false;
    }
    if (aes_key_bytes != nullptr) {
        *aes_key_bytes = info.aes_key_bytes;
    }
    return true;
}

}  // namespace pace
