#include "acme/order_manager.hpp"

namespace acme {

OrderManager::OrderManager(RandomBytes rng, std::string baseUrl,
                           OrderTtlConfig ttl)
    : rng_(std::move(rng)), baseUrl_(std::move(baseUrl)), ttl_(ttl) {
  if (!rng_) rng_ = defaultRandomBytes();
  while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
}

std::string OrderManager::newResourceId(const char* kind) {
  return std::string(kind) + "-" + std::to_string(++seq_) + "-" +
         randomBase64UrlToken(4, rng_);
}

Result<Order> OrderManager::createOrder(
    const std::string& accountUrl,
    const std::vector<Identifier>& identifiers,
    int64_t now) {
  if (identifiers.empty()) {
    return Result<Order>::failure(
        fail(Err::MissingField, "newOrder requires at least one identifier"));
  }
  for (const Identifier& id : identifiers) {
    if (id.value.empty()) {
      return Result<Order>::failure(
          fail(Err::MissingField, "identifier value is empty"));
    }
    if (id.type != "dns") {
      return Result<Order>::failure(
          fail(Err::UnsupportedIdentifier,
               "gateway state machine currently adjudicates dns identifiers "
               "(got type '" + id.type + "')"));
    }
  }

  Order order;
  order.id = baseUrl_ + "/order/" + newResourceId("ord");
  order.accountUrl = accountUrl;
  order.status = OrderStatus::Pending;
  order.createdAt = now;
  order.expiresAt = now + ttl_.orderTtlSeconds;

  const int64_t authzExpiry = now + ttl_.authzTtlSeconds;
  for (const Identifier& identifier : identifiers) {
    Authorization authz;
    authz.id = baseUrl_ + "/authz/" + newResourceId("az");
    authz.orderId = order.id;
    authz.accountUrl = accountUrl;
    authz.identifier = identifier;
    authz.status = AuthzStatus::Pending;
    authz.createdAt = now;
    authz.expiresAt = authzExpiry;

    const char* types[3] = {kChallengeHttp01, kChallengeDns01,
                           kChallengeTlsAlpn01};
    for (const char* type : types) {
      Challenge challenge;
      challenge.id = baseUrl_ + "/challenge/" + newResourceId("ch");
      challenge.authzId = authz.id;
      challenge.orderId = order.id;
      challenge.type = type;
      challenge.token = randomBase64UrlToken(16, rng_);
      challenge.status = ChallengeStatus::Pending;
      challenge.createdAt = now;
      challenge.expiresAt = authzExpiry;
      authz.challenges.push_back(std::move(challenge));
    }
    order.authzs.push_back(std::move(authz));
  }

  auto [it, inserted] = orders_.emplace(order.id, order);
  if (!inserted) {
    return Result<Order>::failure(fail(Err::InternalError, "order id collision"));
  }
  recomputeOrder(it->second, it->second.authzs, now);
  return Result<Order>::success(it->second);
}

Order* OrderManager::findOrder(const std::string& id) {
  auto it = orders_.find(id);
  return it == orders_.end() ? nullptr : &it->second;
}

const Order* OrderManager::findOrder(const std::string& id) const {
  auto it = orders_.find(id);
  return it == orders_.end() ? nullptr : &it->second;
}

Authorization* OrderManager::findAuthz(const std::string& id) {
  for (auto& entry : orders_) {
    for (Authorization& authz : entry.second.authzs) {
      if (authz.id == id) return &authz;
    }
  }
  return nullptr;
}

const Authorization* OrderManager::findAuthz(const std::string& id) const {
  for (const auto& entry : orders_) {
    for (const Authorization& authz : entry.second.authzs) {
      if (authz.id == id) return &authz;
    }
  }
  return nullptr;
}

Challenge* OrderManager::findChallenge(const std::string& id,
                                       Authorization** outAuthz,
                                       Order** outOrder) {
  for (auto& entry : orders_) {
    Order& order = entry.second;
    for (Authorization& authz : order.authzs) {
      for (Challenge& challenge : authz.challenges) {
        if (challenge.id == id) {
          if (outAuthz) *outAuthz = &authz;
          if (outOrder) *outOrder = &order;
          return &challenge;
        }
      }
    }
  }
  return nullptr;
}

const Challenge* OrderManager::findChallenge(
    const std::string& id,
    const Authorization** outAuthz,
    const Order** outOrder) const {
  for (const auto& entry : orders_) {
    const Order& order = entry.second;
    for (const Authorization& authz : order.authzs) {
      for (const Challenge& challenge : authz.challenges) {
        if (challenge.id == id) {
          if (outAuthz) *outAuthz = &authz;
          if (outOrder) *outOrder = &order;
          return &challenge;
        }
      }
    }
  }
  return nullptr;
}

void OrderManager::refreshExpiry(Order& order, int64_t now) {
  for (Authorization& authz : order.authzs) {
    if (authz.status == AuthzStatus::Valid && now >= authz.expiresAt) {
      (void)transitionAuthz(authz, AuthzStatus::Expired);
    }
  }
  recomputeOrder(order, order.authzs, now);
}

Status OrderManager::beginFinalize(Order& order,
                                   const std::string& accountUrl,
                                   const std::string& csr,
                                   int64_t now) {
  if (order.accountUrl != accountUrl) {
    return Status::fail(Err::AccountMismatch,
                         "order does not belong to the authenticated account");
  }
  if (csr.empty()) {
    return Status::fail(Err::CsrMissing, "finalize payload requires non-empty 'csr'");
  }

  if (now >= order.expiresAt) {
    if (order.status != OrderStatus::Invalid) {
      (void)transitionOrder(order, OrderStatus::Invalid);
      order.failureDetail = "order expired before finalization";
    }
    return Status::fail(Err::OrderExpired, "order has expired before finalization");
  }

  refreshExpiry(order, now);
  if (order.status == OrderStatus::Invalid) {
    return Status::fail(
        Err::OrderInvalid,
        "order was invalidated before finalization: " + order.failureDetail);
  }

  if (order.status == OrderStatus::Pending) {
    return Status::fail((Err::OrderNotReady),
                        "order is still pending: not all authorizations are valid");
  }
  if (order.status == OrderStatus::Processing) {
    return Status::fail(Err::OrderAlreadyProcessing,
                        "order finalization is already in progress");
  }
  if (order.status == OrderStatus::Valid) {
    return Status::fail(Err::InvalidTransition, "order already issued");
  }

  // Ready: additionally prove every authorization is currently valid.
  for (const Authorization& authz : order.authzs) {
    if (authz.status != AuthzStatus::Valid || now >= authz.expiresAt) {
      return Status::fail(Err::OrderNotReady,
                          "not all authorizations are fully passed/unexpired");
    }
  }

  order.csr = csr;
  order.finalizedAt = now;
  return transitionOrder(order, OrderStatus::Processing);
}

Status OrderManager::completeIssuance(Order& order,
                                     const std::string& certificatePem,
                                     int64_t now) {
  if (certificatePem.empty()) {
    return Status::fail(Err::IssuanceFailed, "issuer returned an empty certificate");
  }
  Status transition = transitionOrder(order, OrderStatus::Valid);
  if (!transition.ok()) return transition;
  order.certificate = certificatePem;
  order.completedAt = now;
  order.failureDetail.clear();
  return Status::success();
}

Status OrderManager::failIssuance(Order& order, const std::string& detail) {
  Status transition = transitionOrder(order, OrderStatus::Invalid);
  if (!transition.ok()) return transition;
  order.failureDetail = detail;
  return Status::success();
}

void OrderManager::settleChallenge(const std::string& challengeId,
                                   bool ok,
                                   const std::string& detail,
                                   int64_t now) {
  Authorization* authz = nullptr;
  Order* order = nullptr;
  Challenge* challenge = findChallenge(challengeId, &authz, &order);
  if (challenge == nullptr || authz == nullptr || order == nullptr) return;

  challenge->detail = detail;
  if (ok) {
    (void)transitionChallenge(*challenge, ChallengeStatus::Valid);
    challenge->validatedAt = now;
    if (authz->status == AuthzStatus::Pending) {
      (void)transitionAuthz(*authz, AuthzStatus::Valid);
    }
  } else {
    (void)transitionChallenge(*challenge, ChallengeStatus::Invalid);
    if (authz->status == AuthzStatus::Pending ||
        authz->status == AuthzStatus::Valid) {
      (void)transitionAuthz(*authz, AuthzStatus::Invalid);
    }
    order->failureDetail = "challenge " + challenge->type + " failed: " + detail;
  }
  recomputeOrder(*order, order->authzs, now);
}

}  // namespace acme
