#include "acme/account_store.hpp"

namespace acme {

AccountStore::AccountStore(std::string baseUrl, JwkThumbprinter thumbprint)
    : baseUrl_(std::move(baseUrl)), thumbprint_(std::move(thumbprint)) {
  while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
}

Result<Account> AccountStore::create(const Json& jwk,
                                     const std::vector<std::string>& contact,
                                     int64_t now) {
  if (!thumbprint_) {
    return Result<Account>::failure(
        fail(Err::ThumbprinterNotConfigured, "JWK thumbprint callback is missing"));
  }
  std::string thumb;
  try {
    thumb = thumbprint_(jwk);
  } catch (const std::exception& ex) {
    return Result<Account>::failure(
        fail(Err::ThumbprinterNotConfigured, std::string("thumbprint callback threw: ") + ex.what()));
  }
  if (thumb.empty()) {
    return Result<Account>::failure(
        fail(Err::InvalidJwk, "thumbprint callback returned an empty fingerprint"));
  }

  Account account;
  account.url = baseUrl_ + "/acct/" + std::to_string(++seq_);
  account.jwk = jwk;
  account.thumbprint = std::move(thumb);
  account.status = AccountStatus::Valid;
  account.contact = contact;
  account.keyVersion = 1;
  account.createdAt = now;
  account.rotatedAt = 0;

  auto [it, inserted] = accounts_.emplace(account.url, account);
  if (!inserted) {
    return Result<Account>::failure(
        fail(Err::KeyRotationFailed, "account URL collision"));
  }
  return Result<Account>::success(it->second);
}

Account* AccountStore::find(const std::string& url) {
  auto it = accounts_.find(url);
  return it == accounts_.end() ? nullptr : &it->second;
}

const Account* AccountStore::find(const std::string& url) const {
  auto it = accounts_.find(url);
  return it == accounts_.end() ? nullptr : &it->second;
}

Result<Account> AccountStore::rotateKey(const std::string& url,
                                        const Json& newJwk,
                                        const std::string& expectedThumbprint,
                                        int64_t now) {
  auto it = accounts_.find(url);
  if (it == accounts_.end()) {
    return Result<Account>::failure(fail(Err::UnknownAccount, "kid not found: " + url));
  }
  Account& current = it->second;

  // Optimistic guard: the nested claims were matched against the fingerprint
  // observed during this request; refuse to commit if another rotation won.
  if (current.thumbprint != expectedThumbprint) {
    return Result<Account>::failure(
        fail(Err::OldKeyFingerprintMismatch,
             "current key fingerprint changed before commit (concurrent rotation)"));
  }
  if (!thumbprint_) {
    return Result<Account>::failure(
        fail(Err::ThumbprinterNotConfigured, "JWK thumbprint callback is missing"));
  }

  std::string newThumb;
  try {
    newThumb = thumbprint_(newJwk);
  } catch (const std::exception& ex) {
    return Result<Account>::failure(
        fail(Err::ThumbprinterNotConfigured, std::string("thumbprint callback threw: ") + ex.what()));
  }
  if (newThumb.empty()) {
    return Result<Account>::failure(
        fail(Err::InvalidJwk, "new key thumbprint is empty"));
  }

  // Single commit point: replace the whole key material and bump the version.
  // The previous jwk is dropped from the verification path immediately; there
  // is no fallback history that could permit old-key rollback.
  current.jwk = newJwk;
  current.thumbprint = std::move(newThumb);
  ++current.keyVersion;
  current.rotatedAt = now;
  return Result<Account>::success(current);
}

}  // namespace acme
