// Scenario 5: after successful unwrap and cEMI decode, the firewall checks
// the sender identity (wrapper Serial Number and cEMI source physical
// address) against the injected group-key table and ACL mapping. A
// compromised ordinary lighting gateway holding valid cryptographic material
// must NOT be able to inject write commands into the fire-linkage group in
// another zone; the authorized fire controller still can.

#include "knx_firewall/knx_firewall.hpp"
#include "support/frame_builder.hpp"
#include "support/test_framework.hpp"

#include <array>
#include <cstdint>

using namespace knxtest;
using knxfw::Byte;

namespace {

knxfw::SecurityPolicy buildZonePolicy() {
    knxfw::SecurityPolicy policy;

    knxfw::GroupKeyRecord lightingKey;
    lightingKey.groupAddress = kLightingGroupA;
    lightingKey.key = kTestSessionKey;
    lightingKey.requiredLevel = knxfw::SecurityLevel::Encrypted;
    lightingKey.label = "lighting area 1 group key";
    policy.addGroupKey(lightingKey);

    knxfw::GroupKeyRecord fireKey;
    fireKey.groupAddress = kFireGroup;
    fireKey.key = Aes128Key{{0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
                             0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F}};
    fireKey.requiredLevel = knxfw::SecurityLevel::Encrypted;
    fireKey.label = "fire linkage area 3 group key";
    policy.addGroupKey(fireKey);

    knxfw::AclRule lightingRule;
    lightingRule.serial =
        knxfw::serialNumberValue(kLightingGatewaySerial);  // 0x001122334455
    lightingRule.sourceAddress = kLightingGatewayAddress;  // 1.1.1
    lightingRule.groupAddress = 0x0800;                    // main group 1
    lightingRule.groupMask = 0xF800;                       // area/zone prefix
    lightingRule.allowWrite = true;
    lightingRule.minSecurityLevel = knxfw::SecurityLevel::Encrypted;
    lightingRule.zoneName = "lighting zone 1/∗/∗";
    policy.addAclRule(lightingRule);

    knxfw::AclRule fireRule;
    fireRule.serial = knxfw::serialNumberValue(kFireControllerSerial);
    fireRule.sourceAddress = kFireControllerAddress;  // 2.1.1
    fireRule.groupAddress = 0x1800;                   // main group 3
    fireRule.groupMask = 0xF800;
    fireRule.allowWrite = true;
    fireRule.minSecurityLevel = knxfw::SecurityLevel::Encrypted;
    fireRule.zoneName = "fire linkage zone 3/∗/∗";
    policy.addAclRule(fireRule);

    return policy;
}

knxfw::ByteVector securedFrame(
    std::uint16_t sourceAddress, std::uint16_t destinationGroup,
    const std::array<Byte, 6>& serial, std::uint64_t sequence) {
    CemiSpec cemi;
    cemi.sourceAddress = sourceAddress;
    cemi.destinationAddress = destinationGroup;
    return buildSecuredCemi(cemi, sequence, 0x0001, serial,
                            static_cast<std::uint16_t>(sequence & 0xFFFFu),
                            kTestSessionKey);
}

}  // namespace

KNX_TEST(SCENARIO_5_cross_group_unauthorized_injection_blocked) {
    knxfw::KnxFirewall firewall(makeCcmCallback(kTestSessionKey),
                                buildZonePolicy(), 16);

    // Positive baseline: lighting gateway writes its own lighting group.
    const knxfw::ByteVector lightingFrame =
        securedFrame(kLightingGatewayAddress, kLightingGroupA,
                     kLightingGatewaySerial, 8001);
    const knxfw::InspectionReport lightingReport =
        firewall.inspect(knxfw::ByteView(lightingFrame));
    CHECK(lightingReport.ok());
    CHECK(lightingReport.policyEvaluated);
    CHECK(lightingReport.decision.allowed);
    CHECK(lightingReport.decision.matchedRule != nullptr);

    // Same gateway may write another subgroup inside its authorized zone.
    const knxfw::ByteVector lightingFrameB =
        securedFrame(kLightingGatewayAddress, kLightingGroupB,
                     kLightingGatewaySerial, 8002);
    CHECK(firewall.inspect(knxfw::ByteView(lightingFrameB)).ok());

    // THE ATTACK: compromised lighting gateway sends a validly encrypted,
    // fresh cEMI GroupValueWrite to the fire linkage group in zone 3.
    const knxfw::ByteVector attackFrame =
        securedFrame(kLightingGatewayAddress, kFireGroup,
                     kLightingGatewaySerial, 8003);
    const knxfw::InspectionReport attackReport =
        firewall.inspect(knxfw::ByteView(attackFrame));

    CHECK(!attackReport.ok());
    CHECK_EQ(attackReport.error, knxfw::ErrorCode::AclDenied);
    CHECK(attackReport.policyEvaluated);
    CHECK(!attackReport.decision.allowed);
    CHECK_EQ(attackReport.decision.reason, knxfw::ErrorCode::AclDenied);

    // The frame passed crypto/replay/cEMI and reached the policy stage:
    // this is exactly the "valid encrypted frame but unauthorized target"
    // case the firewall must catch after unsealing.
    CHECK_EQ(attackReport.cemi.destinationAddress, kFireGroup);
    CHECK_EQ(attackReport.cemi.sourceAddress, kLightingGatewayAddress);
    CHECK(attackReport.cemi.isGroupDestination());
    CHECK_EQ(attackReport.wrapper.fields.sequence, 8003ULL);
    CHECK(!attackReport.plaintext.empty());
    CHECK(attackReport.decision.detail.find("ACL") != std::string::npos ||
          attackReport.decision.detail.find("No ACL") != std::string::npos);

    // Authorized fire controller may write the fire group.
    const knxfw::ByteVector fireFrame =
        securedFrame(kFireControllerAddress, kFireGroup,
                     kFireControllerSerial, 8004);
    const knxfw::InspectionReport fireReport =
        firewall.inspect(knxfw::ByteView(fireFrame));
    CHECK(fireReport.ok());
    CHECK(fireReport.decision.allowed);
    CHECK(fireReport.decision.matchedGroupKey != nullptr);
    CHECK_EQ(fireReport.decision.matchedGroupKey->groupAddress, kFireGroup);

    // Unknown sender with no ACL entry is denied even for a benign group.
    const knxfw::ByteVector strangerFrame =
        securedFrame(0x9999, kLightingGroupA, serialFromU64(0x010203040506),
                     8005);
    const knxfw::InspectionReport strangerReport =
        firewall.inspect(knxfw::ByteView(strangerFrame));
    CHECK_EQ(strangerReport.error, knxfw::ErrorCode::AclDenied);
}

KNX_TEST(test_acl_security_level_and_write_rights) {
    knxfw::SecurityPolicy policy;

    knxfw::AclRule rule;
    rule.sourceAddress = 0x1234;
    rule.groupAddress = 0x2000;
    rule.groupMask = 0xFFFF;
    rule.allowWrite = true;
    rule.minSecurityLevel = knxfw::SecurityLevel::Authenticated;
    rule.zoneName = "unit-test zone";
    policy.addAclRule(rule);

    // Below the required level is rejected.
    knxfw::PolicyDecision none = policy.authorize(
        0, 0x1234, 0x2000, knxfw::SecurityLevel::None, true);
    CHECK(!none.allowed);
    CHECK_EQ(none.reason, knxfw::ErrorCode::SecurityLevelInsufficient);

    // Authenticated satisfies the rule minimum.
    knxfw::PolicyDecision auth = policy.authorize(
        0, 0x1234, 0x2000, knxfw::SecurityLevel::Authenticated, true);
    CHECK(auth.allowed);

    // A registered group key demanding Encrypted raises the effective level.
    knxfw::GroupKeyRecord key;
    key.groupAddress = 0x2000;
    key.requiredLevel = knxfw::SecurityLevel::Encrypted;
    policy.addGroupKey(key);

    knxfw::PolicyDecision authTooWeak = policy.authorize(
        0, 0x1234, 0x2000, knxfw::SecurityLevel::Authenticated, true);
    CHECK(!authTooWeak.allowed);
    CHECK_EQ(authTooWeak.reason,
             knxfw::ErrorCode::SecurityLevelInsufficient);

    knxfw::PolicyDecision encrypted = policy.authorize(
        0, 0x1234, 0x2000, knxfw::SecurityLevel::Encrypted, true);
    CHECK(encrypted.allowed);

    // Read-only style access (writeRequest=false) is allowed by a write rule.
    CHECK(policy.authorize(0, 0x1234, 0x2000,
                            knxfw::SecurityLevel::Encrypted, false)
              .allowed);

    // Explicit read-only ACL rule blocks write requests.
    knxfw::SecurityPolicy readOnlyPolicy;
    knxfw::AclRule readOnly;
    readOnly.sourceAddress = 0x4321;
    readOnly.groupAddress = 0x3000;
    readOnly.allowWrite = false;
    readOnly.minSecurityLevel = knxfw::SecurityLevel::None;
    readOnlyPolicy.addAclRule(readOnly);
    knxfw::PolicyDecision writeDenied = readOnlyPolicy.authorize(
        0, 0x4321, 0x3000, knxfw::SecurityLevel::Encrypted, true);
    CHECK(!writeDenied.allowed);
    CHECK_EQ(writeDenied.reason, knxfw::ErrorCode::AclDenied);
    CHECK(readOnlyPolicy
              .authorize(0, 0x4321, 0x3000, knxfw::SecurityLevel::None, false)
              .allowed);

    // Serial-number binding works independently of the physical address.
    knxfw::SecurityPolicy serialPolicy;
    knxfw::AclRule serialRule;
    serialRule.serial = 0x001122334455ULL;
    serialRule.groupAddress = 0x4000;
    serialRule.minSecurityLevel = knxfw::SecurityLevel::None;
    serialPolicy.addAclRule(serialRule);
    CHECK(serialPolicy
              .authorize(0x001122334455ULL, 0xFFFF, 0x4000,
                          knxfw::SecurityLevel::None, true)
              .allowed);
    CHECK_EQ(serialPolicy
                 .authorize(0xDEADBEEFCAFEULL, 0xFFFF, 0x4000,
                            knxfw::SecurityLevel::None, true)
                 .reason,
             knxfw::ErrorCode::AclDenied);
}
