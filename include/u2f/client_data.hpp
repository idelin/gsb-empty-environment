#pragma once

#include "u2f/error.hpp"

#include <string>
#include <string_view>

namespace u2f {

// U2F clientData JSON fields relevant to the verification policy. The raw JSON
// bytes (not this decoded structure) are hashed into the signed message.
struct ClientData {
    std::string typ;        // "navigator.id.finishEnrollment" / "navigator.id.getAssertion"
    std::string challenge;  // base64url challenge string issued by the server
    std::string origin;     // exact Origin / authorized FacetID
};

inline constexpr std::string_view kClientDataTypeRegistration =
    "navigator.id.finishEnrollment";
inline constexpr std::string_view kClientDataTypeAuthentication =
    "navigator.id.getAssertion";

// Strictly parse the U2F clientData JSON and extract typ/challenge/origin.
// Rejects malformed JSON, trailing garbage, duplicate object keys and missing
// or non-string required fields.
bool parse_client_data(std::string_view json, ClientData& out, Error& error);

} // namespace u2f
