#ifndef GS2_GS2_POLICY_HPP
#define GS2_GS2_POLICY_HPP

#include <functional>
#include <string>
#include <string_view>

#include "gs2/gs2_error.hpp"
#include "gs2/gs2_header.hpp"
#include "gs2/mechanism_registry.hpp"

namespace gs2 {

// Decides whether the authorization identity carried in the GS2 header may
// be used by the authenticated principal. Return false to reject. When no
// authorizer is configured the server fails closed and rejects every authzid.
using AuthzidAuthorizer =
    std::function<bool(std::string_view authzid, std::string_view saslMechanism)>;

struct Gs2ServerConfig {
    std::string saslMechanism;          // negotiated SASL mechanism name
    bool serverSupportsChannelBinding = true;
    bool requireChannelBinding = false; // reject "n," clients outright
    std::string channelBindingName;     // e.g. "tls-server-end-point"
    std::string channelBindingData;     // raw TLS channel-binding bytes
    AuthzidAuthorizer authorize;        // optional authzid policy hook
    MechanismRegistry mechanismRegistry = MechanismRegistry::createDefault();
};

struct Gs2Verification {
    Gs2Error error = Gs2Error::Ok;
    Gs2Header header;
    std::string channelBindingInput;    // gs2-header + cbind-data on success
};

// Server-side verification of a GS2 first message. `message` is the complete
// initial SASL message (gs2-header followed by the GSS-API token).
Gs2Error verifyInitialMessage(const Gs2ServerConfig& config,
                              std::string_view message,
                              Gs2Verification& result);

}  // namespace gs2

#endif  // GS2_GS2_POLICY_HPP
