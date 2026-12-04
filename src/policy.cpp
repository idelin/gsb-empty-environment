// SPDX-License-Identifier: MIT
#include "kmip_guard/policy.hpp"

namespace kmip_guard {

const char* denyReasonName(DenyReason reason) noexcept {
    switch (reason) {
        case DenyReason::None:                          return "None";
        case DenyReason::UnknownOperation:              return "UnknownOperation";
        case DenyReason::UsageNotInMask:               return "UsageNotInMask";
        case DenyReason::StateNotActiveForProtection:  return "StateNotActiveForProtection";
        case DenyReason::StateRejectsProcessing:       return "StateRejectsProcessing";
        case DenyReason::DeactivatedProcessingDisabled: return "DeactivatedProcessingDisabled";
        case DenyReason::BeforeActivation:             return "BeforeActivation";
        case DenyReason::AfterProtectStop:             return "AfterProtectStop";
        case DenyReason::AfterDeactivation:            return "AfterDeactivation";
        case DenyReason::BeforeProcessStart:           return "BeforeProcessStart";
    }
    return "Unknown";
}

namespace {
AuthzResult deny(DenyReason reason, std::string message) {
    return AuthzResult{false, reason, std::move(message)};
}

AuthzResult allow() { return AuthzResult{true, DenyReason::None, "allowed"}; }
} // namespace

AuthzResult UsageArbiter::authorize(const KeyRecord& key,
                                   UsageFlag operation,
                                   int64_t nowSeconds,
                                   const PolicyConfig& config) const {
    const uint32_t bit = static_cast<uint32_t>(operation);
    if (!isSingleUsageFlag(bit) || usageClass(operation) == UsageClass::Unknown) {
        return deny(DenyReason::UnknownOperation,
                    "requested operation is not one of the governed usage flags");
    }

    if (!maskHasFlag(key.usageMask, operation)) {
        return deny(DenyReason::UsageNotInMask,
                    "key " + key.id + " Cryptographic Usage Mask does not include " +
                        usageFlagName(operation) + " (mask=" + usageMaskToString(key.usageMask) + ")");
    }

    const UsageClass kind = usageClass(operation);

    if (kind == UsageClass::Protection) {
        if (key.state != KeyState::Active) {
            return deny(DenyReason::StateNotActiveForProtection,
                        std::string("protection operation ") + usageFlagName(operation) +
                            " requires Active state; key " + key.id + " is " +
                            keyStateName(key.state));
        }

        if (key.activationDate != kNoTimestamp && nowSeconds < key.activationDate) {
            return deny(DenyReason::BeforeActivation,
                        "now=" + std::to_string(nowSeconds) + " before Activation Date=" +
                            std::to_string(key.activationDate) + " for key " + key.id);
        }

        int64_t upper = kNoTimestamp; // +infinity when both stop bounds are absent
        DenyReason upperReason = DenyReason::AfterProtectStop;
        if (key.protectStopDate != kNoTimestamp) {
            upper = key.protectStopDate;
            upperReason = DenyReason::AfterProtectStop;
        }
        if (key.deactivationDate != kNoTimestamp &&
            (upper == kNoTimestamp || key.deactivationDate < upper)) {
            upper = key.deactivationDate;
            upperReason = DenyReason::AfterDeactivation;
        }
        if (upper != kNoTimestamp && nowSeconds >= upper) {
            return deny(upperReason,
                        "now=" + std::to_string(nowSeconds) + " is at/after protection "
                        "upper bound " + std::to_string(upper) + " for key " + key.id +
                            " (half-open window [Activation, min(ProtectStop, Deactivation)))");
        }
        return allow();
    }

    // Processing class.
    if (key.state == KeyState::Active) {
        if (key.processStartDate != kNoTimestamp && nowSeconds < key.processStartDate) {
            return deny(DenyReason::BeforeProcessStart,
                        "now=" + std::to_string(nowSeconds) + " before Process Start Date=" +
                            std::to_string(key.processStartDate) + " for key " + key.id);
        }
        return allow();
    }

    if (key.state == KeyState::Deactivated) {
        if (!config.allowReadonlyProcessingWhenDeactivated) {
            return deny(DenyReason::DeactivatedProcessingDisabled,
                        "key " + key.id + " is Deactivated and host policy does not permit "
                        "read-only processing");
        }
        if (key.processStartDate != kNoTimestamp && nowSeconds < key.processStartDate) {
            return deny(DenyReason::BeforeProcessStart,
                        "now=" + std::to_string(nowSeconds) + " before Process Start Date=" +
                            std::to_string(key.processStartDate) + " for key " + key.id);
        }
        return allow();
    }

    return deny(DenyReason::StateRejectsProcessing,
                std::string("processing operation ") + usageFlagName(operation) +
                    " is rejected in state " + keyStateName(key.state) + " for key " + key.id);
}

void UsageArbiter::authorizeOrThrow(const KeyRecord& key,
                                   UsageFlag operation,
                                   int64_t nowSeconds,
                                   const PolicyConfig& config) const {
    AuthzResult result = authorize(key, operation, nowSeconds, config);
    if (!result.allowed) {
        throw AuthorizationError(result.reason, result.message);
    }
}

} // namespace kmip_guard
