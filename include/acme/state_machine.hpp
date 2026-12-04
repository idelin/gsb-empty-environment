#pragma once

#include "acme/types.hpp"

namespace acme {

// Strict order transition table (RFC 8555 7.1.6):
//   pending   -> ready | invalid
//   ready     -> processing | invalid
//   processing-> valid | invalid
//   valid/invalid are terminal.
bool canTransitionOrder(OrderStatus from, OrderStatus to);
Status transitionOrder(Order& order, OrderStatus to);

bool canTransitionAuthz(AuthzStatus from, AuthzStatus to);
Status transitionAuthz(Authorization& authz, AuthzStatus to);

bool canTransitionChallenge(ChallengeStatus from, ChallengeStatus to);
Status transitionChallenge(Challenge& challenge, ChallengeStatus to);

// Builds the RFC 8555 8.1 keyAuthorization: token || "." || thumbprint.
std::string buildKeyAuthorization(const std::string& token,
                                   const std::string& accountThumbprint);

// Verifies a presented keyAuthorization against the challenge token and the
// CURRENT account key thumbprint. The token alphabet and base64url
// thumbprint contain no '.', so the binding has exactly one separator.
// Returns Ok with the canonical binding string on success.
Result<std::string> verifyKeyAuthorization(const Challenge& challenge,
                                            const std::string& accountThumbprint,
                                            const std::string& presented);

// Recomputes the order status from its authorizations and the clock. A fully
// valid set moves pending -> ready; any failed/expired authorization moves
// a non-terminal order to invalid. Returns true if the order changed.
bool recomputeOrder(Order& order,
                    const std::vector<Authorization>& authzs,
                    int64_t now);

}  // namespace acme
