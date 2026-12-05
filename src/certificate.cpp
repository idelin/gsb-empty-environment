#include "ti/secure/certificate.hpp"

#include "ti/secure/der.hpp"

#include <array>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace ti::secure {
namespace {

bool fail(Error& error, ErrorCode code, const char* message, std::size_t offset = 0) {
    error = make_error(code, message, offset);
    return false;
}

std::size_t offset_in_cert(ByteView view, ByteView certificate) {
    if (view.data() == nullptr || certificate.data() == nullptr) {
        return 0;
    }
    return static_cast<std::size_t>(view.data() - certificate.data());
}

bool expect_sequence(const der::Node& node, Error& error, const char* what) {
    if (!node.is_universal(16) || !node.constructed) {
        return fail(error, ErrorCode::CertificateStructureInvalid, what, 0);
    }
    return true;
}

bool parse_algorithm_oid(
    const der::Node& node,
    std::string& oid,
    Error& error) {
    if (!expect_sequence(node, error, "AlgorithmIdentifier must be a SEQUENCE")) {
        return false;
    }
    if (node.children.empty() || node.children.size() > 2) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "invalid AlgorithmIdentifier child count");
    }
    return der::parse_oid(node.children[0], oid, error);
}

bool parse_uint32_node(const der::Node& node, std::uint32_t& value, Error& error) {
    std::uint64_t wide = 0;
    if (!der::parse_uint64(node, wide, error)) {
        return false;
    }
    if (wide > std::numeric_limits<std::uint32_t>::max()) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "INTEGER exceeds uint32 range");
    }
    value = static_cast<std::uint32_t>(wide);
    return true;
}

bool parse_boot_info(const der::Node& value, BootInfo& boot, Error& error) {
    if (!expect_sequence(value, error, "Boot Info must be a SEQUENCE") ||
        value.children.size() != 3) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Boot Info must contain core, address and type");
    }
    std::uint64_t core = 0;
    std::uint64_t address = 0;
    std::uint64_t type = 0;
    if (!der::parse_uint64(value.children[0], core, error) ||
        !der::parse_uint64(value.children[1], address, error) ||
        !der::parse_uint64(value.children[2], type, error)) {
        return false;
    }
    if (core > std::numeric_limits<std::uint32_t>::max()) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Boot Info core ID is out of range");
    }

    // K3 tooling emits either { core, loadAddress, imageType } or the
    // older { core, imageType, loadAddress } ordering.  Image type is
    // always 0..2, while a useful load address is normally larger.
    std::uint64_t image_type = 0;
    std::uint64_t load_address = 0;
    if (address <= 2 && type <= 2) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Boot Info ordering is ambiguous");
    }
    if (type <= 2) {
        image_type = type;
        load_address = address;
    } else if (address <= 2) {
        image_type = address;
        load_address = type;
    } else {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Boot Info image type is out of range");
    }
    boot.core_id = static_cast<std::uint32_t>(core);
    boot.load_address = load_address;
    boot.image_type = static_cast<ImageType>(image_type);
    return true;
}

bool parse_image_integrity(
    const der::Node& value,
    ImageIntegrity& integrity,
    Error& error) {
    if (!expect_sequence(value, error, "Image Integrity must be a SEQUENCE")) {
        return false;
    }
    if (value.children.size() == 2) {
        if (!der::parse_uint64(value.children[0], integrity.image_length, error)) {
            return false;
        }
        const der::Node& digest = value.children[1];
        if (!digest.is_universal(4) || digest.content.size() != 64) {
            return fail(error, ErrorCode::CertificateExtensionInvalid,
                        "Image Integrity digest must be a 64-byte OCTET STRING");
        }
        std::memcpy(integrity.digest.data(), digest.content.data(), 64);
        return true;
    }
    if (value.children.size() != 3) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Image Integrity must contain two or three fields");
    }
    std::string sha_oid;
    if (!der::parse_oid(value.children[0], sha_oid, error)) {
        return false;
    }
    if (sha_oid != "2.16.840.1.101.3.4.2.3") {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Image Integrity shaType must be SHA-512");
    }
    const der::Node& digest = value.children[1];
    if (!digest.is_universal(4) || digest.content.size() != 64) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Image Integrity digest must be a 64-byte OCTET STRING");
    }
    std::memcpy(integrity.digest.data(), digest.content.data(), 64);
    return der::parse_uint64(value.children[2], integrity.image_length, error);
}

bool parse_software_revision(
    const der::Node& value,
    std::uint32_t& revision,
    Error& error) {
    if (value.is_universal(2)) {
        return parse_uint32_node(value, revision, error);
    }
    if (value.is_universal(16) && value.children.size() == 1 &&
        value.children[0].is_universal(2)) {
        return parse_uint32_node(value.children[0], revision, error);
    }
    {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Software Revision must be INTEGER or SEQUENCE { INTEGER }");
    }
}

bool integer_uid_to_bytes(
    const der::Node& node,
    std::vector<std::uint8_t>& uid) {
    std::uint64_t value = 0;
    Error ignored;
    if (!der::parse_uint64(node, value, ignored)) {
        return false;
    }
    uid.resize(8);
    for (std::size_t i = 0; i < uid.size(); ++i) {
        uid[uid.size() - 1 - i] =
            static_cast<std::uint8_t>(value >> (i * 8u));
    }
    return true;
}

bool parse_debug_extension(
    const der::Node& value,
    DebugExtension& debug,
    Error& error) {
    if (!expect_sequence(value, error, "Debug Extension must be a SEQUENCE") ||
        value.children.size() != 2) {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Debug Extension must contain UID and level mask");
    }

    const der::Node& uid_node = value.children[0];
    if (uid_node.is_universal(4)) {
        if (uid_node.content.empty() || uid_node.content.size() > 64) {
            return fail(error, ErrorCode::CertificateExtensionInvalid,
                        "Debug UID OCTET STRING must contain 1..64 bytes");
        }
        debug.uid.assign(uid_node.content.begin(), uid_node.content.end());
    } else if (uid_node.is_universal(2)) {
        if (!integer_uid_to_bytes(uid_node, debug.uid)) {
            return fail(error, ErrorCode::CertificateExtensionInvalid,
                        "Debug UID INTEGER is malformed");
        }
    } else if (uid_node.is_universal(16)) {
        if (uid_node.children.empty() || uid_node.children.size() > 8) {
            return fail(error, ErrorCode::CertificateExtensionInvalid,
                        "Debug UID word sequence must contain 1..8 INTEGERs");
        }
        debug.uid.clear();
        debug.uid.reserve(uid_node.children.size() * 4);
        for (const der::Node& word_node : uid_node.children) {
            std::uint32_t word = 0;
            if (!parse_uint32_node(word_node, word, error)) {
                return false;
            }
            for (std::size_t i = 0; i < 4; ++i) {
                debug.uid.push_back(
                    static_cast<std::uint8_t>(word >> ((3 - i) * 8u)));
            }
        }
    } else {
        return fail(error, ErrorCode::CertificateExtensionInvalid,
                    "Debug UID must be OCTET STRING, INTEGER, or two-word SEQUENCE");
    }

    return parse_uint32_node(value.children[1], debug.level, error);
}

}  // namespace

namespace detail {

bool parse_extensions(
    const der::Node& extensions_wrapper,
    Certificate& certificate,
    Error& error) {
    if (!extensions_wrapper.constructed ||
        extensions_wrapper.children.size() != 1 ||
        !expect_sequence(extensions_wrapper.children[0],
                         error,
                         "X.509 Extensions must contain a SEQUENCE")) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "invalid [3] EXPLICIT Extensions wrapper");
    }

    const der::Node& extensions = extensions_wrapper.children[0];
    bool seen_boot = false;
    bool seen_integrity = false;
    bool seen_swrev = false;
    bool seen_debug = false;

    for (const der::Node& extension : extensions.children) {
        if (!expect_sequence(extension, error, "Extension must be a SEQUENCE")) {
            return false;
        }
        if (extension.children.size() < 2 || extension.children.size() > 3) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "Extension must contain OID, optional critical bit and value");
        }
        if (!extension.children[0].is_universal(6)) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "Extension identifier must be an OBJECT IDENTIFIER");
        }
        std::string oid;
        if (!der::parse_oid(extension.children[0], oid, error)) {
            return false;
        }

        const der::Node* value_node = nullptr;
        if (extension.children.size() == 3) {
            if (!extension.children[1].is_universal(1)) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "Extension critical field must be BOOLEAN");
            }
            value_node = &extension.children[2];
        } else {
            if (extension.children[1].is_universal(1)) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "Extension with two children must end in extnValue");
            }
            value_node = &extension.children[1];
        }
        if (!value_node->is_universal(4)) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "Extension value must be an OCTET STRING");
        }

        const bool is_boot = oid == kOidBootInfo;
        const bool is_integrity = oid == kOidImageIntegrity;
        const bool is_swrev = oid == kOidSoftwareRevision;
        const bool is_debug = oid == kOidDebug;
        if (!is_boot && !is_integrity && !is_swrev && !is_debug) {
            continue;
        }

        Result<der::Node> inner = der::parse(value_node->content);
        if (!inner) {
            error = inner.error();
            return false;
        }

        if (is_boot) {
            if (seen_boot) {
                return fail(error, ErrorCode::CertificateExtensionDuplicate,
                            "duplicate Boot Info extension");
            }
            seen_boot = true;
            if (!parse_boot_info(inner.value(), certificate.boot_info, error)) {
                return false;
            }
            certificate.has_boot_info_ = true;
        } else if (is_integrity) {
            if (seen_integrity) {
                return fail(error, ErrorCode::CertificateExtensionDuplicate,
                            "duplicate Image Integrity extension");
            }
            seen_integrity = true;
            if (!parse_image_integrity(
                    inner.value(), certificate.image_integrity, error)) {
                return false;
            }
            certificate.has_image_integrity_ = true;
        } else if (is_swrev) {
            if (seen_swrev) {
                return fail(error, ErrorCode::CertificateExtensionDuplicate,
                            "duplicate Software Revision extension");
            }
            seen_swrev = true;
            if (!parse_software_revision(
                    inner.value(), certificate.software_revision, error)) {
                return false;
            }
            certificate.has_software_revision_ = true;
        } else {
            if (seen_debug) {
                return fail(error, ErrorCode::CertificateExtensionDuplicate,
                            "duplicate Debug extension");
            }
            seen_debug = true;
            if (!parse_debug_extension(
                    inner.value(), certificate.debug_extension, error)) {
                return false;
            }
            certificate.has_debug_extension_ = true;
        }
    }
    return true;
}

bool validate_name(const der::Node& node, Error& error, const char* name_kind) {
    return expect_sequence(node, error, name_kind);
}

bool validate_validity(const der::Node& node, Error& error) {
    if (!expect_sequence(node, error, "Validity must be a SEQUENCE")) {
        return false;
    }
    if (node.children.size() != 2) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "Validity must contain notBefore and notAfter");
    }
    for (const der::Node& time : node.children) {
        if (!time.is_universal(23) && !time.is_universal(24)) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "Validity time must be UTCTime or GeneralizedTime");
        }
    }
    return true;
}

bool parse_tbs(
    const der::Node& tbs,
    Certificate& certificate,
    ByteView certificate_bytes,
    Error& error) {
    if (!expect_sequence(tbs, error, "TBSCertificate must be a SEQUENCE")) {
        return false;
    }

    std::size_t index = 0;
    std::uint32_t version = 0;
    if (index < tbs.children.size() && tbs.children[index].is_context(0)) {
        const der::Node& version_wrapper = tbs.children[index];
        if (!version_wrapper.constructed || version_wrapper.children.size() != 1 ||
            !version_wrapper.children[0].is_universal(2)) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "version [0] must explicitly wrap one INTEGER");
        }
        std::uint32_t explicit_version = 0;
        if (!parse_uint32_node(version_wrapper.children[0],
                              explicit_version,
                              error)) {
            return false;
        }
        if (explicit_version > 2) {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "X.509 version is greater than v3");
        }
        version = explicit_version + 1;
        ++index;
    } else {
        version = 1;
    }

    if (tbs.children.size() < index + 6) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "TBSCertificate is missing mandatory fields");
    }

    if (!der::parse_uint64(tbs.children[index], certificate.serial_number, error)) {
        return false;
    }
    ++index;

    std::string tbs_signature_algorithm;
    if (!parse_algorithm_oid(tbs.children[index], tbs_signature_algorithm, error)) {
        return false;
    }
    ++index;

    if (!validate_name(tbs.children[index], error, "issuer Name must be a SEQUENCE")) {
        return false;
    }
    ++index;
    if (!validate_validity(tbs.children[index], error)) {
        return false;
    }
    ++index;
    if (!validate_name(tbs.children[index], error, "subject Name must be a SEQUENCE")) {
        return false;
    }
    ++index;

    const der::Node& spki = tbs.children[index];
    if (!expect_sequence(spki, error, "SubjectPublicKeyInfo must be a SEQUENCE") ||
        spki.children.size() != 2) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "SubjectPublicKeyInfo must contain algorithm and key");
    }
    std::string spki_algorithm;
    if (!parse_algorithm_oid(spki.children[0], spki_algorithm, error)) {
        return false;
    }
    if (!spki.children[1].is_universal(3) ||
        der::bit_string_bytes(spki.children[1]).empty()) {
        return fail(error, ErrorCode::CertificateStructureInvalid,
                    "SubjectPublicKeyInfo key must be a non-empty BIT STRING");
    }
    certificate.public_key_hash = sha512(spki.raw);
    certificate.spki_offset_ = offset_in_cert(spki.raw, certificate_bytes);
    certificate.spki_size_ = spki.raw.size();
    ++index;

    bool seen_issuer_uid = false;
    bool seen_subject_uid = false;
    bool seen_extensions = false;
    while (index < tbs.children.size()) {
        const der::Node& optional = tbs.children[index];
        if (optional.is_context(1)) {
            if (seen_issuer_uid || seen_subject_uid || seen_extensions) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "issuerUniqueID is out of order or duplicated");
            }
            seen_issuer_uid = true;
        } else if (optional.is_context(2)) {
            if (seen_subject_uid || seen_extensions) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "subjectUniqueID is out of order or duplicated");
            }
            seen_subject_uid = true;
        } else if (optional.is_context(3)) {
            if (seen_extensions) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "extensions [3] is duplicated");
            }
            seen_extensions = true;
            if (version != 3) {
                return fail(error, ErrorCode::CertificateStructureInvalid,
                            "X.509 extensions require v3 certificate");
            }
            if (!parse_extensions(optional, certificate, error)) {
                return false;
            }
        } else {
            return fail(error, ErrorCode::CertificateStructureInvalid,
                        "unexpected TBSCertificate field");
        }
        ++index;
    }

    certificate.version = version;
    certificate.tbs_offset_ = offset_in_cert(tbs.raw, certificate_bytes);
    certificate.tbs_size_ = tbs.raw.size();
    certificate.signature_algorithm_oid = std::move(tbs_signature_algorithm);
    return true;
}

}  // namespace detail

ByteView Certificate::tbs_certificate() const noexcept {
    if (der_.empty()) {
        return {};
    }
    return ByteView(der_.data() + tbs_offset_, tbs_size_);
}

ByteView Certificate::subject_public_key_info() const noexcept {
    if (der_.empty()) {
        return {};
    }
    return ByteView(der_.data() + spki_offset_, spki_size_);
}

ByteView Certificate::signature() const noexcept {
    if (der_.empty()) {
        return {};
    }
    return ByteView(der_.data() + signature_offset_, signature_size_);
}

Result<Certificate> parse_certificate(ByteView input) {
    if (input.empty()) {
        return make_error(ErrorCode::DerTruncated,
                          "empty certificate input", 0);
    }

    Certificate certificate;
    certificate.der_.assign(input.begin(), input.end());
    Result<der::Node> parsed = der::parse(ByteView(certificate.der_));
    if (!parsed) {
        return parsed.error();
    }

    const der::Node& root = parsed.value();
    if (!root.is_universal(16) || root.children.size() != 3) {
        return make_error(ErrorCode::CertificateStructureInvalid,
                          "Certificate must be a three-element SEQUENCE", 0);
    }
    const der::Node& tbs = root.children[0];
    const der::Node& signature_algorithm = root.children[1];
    const der::Node& signature_value = root.children[2];
    if (!tbs.is_universal(16) ||
        !signature_algorithm.is_universal(16) ||
        !signature_value.is_universal(3)) {
        return make_error(ErrorCode::CertificateStructureInvalid,
                          "Certificate field tags are invalid", 0);
    }
    if (der::bit_string_bytes(signature_value).empty()) {
        return make_error(ErrorCode::CertificateStructureInvalid,
                          "Certificate signature is empty", 0);
    }

    Error error;
    if (!detail::parse_tbs(
            tbs,
            certificate,
            ByteView(certificate.der_),
            error)) {
        return error;
    }

    std::string outer_algorithm;
    if (!parse_algorithm_oid(signature_algorithm, outer_algorithm, error)) {
        return error;
    }
    if (outer_algorithm != certificate.signature_algorithm_oid) {
        return make_error(
            ErrorCode::CertificateSignatureAlgorithmMismatch,
            "TBS and outer signatureAlgorithm OIDs differ",
            0);
    }

    certificate.signature_unused_bits = signature_value.content[0];
    const ByteView signature_bytes = der::bit_string_bytes(signature_value);
    certificate.signature_offset_ =
        offset_in_cert(signature_bytes, ByteView(certificate.der_));
    certificate.signature_size_ = signature_bytes.size();
    return certificate;
}

bool constant_time_equal(ByteView left, ByteView right) {
    if (left.size() != right.size()) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

}  // namespace ti::secure
