#pragma once

#include "peauth/authenticode.hpp"

namespace peauth {

// Extract the SHA-256 DigestInfo declared inside the SpcIndirectDataContent
// carried by an Authenticode PKCS#7 ContentInfo DER blob (the bytes of the
// top-level WIN_CERTIFICATE certificate). Returns Ok and fills `digest` and
// `oid_dotted` on success.
ErrorCode extractSpcSha256Digest(const std::uint8_t* der, std::size_t der_length,
                                Sha256::Digest& digest, std::string& oid_dotted);

// Recursive pattern-search fallback for non-standard but valid DER layouts.
bool findSpcSha256DigestFallback(const std::uint8_t* der, std::size_t der_length,
                                 Sha256::Digest& digest,
                                 std::string& oid_dotted);

}  // namespace peauth
