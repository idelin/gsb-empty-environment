#include "acme/state_machine.hpp"

#include "acme/codec.hpp"

namespace acme {

const char* orderStatusName(OrderStatus s) {
  switch (s) {
    case OrderStatus::Pending: return "pending";
    case OrderStatus::Ready: return "ready";
    case OrderStatus::Processing: return "processing";
    case OrderStatus::Valid: return "valid";
    case OrderStatus::Invalid: return "invalid";
  }
  return "unknown";
}

const char* authzStatusName(AuthzStatus s) {
  switch (s) {
    case AuthzStatus::Pending: return "pending";
    case AuthzStatus::Valid: return "valid";
    case AuthzStatus::Invalid: return "invalid";
    case AuthzStatus::Expired: return "expired";
    case AuthzStatus::Deactivated: return "deactivated";
  }
  return "unknown";
}

const char* challengeStatusName(ChallengeStatus s) {
  switch (s) {
    case ChallengeStatus::Pending: return "pending";
    case ChallengeStatus::Processing: return "processing";
    case ChallengeStatus::Valid: return "valid";
    case ChallengeStatus::Invalid: return "invalid";
  }
  return "unknown";
}

const char* accountStatusName(AccountStatus s) {
  switch (s) {
    case AccountStatus::Valid: return "valid";
    case AccountStatus::Deactivated: return "deactivated";
    case AccountStatus::Revoked: return "revoked";
  }
  return "unknown";
}

bool isKnownChallengeType(const std::string& type) {
  return type == kChallengeHttp01 || type == kChallengeDns01 ||
         type == kChallengeTlsAlpn01;
}

bool canTransitionOrder(OrderStatus from, OrderStatus to) {
  if (from == to) return true;  // idempotent re-drive
  switch (from) {
    case OrderStatus::Pending:
      return to == OrderStatus::Ready || to == OrderStatus::Invalid;
    case OrderStatus::Ready:
      return to == OrderStatus::Processing || to == OrderStatus::Invalid;
    case OrderStatus::Processing:
      return to == OrderStatus::Valid || to == OrderStatus::Invalid;
    case OrderStatus::Valid:
    case OrderStatus::Invalid:
      return false;  // terminal
  }
  return false;
}

Status transitionOrder(Order& order, OrderStatus to) {
  if (!canTransitionOrder(order.status, to)) {
    return Status::fail(
        Err::InvalidTransition,
        std::string("order cannot transition ") + orderStatusName(order.status) +
            " -> " + orderStatusName(to));
  }
  order.status = to;
  return Status::success();
}

bool canTransitionAuthz(AuthzStatus from, AuthzStatus to) {
  if (from == to) return true;
  switch (from) {
    case AuthzStatus::Pending:
      return to == AuthzStatus::Valid || to == AuthzStatus::Invalid ||
             to == AuthzStatus::Expired || to == AuthzStatus::Deactivated;
    case AuthzStatus::Valid:
      return to == AuthzStatus::Expired || to == AuthzStatus::Deactivated;
    case AuthzStatus::Invalid:
    case AuthzStatus::Expired:
    case AuthzStatus::Deactivated:
      return false;
  }
  return false;
}

Status transitionAuthz(Authorization& authz, AuthzStatus to) {
  if (!canTransitionAuthz(authz.status, to)) {
    return Status::fail(Err::InvalidTransition, "illegal authorization transition");
  }
  authz.status = to;
  return Status::success();
}

bool canTransitionChallenge(ChallengeStatus from, ChallengeStatus to) {
  if (from == to) return true;
  switch (from) {
    case ChallengeStatus::Pending:
      return to == ChallengeStatus::Processing || to == ChallengeStatus::Invalid;
    case ChallengeStatus::Processing:
      return to == ChallengeStatus::Valid || to == ChallengeStatus::Invalid;
    case ChallengeStatus::Valid:
    case ChallengeStatus::Invalid:
      return false;
  }
  return false;
}

Status transitionChallenge(Challenge& challenge, ChallengeStatus to) {
  if (!canTransitionChallenge(challenge.status, to)) {
    return Status::fail(
        Err::InvalidTransition,
        std::string("challenge cannot transition ") +
            challengeStatusName(challenge.status) + " -> " +
            challengeStatusName(to));
  }
  challenge.status = to;
  return Status::success();
}

std::string buildKeyAuthorization(const std::string& token,
                                   const std::string& accountThumbprint) {
  return token + "." + accountThumbprint;
}

Result<std::string> verifyKeyAuthorization(const Challenge& challenge,
                                            const std::string& accountThumbprint,
                                            const std::string& presented) {
  const std::string expected = buildKeyAuthorization(challenge.token, accountThumbprint);

  size_t firstDot = presented.find('.');
  if (firstDot == std::string::npos || presented.find('.', firstDot + 1) != std::string::npos) {
    return Result<std::string>::failure(
        fail(Err::ChallengeBindingMismatch,
             "keyAuthorization must be exactly '<token>.<thumbprint>'"));
  }
  std::string presentedToken = presented.substr(0, firstDot);
  std::string presentedThumb = presented.substr(firstDot + 1);

  if (!constantTimeEqual(presentedToken, challenge.token) ||
      !constantTimeEqual(presentedThumb, accountThumbprint) ||
      !constantTimeEqual(presented, expected)) {
    return Result<std::string>::failure(
        fail(Err::ChallengeBindingMismatch,
             "keyAuthorization does not bind challenge token to current account key"));
  }
  return Result<std::string>::success(expected);
}

bool recomputeOrder(Order& order,
                    const std::vector<Authorization>& authzs,
                    int64_t now) {
  if (order.status == OrderStatus::Valid || order.status == OrderStatus::Invalid) {
    return false;  // terminal
  }

  if (now >= order.expiresAt) {
    (void)transitionOrder(order, OrderStatus::Invalid);
    order.failureDetail = "order expired";
    return true;
  }

  bool allValid = !authzs.empty();
  for (const Authorization& authz : authzs) {
    if (authz.status == AuthzStatus::Invalid ||
        authz.status == AuthzStatus::Expired ||
        authz.status == AuthzStatus::Deactivated) {
      (void)transitionOrder(order, OrderStatus::Invalid);
      order.failureDetail = "authorization " + authz.id + " is not valid";
      return true;
    }
    if (authz.status != AuthzStatus::Valid) allValid = false;
    if (now >= authz.expiresAt && authz.status == AuthzStatus::Valid) {
      // A valid authorization past its lifetime can no longer back issuance.
      allValid = false;
    }
  }

  if (allValid) {
    if (order.status == OrderStatus::Pending) {
      (void)transitionOrder(order, OrderStatus::Ready);
      return true;
    }
  }
  return false;
}

}  // namespace acme
