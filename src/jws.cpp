#include "acme/jws.hpp"

#include "acme/codec.hpp"

#include <algorithm>

namespace acme {

std::vector<std::string> defaultAsymmetricAlgs() {
  return {
      "RS256", "RS384", "RS512",
      "PS256", "PS384", "PS512",
      "ES256", "ES384", "ES512",
      "EdDSA",
  };
}

bool isAllowedAsymmetricAlg(const std::string& alg,
                             const std::vector<std::string>& allowed) {
  if (alg.empty()) return false;
  if (alg == "none") return false;
  // Symmetric MAC algorithms must never be accepted as an ACME account key
  // algorithm; this blocks classic alg-confusion attacks (HS256 with an RSA
  // public key as HMAC secret, etc.).
  if (alg.rfind("HS", 0) == 0) return false;
  const auto& list = allowed.empty() ? defaultAsymmetricAlgs() : allowed;
  return std::find(list.begin(), list.end(), alg) != list.end();
}

namespace {

Result<JwsMessage> buildMessage(std::string protectedSeg,
                                std::string payloadSeg,
                                std::string signatureSeg) {
  if (protectedSeg.empty()) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "JWS protected header segment is empty"));
  }
  if (signatureSeg.empty()) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "JWS signature segment is empty"));
  }
  auto protectedBytes = decodeBase64Url(protectedSeg);
  if (!protectedBytes.ok()) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "protected header is not valid base64url: " +
                                    protectedBytes.error().detail));
  }
  auto payloadBytes = decodeBase64Url(payloadSeg);  // may be empty (POST-as-GET)
  if (!payloadBytes.ok()) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "payload is not valid base64url: " +
                                    payloadBytes.error().detail));
  }
  auto signatureBytes = decodeBase64Url(signatureSeg);
  if (!signatureBytes.ok()) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "signature is not valid base64url: " +
                                    signatureBytes.error().detail));
  }

  JwsMessage message;
  message.protectedSegment = std::move(protectedSeg);
  message.payloadSegment = std::move(payloadSeg);
  message.signatureSegment = std::move(signatureSeg);
  message.protectedBytes = std::move(protectedBytes.value());
  message.payloadBytes = std::move(payloadBytes.value());
  message.signatureBytes = std::move(signatureBytes.value());
  return Result<JwsMessage>::success(std::move(message));
}

}  // namespace

Result<JwsMessage> parseCompactJws(const std::string& compact) {
  if (compact.empty()) {
    return Result<JwsMessage>::failure(fail(Err::MalformedJws, "empty JWS body"));
  }
  size_t first = compact.find('.');
  if (first == std::string::npos) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "compact JWS must contain two '.' separators"));
  }
  size_t second = compact.find('.', first + 1);
  if (second == std::string::npos || compact.find('.', second + 1) != std::string::npos) {
    return Result<JwsMessage>::failure(
        fail(Err::MalformedJws, "compact JWS must have exactly three segments"));
  }
  std::string protectedSeg = compact.substr(0, first);
  std::string payloadSeg = compact.substr(first + 1, second - first - 1);
  std::string signatureSeg = compact.substr(second + 1);
  return buildMessage(std::move(protectedSeg), std::move(payloadSeg),
                      std::move(signatureSeg));
}

Result<JwsMessage> parseFlattenedJws(const Json& flattened) {
  if (!flattened.isObject()) {
    return Result<JwsMessage>::failure(
        fail(Err::KeyChangeMalformed, "nested keyChange JWS must be a JSON object"));
  }
  const Json* prot = flattened.find("protected");
  const Json* payload = flattened.find("payload");
  const Json* sig = flattened.find("signature");
  if (prot == nullptr || payload == nullptr || sig == nullptr ||
      !prot->isString() || !payload->isString() || !sig->isString()) {
    return Result<JwsMessage>::failure(
        fail(Err::KeyChangeMalformed,
             "nested JWS must contain string fields protected/payload/signature"));
  }
  return buildMessage(prot->asString(), payload->asString(), sig->asString());
}

Result<ProtectedHeader> parseProtectedHeader(const JwsMessage& message,
                                             const HeaderPolicy& policy) {
  Result<Json> doc = Json::parse(
      std::string(reinterpret_cast<const char*>(message.protectedBytes.data()),
                  message.protectedBytes.size()));
  if (!doc.ok()) {
    return Result<ProtectedHeader>::failure(
        fail(Err::MalformedHeader, "protected header is not JSON: " + doc.detail()));
  }
  const Json& header = doc.value();
  if (!header.isObject()) {
    return Result<ProtectedHeader>::failure(
        fail(Err::MalformedHeader, "protected header must be a JSON object"));
  }

  ProtectedHeader out;
  out.doc = header;

  const Json* alg = header.find("alg");
  if (alg == nullptr || !alg->isString() || alg->asString().empty()) {
    return Result<ProtectedHeader>::failure(
        fail(Err::MissingField, "protected header requires string 'alg'"));
  }
  out.alg = alg->asString();
  if (!isAllowedAsymmetricAlg(out.alg, policy.allowedAlgs)) {
    return Result<ProtectedHeader>::failure(
        fail(Err::InvalidAlg, "alg '" + out.alg +
                                   "' is blocked: only asymmetric whitelist "
                                   "algorithms are accepted (none/HS* forbidden)"));
  }

  out.hasKid = header.contains("kid");
  out.hasJwk = header.contains("jwk");
  if (out.hasKid && out.hasJwk) {
    return Result<ProtectedHeader>::failure(
        fail(Err::KidJwkConflict,
             "protected header must not contain both 'kid' and 'jwk'"));
  }
  if (!out.hasKid && !out.hasJwk) {
    return Result<ProtectedHeader>::failure(
        fail(Err::MissingKeyIdentifier,
             "protected header must contain exactly one of 'kid' or 'jwk'"));
  }

  if (out.hasKid) {
    const Json* kid = header.find("kid");
    if (!kid->isString() || kid->asString().empty()) {
      return Result<ProtectedHeader>::failure(
          fail(Err::MalformedHeader, "'kid' must be a non-empty string"));
    }
    out.kid = kid->asString();
  }
  if (out.hasJwk) {
    const Json* jwk = header.find("jwk");
    if (!jwk->isObject()) {
      return Result<ProtectedHeader>::failure(
          fail(Err::InvalidJwk, "'jwk' must be a JSON object"));
    }
    out.jwk = *jwk;
  }

  const Json* url = header.find("url");
  if (url == nullptr || !url->isString() || url->asString().empty()) {
    return Result<ProtectedHeader>::failure(
        fail(Err::MissingField, "protected header requires string 'url'"));
  }
  out.url = url->asString();
  out.hasUrl = true;
  if (!policy.expectedUrl.empty() && out.url != policy.expectedUrl) {
    return Result<ProtectedHeader>::failure(
        fail(Err::UrlMismatch,
             "protected url does not match the actual endpoint (byte-exact "
             "comparison failed)"));
  }

  const Json* nonce = header.find("nonce");
  if (nonce != nullptr) {
    if (!nonce->isString() || nonce->asString().empty()) {
      return Result<ProtectedHeader>::failure(
          fail(Err::MalformedHeader, "'nonce' must be a non-empty string"));
    }
    out.nonce = nonce->asString();
    out.hasNonce = true;
  }

  return Result<ProtectedHeader>::success(std::move(out));
}

Result<ProtectedHeader> parseProtectedHeader(const JwsMessage& message,
                                             const std::string& expectedUrl) {
  HeaderPolicy policy;
  policy.expectedUrl = expectedUrl;
  return parseProtectedHeader(message, policy);
}

}  // namespace acme
