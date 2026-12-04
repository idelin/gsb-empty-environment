// SPDX-License-Identifier: MIT
// Host-facing authentication and object ACL gate.  The library never owns
// credentials: the embedding gateway supplies a credential-verification
// callback (mTLS peer, HSM login, token introspection, ...) and an ACL
// callback backed by its policy store.
#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace kmip_guard {

enum class AclAction {
    Read,       // Get / inspect metadata
    Use,        // cryptographic operation (sign/decrypt/...)
    Activate,
    Revoke,
    Destroy,
    ReKey,
    Admin,      // policy / ACL administration
};

const char* aclActionName(AclAction action) noexcept;
uint32_t aclActionBit(AclAction action) noexcept;

// Host-supplied credential envelope. `secret` is opaque to the library.
struct Credential {
    std::string principalId; // claimed subject (may be empty for token-only creds)
    std::string secret;     // token / password / material reference
};

struct Principal {
    std::string id;
    std::vector<std::string> roles;
};

using CredentialVerifyCallback =
    std::function<std::optional<Principal>(const Credential& credential)>;

using AclCheckCallback =
    std::function<bool(const Principal& principal,
                       const std::string& objectId,
                       AclAction action)>;

struct GateResult {
    bool ok = false;
    std::string errorCode; // "BAD_CREDENTIAL" | "ACL_DENIED" | ""
    std::string message;
    std::optional<Principal> principal;
};

// Combines the host credential callback and the object ACL callback.
class AuthGateway {
public:
    AuthGateway(CredentialVerifyCallback verifyCredential, AclCheckCallback checkAcl);

    std::optional<Principal> authenticate(const Credential& credential) const;
    bool authorizeObject(const Principal& principal,
                         const std::string& objectId,
                         AclAction action) const;
    GateResult gate(const Credential& credential,
                    const std::string& objectId,
                    AclAction action) const;

private:
    CredentialVerifyCallback verify_;
    AclCheckCallback acl_;
};

// Simple in-memory ACL suitable for tests, examples and small embeddings.
// Object id "*" is a wildcard; an explicit Admin grant implies every action.
class MemoryAcl {
public:
    void grant(const std::string& principalId,
               const std::string& objectId,
               std::initializer_list<AclAction> actions);
    void grantAll(const std::string& principalId, const std::string& objectId);
    void revoke(const std::string& principalId,
                const std::string& objectId,
                AclAction action);
    bool allows(const Principal& principal,
                const std::string& objectId,
                AclAction action) const;

    AclCheckCallback callback() const;

private:
    struct ObjectGrant {
        uint32_t actionBits = 0;
    };
    std::unordered_map<std::string, std::unordered_map<std::string, uint32_t>> grants_;
};

// Credential verifier backed by a static id->secret map (test/demo helper).
class StaticCredentialVerifier {
public:
    explicit StaticCredentialVerifier(std::unordered_map<std::string, std::string> secrets);
    void addRole(const std::string& principalId, std::string role);
    CredentialVerifyCallback callback() const;
    std::optional<Principal> verify(const Credential& credential) const;

private:
    std::unordered_map<std::string, std::string> secrets_;
    std::unordered_map<std::string, std::vector<std::string>> roles_;
};

} // namespace kmip_guard
