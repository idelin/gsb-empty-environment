#include "ikev2_guard/ikev2_guard.hpp"

#include <algorithm>

namespace ikev2guard {

namespace {

bool containsId(const std::vector<std::uint16_t>& ids, std::uint16_t id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

} // namespace

CryptoPolicy CryptoPolicy::hardenedDefaults() {
  CryptoPolicy policy;
  // DES family (DES_IV64=1, DES=2, 3DES=3, DES_IV32=9) and NULL=11.
  policy.forbidden_encryption = {kEncrDesIv64, kEncrDes, kEncr3Des,
                                kEncrDesIv32, kEncrNull};
  // HMAC-MD5-96=1 and HMAC-SHA1-96=2.
  policy.forbidden_integrity = {kIntegHmacMd596, kIntegHmacSha196};
  // MODP-768=1, MODP-1024=2, MODP-1536=5.
  policy.forbidden_dh = {kDhModp768, kDhModp1024, kDhModp1536};
  return policy;
}

bool CryptoPolicy::isForbiddenEncryption(std::uint16_t transform_id) const {
  return containsId(forbidden_encryption, transform_id);
}

bool CryptoPolicy::isForbiddenIntegrity(std::uint16_t transform_id) const {
  return containsId(forbidden_integrity, transform_id);
}

bool CryptoPolicy::isForbiddenDh(std::uint16_t group_id) const {
  return containsId(forbidden_dh, group_id);
}

TrafficPolicy TrafficPolicy::privateNetworkDefaults() {
  TrafficPolicy policy;
  Cidr cidr;
  const char* defaults[] = {"10.0.0.0/8", "172.16.0.0/12",
                            "192.168.0.0/16", "fd00::/8"};
  for (const char* entry : defaults) {
    if (Cidr::parse(entry, cidr)) {
      policy.authorized_cidrs.push_back(cidr);
    }
  }
  return policy;
}

bool TrafficPolicy::selectorIsAuthorized(const TrafficSelector& selector,
                                         std::string* reason_out) const {
  for (const Cidr& cidr : authorized_cidrs) {
    if (cidr.network.family != selector.start_address.family) {
      continue;
    }
    if (cidr.contains(selector.start_address) &&
        cidr.contains(selector.end_address)) {
      return true;
    }
  }
  if (reason_out != nullptr) {
    *reason_out = "selector interval " + selector.start_address.toString() +
                  " - " + selector.end_address.toString() +
                  " is not fully contained in an authorized CIDR";
  }
  return false;
}

} // namespace ikev2guard
