// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include "kmip_guard/policy.hpp"
#include "kmip_guard/types.hpp"

using namespace kmip_guard;

namespace {

// Timeline: Activation=ProcessStart=1000, ProtectStop=5000, Deactivation=6000.
KeyRecord timelineKey(KeyState state = KeyState::Active) {
    KeyRecord key;
    key.id = "policy-key";
    key.state = state;
    key.usageMask = kUsageMaskAll;
    key.activationDate = 1000;
    key.processStartDate = 1000;
    key.protectStopDate = 5000;
    key.deactivationDate = 6000;
    return key;
}

void expectDeny(const AuthzResult& result, DenyReason reason) {
    KMIP_CHECK(!result.allowed);
    KMIP_CHECK_EQ(static_cast<int>(result.reason), static_cast<int>(reason));
}

} // namespace

KMIP_TEST(policy, protection_window_inclusive_lower_exclusive_upper) {
    const UsageArbiter arbiter;
    const KeyRecord key = timelineKey(KeyState::Active);

    for (UsageFlag op : {UsageFlag::Sign, UsageFlag::Encrypt, UsageFlag::Wrap,
                         UsageFlag::Derive, UsageFlag::Mac}) {
        KMIP_CHECK(arbiter.authorize(key, op, 1000).allowed);  // == Activation
        KMIP_CHECK(arbiter.authorize(key, op, 4999).allowed);  // inside
        expectDeny(arbiter.authorize(key, op, 999), DenyReason::BeforeActivation);
        expectDeny(arbiter.authorize(key, op, 5000), DenyReason::AfterProtectStop); // == stop
        expectDeny(arbiter.authorize(key, op, 5001), DenyReason::AfterProtectStop);
    }
}

KMIP_TEST(policy, protection_upper_is_min_of_protect_stop_and_deactivation) {
    const UsageArbiter arbiter;

    // Deactivation earlier than ProtectStop -> Deactivation wins the min.
    KeyRecord earlyDeact = timelineKey();
    earlyDeact.protectStopDate = 9000;
    earlyDeact.deactivationDate = 6000;
    KMIP_CHECK(arbiter.authorize(earlyDeact, UsageFlag::Sign, 5999).allowed);
    expectDeny(arbiter.authorize(earlyDeact, UsageFlag::Sign, 6000),
               DenyReason::AfterDeactivation);
    expectDeny(arbiter.authorize(earlyDeact, UsageFlag::Encrypt, 7000),
               DenyReason::AfterDeactivation);

    // ProtectStop earlier -> ProtectStop wins.
    KeyRecord earlyStop = timelineKey();
    earlyStop.protectStopDate = 4000;
    earlyStop.deactivationDate = 9000;
    KMIP_CHECK(arbiter.authorize(earlyStop, UsageFlag::Sign, 3999).allowed);
    expectDeny(arbiter.authorize(earlyStop, UsageFlag::Sign, 4000),
               DenyReason::AfterProtectStop);

    // Missing bounds behave as infinity; missing Activation removes lower bound.
    KeyRecord open = timelineKey();
    open.protectStopDate = kNoTimestamp;
    open.deactivationDate = kNoTimestamp;
    open.activationDate = kNoTimestamp;
    KMIP_CHECK(arbiter.authorize(open, UsageFlag::Mac, 0).allowed);
    KMIP_CHECK(arbiter.authorize(open, UsageFlag::Mac, 999999999LL).allowed);

    // Only Deactivation bound present.
    KeyRecord onlyDeact = timelineKey();
    onlyDeact.protectStopDate = kNoTimestamp;
    onlyDeact.deactivationDate = 2000;
    KMIP_CHECK(arbiter.authorize(onlyDeact, UsageFlag::Sign, 1999).allowed);
    expectDeny(arbiter.authorize(onlyDeact, UsageFlag::Sign, 2000),
               DenyReason::AfterDeactivation);
}

KMIP_TEST(policy, protection_requires_active_state) {
    const UsageArbiter arbiter;
    const PolicyConfig policy{};

    for (KeyState state : {KeyState::PreActive, KeyState::Deactivated,
                           KeyState::Compromised, KeyState::Destroyed,
                           KeyState::DestroyedCompromised}) {
        KeyRecord key = timelineKey(state);
        // Even enabling read-only deactivated processing must not unlock protection.
        PolicyConfig allowReadonly;
        allowReadonly.allowReadonlyProcessingWhenDeactivated = true;
        for (UsageFlag op : {UsageFlag::Sign, UsageFlag::Encrypt, UsageFlag::Wrap,
                             UsageFlag::Derive, UsageFlag::Mac}) {
            expectDeny(arbiter.authorize(key, op, 2000, policy),
                       DenyReason::StateNotActiveForProtection);
            expectDeny(arbiter.authorize(key, op, 2000, allowReadonly),
                       DenyReason::StateNotActiveForProtection);
        }
    }
}

KMIP_TEST(policy, processing_active_uses_process_start_only) {
    const UsageArbiter arbiter;
    const KeyRecord key = timelineKey(KeyState::Active);

    for (UsageFlag op : {UsageFlag::Verify, UsageFlag::Decrypt, UsageFlag::Unwrap}) {
        KMIP_CHECK(arbiter.authorize(key, op, 1000).allowed);   // == ProcessStart
        KMIP_CHECK(arbiter.authorize(key, op, 1001).allowed);
        KMIP_CHECK(arbiter.authorize(key, op, 100000).allowed); // past ProtectStop still processes
        expectDeny(arbiter.authorize(key, op, 999), DenyReason::BeforeProcessStart);
    }

    // Missing Process Start means no lower gate.
    KeyRecord noProcessStart = timelineKey(KeyState::Active);
    noProcessStart.processStartDate = kNoTimestamp;
    KMIP_CHECK(arbiter.authorize(noProcessStart, UsageFlag::Decrypt, 1).allowed);
}

KMIP_TEST(policy, deactivated_processing_requires_explicit_policy) {
    const UsageArbiter arbiter;
    KeyRecord deactivated = timelineKey(KeyState::Deactivated);

    // Secure default: denied.
    for (UsageFlag op : {UsageFlag::Verify, UsageFlag::Decrypt, UsageFlag::Unwrap}) {
        expectDeny(arbiter.authorize(deactivated, op, 2000),
                   DenyReason::DeactivatedProcessingDisabled);
    }

    // Host explicitly allows read-only processing.
    PolicyConfig allowReadonly;
    allowReadonly.allowReadonlyProcessingWhenDeactivated = true;
    for (UsageFlag op : {UsageFlag::Verify, UsageFlag::Decrypt, UsageFlag::Unwrap}) {
        KMIP_CHECK(arbiter.authorize(deactivated, op, 1000, allowReadonly).allowed);
        KMIP_CHECK(arbiter.authorize(deactivated, op, 4999, allowReadonly).allowed);
        expectDeny(arbiter.authorize(deactivated, op, 999, allowReadonly),
                   DenyReason::BeforeProcessStart);
    }

    // Other non-active states are rejected even with the policy flag.
    for (KeyState state : {KeyState::PreActive, KeyState::Compromised,
                           KeyState::Destroyed, KeyState::DestroyedCompromised}) {
        KeyRecord key = timelineKey(state);
        expectDeny(arbiter.authorize(key, UsageFlag::Decrypt, 2000, allowReadonly),
                   DenyReason::StateRejectsProcessing);
    }
}

KMIP_TEST(policy, mask_enforcement_and_unknown_operations) {
    const UsageArbiter arbiter;
    KeyRecord signOnly = timelineKey(KeyState::Active);
    signOnly.usageMask = static_cast<UsageMask>(UsageFlag::Sign); // 0x01

    KMIP_CHECK(arbiter.authorize(signOnly, UsageFlag::Sign, 2000).allowed);
    expectDeny(arbiter.authorize(signOnly, UsageFlag::Verify, 2000),
               DenyReason::UsageNotInMask);
    expectDeny(arbiter.authorize(signOnly, UsageFlag::Encrypt, 2000),
               DenyReason::UsageNotInMask);
    expectDeny(arbiter.authorize(signOnly, UsageFlag::Decrypt, 2000),
               DenyReason::UsageNotInMask);

    expectDeny(arbiter.authorize(signOnly, UsageFlag::None, 2000),
               DenyReason::UnknownOperation);
    expectDeny(arbiter.authorize(signOnly, static_cast<UsageFlag>(1u << 8), 2000),
               DenyReason::UnknownOperation);

    // authorizeOrThrow translates deny into AuthorizationError.
    try {
        arbiter.authorizeOrThrow(signOnly, UsageFlag::Encrypt, 2000);
        KMIP_CHECK(false);
    } catch (const AuthorizationError& error) {
        KMIP_CHECK_EQ(static_cast<int>(error.reason),
                      static_cast<int>(DenyReason::UsageNotInMask));
    }
    arbiter.authorizeOrThrow(signOnly, UsageFlag::Sign, 2000); // no throw
}

KMIP_TEST(policy, mask_classification_tables) {
    KMIP_CHECK_EQ(static_cast<uint32_t>(kUsageProtectionMask), 0xD5u);
    KMIP_CHECK_EQ(static_cast<uint32_t>(kUsageProcessingMask), 0x2Au);
    KMIP_CHECK_EQ(kUsageProtectionMask | kUsageProcessingMask, kUsageMaskAll);

    KMIP_CHECK(usageClass(UsageFlag::Sign) == UsageClass::Protection);
    KMIP_CHECK(usageClass(UsageFlag::Encrypt) == UsageClass::Protection);
    KMIP_CHECK(usageClass(UsageFlag::Wrap) == UsageClass::Protection);
    KMIP_CHECK(usageClass(UsageFlag::Derive) == UsageClass::Protection);
    KMIP_CHECK(usageClass(UsageFlag::Mac) == UsageClass::Protection);
    KMIP_CHECK(usageClass(UsageFlag::Verify) == UsageClass::Processing);
    KMIP_CHECK(usageClass(UsageFlag::Decrypt) == UsageClass::Processing);
    KMIP_CHECK(usageClass(UsageFlag::Unwrap) == UsageClass::Processing);

    const std::vector<UsageFlag> all = usageFlagsInMask(kUsageMaskAll);
    KMIP_CHECK_EQ(all.size(), 8u);
    KMIP_CHECK(usageMaskToString(static_cast<UsageMask>(UsageFlag::Sign) |
                                static_cast<UsageMask>(UsageFlag::Encrypt))
                   .find("Sign") != std::string::npos);
}
