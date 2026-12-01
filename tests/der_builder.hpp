#pragma once

#include "peauth/sha256.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Minimal, deterministic DER encoder used by the unit tests to synthesize
// faithful Authenticode PKCS#7 SpcIndirectDataContent blobs without any
// external cryptographic or signing dependency.
namespace peauth::testutil {

using ByteVec = std::vector<std::uint8_t>;

inline ByteVec derEncodeLength(std::size_t length) {
    ByteVec encoded;
    if (length < 0x80u) {
        encoded.push_back(static_cast<std::uint8_t>(length));
        return encoded;
    }
    std::uint8_t length_bytes[8] = {};
    unsigned int count = 0;
    std::size_t value = length;
    while (value > 0) {
        length_bytes[count++] = static_cast<std::uint8_t>(value & 0xffu);
        value >>= 8;
    }
    encoded.push_back(static_cast<std::uint8_t>(0x80u | count));
    for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
        encoded.push_back(length_bytes[static_cast<unsigned int>(i)]);
    }
    return encoded;
}

inline ByteVec derTlv(std::uint8_t tag, const ByteVec& content) {
    ByteVec tlv;
    tlv.push_back(tag);
    const ByteVec length = derEncodeLength(content.size());
    tlv.insert(tlv.end(), length.begin(), length.end());
    tlv.insert(tlv.end(), content.begin(), content.end());
    return tlv;
}

inline ByteVec derSequence(const std::vector<ByteVec>& children) {
    ByteVec content;
    for (const ByteVec& child : children) {
        content.insert(content.end(), child.begin(), child.end());
    }
    return derTlv(0x30u, content);
}

inline ByteVec derSet(const std::vector<ByteVec>& children) {
    ByteVec content;
    for (const ByteVec& child : children) {
        content.insert(content.end(), child.begin(), child.end());
    }
    return derTlv(0x31u, content);
}

inline ByteVec derOid(const ByteVec& oid_content) {
    return derTlv(0x06u, oid_content);
}

inline ByteVec derOctetString(const ByteVec& value) {
    return derTlv(0x04u, value);
}

inline ByteVec derNull() {
    return derTlv(0x05u, ByteVec{});
}

inline ByteVec derInteger(std::uint64_t value) {
    ByteVec bytes;
    if (value == 0) {
        bytes.push_back(0x00u);
    } else {
        while (value > 0) {
            bytes.insert(bytes.begin(),
                         static_cast<std::uint8_t>(value & 0xffu));
            value >>= 8;
        }
        if ((bytes[0] & 0x80u) != 0) {
            bytes.insert(bytes.begin(), 0x00u);
        }
    }
    return derTlv(0x02u, bytes);
}

inline ByteVec oidSha256Content() {
    return {0x60u, 0x86u, 0x48u, 0x01u, 0x65u, 0x03u, 0x04u, 0x02u, 0x01u};
}

inline ByteVec oidPkcs7DataContent() {
    return {0x2au, 0x86u, 0x48u, 0x86u, 0xf7u, 0x0du, 0x01u, 0x07u, 0x01u};
}

inline ByteVec oidPkcs7SignedDataContent() {
    return {0x2au, 0x86u, 0x48u, 0x86u, 0xf7u, 0x0du, 0x01u, 0x07u, 0x02u};
}

inline ByteVec oidSpcPeImageDataContent() {
    return {0x2bu, 0x06u, 0x01u, 0x04u, 0x01u,
            0x82u, 0x37u, 0x02u, 0x01u, 0x0fu};
}

// Build the SpcIndirectDataContent value embedding the given SHA-256 digest.
inline ByteVec buildSpcIndirectData(const Sha256::Digest& digest,
                                    const std::string& file_name) {
    const ByteVec sha256_algorithm =
        derSequence({derOid(oidSha256Content()), derNull()});
    const ByteVec digest_value( digest.begin(), digest.end());
    const ByteVec digest_info =
        derSequence({sha256_algorithm, derOctetString(digest_value)});

    ByteVec bmp_name;
    for (char character : file_name) {
        bmp_name.push_back(static_cast<std::uint8_t>(character));
        bmp_name.push_back(0x00u);
    }
    const ByteVec unicode_string = derTlv(0x80u, bmp_name);
    const ByteVec file_link = derTlv(0xa1u, unicode_string);
    const ByteVec spc_pe_image_data = derSequence({file_link});
    const ByteVec pe_image_value = derTlv(0xa0u, spc_pe_image_data);
    const ByteVec attribute_and_value =
        derSequence({derOid(oidSpcPeImageDataContent()), pe_image_value});

    return derSequence({attribute_and_value, digest_info});
}

// Build a complete (cryptographically unsigned but structurally faithful)
// PKCS#7 SignedData ContentInfo DER blob whose encapContentInfo carries the
// SpcIndirectDataContent above.
inline ByteVec buildPkcs7SignedDataDer(const Sha256::Digest& digest) {
    const ByteVec spc_indirect =
        buildSpcIndirectData(digest, "peauth-test.exe");
    const ByteVec econtent_octets = derOctetString(spc_indirect);
    const ByteVec econtent_explicit = derTlv(0xa0u, econtent_octets);
    const ByteVec encap_content_info =
        derSequence({derOid(oidPkcs7DataContent()), econtent_explicit});

    const ByteVec digest_algorithm =
        derSequence({derOid(oidSha256Content()), derNull()});
    const ByteVec digest_algorithms = derSet({digest_algorithm});
    const ByteVec version = derInteger(1);

    const ByteVec dummy_issuer =
        derSequence({derSequence({derTlv(0x0cu, ByteVec{'t', 'e', 's', 't'})})});
    const ByteVec dummy_serial = derOctetString(ByteVec(16, 0x11u));
    const ByteVec signer_identifier =
        derSequence({derInteger(1), dummy_issuer, dummy_serial});
    const ByteVec signature_value = derOctetString(ByteVec(64, 0x22u));
    const ByteVec signer_info = derSequence(
        {version, signer_identifier, digest_algorithm,
         derSequence({derOid(oidSha256Content()), derNull()}),
         signature_value});
    const ByteVec signer_infos = derSet({signer_info});

    const ByteVec dummy_certificate =
        derSequence({derInteger(1), derSequence({})});
    const ByteVec certificates = derTlv(0xa0u, dummy_certificate);

    const ByteVec signed_data =
        derSequence({version, digest_algorithms, encap_content_info,
                      certificates, signer_infos});
    return derSequence({derOid(oidPkcs7SignedDataContent()),
                        derTlv(0xa0u, signed_data)});
}

}  // namespace peauth::testutil
