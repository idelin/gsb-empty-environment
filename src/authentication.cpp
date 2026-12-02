#include "u2f/u2f.hpp"

#include "frame_reader.hpp"
#include "p256_params.hpp"
#include "policy.hpp"

#include <utility>

namespace u2f {

namespace {

constexpr uint8_t kUserPresenceFlag = 0x01;
constexpr uint8_t kUserPresenceReservedMask = 0xFE;
constexpr uint8_t kStatusWordSuccessHigh = 0x90;
constexpr uint8_t kStatusWordSuccessLow = 0x00;

void reject(AuthenticationResult& result, Error error, std::string detail) {
    result.error = error;
    result.detail = std::move(detail);
}

bool registered_key_is_usable(const P256PublicKey* key) {
    if (key == nullptr || !key->is_uncompressed_p256()) {
        return false;
    }
    return internal::p256_coordinate_in_field(key->bytes.data() + 1) &&
           internal::p256_coordinate_in_field(key->bytes.data() + 33);
}

// Strictly split the authentication frame:
//   userPresence(1) || counter(4 BE) || signatureDer(TLV) || SW(0x9000)
bool parse_authentication_frame(Bytes frame, AuthenticationResult& result, Error& error) {
    internal::FrameReader reader(frame);

    uint8_t user_presence = 0;
    if (!reader.read_u8(user_presence, error)) {
        return false;
    }
    result.user_presence = user_presence;

    // Require an explicit physical-presence assertion and zero reserved bits.
    // A silent 0x00 must never authenticate; non-zero high bits are a
    // protocol violation / potential bypass.
    if ((user_presence & kUserPresenceFlag) == 0) {
        error = Error::UserPresenceNotSet;
        return false;
    }
    if ((user_presence & kUserPresenceReservedMask) != 0) {
        error = Error::UserPresenceReservedBits;
        return false;
    }

    Bytes counter_bytes{};
    if (!reader.take(4, counter_bytes, error)) {
        return false;
    }
    result.counter_bytes = {counter_bytes[0], counter_bytes[1],
                            counter_bytes[2], counter_bytes[3]};
    result.counter = der::read_be32(counter_bytes.data());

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
    if (!der::parse_ecdsa_signature(signature_bytes, result.signature, error)) {
        return false;
    }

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
    return true;
}

} // namespace

AuthenticationResult verify_authentication(Bytes response_frame,
                                           std::string_view client_data_json,
                                           const AuthenticationOptions& options) {
    AuthenticationResult result;

    Error error = Error::Ok;
    std::string detail;
    if (!internal::validate_common_options(options.app_id, options.expected_challenge,
                                           options.expected_origin, options.verify, error,
                                           detail)) {
        reject(result, error, std::move(detail));
        return result;
    }
    if (!registered_key_is_usable(options.registered_public_key)) {
        reject(result, Error::InvalidArgument,
               "registered_public_key must be a 65-byte uncompressed P-256 point");
        return result;
    }

    // Absolute minimum: UP + counter + 2 SW (signature DER adds more).
    if (response_frame.size() < 1u + 4u + 2u) {
        reject(result, Error::TruncatedFrame, error_description(Error::TruncatedFrame));
        return result;
    }

    if (!parse_authentication_frame(response_frame, result, error)) {
        reject(result, error, error_description(error));
        return result;
    }

    internal::ClientPolicy policy;
    if (!internal::evaluate_client_policy(client_data_json, Flow::Authentication,
                                          options.app_id, options.expected_challenge,
                                          options.expected_origin, policy, error, detail)) {
        reject(result, error, std::move(detail));
        return result;
    }
    result.app_id_hash = policy.app_id_hash;
    result.client_data_hash = policy.client_data_hash;

    // Clone / replay hard line: the authenticator counter must advance
    // strictly beyond the persisted value for this credential. Equal means a
    // replayed assertion; lower means a cloned key with a divergent counter.
    if (result.counter == options.last_counter) {
        result.clone_detected = true;
        reject(result, Error::CounterEqualReplay,
               "counter " + std::to_string(result.counter) +
                   " equals persisted last_counter " + std::to_string(options.last_counter) +
                   "; possible replay or cloned key");
        return result;
    }
    if (result.counter < options.last_counter) {
        result.clone_detected = true;
        reject(result, Error::CounterRollback,
               "counter " + std::to_string(result.counter) +
                   " is below persisted last_counter " + std::to_string(options.last_counter) +
                   "; key clone suspected");
        return result;
    }

    // U2F authentication signed message:
    // SHA256(appId) || userPresence || counter(4 big-endian) || SHA256(clientData)
    std::vector<uint8_t> signed_message;
    signed_message.reserve(32u + 1u + 4u + 32u);
    append_bytes(signed_message, policy.app_id_hash.data(), policy.app_id_hash.size());
    signed_message.push_back(result.user_presence);
    append_bytes(signed_message, result.counter_bytes.data(), result.counter_bytes.size());
    append_bytes(signed_message, policy.client_data_hash.data(),
                 policy.client_data_hash.size());
    result.signed_message = std::move(signed_message);

    if (!options.verify(*options.registered_public_key, result.signed_message.data(),
                         result.signed_message.size(), result.signature,
                         options.verify_context)) {
        reject(result, Error::SignatureVerificationFailed,
               error_description(Error::SignatureVerificationFailed));
        return result;
    }

    result.signature_valid = true;
    result.next_counter = result.counter;
    result.error = Error::Ok;
    result.detail.clear();
    return result;
}

} // namespace u2f
