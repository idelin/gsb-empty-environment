// SPDX-License-Identifier: MIT
// Cryptographic usage arbitration.
//
// Protection-class operations (Sign/Encrypt/Wrap/Derive/MAC):
//   * only in state Active;
//   * clock inside the half-open window
//       [Activation, min(ProtectStop, Deactivation))
//
// Processing-class operations (Verify/Decrypt/Unwrap):
//   * Active: permitted once now >= Process Start;
//   * Deactivated: permitted only when PolicyConfig allows read-only
//     processing (and now >= Process Start);
//   * every other state is denied.
//
// Additionally the requested capability bit must be present in the key's
// Cryptographic Usage Mask.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

#include "kmip_guard/types.hpp"

namespace kmip_guard {

struct PolicyConfig {
    // Secure default: Deactivated keys cannot even be used for read-only
    // processing. A gateway may opt in for decryption/verification of legacy
    // data under an explicit host policy.
    bool allowReadonlyProcessingWhenDeactivated = false;
};

enum class DenyReason {
    None,
    UnknownOperation,
    UsageNotInMask,
    StateNotActiveForProtection,
    StateRejectsProcessing,
    DeactivatedProcessingDisabled,
    BeforeActivation,
    AfterProtectStop,
    AfterDeactivation,
    BeforeProcessStart,
};

const char* denyReasonName(DenyReason reason) noexcept;

struct AuthzResult {
    bool allowed = false;
    DenyReason reason = DenyReason::None;
    std::string message;

    explicit operator bool() const noexcept { return allowed; }
};

class AuthorizationError : public std::runtime_error {
public:
    DenyReason reason;

    AuthorizationError(DenyReason reason, std::string message)
        : std::runtime_error(std::move(message)), reason(reason) {}
};

class UsageArbiter {
public:
    AuthzResult authorize(const KeyRecord& key,
                          UsageFlag operation,
                          int64_t nowSeconds,
                          const PolicyConfig& config = PolicyConfig{}) const;

    // Throws AuthorizationError when the decision is deny.
    void authorizeOrThrow(const KeyRecord& key,
                          UsageFlag operation,
                          int64_t nowSeconds,
                          const PolicyConfig& config = PolicyConfig{}) const;
};

} // namespace kmip_guard
