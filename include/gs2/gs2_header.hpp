#ifndef GS2_GS2_HEADER_HPP
#define GS2_GS2_HEADER_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "gs2/gs2_error.hpp"

namespace gs2 {

// RFC 5801 section 4 channel-binding flag.
enum class CbFlag {
    None,     // "n," : client does not support channel binding
    Supports, // "y," : client supports channel binding but is not using it
    Required  // "p=<cb-name>," : client requires channel binding
};

struct Gs2Header {
    bool frameFlag = false;       // non-standard "F," prefix was present
    CbFlag cbFlag = CbFlag::None;
    std::string cbName;           // populated only when cbFlag == Required
    bool hasAuthzid = false;      // "a=<authzid>" was present
    std::string authzid;          // decoded authorization identity
    std::size_t headerLength = 0; // raw header size including the final ','
};

// Inverse of the RFC 5801 section 5.1 authzid escaping.
// Accepts only "=2C" (",") and "=3D" ("="); every other occurrence of '='
// or any bare ',' is rejected. An empty input is rejected.
Gs2Error unescapeAuthzid(std::string_view escaped, std::string& decoded);

// Parses a GS2 header (RFC 5801 section 4) from the start of `message`.
// On success the raw header bytes are [message.data(), headerLength).
Gs2Error parseGs2Header(std::string_view message, Gs2Header& header);

}  // namespace gs2

#endif  // GS2_GS2_HEADER_HPP
