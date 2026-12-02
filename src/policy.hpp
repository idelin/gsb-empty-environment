#pragma once

#include "u2f/client_data.hpp"
#include "u2f/error.hpp"
#include "u2f/sha256.hpp"
#include "u2f/u2f.hpp"

#include <string>
#include <string_view>

namespace u2f::internal {

struct ClientPolicy {
    ClientData client_data;
    Sha256Digest app_id_hash{};
    Sha256Digest client_data_hash{};
};

// Validate caller-supplied options that are common to both flows.
bool validate_common_options(std::string_view app_id, std::string_view expected_challenge,
                             std::string_view expected_origin,
                             EcdsaP256VerifyCallback callback, Error& error,
                             std::string& detail);

// Parse clientData and enforce typ flow binding, constant-time single-use
// challenge match and exact Origin/FacetID match. Also computes the two
// SHA-256 parameters embedded in the signed message.
bool evaluate_client_policy(std::string_view client_data_json, Flow flow,
                           std::string_view app_id, std::string_view expected_challenge,
                           std::string_view expected_origin, ClientPolicy& policy,
                           Error& error, std::string& detail);

} // namespace u2f::internal
