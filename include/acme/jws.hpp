#pragma once

#include "acme/codec.hpp"
#include "acme/json.hpp"
#include "acme/result.hpp"

#include <string>
#include <vector>

namespace acme {

// A parsed compact JWS (RFC 7515) or the flattened inner JWS embedded in a
// keyChange payload. The three base64url segments are retained verbatim so
// signingInput can be reconstructed exactly as signed.
struct JwsMessage {
  std::string protectedSegment;
  std::string payloadSegment;
  std::string signatureSegment;
  Bytes protectedBytes;
  Bytes payloadBytes;
  Bytes signatureBytes;

  // `b64(protected) || '.' || b64(payload)` — the exact JWS signing input.
  std::string signingInput() const {
    return protectedSegment + "." + payloadSegment;
  }
};

Result<JwsMessage> parseCompactJws(const std::string& compact);

// Parses a flattened JWS object {"protected":..,"payload":..,"signature":..}.
Result<JwsMessage> parseFlattenedJws(const Json& flattened);

struct ProtectedHeader {
  Json doc;
  std::string alg;
  std::string kid;
  Json jwk;
  std::string url;
  std::string nonce;
  bool hasKid = false;
  bool hasJwk = false;
  bool hasUrl = false;
  bool hasNonce = false;
};

struct HeaderPolicy {
  // Empty => default asymmetric whitelist.
  std::vector<std::string> allowedAlgs;
  // When non-empty, protected `url` must equal this string byte-for-byte.
  std::string expectedUrl;
};

std::vector<std::string> defaultAsymmetricAlgs();

// True only for the configured asymmetric JWS algorithms. Explicitly rejects
// "none" and symmetric HS* / other MAC-style names.
bool isAllowedAsymmetricAlg(const std::string& alg,
                             const std::vector<std::string>& allowed);

// Decodes the protected header and enforces:
//  * alg present and on the asymmetric whitelist (blocks none / HS confusion)
//  * exactly one of kid / jwk
//  * url present and byte-identical to expectedUrl when supplied
Result<ProtectedHeader> parseProtectedHeader(const JwsMessage& message,
                                             const HeaderPolicy& policy);

// Convenience for the common case.
Result<ProtectedHeader> parseProtectedHeader(const JwsMessage& message,
                                             const std::string& expectedUrl);

}  // namespace acme
