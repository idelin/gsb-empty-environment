#pragma once

#include "acme/result.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace acme {

using Bytes = std::vector<uint8_t>;

// RFC 4648 base64url encoding without padding (as used by JWS/JWK/ACME).
std::string encodeBase64Url(const uint8_t* data, size_t length);
std::string encodeBase64Url(const Bytes& data);
std::string encodeBase64Url(const std::string& bytes);

// Decodes base64url (padding optional). Also tolerates standard '+'/'/' so the
// helper is useful for diagnostic input. Returns BadBase64 on illegal input.
Result<Bytes> decodeBase64Url(const std::string& text);

// Constant-time-ish byte comparison for tokens/signatures of equal length.
bool constantTimeEqual(const uint8_t* a, size_t na, const uint8_t* b, size_t nb);
bool constantTimeEqual(const Bytes& a, const Bytes& b);
bool constantTimeEqual(const std::string& a, const std::string& b);

// Cryptographic-ish random byte source. Production gateways inject a CSPRNG
// (e.g. getentropy/SecRandom/OpenSSL); the library ships a seeded fallback.
using RandomBytes = std::function<void(uint8_t* out, size_t length)>;
void systemRandomBytes(uint8_t* out, size_t length);
RandomBytes defaultRandomBytes();

// Convenience: random base64url token of `byteCount` random bytes.
std::string randomBase64UrlToken(size_t byteCount, const RandomBytes& rng);

}  // namespace acme
