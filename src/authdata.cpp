#include "pace/pace.hpp"

namespace pace {

const Bytes* AuthData::find(std::uint8_t context_number) const {
    Bytes expected = der::context_tag(context_number);
    for (const auto& field : fields) {
        if (field.first == expected) {
            return &field.second;
        }
    }
    return nullptr;
}

PaceError parse_auth_message(const Bytes& message, AuthData& out) {
    out.fields.clear();

    Bytes outer_tag;
    Bytes content;
    PaceError error = der::parse_single_tlv(message, outer_tag, content);
    if (error != PaceError::Ok) {
        return error;
    }
    if (outer_tag != der::tag_dynamic_auth_data()) {
        return PaceError::AuthDataMalformed;
    }

    std::vector<std::pair<Bytes, Bytes>> raw;
    error = der::parse_tlv_list(content, raw);
    if (error != PaceError::Ok) {
        return error;
    }

    bool seen[256] = {};
    for (auto& tlv : raw) {
        const Bytes& tag = tlv.first;
        if (tag.size() != 1 || tag[0] < 0x80 || tag[0] > 0x86) {
            return PaceError::AuthDataUnexpectedTag;
        }
        std::uint8_t tag_byte = tag[0];
        if (seen[tag_byte]) {
            return PaceError::AuthDataDuplicateTag;
        }
        seen[tag_byte] = true;
        out.fields.emplace_back(std::move(tlv.first), std::move(tlv.second));
    }
    return PaceError::Ok;
}

Bytes encode_auth_message(const std::vector<AuthField>& fields) {
    Bytes content;
    for (const AuthField& field : fields) {
        Bytes tag = der::context_tag(field.first);
        Bytes tlv = der::encode_tlv(tag, field.second);
        content.insert(content.end(), tlv.begin(), tlv.end());
    }
    return der::encode_tlv(der::tag_dynamic_auth_data(), content);
}

Bytes build_public_key_do(const Bytes& oid_content,
                          const Bytes& uncompressed_point) {
    Bytes content;

    Bytes oid_tlv = oid_der(oid_content);
    content.insert(content.end(), oid_tlv.begin(), oid_tlv.end());

    Bytes point_tlv =
        der::encode_tlv(der::context_tag(kPkDoPublicPointTag),
                        uncompressed_point);
    content.insert(content.end(), point_tlv.begin(), point_tlv.end());

    return der::encode_tlv(der::tag_public_key_do(), content);
}

PaceError parse_public_key_do(const Bytes& message, Bytes& oid_content,
                              Bytes& uncompressed_point) {
    oid_content.clear();
    uncompressed_point.clear();

    Bytes outer_tag;
    Bytes content;
    PaceError error = der::parse_single_tlv(message, outer_tag, content);
    if (error != PaceError::Ok) {
        return error;
    }
    if (outer_tag != der::tag_public_key_do()) {
        return PaceError::AuthDataMalformed;
    }

    std::vector<std::pair<Bytes, Bytes>> fields;
    error = der::parse_tlv_list(content, fields);
    if (error != PaceError::Ok) {
        return error;
    }

    bool have_oid = false;
    bool have_point = false;
    for (const auto& field : fields) {
        if (field.first == der::tag_object_identifier()) {
            if (have_oid) {
                return PaceError::AuthDataDuplicateTag;
            }
            oid_content = field.second;
            have_oid = true;
        } else if (field.first == der::context_tag(kPkDoPublicPointTag)) {
            if (have_point) {
                return PaceError::AuthDataDuplicateTag;
            }
            uncompressed_point = field.second;
            have_point = true;
        } else {
            return PaceError::AuthDataUnexpectedTag;
        }
    }
    if (!have_oid || !have_point) {
        return PaceError::AuthDataMissingTag;
    }
    return PaceError::Ok;
}

bool callbacks_complete(const CryptoCallbacks& callbacks) noexcept {
    return callbacks.sha256 != nullptr &&
           callbacks.aes_cbc_encrypt != nullptr &&
           callbacks.aes_cbc_decrypt != nullptr &&
           callbacks.cmac != nullptr &&
           callbacks.random_bytes != nullptr &&
           callbacks.point_check != nullptr &&
           callbacks.point_mul != nullptr &&
           callbacks.point_add != nullptr;
}

Bytes derive_kpi(const CryptoCallbacks& callbacks, const Bytes& password,
                 std::size_t key_length, PaceError& error) {
    if (!callbacks_complete(callbacks) || callbacks.sha256 == nullptr) {
        error = PaceError::CallbackMissing;
        return Bytes();
    }
    if (key_length != 16 && key_length != 24 && key_length != 32) {
        error = PaceError::InvalidArgument;
        return Bytes();
    }
    std::uint8_t digest[32] = {};
    if (!callbacks.sha256(password.data(), password.size(), digest,
                           callbacks.user)) {
        secure_zero(digest, sizeof(digest));
        error = PaceError::CryptoCallbackFailed;
        return Bytes();
    }
    Bytes key(digest, digest + key_length);
    secure_zero(digest, sizeof(digest));
    error = PaceError::Ok;
    return key;
}

PaceError derive_session_keys(const CryptoCallbacks& callbacks,
                             const Bytes& shared_x, const Bytes& nonce_s,
                             std::size_t key_length, Bytes& ks_enc,
                             Bytes& ks_mac) {
    ks_enc.clear();
    ks_mac.clear();
    if (callbacks.sha256 == nullptr) {
        return PaceError::CallbackMissing;
    }
    if (key_length != 16 && key_length != 24 && key_length != 32) {
        return PaceError::InvalidArgument;
    }
    if (shared_x.empty() || nonce_s.empty()) {
        return PaceError::InvalidArgument;
    }

    const std::size_t needed = 2 * key_length;
    Bytes material;
    material.reserve(needed + 32);

    std::uint32_t counter = 1;
    while (material.size() < needed) {
        Bytes input;
        input.reserve(shared_x.size() + nonce_s.size() + 4);
        input.insert(input.end(), shared_x.begin(), shared_x.end());
        input.insert(input.end(), nonce_s.begin(), nonce_s.end());
        input.push_back(static_cast<std::uint8_t>((counter >> 24) & 0xFF));
        input.push_back(static_cast<std::uint8_t>((counter >> 16) & 0xFF));
        input.push_back(static_cast<std::uint8_t>((counter >> 8) & 0xFF));
        input.push_back(static_cast<std::uint8_t>(counter & 0xFF));

        std::uint8_t digest[32] = {};
        if (!callbacks.sha256(input.data(), input.size(), digest,
                              callbacks.user)) {
            secure_zero(digest, sizeof(digest));
            return PaceError::CryptoCallbackFailed;
        }
        material.insert(material.end(), digest, digest + 32);
        secure_zero(digest, sizeof(digest));
        if (counter == 0xFFFFFFFFu) {
            secure_zero(material.data(), material.size());
            return PaceError::InvalidArgument;
        }
        ++counter;
    }

    ks_enc.assign(material.begin(), material.begin() + key_length);
    ks_mac.assign(material.begin() + key_length,
                  material.begin() + 2 * key_length);
    secure_zero(material.data(), material.size());
    return PaceError::Ok;
}

namespace {

PaceError cmac_truncated8(const CryptoCallbacks& callbacks,
                           const Bytes& mac_key, const Bytes& message,
                           Bytes& token8) {
    if (callbacks.cmac == nullptr) {
        return PaceError::CallbackMissing;
    }
    std::uint8_t mac[16] = {};
    if (!callbacks.cmac(mac_key.data(), mac_key.size(), message.data(),
                        message.size(), mac, callbacks.user)) {
        secure_zero(mac, sizeof(mac));
        return PaceError::CryptoCallbackFailed;
    }
    token8.assign(mac, mac + 8);
    secure_zero(mac, sizeof(mac));
    return PaceError::Ok;
}

}  // namespace

PaceError compute_auth_token(const CryptoCallbacks& callbacks,
                             const Bytes& ks_mac, const Bytes& oid_content,
                             const Bytes& template_point, Bytes& token8) {
    if (ks_mac.empty() || oid_content.empty() || template_point.empty()) {
        return PaceError::InvalidArgument;
    }
    Bytes template_do = build_public_key_do(oid_content, template_point);
    return cmac_truncated8(callbacks, ks_mac, template_do, token8);
}

PaceError verify_auth_token(const CryptoCallbacks& callbacks,
                            const Bytes& ks_mac, const Bytes& oid_content,
                            const Bytes& template_point,
                            const Bytes& token8) {
    if (token8.size() != 8) {
        return PaceError::TokenLengthInvalid;
    }
    Bytes expected;
    PaceError error =
        compute_auth_token(callbacks, ks_mac, oid_content, template_point,
                           expected);
    if (error != PaceError::Ok) {
        return error;
    }
    if (!constant_time_equal(token8, expected)) {
        return PaceError::TokenMismatch;
    }
    return PaceError::Ok;
}

}  // namespace pace
