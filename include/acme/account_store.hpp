#pragma once

#include "acme/callbacks.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace acme {

// Stores accounts keyed by their ACME account URL (the JWS `kid`). Key
// rotation is a single in-place state swap under the gateway lock: readers
// either see the complete old key or the complete new key, and verification
// always resolves the CURRENT jwk, so old keys cannot be rolled back into
// service.
class AccountStore {
public:
  AccountStore(std::string baseUrl, JwkThumbprinter thumbprint);

  // Creates a new account from a verified jwk. The thumbprint is computed via
  // the injected callback.
  Result<Account> create(const Json& jwk,
                         const std::vector<std::string>& contact,
                         int64_t now);

  Account* find(const std::string& url);
  const Account* find(const std::string& url) const;

  size_t size() const { return accounts_.size(); }
  uint64_t nextSequence() const { return seq_ + 1; }

  // Atomically replaces the current key with `newJwk`. Validates that the
  // store still holds `expectedThumbprint` (optimistic guard against concurrent
  // rotation) before committing. Returns the updated account.
  Result<Account> rotateKey(const std::string& url,
                            const Json& newJwk,
                            const std::string& expectedThumbprint,
                            int64_t now);

private:
  std::string baseUrl_;
  JwkThumbprinter thumbprint_;
  uint64_t seq_ = 0;
  std::unordered_map<std::string, Account> accounts_;
};

}  // namespace acme
