#pragma once

#include "name_constraints/name_constraints.hpp"

#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace ncv_test {

using ncv::Bytes;
using ncv::NameConstraints;
using ncv::NameKind;
using ncv::Rdn;
using ncv::Subtree;
using ncv::X500Name;
using ncv::der::Writer;

constexpr const char* kOidCn = "2.5.4.3";
constexpr const char* kOidNameConstraints = "2.5.29.30";
constexpr const char* kOidSubjectAltName = "2.5.29.17";
constexpr const char* kOidSha256WithRsa = "1.2.840.113549.1.1.11";

// Encode one Subtree base as its GeneralName TLV.
inline Bytes general_name_tlv(const Subtree& subtree) {
    Writer writer;
    switch (subtree.kind) {
        case NameKind::Dns:
            writer.write_context_primitive(
                2, Bytes(subtree.text.begin(), subtree.text.end()));
            break;
        case NameKind::Rfc822:
            writer.write_context_primitive(
                1, Bytes(subtree.text.begin(), subtree.text.end()));
            break;
        case NameKind::Uri:
            writer.write_context_primitive(
                6, Bytes(subtree.text.begin(), subtree.text.end()));
            break;
        case NameKind::Ip: {
            Bytes raw = subtree.ip.address;
            raw.insert(raw.end(), subtree.ip.mask.begin(), subtree.ip.mask.end());
            writer.write_context_primitive(7, raw);
            break;
        }
        case NameKind::Directory: {
            Writer rdn_content;
            for (const Rdn& rdn : subtree.dn.rdns) {
                Writer set_writer;
                for (const ncv::X500Attribute& attribute : rdn.attributes) {
                    Writer atv;
                    atv.write_oid(attribute.oid);
                    const std::uint8_t tag =
                        attribute.value_tag != 0 ? attribute.value_tag : 0x0C;
                    atv.write_tlv(tag, Bytes(attribute.value.begin(),
                                              attribute.value.end()));
                    set_writer.write_sequence(atv.take());
                }
                rdn_content.write_set(set_writer.take());
            }
            Writer name_sequence;
            name_sequence.write_sequence(rdn_content.take());
            writer.write_context_constructed(4, name_sequence.take());
            break;
        }
    }
    return writer.take();
}

// Encode a GeneralSubtree SEQUENCE wrapping a base GeneralName TLV, optionally
// with a minimum [0] INTEGER content byte or a maximum [1] field.
inline Bytes general_subtree_tlv(const Bytes& base_tlv,
                                int minimum_value = -1,
                                bool add_maximum = false) {
    Writer body;
    body.write_bytes(base_tlv);
    if (minimum_value >= 0) {
        body.write_context_primitive(
            0, Bytes{static_cast<std::uint8_t>(minimum_value & 0xFF)});
    }
    if (add_maximum) {
        body.write_context_primitive(1, Bytes{0x00});
    }
    Writer sequence;
    sequence.write_sequence(body.take());
    return sequence.take();
}

// Encode a structured NameConstraints object as its DER SEQUENCE.
inline Bytes encode_name_constraints_der(const NameConstraints& constraints) {
    Writer body;
    if (constraints.has_permitted_subtrees || !constraints.permitted.empty()) {
        Writer permitted_concat;
        for (const Subtree& subtree : constraints.permitted) {
            permitted_concat.write_bytes(
                general_subtree_tlv(general_name_tlv(subtree)));
        }
        body.write_context_constructed(0, permitted_concat.take());
    }
    if (constraints.has_excluded_subtrees || !constraints.excluded.empty()) {
        Writer excluded_concat;
        for (const Subtree& subtree : constraints.excluded) {
            excluded_concat.write_bytes(
                general_subtree_tlv(general_name_tlv(subtree)));
        }
        body.write_context_constructed(1, excluded_concat.take());
    }
    Writer outer;
    outer.write_sequence(body.take());
    return outer.take();
}

// Build a full Subject Name SEQUENCE containing a single CN RDN.
inline Bytes build_cn_name_der(const std::string& common_name) {
    Writer attribute_value;
    attribute_value.write_oid(kOidCn);
    attribute_value.write_utf8_string(common_name);
    Writer atv_sequence;
    atv_sequence.write_sequence(attribute_value.take());
    Writer rdn_set;
    rdn_set.write_set(atv_sequence.take());
    Writer name_content;
    name_content.write_bytes(rdn_set.take());
    Writer name_sequence;
    name_sequence.write_sequence(name_content.take());
    return name_sequence.take();
}

// Build the extnValue content for SubjectAltName: the GeneralNames SEQUENCE.
inline Bytes build_general_names_der(const std::vector<Bytes>& general_name_tlvs) {
    Writer concatenated;
    for (const Bytes& name_tlv : general_name_tlvs) {
        concatenated.write_bytes(name_tlv);
    }
    Writer sequence;
    sequence.write_sequence(concatenated.take());
    return sequence.take();
}

// Build one Extension SEQUENCE.  extension_value_content is the octets that
// go inside extnValue OCTET STRING (i.e. the encoded extension value).
inline Bytes build_extension_der(const std::string& oid,
                                 const Bytes& extension_value_content,
                                 bool critical = false) {
    Writer extension_body;
    extension_body.write_oid(oid);
    if (critical) {
        extension_body.write_tlv(0x01, Bytes{0x01});
    }
    extension_body.write_octet_string(extension_value_content);
    Writer extension_sequence;
    extension_sequence.write_sequence(extension_body.take());
    return extension_sequence.take();
}

// Build a minimal but structurally valid DER Certificate carrying the given
// subject Name and extension TLVs.  Signature bytes are dummy and never parsed.
inline Bytes build_certificate_der(const Bytes& subject_name_der,
                                    const std::vector<Bytes>& extension_tlvs) {
    Writer version_integer;
    version_integer.write_integer(2);
    Writer version_wrapper;
    version_wrapper.write_context_constructed(0, version_integer.take());

    Writer serial;
    serial.write_integer(1);

    Writer algorithm_body;
    algorithm_body.write_oid(kOidSha256WithRsa);
    algorithm_body.write_tlv(0x05, Bytes{});
    Writer algorithm_identifier;
    algorithm_identifier.write_sequence(algorithm_body.take());
    const Bytes algorithm_tlv = algorithm_identifier.take();

    Writer validity_body;
    validity_body.write_tlv(0x17, Bytes(
        {'2', '5', '0', '1', '0', '1', '0', '0', '0', '0', '0', '0', 'Z'}));
    validity_body.write_tlv(0x17, Bytes(
        {'3', '0', '0', '1', '0', '1', '0', '0', '0', '0', '0', '0', 'Z'}));
    Writer validity;
    validity.write_sequence(validity_body.take());

    Writer spki_body;
    spki_body.write_oid(kOidSha256WithRsa);
    spki_body.write_tlv(0x05, Bytes{});
    spki_body.write_tlv(0x03, Bytes{0x00, 0x01, 0x02, 0x03});
    Writer spki;
    spki.write_sequence(spki_body.take());

    Writer extensions_concat;
    for (const Bytes& extension_tlv : extension_tlvs) {
        extensions_concat.write_bytes(extension_tlv);
    }
    Writer extensions_sequence;
    extensions_sequence.write_sequence(extensions_concat.take());
    Writer extensions_wrapper;
    extensions_wrapper.write_context_constructed(3, extensions_sequence.take());

    Writer tbs_body;
    tbs_body.write_bytes(version_wrapper.take());
    tbs_body.write_bytes(serial.take());
    tbs_body.write_bytes(algorithm_tlv);
    tbs_body.write_bytes(subject_name_der); // issuer
    tbs_body.write_bytes(validity.take());
    tbs_body.write_bytes(subject_name_der); // subject
    tbs_body.write_bytes(spki.take());
    tbs_body.write_bytes(extensions_wrapper.take());
    Writer tbs_sequence;
    tbs_sequence.write_sequence(tbs_body.take());

    Writer signature_bitstring;
    signature_bitstring.write_tlv(0x03, Bytes{0x00, 0xAA, 0xBB, 0xCC, 0xDD});

    Writer certificate_body;
    certificate_body.write_bytes(tbs_sequence.take());
    certificate_body.write_bytes(algorithm_tlv);
    certificate_body.write_bytes(signature_bitstring.take());
    Writer certificate;
    certificate.write_sequence(certificate_body.take());
    return certificate.take();
}

// Read a test fixture relative to NCV_SOURCE_DIR (defined by CMake).
inline std::optional<Bytes> read_fixture(const std::string& relative_path) {
#ifdef NCV_SOURCE_DIR
    const std::string path = std::string(NCV_SOURCE_DIR) + "/" + relative_path;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    std::vector<char> raw((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
    Bytes data;
    data.reserve(raw.size());
    for (char byte : raw) {
        data.push_back(static_cast<std::uint8_t>(byte));
    }
    return data;
#else
    (void)relative_path;
    return std::nullopt;
#endif
}

} // namespace ncv_test
