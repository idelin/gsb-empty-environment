#include "gnap/interaction.hpp"

#include "gnap/json.hpp"
#include "gnap/sha256.hpp"

namespace gnap {

std::string interactionHashBase(const InteractionHashInput& input) {
  std::string base;
  base.reserve(input.client_nonce.size() + input.server_nonce.size() +
               input.interact_ref.size() + input.grant_endpoint.size() + 3);
  base += input.client_nonce;
  base.push_back('\n');
  base += input.server_nonce;
  base.push_back('\n');
  base += input.interact_ref;
  base.push_back('\n');
  base += input.grant_endpoint;
  return base;
}

std::string computeInteractionHash(const InteractionHashInput& input) {
  const std::string base = interactionHashBase(input);
  const auto digest = sha256(base);
  return base64UrlDigest(digest);
}

bool verifyInteractionHash(const InteractionHashInput& input,
                          const std::string& supplied_hash) {
  if (supplied_hash.empty()) return false;
  const std::string expected = computeInteractionHash(input);
  // Compare raw digests so padded vs unpadded encodings are equivalent and the
  // comparison itself is constant time over the 32-byte digest.
  const auto expected_digest = sha256(interactionHashBase(input));
  const std::vector<std::uint8_t> supplied_bytes =
      base64Decode(supplied_hash);
  if (supplied_bytes.size() != expected_digest.size()) return false;
  return constantTimeEquals(supplied_bytes.data(), supplied_bytes.size(),
                            expected_digest.data(), expected_digest.size());
}

std::string buildInteractionCallbackUrl(const std::string& finish_uri,
                                        const std::string& interact_ref,
                                        const std::string& hash) {
  std::string url = finish_uri;
  url.push_back(url.find('?') == std::string::npos ? '?' : '&');
  url += "interact_ref=";
  url += json::percentEncode(interact_ref);
  url.push_back('&');
  url += "hash=";
  url += json::percentEncode(hash);
  return url;
}

bool parseInteractionCallback(const std::string& callback_url_or_query,
                             std::string& interact_ref, std::string& hash) {
  std::string query = callback_url_or_query;
  const std::size_t q = query.find('?');
  if (q != std::string::npos) query = query.substr(q + 1);
  const std::size_t fragment = query.find('#');
  if (fragment != std::string::npos) query = query.substr(0, fragment);
  bool has_ref = false;
  bool has_hash = false;
  for (const auto& [key, value] : json::parseQuery(query)) {
    if (key == "interact_ref") {
      interact_ref = value;
      has_ref = true;
    } else if (key == "hash") {
      hash = value;
      has_hash = true;
    }
  }
  return has_ref && has_hash && !interact_ref.empty() && !hash.empty();
}

bool supportedInteractionHashMethod(const std::string& method) {
  return method.empty() || method == "sha-256" || method == "sha256";
}

}  // namespace gnap
