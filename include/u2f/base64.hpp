#pragma once

#include "u2f/bytes.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u2f {

// Encode bytes using the unpadded base64url alphabet (RFC 4648 §5), which is
// the encoding used for U2F clientData.challenge.
std::string base64url_encode(Bytes input);

// Decode base64url text. Accepts optional '=' padding and the standard '+' '/'
// alphabet as a convenience. Returns false on malformed input.
bool base64url_decode(std::string_view input, std::vector<uint8_t>& output);

} // namespace u2f
