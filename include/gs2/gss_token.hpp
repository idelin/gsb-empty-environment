#ifndef GS2_GSS_TOKEN_HPP
#define GS2_GSS_TOKEN_HPP

#include <string_view>

#include "gs2/gs2_error.hpp"
#include "gs2/oid.hpp"

namespace gs2 {

// GSS-API InitialContextToken (RFC 2743 section 3.1), in GS2 the token that
// immediately follows the gs2-header in the first SASL message.
//
//   [APPLICATION 0] IMPLICIT SEQUENCE {
//       thisMech     MechType,
//       innerContextToken [0] ANY, ...
//   }
struct InitialContextToken {
    Oid mechanism;
    std::string_view innerToken;
};

// Strictly parses a DER encoded InitialContextToken. Trailing bytes after the
// outer SEQUENCE are rejected.
Gs2Error parseInitialContextToken(std::string_view token,
                                  InitialContextToken& parsed);

}  // namespace gs2

#endif  // GS2_GSS_TOKEN_HPP
