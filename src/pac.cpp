#include "eapfast/pac.hpp"

#include "eapfast/crypto.hpp"
#include "eapfast/tlv.hpp"

#include <optional>

namespace eapfast {
namespace {

constexpr std::size_t pac_opaque_header_size = 16;
constexpr std::size_t pac_opaque_tag_size = 16;
constexpr std::size_t pac_opaque_nonce_size = 12;

struct RecoveredFields {
    std::optional<Bytes> pac_key;
    std::optional<Bytes> authority_id;
    std::optional<Bytes> identity;
    std::optional<std::uint32_t> expires_at;
    std::optional<Bytes> authority_id_info;
};

Bytes encode_credential_plaintext(const PacCredential& credential) {
    const Bytes info = concat({
        tlv::encode_pac_attribute(
            static_cast<std::uint16_t>(tlv::PacAttributeType::authority_id),
            credential.authority_id),
        tlv::encode_pac_attribute(
            static_cast<std::uint16_t>(tlv::PacAttributeType::identity),
            credential.identity),
        [&credential]() {
            Bytes lifetime;
            append_u32_be(lifetime, credential.expires_at_unix);
            return tlv::encode_pac_attribute(
                static_cast<std::uint16_t>(tlv::PacAttributeType::pac_lifetime),
                lifetime);
        }(),
        credential.authority_id_info.empty()
            ? Bytes{}
            : tlv::encode_pac_attribute(
                  static_cast<std::uint16_t>(
                      tlv::PacAttributeType::authority_id_info),
                  credential.authority_id_info)});

    return concat({
        tlv::encode_pac_attribute(
            static_cast<std::uint16_t>(tlv::PacAttributeType::pac_key),
            credential.pac_key),
        tlv::encode_pac_attribute(
            static_cast<std::uint16_t>(tlv::PacAttributeType::pac_info), info)});
}

void set_once(std::optional<Bytes>& destination, const tlv::PacAttribute& attribute,
              const char* name) {
    if (destination.has_value()) {
        throw Error(ErrorCode::duplicate_attribute,
                    std::string("duplicate PAC attribute: ") + name);
    }
    destination = attribute.value;
}

void collect_fields(ByteSpan data, RecoveredFields& fields, bool inside_pac_info) {
    for (const auto& attribute : tlv::parse_pac_attributes(data)) {
        switch (static_cast<tlv::PacAttributeType>(attribute.type)) {
            case tlv::PacAttributeType::pac_key: {
                if (attribute.value.size() != PacServer::pac_key_size) {
                    throw Error(ErrorCode::invalid_pac_opaque,
                                "PAC-Key must be 32 bytes");
                }
                set_once(fields.pac_key, attribute, "PAC-Key");
                break;
            }
            case tlv::PacAttributeType::pac_lifetime: {
                if (attribute.value.size() != 4) {
                    throw Error(ErrorCode::invalid_pac_opaque,
                                "PAC-Lifetime must be four bytes");
                }
                if (fields.expires_at.has_value()) {
                    throw Error(ErrorCode::duplicate_attribute,
                                "duplicate PAC-Lifetime attribute");
                }
                fields.expires_at = read_u32_be(attribute.value);
                break;
            }
            case tlv::PacAttributeType::authority_id:
                if (attribute.value.empty()) {
                    throw Error(ErrorCode::invalid_pac_opaque,
                                "A-ID must not be empty");
                }
                set_once(fields.authority_id, attribute, "A-ID");
                break;
            case tlv::PacAttributeType::identity:
                if (attribute.value.empty()) {
                    throw Error(ErrorCode::invalid_pac_opaque,
                                "I-ID must not be empty");
                }
                set_once(fields.identity, attribute, "I-ID");
                break;
            case tlv::PacAttributeType::authority_id_info:
                set_once(fields.authority_id_info, attribute, "A-ID-Info");
                break;
            case tlv::PacAttributeType::pac_info:
                if (inside_pac_info) {
                    throw Error(ErrorCode::malformed_tlv,
                                "PAC-Info must not be recursively nested");
                }
                collect_fields(attribute.value, fields, true);
                break;
            default:
                // Unknown non-mandatory PAC attributes are forward-compatible
                // extensions and do not affect credential validity.
                break;
        }
    }
}

std::uint16_t encoded_length(std::size_t size) {
    if (size > 0xffffU) {
        throw Error(ErrorCode::invalid_argument,
                    "PAC-Opaque plaintext is too large");
    }
    return static_cast<std::uint16_t>(size);
}

}  // namespace

PacServer::PacServer(Bytes master_key) : master_key_(std::move(master_key)) {
    if (master_key_.size() < 16) {
        throw Error(ErrorCode::invalid_key_material,
                    "PAC master key must contain at least 16 bytes");
    }

    Bytes derived =
        crypto::hmac_sha256(master_key_,
                            ByteSpan("EAP-FAST PAC-Opaque encryption key v1"));
    encryption_key_.assign(derived.begin(), derived.begin() + 16);
    secure_wipe(derived);
}

PacServer::~PacServer() {
    secure_wipe(master_key_);
    secure_wipe(encryption_key_);
}

Bytes PacServer::seal(const PacCredential& credential) const {
    const Bytes nonce = random_bytes(pac_opaque_nonce_size);
    return seal(credential, ByteSpan(nonce));
}

Bytes PacServer::seal(const PacCredential& credential, ByteSpan nonce) const {
    if (credential.pac_key.size() != pac_key_size) {
        throw Error(ErrorCode::invalid_key_material,
                    "PAC-Key must be exactly 32 bytes");
    }
    if (credential.authority_id.empty() || credential.identity.empty()) {
        throw Error(ErrorCode::invalid_argument,
                    "A-ID and I-ID must not be empty");
    }
    if (nonce.size() != pac_opaque_nonce_size) {
        throw Error(ErrorCode::invalid_argument,
                    "PAC-Opaque nonce must be 12 bytes");
    }

    Bytes plaintext = encode_credential_plaintext(credential);
    const std::uint16_t ciphertext_length = encoded_length(plaintext.size());

    Bytes header;
    header.reserve(pac_opaque_header_size);
    header.push_back(1);  // version
    header.push_back(0);  // reserved
    append_u16_be(header, ciphertext_length);
    header.insert(header.end(), nonce.data(), nonce.data() + nonce.size());

    const Bytes aad(header.begin(), header.begin() + 4);
    crypto::AeadResult encrypted;
    try {
        encrypted =
            crypto::aes_128_gcm_encrypt(encryption_key_, nonce, plaintext, aad);
    } catch (...) {
        secure_wipe(plaintext);
        throw;
    }
    secure_wipe(plaintext);

    Bytes output;
    output.reserve(header.size() + encrypted.ciphertext.size() +
                   encrypted.tag.size());
    output.insert(output.end(), header.begin(), header.end());
    output.insert(output.end(), encrypted.ciphertext.begin(),
                  encrypted.ciphertext.end());
    output.insert(output.end(), encrypted.tag.begin(), encrypted.tag.end());
    return output;
}

PacCredential PacServer::unseal(ByteSpan pac_opaque,
                                ByteSpan expected_authority_id,
                                std::uint32_t now_unix) const {
    if (pac_opaque.size() < pac_opaque_header_size + pac_opaque_tag_size) {
        throw Error(ErrorCode::invalid_pac_opaque,
                    "PAC-Opaque is too short");
    }
    if (pac_opaque.data()[0] != 1) {
        throw Error(ErrorCode::invalid_pac_opaque,
                    "unsupported PAC-Opaque version");
    }
    if (pac_opaque.data()[1] != 0) {
        throw Error(ErrorCode::invalid_pac_opaque,
                    "PAC-Opaque reserved byte must be zero");
    }

    const std::uint16_t ciphertext_length = read_u16_be(
        ByteSpan(pac_opaque.data() + 2, 2));
    const std::size_t expected_size =
        pac_opaque_header_size + static_cast<std::size_t>(ciphertext_length) +
        pac_opaque_tag_size;
    if (pac_opaque.size() != expected_size) {
        throw Error(ErrorCode::invalid_pac_opaque,
                    "PAC-Opaque length does not match its header");
    }

    const ByteSpan nonce(pac_opaque.data() + 4, pac_opaque_nonce_size);
    const ByteSpan ciphertext(pac_opaque.data() + pac_opaque_header_size,
                              ciphertext_length);
    const ByteSpan tag(pac_opaque.data() + pac_opaque_header_size +
                           ciphertext_length,
                       pac_opaque_tag_size);
    const ByteSpan aad(pac_opaque.data(), 4);

    Bytes plaintext;
    if (!crypto::aes_128_gcm_decrypt(encryption_key_, nonce, ciphertext, tag, aad,
                                     plaintext)) {
        throw Error(ErrorCode::pac_authentication_failed,
                    "PAC-Opaque authentication failed");
    }

    RecoveredFields fields;
    try {
        collect_fields(ByteSpan(plaintext), fields, false);
    } catch (...) {
        secure_wipe(plaintext);
        throw;
    }
    secure_wipe(plaintext);

    if (!fields.pac_key.has_value()) {
        throw Error(ErrorCode::missing_attribute, "PAC-Key is missing");
    }
    if (!fields.authority_id.has_value()) {
        throw Error(ErrorCode::missing_attribute, "A-ID is missing");
    }
    if (!fields.identity.has_value()) {
        throw Error(ErrorCode::missing_attribute, "I-ID is missing");
    }
    if (!fields.expires_at.has_value()) {
        throw Error(ErrorCode::missing_attribute,
                    "PAC-Lifetime is missing");
    }

    if (!constant_time_equal(ByteSpan(fields.authority_id.value()),
                             expected_authority_id)) {
        throw Error(ErrorCode::authority_id_mismatch,
                    "PAC A-ID does not match the expected authority");
    }
    if (fields.expires_at.value() <= now_unix) {
        throw Error(ErrorCode::pac_expired, "PAC has expired");
    }

    PacCredential credential;
    credential.pac_key = std::move(fields.pac_key.value());
    credential.authority_id = std::move(fields.authority_id.value());
    credential.identity = std::move(fields.identity.value());
    credential.expires_at_unix = fields.expires_at.value();
    if (fields.authority_id_info.has_value()) {
        credential.authority_id_info = std::move(fields.authority_id_info.value());
    }
    return credential;
}

}  // namespace eapfast
