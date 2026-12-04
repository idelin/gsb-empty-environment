#include "gs2/gs2_error.hpp"

namespace gs2 {

const char* toString(Gs2Error error) noexcept {
    switch (error) {
        case Gs2Error::Ok:
            return "ok";
        case Gs2Error::EmptyInput:
            return "empty input";
        case Gs2Error::Truncated:
            return "truncated GS2 message";
        case Gs2Error::UnsupportedFrameFlag:
            return "unsupported non-standard frame flag";
        case Gs2Error::MissingCsv:
            return "missing comma separator in gs2-header";
        case Gs2Error::InvalidBindingFlag:
            return "invalid channel-binding flag";
        case Gs2Error::EmptyChannelBindingName:
            return "empty channel-binding name in p= flag";
        case Gs2Error::InvalidAuthzid:
            return "malformed authzid field";
        case Gs2Error::InvalidAuthzidEscape:
            return "illegal hexadecimal escape in authzid";
        case Gs2Error::BareCommaInAuthzid:
            return "unescaped comma in authzid";
        case Gs2Error::BareEqualsInAuthzid:
            return "unescaped equals sign in authzid";
        case Gs2Error::EmptyAuthzid:
            return "empty authzid";
        case Gs2Error::InvalidDer:
            return "malformed DER encoding";
        case Gs2Error::InvalidOid:
            return "malformed object identifier";
        case Gs2Error::UnknownMechanism:
            return "unknown SASL mechanism";
        case Gs2Error::MechanismMismatch:
            return "GSS-API mechanism OID does not match SASL mechanism";
        case Gs2Error::DowngradeAttempt:
            return "channel-binding downgrade attempt";
        case Gs2Error::ChannelBindingMismatch:
            return "channel-binding type or data mismatch";
        case Gs2Error::ChannelBindingUnsupported:
            return "server does not support channel binding";
        case Gs2Error::ChannelBindingRequired:
            return "channel binding is required by server policy";
        case Gs2Error::AuthorizationRejected:
            return "authzid authorization rejected";
    }
    return "unknown error";
}

}  // namespace gs2
