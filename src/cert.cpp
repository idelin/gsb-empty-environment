#include "matter_case/cert.hpp"

#include <cstring>

namespace matter_case::cert {

namespace {

constexpr uint8_t kEcdsaSha256Oid[] = {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};

bool bytesContain(ByteView haystack, const uint8_t* needle, size_t needle_length) {
    if (needle_length > haystack.size) return false;
    for (size_t i = 0; i + needle_length <= haystack.size; ++i) {
        if (std::memcmp(haystack.data + i, needle, needle_length) == 0) return true;
    }
    return false;
}

Status parseSignatureAlgorithm(const tlv::Element& certificate, uint8_t& algorithm) {
    const tlv::Element* algorithm_element = certificate.findContext(kTagSignatureAlgorithm);
    if (algorithm_element == nullptr)
        return Status::failure(ErrorCode::CertificateAlgorithm, "missing sig-algo");

    if (algorithm_element->type == tlv::ElementType::UInt8 ||
        algorithm_element->type == tlv::ElementType::UInt16 ||
        algorithm_element->type == tlv::ElementType::UInt32 ||
        algorithm_element->type == tlv::ElementType::UInt64) {
        if (algorithm_element->unsigned_value != kSigAlgoEcdsaSha256)
            return Status::failure(ErrorCode::CertificateAlgorithm,
                                   "only ECDSA-SHA256 certificates are accepted");
        algorithm = kSigAlgoEcdsaSha256;
        return Status::success();
    }

    if (algorithm_element->type == tlv::ElementType::ByteString1Length ||
        algorithm_element->type == tlv::ElementType::ByteString2Length ||
        algorithm_element->type == tlv::ElementType::ByteString4Length ||
        algorithm_element->type == tlv::ElementType::ByteString8Length) {
        ByteView encoded(algorithm_element->bytes_value);
        if (encoded.size == std::char_traits<char>::length("ECDSA-SHA256") &&
            std::memcmp(encoded.data, "ECDSA-SHA256", encoded.size) == 0) {
            algorithm = kSigAlgoEcdsaSha256;
            return Status::success();
        }
        if (bytesContain(encoded, kEcdsaSha256Oid, sizeof(kEcdsaSha256Oid))) {
            algorithm = kSigAlgoEcdsaSha256;
            return Status::success();
        }
    }

    return Status::failure(ErrorCode::CertificateAlgorithm,
                           "unsupported signature algorithm encoding");
}

Status parseValidity(const tlv::Element& certificate, CertificateInfo& info) {
    const tlv::Element* validity = certificate.findContext(kTagValidity);
    if (validity == nullptr || !validity->isContainer())
        return Status::failure(ErrorCode::CertificateValidity, "missing validity structure");

    uint64_t not_before = 0;
    uint64_t not_after = 0;
    if (!validity->getContextUInt(1, not_before) || !validity->getContextUInt(2, not_after))
        return Status::failure(ErrorCode::CertificateValidity,
                               "validity must contain notBefore and notAfter");
    if (not_before > UINT32_MAX || not_after > UINT32_MAX || not_before >= not_after)
        return Status::failure(ErrorCode::CertificateValidity, "invalid validity interval");

    info.not_before_matter_epoch = static_cast<uint32_t>(not_before);
    info.not_after_matter_epoch = static_cast<uint32_t>(not_after);
    return Status::success();
}

Status parsePublicKey(const tlv::Element& certificate, CertificateInfo& info) {
    const tlv::Element* key = certificate.findContext(kTagSubjectPublicKey);
    if (key == nullptr)
        return Status::failure(ErrorCode::CertificateParse, "missing subject public key");

    if (key->type == tlv::ElementType::ByteString1Length ||
        key->type == tlv::ElementType::ByteString2Length ||
        key->type == tlv::ElementType::ByteString4Length ||
        key->type == tlv::ElementType::ByteString8Length) {
        if (isUncompressedP256PublicKey(key->bytes_value)) {
            info.public_key = key->bytes_value;
            return Status::success();
        }
    } else if (key->isContainer()) {
        for (uint8_t tag : {uint8_t(1), uint8_t(2), uint8_t(3)}) {
            Bytes candidate;
            if (key->getContextBytes(tag, candidate) && isUncompressedP256PublicKey(candidate)) {
                info.public_key = std::move(candidate);
                return Status::success();
            }
        }
    }
    return Status::failure(ErrorCode::CertificateParse,
                           "subject public key must be a 65-byte uncompressed P-256 key");
}

Status parseBasicConstraints(const tlv::Element& certificate, CertificateInfo& info) {
    const tlv::Element* constraints = certificate.findContext(kTagBasicConstraints);
    if (constraints == nullptr) return Status::success();

    info.basic_constraints_present = true;
    if (constraints->type == tlv::ElementType::BooleanTrue ||
        constraints->type == tlv::ElementType::BooleanFalse) {
        info.is_ca = constraints->type == tlv::ElementType::BooleanTrue;
        return Status::success();
    }
    if (!constraints->isContainer())
        return Status::failure(ErrorCode::BasicConstraintsInvalid,
                              "basic-constraints must be boolean or structure");

    bool is_ca = false;
    if (constraints->getContextBool(1, is_ca)) info.is_ca = is_ca;
    uint64_t path_len = 0;
    if (constraints->getContextUInt(2, path_len)) {
        if (path_len > UINT32_MAX)
            return Status::failure(ErrorCode::BasicConstraintsInvalid, "pathLen too large");
        info.path_len = static_cast<uint32_t>(path_len);
    }
    return Status::success();
}

Status parseKeyUsage(const tlv::Element& certificate, CertificateInfo& info) {
    const tlv::Element* usage = certificate.findContext(kTagKeyUsage);
    if (usage == nullptr) return Status::success();

    info.key_usage_present = true;
    if (usage->type == tlv::ElementType::UInt8 || usage->type == tlv::ElementType::UInt16 ||
        usage->type == tlv::ElementType::UInt32 || usage->type == tlv::ElementType::UInt64) {
        info.key_usage = static_cast<uint16_t>(usage->unsigned_value & 0xffffu);
        return Status::success();
    }
    if (usage->type == tlv::ElementType::ByteString1Length ||
        usage->type == tlv::ElementType::ByteString2Length ||
        usage->type == tlv::ElementType::ByteString4Length ||
        usage->type == tlv::ElementType::ByteString8Length) {
        if (usage->bytes_value.size() == 1)
            info.key_usage = usage->bytes_value[0];
        else if (usage->bytes_value.size() >= 2)
            info.key_usage = readLe16(usage->bytes_value.data());
        return Status::success();
    }
    return Status::failure(ErrorCode::KeyUsageInvalid, "unsupported key-usage encoding");
}

Status parseCatTags(const tlv::Element& certificate, CertificateInfo& info) {
    const tlv::Element* cats = certificate.findContext(kTagMatterCaseAuthTag);
    if (cats == nullptr) return Status::success();

    auto append_uint = [&](const tlv::Element& value) -> Status {
        switch (value.type) {
            case tlv::ElementType::UInt8:
            case tlv::ElementType::UInt16:
            case tlv::ElementType::UInt32:
                info.case_auth_tags.push_back(static_cast<uint32_t>(value.unsigned_value));
                return Status::success();
            case tlv::ElementType::UInt64:
                if (value.unsigned_value > UINT32_MAX)
                    return Status::failure(ErrorCode::CertificateParse,
                                          "CAT must be 32-bit");
                info.case_auth_tags.push_back(static_cast<uint32_t>(value.unsigned_value));
                return Status::success();
            default:
                return Status::failure(ErrorCode::CertificateParse, "CAT must be an integer");
        }
    };

    if (cats->isContainer() && cats->type == tlv::ElementType::Array) {
        for (const tlv::Element& cat : cats->children) {
            Status status = append_uint(cat);
            if (!status) return status;
        }
        return Status::success();
    }
    return append_uint(*cats);
}

void writeCertificateFields(tlv::Writer& writer, const CertificateFields& fields,
                            const Bytes* signature) {
    writer.startStructure(tlv::Tag::anonymous());

    if (!fields.serial_number.empty())
        writer.writeBytes(tlv::Tag::context(kTagSerialNumber), fields.serial_number);
    writer.writeUInt8(tlv::Tag::context(kTagSignatureAlgorithm),
                      fields.signature_algorithm);

    writer.startStructure(tlv::Tag::context(kTagValidity));
    writer.writeUInt32(tlv::Tag::context(1), fields.not_before_matter_epoch);
    writer.writeUInt32(tlv::Tag::context(2), fields.not_after_matter_epoch);
    writer.endContainer();

    writer.writeString(tlv::Tag::context(kTagSubject), "matter-case-certificate");
    writer.writeBytes(tlv::Tag::context(kTagSubjectPublicKey), fields.public_key);

    if (fields.basic_constraints_present) {
        writer.startStructure(tlv::Tag::context(kTagBasicConstraints));
        writer.writeBool(tlv::Tag::context(1), fields.is_ca);
        writer.writeUInt32(tlv::Tag::context(2), fields.path_len);
        writer.endContainer();
    }

    if (fields.key_usage_present)
        writer.writeUInt16(tlv::Tag::context(kTagKeyUsage), fields.key_usage);

    if (fields.node_id != 0)
        writer.writeUInt64(tlv::Tag::context(kTagMatterNodeId), fields.node_id);
    writer.writeUInt64(tlv::Tag::context(kTagMatterFabricId), fields.fabric_id);

    if (fields.case_auth_tags.size() == 1) {
        writer.writeUInt32(tlv::Tag::context(kTagMatterCaseAuthTag),
                           fields.case_auth_tags.front());
    } else if (fields.case_auth_tags.size() > 1) {
        writer.startArray(tlv::Tag::context(kTagMatterCaseAuthTag));
        for (uint32_t cat : fields.case_auth_tags)
            writer.writeUInt32(tlv::Tag::anonymous(), cat);
        writer.endContainer();
    }

    if (signature != nullptr && !signature->empty())
        writer.writeBytes(tlv::Tag::context(kTagSignature), *signature);

    writer.endContainer();
}

}  // namespace

uint32_t matterEpochFromUnix(uint64_t unix_seconds) {
    if (unix_seconds < kMatterEpochToUnixEpochOffset) return 0;
    return static_cast<uint32_t>(unix_seconds - kMatterEpochToUnixEpochOffset);
}

bool isValidOperationalNodeId(uint64_t node_id) {
    return node_id >= kUndefinedNodeId + 1 && node_id <= kReservedNodeIdUpperBound;
}

bool catSatisfiesMinimum(uint32_t required_minimum, const std::vector<uint32_t>& actual) {
    if (required_minimum == 0) return true;
    for (uint32_t cat : actual) {
        if (cat >= required_minimum) return true;
    }
    return false;
}

Result<CertificateInfo> parseCertificate(ByteView certificate_tlv) {
    if (certificate_tlv.data == nullptr || certificate_tlv.size == 0)
        return Result<CertificateInfo>(ErrorCode::CertificateParse, "empty certificate");

    tlv::Element root;
    Status decode_status = tlv::decodeRoot(
        Bytes(certificate_tlv.data, certificate_tlv.data + certificate_tlv.size), root);
    if (!decode_status) return Result<CertificateInfo>(decode_status.error);
    if (root.type != tlv::ElementType::Structure)
        return Result<CertificateInfo>(ErrorCode::CertificateParse,
                                       "certificate root must be a TLV structure");

    CertificateInfo info;
    info.raw = Bytes(certificate_tlv.data, certificate_tlv.data + certificate_tlv.size);
    info.root = std::move(root);

    Status status = parseSignatureAlgorithm(info.root, info.signature_algorithm);
    if (!status) return Result<CertificateInfo>(status.error);

    status = parseValidity(info.root, info);
    if (!status) return Result<CertificateInfo>(status.error);

    status = parsePublicKey(info.root, info);
    if (!status) return Result<CertificateInfo>(status.error);

    const tlv::Element* signature = info.root.findContext(kTagSignature);
    if (signature == nullptr || signature->bytes_value.empty())
        return Result<CertificateInfo>(ErrorCode::CertificateParse, "missing certificate signature");
    info.signature = signature->bytes_value;

    uint64_t fabric_id = 0;
    if (!info.root.getContextUInt(kTagMatterFabricId, fabric_id))
        return Result<CertificateInfo>(ErrorCode::FabricIdInvalid, "missing matter-fabric-id");
    info.fabric_id = fabric_id;
    if (info.fabric_id == 0)
        return Result<CertificateInfo>(ErrorCode::FabricIdInvalid, "fabric-id must be nonzero");

    uint64_t node_id = 0;
    if (info.root.getContextUInt(kTagMatterNodeId, node_id))
        info.node_id = node_id;
    else if (info.root.findContext(kTagMatterNodeId) != nullptr)
            return Result<CertificateInfo>(ErrorCode::NodeIdInvalid, "invalid matter-node-id");

    status = parseBasicConstraints(info.root, info);
    if (!status) return Result<CertificateInfo>(status.error);
    status = parseKeyUsage(info.root, info);
    if (!status) return Result<CertificateInfo>(status.error);
    status = parseCatTags(info.root, info);
    if (!status) return Result<CertificateInfo>(status.error);

    return info;
}

Status validateCertificateForRole(const CertificateInfo& certificate, CertificateRole role,
                                 const ValidationOptions& options) {
    if (certificate.signature_algorithm != kSigAlgoEcdsaSha256)
        return Status::failure(ErrorCode::CertificateAlgorithm, "ECDSA-SHA256 required");
    if (certificate.fabric_id == 0)
        return Status::failure(ErrorCode::FabricIdInvalid, "fabric-id must be nonzero");

    if (options.enforce_validity &&
        (options.now_matter_epoch < certificate.not_before_matter_epoch ||
         options.now_matter_epoch > certificate.not_after_matter_epoch)) {
        return Status::failure(ErrorCode::CertificateValidity,
                               "certificate is outside its 2000-epoch validity interval");
    }

    if (certificate.node_id != 0 && !isValidOperationalNodeId(certificate.node_id))
        return Status::failure(ErrorCode::NodeIdInvalid, "illegal Matter node-id");

    switch (role) {
        case CertificateRole::RootAuthority:
            if (!certificate.basic_constraints_present || !certificate.is_ca)
                return Status::failure(ErrorCode::BasicConstraintsInvalid,
                                       "RCAC must assert cA=true");
            if (options.enforce_key_usage &&
                (certificate.key_usage & kKeyUsageKeyCertSign) == 0)
                return Status::failure(ErrorCode::KeyUsageInvalid,
                                       "RCAC lacks keyCertSign");
            break;
        case CertificateRole::IntermediateAuthority:
            if (!certificate.basic_constraints_present || !certificate.is_ca)
                return Status::failure(ErrorCode::BasicConstraintsInvalid,
                                       "ICAC must assert cA=true");
            if (options.enforce_key_usage &&
                (certificate.key_usage & kKeyUsageKeyCertSign) == 0)
                return Status::failure(ErrorCode::KeyUsageInvalid,
                                       "ICAC lacks keyCertSign");
            break;
        case CertificateRole::NodeOperational:
            if (!certificate.basic_constraints_present || certificate.is_ca)
                return Status::failure(ErrorCode::BasicConstraintsInvalid,
                                       "NOC must assert cA=false");
            if (options.enforce_key_usage &&
                (certificate.key_usage & kKeyUsageDigitalSignature) == 0)
                return Status::failure(ErrorCode::KeyUsageInvalid,
                                       "NOC lacks digitalSignature");
            if (!isValidOperationalNodeId(certificate.node_id))
                return Status::failure(ErrorCode::NodeIdInvalid,
                                       "NOC has an illegal Matter node-id");
            if (options.enforce_cat && options.required_case_cat != 0 &&
                !catSatisfiesMinimum(options.required_case_cat, certificate.case_auth_tags))
                return Status::failure(ErrorCode::CatInsufficient,
                                       "NOC CAT is below the ACL minimum");
            break;
    }
    return Status::success();
}

Status verifyCertificateSignature(const CertificateInfo& certificate,
                                  ByteView issuer_public_key,
                                  const CryptoCallbacks& crypto) {
    Bytes tbs = certificate.raw;
    const tlv::Element* signature = certificate.root.findContext(kTagSignature);
    if (signature != nullptr && signature->wire_length > 0) {
        if (signature->wire_offset > tbs.size() ||
            signature->wire_length > tbs.size() - signature->wire_offset)
            return Status::failure(ErrorCode::CertificateParse, "signature wire range is invalid");
        tbs.erase(tbs.begin() + static_cast<std::ptrdiff_t>(signature->wire_offset),
                  tbs.begin() + static_cast<std::ptrdiff_t>(signature->wire_offset +
                                                             signature->wire_length));
    }
    return cryptoEcdsaVerify(crypto, issuer_public_key, tbs, certificate.signature);
}

Status verifyCertificateChain(const CertificateChain& chain,
                              const CryptoCallbacks& crypto,
                              const ValidationOptions& options,
                              CertificateInfo* node_out) {
    Status crypto_status = validateCryptoCallbacks(crypto);
    if (!crypto_status) return crypto_status;
    if (chain.root_certificate.empty() || chain.node_certificate.empty())
        return Status::failure(ErrorCode::CertificateChain, "RCAC and NOC are required");

    Result<CertificateInfo> root = parseCertificate(chain.root_certificate);
    if (!root) return Status{false, root.error()};
    Status status = validateCertificateForRole(root.value(), CertificateRole::RootAuthority, options);
    if (!status) return status;

    status = verifyCertificateSignature(root.value(), root.value().public_key, crypto);
    if (!status)
        return Status::failure(ErrorCode::CertificateChain, "RCAC self-signature verification failed");

    Result<CertificateInfo> node = parseCertificate(chain.node_certificate);
    if (!node) return Status{false, node.error()};
    status = validateCertificateForRole(node.value(), CertificateRole::NodeOperational, options);
    if (!status) return status;

    uint64_t expected_fabric = root.value().fabric_id;
    if (node.value().fabric_id != expected_fabric)
        return Status::failure(ErrorCode::FabricMismatch,
                               "NOC fabric-id does not match RCAC fabric-id");

    const CertificateInfo* issuer = &root.value();
    std::optional<CertificateInfo> intermediate_storage;
    if (!chain.intermediate_certificate.empty()) {
        Result<CertificateInfo> intermediate_result =
            parseCertificate(chain.intermediate_certificate);
        if (!intermediate_result) return Status{false, intermediate_result.error()};
        intermediate_storage.emplace(std::move(intermediate_result.value()));
        CertificateInfo& intermediate = *intermediate_storage;
        status = validateCertificateForRole(intermediate,
                                           CertificateRole::IntermediateAuthority, options);
        if (!status) return status;
        if (intermediate.fabric_id != expected_fabric)
            return Status::failure(ErrorCode::FabricMismatch,
                                   "ICAC fabric-id does not match RCAC fabric-id");
        if (node.value().fabric_id != intermediate.fabric_id)
            return Status::failure(ErrorCode::FabricMismatch,
                                   "NOC fabric-id does not match ICAC fabric-id");

        status = verifyCertificateSignature(intermediate, root.value().public_key, crypto);
        if (!status)
            return Status::failure(ErrorCode::CertificateChain, "ICAC signature verification failed");
        issuer = &intermediate;
    }

    status = verifyCertificateSignature(node.value(), issuer->public_key, crypto);
    if (!status)
        return Status::failure(ErrorCode::CertificateChain, "NOC signature verification failed");

    if (node_out != nullptr) *node_out = std::move(node.value());
    return Status::success();
}

Result<Bytes> encodeCertificateTbs(const CertificateFields& fields) {
    tlv::Writer writer;
    writeCertificateFields(writer, fields, nullptr);
    if (!writer.buffer().empty()) return writer.take();
    return Result<Bytes>(ErrorCode::CertificateParse, "failed to encode certificate TBS");
}

Result<Bytes> buildSignedCertificate(const CertificateFields& fields,
                                    const CryptoCallbacks& crypto,
                                    ByteView signing_private_key) {
    Status crypto_status = validateCryptoCallbacks(crypto);
    if (!crypto_status) return Result<Bytes>(crypto_status.error);
    if (!isUncompressedP256PublicKey(fields.public_key))
        return Result<Bytes>(ErrorCode::InvalidEphemeralPublicKey,
                             "certificate subject key must be a 65-byte P-256 key");

    Result<Bytes> tbs = encodeCertificateTbs(fields);
    if (!tbs) return Result<Bytes>(tbs.error());
    Result<Bytes> signature = cryptoEcdsaSign(crypto, signing_private_key, tbs.value());
    if (!signature) return signature.error();

    tlv::Writer writer;
    writeCertificateFields(writer, fields, &signature.value());
    return writer.take();
}

}  // namespace matter_case::cert
