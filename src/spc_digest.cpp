#include "internal.hpp"

#include "peauth/asn1.hpp"

#include <cstring>

namespace peauth {

namespace {

constexpr std::uint8_t kOidSha256[] = {
    0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01};
constexpr std::uint8_t kOidPkcs7Data[] = {
    0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01};
constexpr std::uint8_t kOidPkcs7SignedData[] = {
    0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x02};

bool oidContentEquals(const std::uint8_t* content, std::size_t length,
                      const std::uint8_t* expected,
                      std::size_t expected_length) noexcept {
    return length == expected_length &&
           std::memcmp(content, expected, expected_length) == 0;
}

bool oidTlvIs(const std::uint8_t* buffer, const asn1::TlvView& oid_tlv,
              const std::uint8_t* expected_oid,
              std::size_t expected_length) noexcept {
    return oid_tlv.tag == 0x06 &&
           oidContentEquals(buffer + oid_tlv.content_offset,
                            oid_tlv.content_length, expected_oid,
                            expected_length);
}

bool copySha256Digest(const std::uint8_t* buffer,
                      const asn1::TlvView& digest_octets,
                      Sha256::Digest& digest) {
    if (digest_octets.content_length != Sha256::Digest().size()) {
        return false;
    }
    std::memcpy(digest.data(), buffer + digest_octets.content_offset,
                Sha256::Digest().size());
    return true;
}

// Recursive fallback for benign encoder variations: match a DigestInfo-shaped
// SEQUENCE whose AlgorithmIdentifier is SHA-256 and whose second child is a
// 32-byte OCTET STRING.
bool findSha256DigestRecursive(const std::uint8_t* buffer,
                               std::size_t buffer_size,
                               std::size_t range_start,
                               std::size_t range_end,
                               unsigned int depth,
                               Sha256::Digest& digest,
                               std::string& oid_dotted) {
    if (depth > 32u || range_start >= range_end) {
        return false;
    }

    std::size_t position = range_start;
    while (position < range_end) {
        asn1::TlvView tlv;
        if (!asn1::parseTlv(buffer, buffer_size, position, tlv)) {
            return false;
        }
        const std::size_t tlv_end = tlv.offset + tlv.total_length;
        if (tlv_end > range_end) {
            return false;
        }

        if (tlv.tag == 0x30) {
            asn1::TlvView algorithm_identifier;
            if (asn1::parseTlv(buffer, buffer_size, tlv.content_offset,
                               algorithm_identifier) &&
                algorithm_identifier.tag == 0x30) {
                asn1::TlvView algorithm_oid;
                if (asn1::parseTlv(buffer, buffer_size,
                                   algorithm_identifier.content_offset,
                                   algorithm_oid) &&
                    oidTlvIs(buffer, algorithm_oid, kOidSha256,
                             sizeof(kOidSha256))) {
                    const std::size_t after_alg =
                        algorithm_identifier.offset +
                        algorithm_identifier.total_length;
                    asn1::TlvView digest_octets;
                    if (asn1::parseTlv(buffer, buffer_size, after_alg,
                                       digest_octets) &&
                        digest_octets.tag == 0x04 &&
                        copySha256Digest(buffer, digest_octets, digest)) {
                        oid_dotted = asn1::decodeOid(
                            buffer + algorithm_oid.content_offset,
                            algorithm_oid.content_length);
                        return true;
                    }
                }
            }

            if (findSha256DigestRecursive(
                    buffer, buffer_size, tlv.content_offset,
                    tlv.content_offset + tlv.content_length, depth + 1u,
                    digest, oid_dotted)) {
                return true;
            }
        }

        position = tlv_end;
    }
    return false;
}

}  // namespace

ErrorCode extractSpcSha256Digest(const std::uint8_t* der,
                                std::size_t der_length,
                                Sha256::Digest& digest,
                                std::string& oid_dotted) {
    asn1::TlvView content_info;
    if (!asn1::parseTlv(der, der_length, 0, content_info) ||
        content_info.tag != 0x30 || content_info.total_length != der_length) {
        return ErrorCode::BadDerEncoding;
    }

    std::size_t position = content_info.content_offset;
    asn1::TlvView content_type_oid;
    if (!asn1::parseTlv(der, der_length, position, content_type_oid) ||
        !oidTlvIs(der, content_type_oid, kOidPkcs7SignedData,
                  sizeof(kOidPkcs7SignedData))) {
        return ErrorCode::SpcContentNotFound;
    }
    position += content_type_oid.total_length;

    asn1::TlvView signed_data_explicit;
    if (!asn1::parseTlv(der, der_length, position, signed_data_explicit) ||
        signed_data_explicit.tag != 0xa0) {
        return ErrorCode::BadDerEncoding;
    }

    asn1::TlvView signed_data;
    if (!asn1::parseTlv(der, der_length,
                        signed_data_explicit.content_offset, signed_data) ||
        signed_data.tag != 0x30) {
        return ErrorCode::BadDerEncoding;
    }

    bool found_encap = false;
    asn1::TlvView encap_content_info{};
    position = signed_data.content_offset;
    const std::size_t signed_data_end =
        signed_data.content_offset + signed_data.content_length;
    while (position < signed_data_end) {
        asn1::TlvView child;
        if (!asn1::parseTlv(der, der_length, position, child)) {
            return ErrorCode::BadDerEncoding;
        }
        const std::size_t child_end = child.offset + child.total_length;
        if (child_end > signed_data_end) {
            return ErrorCode::BadDerEncoding;
        }
        if (child.tag == 0x30) {
            asn1::TlvView first_child;
            if (asn1::parseTlv(der, der_length, child.content_offset,
                               first_child) &&
                oidTlvIs(der, first_child, kOidPkcs7Data,
                          sizeof(kOidPkcs7Data))) {
                encap_content_info = child;
                found_encap = true;
                break;
            }
        }
        position = child_end;
    }
    if (!found_encap) {
        return ErrorCode::SpcContentNotFound;
    }

    position = encap_content_info.content_offset;
    asn1::TlvView encap_type_oid;
    if (!asn1::parseTlv(der, der_length, position, encap_type_oid) ||
        !oidTlvIs(der, encap_type_oid, kOidPkcs7Data,
                  sizeof(kOidPkcs7Data))) {
        return ErrorCode::BadDerEncoding;
    }
    position += encap_type_oid.total_length;

    asn1::TlvView econtent_explicit;
    if (!asn1::parseTlv(der, der_length, position, econtent_explicit) ||
        econtent_explicit.tag != 0xa0) {
        return ErrorCode::BadDerEncoding;
    }

    asn1::TlvView econtent_octets;
    if (!asn1::parseTlv(der, der_length,
                        econtent_explicit.content_offset, econtent_octets) ||
        econtent_octets.tag != 0x04) {
        return ErrorCode::BadDerEncoding;
    }

    asn1::TlvView spc_indirect;
    if (!asn1::parseTlv(der, der_length,
                        econtent_octets.content_offset, spc_indirect) ||
        spc_indirect.tag != 0x30) {
        return ErrorCode::BadDerEncoding;
    }

    position = spc_indirect.content_offset;
    asn1::TlvView attribute_value;
    if (!asn1::parseTlv(der, der_length, position, attribute_value) ||
        attribute_value.tag != 0x30) {
        return ErrorCode::BadDerEncoding;
    }
    position += attribute_value.total_length;

    asn1::TlvView digest_info;
    if (!asn1::parseTlv(der, der_length, position, digest_info) ||
        digest_info.tag != 0x30) {
        return ErrorCode::SpcContentNotFound;
    }

    position = digest_info.content_offset;
    asn1::TlvView algorithm_identifier;
    if (!asn1::parseTlv(der, der_length, position, algorithm_identifier) ||
        algorithm_identifier.tag != 0x30) {
        return ErrorCode::BadDerEncoding;
    }
    asn1::TlvView algorithm_oid;
    if (!asn1::parseTlv(der, der_length,
                        algorithm_identifier.content_offset, algorithm_oid) ||
        algorithm_oid.tag != 0x06) {
        return ErrorCode::BadDerEncoding;
    }
    oid_dotted = asn1::decodeOid(der + algorithm_oid.content_offset,
                                algorithm_oid.content_length);
    if (!oidTlvIs(der, algorithm_oid, kOidSha256, sizeof(kOidSha256))) {
        return ErrorCode::DigestAlgorithmUnsupported;
    }

    position = algorithm_identifier.offset + algorithm_identifier.total_length;
    asn1::TlvView digest_octets;
    if (!asn1::parseTlv(der, der_length, position, digest_octets) ||
        digest_octets.tag != 0x04) {
        return ErrorCode::BadDerEncoding;
    }
    if (!copySha256Digest(der, digest_octets, digest)) {
        return ErrorCode::DigestLengthInvalid;
    }
    return ErrorCode::Ok;
}

// Recursive fallback entry point used by the certificate inspector when the
// strict navigation does not recognise the encoder layout.
bool findSpcSha256DigestFallback(const std::uint8_t* der, std::size_t der_length,
                                 Sha256::Digest& digest,
                                 std::string& oid_dotted) {
    return findSha256DigestRecursive(der, der_length, 0, der_length, 0,
                                      digest, oid_dotted);
}

}  // namespace peauth
