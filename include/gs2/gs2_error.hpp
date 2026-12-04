#ifndef GS2_GS2_ERROR_HPP
#define GS2_GS2_ERROR_HPP

#include <string>

namespace gs2 {

enum class Gs2Error {
    Ok = 0,
    EmptyInput,
    Truncated,
    UnsupportedFrameFlag,
    MissingCsv,
    InvalidBindingFlag,
    EmptyChannelBindingName,
    InvalidAuthzid,
    InvalidAuthzidEscape,
    BareCommaInAuthzid,
    BareEqualsInAuthzid,
    EmptyAuthzid,
    InvalidDer,
    InvalidOid,
    UnknownMechanism,
    MechanismMismatch,
    DowngradeAttempt,
    ChannelBindingMismatch,
    ChannelBindingUnsupported,
    ChannelBindingRequired,
    AuthorizationRejected,
};

const char* toString(Gs2Error error) noexcept;

}  // namespace gs2

#endif  // GS2_GS2_ERROR_HPP
