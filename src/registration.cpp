#include "u2f/u2f.hpp"

#include "frame_reader.hpp"
#include "p256_params.hpp"
#include "policy.hpp"

#include <utility>

namespace u2f {

namespace {

constexpr uint8_t kRegistrationReservedByte = 0x05;
constexpr uint8_t kUncompressedPointPrefix = 0x04;
constexpr uint8_t kStatusWordSuccessHigh = 0x90;
constexpr uint8_t kStatusWordSuccessLow = 0x00;

bool copy_point(const uint8_t* source, P256PublicKey& destination) {
    for (std::size_t i = 0; i < 65; ++i) {
        destination.bytes[i] = source[i];
    }
    return internal::p256_coordinate_in_field(destination.bytes.data() + 1) &&
           internal::p256_coordinate_in_field(destination.bytes.data() + 33);
}

// Strictly split the registration frame:
//   0x05 || userPubKey(65, 0x04...) || keyHandleLen(1) || keyHandle ||
//   certDer(TLV) || signatureDer(TLV) || SW(0x9000)
// Every byte must be consumed exactly; DER length delimiters split the
// certificate and signature with no ambiguity and no trailing bytes.
bool parse_registration_frame(Bytes frame, RegistrationResult& result,
                              P256Signature& attestation_signature, Error& error) {
    internal::FrameReader reader(frame);

    uint8_t reserved = 0;
    if (!reader.read_u8(reserved, error)) {
        return false;
    }
    if (reserved != kRegistrationReservedByte) {
        error = Error::BadReservedByte;
        return false;
    }

    Bytes user_point{};
    if (!reader.take(65, user_point, error)) {
        return false;
    }
    if (user_point[0] != kUncompressedPointPrefix || !copy_point(user_point.data(),
                                                               result.user_public_key)) {
        error = Error::BadPublicKeyPoint;
        return false;
    }

    uint8_t key_handle_length = 0;
    if (!reader.read_u8(key_handle_length, error)) {
        return false;
    }
    if (!reader.has(key_handle_length)) {
        error = Error::InvalidKeyHandleLength;
        return false;
    }
    Bytes key_handle{};
    if (!reader.take(key_handle_length, key_handle, error)) {
        error = Error::InvalidKeyHandleLength;
        return false;
    }
    result.key_handle.assign(key_handle.data(), key_handle.data() + key_handle.size());

    der::Tlv certificate_tlv{};
    if (!reader.read_der_tlv(certificate_tlv, error)) {
        return false;
    }
    if (certificate_tlv.tag != der::kTagSequence) {
        error = Error::DerEncodingError;
        return false;
    }
    result.attestation_certificate.assign(
        frame.data() + certificate_tlv.start_offset,
        frame.data() + certificate_tlv.start_offset + certificate_tlv.total_size);

    der::Tlv signature_tlv{};
    if (!reader.read_der_tlv(signature_tlv, error)) {
        return false;
    }
    if (signature_tlv.tag != der::kTagSequence) {
        error = Error::SignatureEncodingError;
        return false;
    }
    const Bytes signature_bytes =
        frame.subspan_view(signature_tlv.start_offset, signature_tlv.total_size);
    if (!der::parse_ecdsa_signature(signature_bytes, attestation_signature, error)) {
        return false;
    }

    // Exactly the two status-word bytes may remain.
    if (reader.remaining() < 2) {
        error = Error::TruncatedFrame;
        return false;
    }
    if (reader.remaining() > 2) {
        error = Error::TrailingBytes;
        return false;
    }
    uint8_t status_high = 0;
    uint8_t status_low = 0;
    if (!reader.read_u8(status_high, error) || !reader.read_u8(status_low, error)) {
        return false;
    }
    if (status_high != kStatusWordSuccessHigh || status_low != kStatusWordSuccessLow) {
        error = Error::BadStatusWord;
        return false;
    }

    if (!der::extract_p256_public_key(result.attestation_certificate,
                                      result.attestation_public_key, error)) {
        return false;
    }
    return true;
}

void reject(RegistrationResult& result, Error error, std::string detail) {
    result.error = error;
    result.detail = std::move(detail);
}

} // namespace

RegistrationResult verify_registration(Bytes response_frame,
                                       std::string_view client_data_json,
                                       const RegistrationOptions& options) {
    RegistrationResult result;

    Error error = Error::Ok;
    std::string detail;
    if (!internal::validate_common_options(options.app_id, options.expected_challenge,
                                           options.expected_origin, options.verify, error,
                                           detail)) {
        reject(result, error, std::move(detail));
        return result;
    }

    // Absolute minimum: reserved + 65 key + handleLen + 2 SW (cert/sig DER
    // add more and are enforced by the delimiter).
    if (response_frame.size() < 1u + 65u + 1u + 2u) {
        reject(result, Error::TruncatedFrame, error_description(Error::TruncatedFrame));
        return result;
    }

    P256Signature attestation_signature{};
    if (!parse_registration_frame(response_frame, result, attestation_signature, error)) {
        reject(result, error, error_description(error));
        return result;
    }

    internal::ClientPolicy policy;
    if (!internal::evaluate_client_policy(client_data_json, Flow::Registration,
                                          options.app_id, options.expected_challenge,
                                          options.expected_origin, policy, error, detail)) {
        reject(result, error, std::move(detail));
        return result;
    }
    result.app_id_hash = policy.app_id_hash;
    result.client_data_hash = policy.client_data_hash;

    // U2F registration signed message (FIDO U2F Raw Message Formats):
    // 0x00 || SHA256(appId) || SHA256(clientData) || keyHandle || userPublicKey
    std::vector<uint8_t> signed_message;
    signed_message.reserve(1u + 32u + 32u + result.key_handle.size() + 65u);
    signed_message.push_back(0x00);
    append_bytes(signed_message, policy.app_id_hash.data(), policy.app_id_hash.size());
    append_bytes(signed_message, policy.client_data_hash.data(),
                 policy.client_data_hash.size());
    append_bytes(signed_message, result.key_handle.data(), result.key_handle.size());
    append_bytes(signed_message, result.user_public_key.bytes.data(),
                 result.user_public_key.bytes.size());
    result.signed_message = std::move(signed_message);

    if (!options.verify(result.attestation_public_key, result.signed_message.data(),
                         result.signed_message.size(), attestation_signature,
                         options.verify_context)) {
        reject(result, Error::SignatureVerificationFailed,
               error_description(Error::SignatureVerificationFailed));
        return result;
    }

    result.signature_valid = true;
    result.error = Error::Ok;
    result.detail.clear();
    return result;
}

} // namespace u2f
