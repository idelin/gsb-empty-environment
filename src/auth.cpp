// SPDX-License-Identifier: MIT
#include "kmip_guard/auth.hpp"

namespace kmip_guard {

const char* aclActionName(AclAction action) noexcept {
    switch (action) {
        case AclAction::Read:    return "Read";
        case AclAction::Use:     return "Use";
        case AclAction::Activate: return "Activate";
        case AclAction::Revoke:  return "Revoke";
        case AclAction::Destroy:  return "Destroy";
        case AclAction::ReKey:    return "ReKey";
        case AclAction::Admin:    return "Admin";
    }
    return "Unknown";
}

uint32_t aclActionBit(AclAction action) noexcept {
    switch (action) {
        case AclAction::Read:    return 1u << 0;
        case AclAction::Use:     return 1u << 1;
        case AclAction::Activate: return 1u << 2;
        case AclAction::Revoke:  return 1u << 3;
        case AclAction::Destroy:  return 1u << 4;
        case AclAction::ReKey:    return 1u << 5;
        case AclAction::Admin:    return 1u << 6;
    }
    return 0;
}

AuthGateway::AuthGateway(CredentialVerifyCallback verifyCredential,
                         AclCheckCallback checkAcl)
    : verify_(std::move(verifyCredential)), acl_(std::move(checkAcl)) {}

std::optional<Principal> AuthGateway::authenticate(const Credential& credential) const {
    if (!verify_) return std::nullopt;
    return verify_(credential);
}

bool AuthGateway::authorizeObject(const Principal& principal,
                                 const std::string& objectId,
                                 AclAction action) const {
    if (!acl_) return false;
    return acl_(principal, objectId, action);
}

GateResult AuthGateway::gate(const Credential& credential,
                             const std::string& objectId,
                             AclAction action) const {
    std::optional<Principal> principal = authenticate(credential);
    if (!principal) {
        return GateResult{false, "BAD_CREDENTIAL",
                          "host credential verification failed for subject '" +
                              credential.principalId + "'",
                          std::nullopt};
    }
    if (!authorizeObject(*principal, objectId, action)) {
        return GateResult{false, "ACL_DENIED",
                          "principal '" + principal->id + "' lacks " +
                              aclActionName(action) + " on object '" + objectId + "'",
                          principal};
    }
    return GateResult{true, "", "", principal};
}

void MemoryAcl::grant(const std::string& principalId,
                      const std::string& objectId,
                      std::initializer_list<AclAction> actions) {
    uint32_t& bits = grants_[principalId][objectId];
    for (AclAction action : actions) bits |= aclActionBit(action);
}

void MemoryAcl::grantAll(const std::string& principalId, const std::string& objectId) {
    grants_[principalId][objectId] =
        (1u << 7) - 1u; // all defined action bits
}

void MemoryAcl::revoke(const std::string& principalId,
                       const std::string& objectId,
                       AclAction action) {
    auto principalIt = grants_.find(principalId);
    if (principalIt == grants_.end()) return;
    auto objectIt = principalIt->second.find(objectId);
    if (objectIt == principalIt->second.end()) return;
    objectIt->second &= ~aclActionBit(action);
}

bool MemoryAcl::allows(const Principal& principal,
                      const std::string& objectId,
                      AclAction action) const {
    auto principalIt = grants_.find(principal.id);
    if (principalIt == grants_.end()) {
        // Roles may carry implicit grants via role names encoded as "role:<name>".
        for (const std::string& role : principal.roles) {
            auto roleIt = grants_.find("role:" + role);
            if (roleIt != grants_.end() &&
                roleIt->second.count(objectId) &&
                (roleIt->second.at(objectId) & aclActionBit(action))) {
                return true;
            }
            if (roleIt != grants_.end() && roleIt->second.count("*") &&
                (roleIt->second.at("*") & aclActionBit(action))) {
                return true;
            }
        }
        return false;
    }
    const auto& objects = principalIt->second;
    auto exact = objects.find(objectId);
    if (exact != objects.end() && (exact->second & aclActionBit(action))) return true;
    auto wildcard = objects.find("*");
    if (wildcard != objects.end() && (wildcard->second & aclActionBit(action))) return true;
    // Admin bit implies every action.
    constexpr uint32_t kAdminBit = 1u << 6;
    if (exact != objects.end() && (exact->second & kAdminBit)) return true;
    if (wildcard != objects.end() && (wildcard->second & kAdminBit)) return true;
    return false;
}

AclCheckCallback MemoryAcl::callback() const {
    return [this](const Principal& principal, const std::string& objectId,
                  AclAction action) { return allows(principal, objectId, action); };
}

StaticCredentialVerifier::StaticCredentialVerifier(
    std::unordered_map<std::string, std::string> secrets)
    : secrets_(std::move(secrets)) {}

void StaticCredentialVerifier::addRole(const std::string& principalId, std::string role) {
    roles_[principalId].push_back(std::move(role));
}

std::optional<Principal> StaticCredentialVerifier::verify(const Credential& credential) const {
    auto it = secrets_.find(credential.principalId);
    if (it == secrets_.end() || it->second != credential.secret) return std::nullopt;
    Principal principal;
    principal.id = credential.principalId;
    auto roleIt = roles_.find(credential.principalId);
    if (roleIt != roles_.end()) principal.roles = roleIt->second;
    return principal;
}

CredentialVerifyCallback StaticCredentialVerifier::callback() const {
    return [this](const Credential& credential) { return verify(credential); };
}

} // namespace kmip_guard
