#include "gs2/gs2_policy.hpp"

#include "gs2/gss_token.hpp"

namespace gs2 {

Gs2Error verifyInitialMessage(const Gs2ServerConfig& config,
                              std::string_view message,
                              Gs2Verification& result) {
    if (message.empty()) {
        return Gs2Error::EmptyInput;
    }

    Gs2Header header;
    Gs2Error error = parseGs2Header(message, header);
    if (error != Gs2Error::Ok) {
        result.error = error;
        return error;
    }

    const std::string_view gssToken = message.substr(header.headerLength);
    if (gssToken.empty()) {
        result.error = Gs2Error::Truncated;
        return result.error;
    }

    InitialContextToken initialToken;
    error = parseInitialContextToken(gssToken, initialToken);
    if (error != Gs2Error::Ok) {
        result.error = error;
        return error;
    }

    const Oid* expectedOid = nullptr;
    error = config.mechanismRegistry.lookup(config.saslMechanism, expectedOid);
    if (error != Gs2Error::Ok) {
        result.error = error;
        return error;
    }
    if (initialToken.mechanism != *expectedOid) {
        result.error = Gs2Error::MechanismMismatch;
        return result.error;
    }

    switch (header.cbFlag) {
        case CbFlag::Supports:
            // RFC 5801 section 6: "y," while the server can do channel
            // binding is a downgrade attack and must be refused.
            if (config.serverSupportsChannelBinding) {
                result.error = Gs2Error::DowngradeAttempt;
                return result.error;
            }
            break;

        case CbFlag::Required:
            if (!config.serverSupportsChannelBinding) {
                result.error = Gs2Error::ChannelBindingUnsupported;
                return result.error;
            }
            if (header.cbName != config.channelBindingName) {
                result.error = Gs2Error::ChannelBindingMismatch;
                return result.error;
            }
            if (config.channelBindingData.empty()) {
                result.error = Gs2Error::ChannelBindingMismatch;
                return result.error;
            }
            break;

        case CbFlag::None:
            if (config.requireChannelBinding) {
                result.error = Gs2Error::ChannelBindingRequired;
                return result.error;
            }
            break;
    }

    if (header.hasAuthzid) {
        if (!config.authorize ||
            !config.authorize(header.authzid, config.saslMechanism)) {
            result.error = Gs2Error::AuthorizationRejected;
            return result.error;
        }
    }

    std::string channelBindingInput;
    channelBindingInput.reserve(header.headerLength +
                                config.channelBindingData.size());
    channelBindingInput.append(message.data(), header.headerLength);
    channelBindingInput.append(config.channelBindingData);

    result.error = Gs2Error::Ok;
    result.header = std::move(header);
    result.channelBindingInput = std::move(channelBindingInput);
    return Gs2Error::Ok;
}

}  // namespace gs2
