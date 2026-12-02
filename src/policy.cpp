#include "policy.hpp"

#include "u2f/bytes.hpp"
#include "u2f/client_data.hpp"
#include "u2f/sha256.hpp"

namespace u2f::internal {

bool validate_common_options(std::string_view app_id, std::string_view expected_challenge,
                             std::string_view expected_origin,
                             EcdsaP256VerifyCallback callback, Error& error,
                             std::string& detail) {
    if (callback == nullptr) {
        error = Error::CallbackMissing;
        detail = "an ECDSA P-256 verify callback is required";
        return false;
    }
    if (app_id.empty()) {
        error = Error::InvalidArgument;
        detail = "app_id must not be empty";
        return false;
    }
    if (expected_challenge.empty()) {
        error = Error::InvalidArgument;
        detail = "expected_challenge must not be empty";
        return false;
    }
    if (expected_origin.empty()) {
        error = Error::InvalidArgument;
        detail = "expected_origin (authorized FacetID) must not be empty";
        return false;
    }
    error = Error::Ok;
    return true;
}

bool evaluate_client_policy(std::string_view client_data_json, Flow flow,
                           std::string_view app_id, std::string_view expected_challenge,
                           std::string_view expected_origin, ClientPolicy& policy,
                           Error& error, std::string& detail) {
    if (!parse_client_data(client_data_json, policy.client_data, error)) {
        detail = error_description(error);
        return false;
    }

    const std::string_view expected_typ =
        (flow == Flow::Registration) ? kClientDataTypeRegistration
                                     : kClientDataTypeAuthentication;
    if (policy.client_data.typ != expected_typ) {
        error = Error::ClientDataTypMismatch;
        detail = "clientData typ '" + policy.client_data.typ + "' does not match flow '" +
                 std::string(expected_typ) + "'";
        return false;
    }

    // Constant-time challenge comparison: the outstanding server-issued
    // challenge must equal the one echoed by the clientData. The caller is
    // responsible for issuing a fresh challenge per attempt and retiring it
    // after this call (single-use / anti-replay state).
    if (!constant_time_equal(policy.client_data.challenge, expected_challenge)) {
        error = Error::ChallengeMismatch;
        detail = "clientData challenge does not match the outstanding challenge";
        return false;
    }

    // Exact Origin <-> authorized FacetID binding. No suffix/host matching:
    // https://evil.example.com must never match https://example.com.
    if (policy.client_data.origin != expected_origin) {
        error = Error::OriginMismatch;
        detail = "clientData origin '" + policy.client_data.origin +
                 "' is not the authorized FacetID '" + std::string(expected_origin) + "'";
        return false;
    }

    policy.app_id_hash = sha256(app_id);
    policy.client_data_hash = sha256(client_data_json);
    error = Error::Ok;
    return true;
}

} // namespace u2f::internal
