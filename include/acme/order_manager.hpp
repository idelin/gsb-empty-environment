#pragma once

#include "acme/clock.hpp"
#include "acme/codec.hpp"
#include "acme/state_machine.hpp"
#include "acme/types.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace acme {

struct OrderTtlConfig {
  int64_t orderTtlSeconds = 7 * 24 * 3600;
  int64_t authzTtlSeconds = 7 * 24 * 3600;
};

class OrderManager {
public:
  OrderManager(RandomBytes rng, std::string baseUrl, OrderTtlConfig ttl = {});

  // Creates a pending order with one authorization per identifier and the
  // three supported challenges (http-01/dns-01/tls-alpn-01) per authorization.
  Result<Order> createOrder(const std::string& accountUrl,
                            const std::vector<Identifier>& identifiers,
                            int64_t now);

  Order* findOrder(const std::string& id);
  const Order* findOrder(const std::string& id) const;
  Authorization* findAuthz(const std::string& id);
  const Authorization* findAuthz(const std::string& id) const;

  // Locates a challenge by resource URL and optionally reports its parents.
  Challenge* findChallenge(const std::string& id,
                           Authorization** outAuthz = nullptr,
                           Order** outOrder = nullptr);
  const Challenge* findChallenge(const std::string& id,
                                 const Authorization** outAuthz = nullptr,
                                 const Order** outOrder = nullptr) const;

  // Lazy expiry enforcement for an order and its authorizations.
  void refreshExpiry(Order& order, int64_t now);

  // Finalize gate: ownership, expiry and the ready/processing state rule.
  // On success the order moves Ready -> Processing and stores the CSR.
  Status beginFinalize(Order& order, const std::string& accountUrl,
                       const std::string& csr, int64_t now);

  Status completeIssuance(Order& order, const std::string& certificatePem,
                          int64_t now);
  Status failIssuance(Order& order, const std::string& detail);

  // Applies a challenge verdict, propagates it to the authorization and then
  // recomputes the aggregate order status (pending->ready or ->invalid).
  void settleChallenge(const std::string& challengeId, bool ok,
                       const std::string& detail, int64_t now);

  size_t orderCount() const { return orders_.size(); }

private:
  std::string newResourceId(const char* kind);

  RandomBytes rng_;
  std::string baseUrl_;
  OrderTtlConfig ttl_;
  uint64_t seq_ = 0;
  std::unordered_map<std::string, Order> orders_;
};

}  // namespace acme
