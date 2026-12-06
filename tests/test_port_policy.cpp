#include "test_framework.hpp"

#include <utility>
#include <vector>

#include "gpon/port_policy.hpp"

using namespace gponsec;

GPON_TEST(port_policy_authorizes_and_classifies) {
    GemPortPolicy policy;
    policy.authorize(0x010, PortSecurity::Encrypted);
    policy.authorize(0x020, PortSecurity::Plain);
    policy.authorize(0x030, PortSecurity::Blocked);

    GPON_CHECK_TRUE(policy.checkIngress(0x010).ok());
    GPON_CHECK_TRUE(policy.checkIngress(0x020).ok());
    GPON_CHECK_FALSE(policy.checkIngress(0x030).ok());
    GPON_CHECK_EQ(policy.checkIngress(0x030).code, GponError::UnauthorizedPort);

    // Unprovisioned port injection is rejected.
    const Status unknown = policy.checkIngress(0x999);
    GPON_CHECK_FALSE(unknown.ok());
    GPON_CHECK_EQ(unknown.code, GponError::UnauthorizedPort);
    GPON_CHECK_FALSE(policy.isAuthorized(0x999));
    GPON_CHECK_EQ(policy.securityOf(0x999), PortSecurity::Blocked);

    GPON_CHECK_EQ(policy.securityOf(0x010), PortSecurity::Encrypted);
    GPON_CHECK_EQ(policy.securityOf(0x020), PortSecurity::Plain);

    const std::vector<uint16_t> encrypted = policy.encryptedPorts();
    GPON_CHECK_EQ(encrypted.size(), 1u);
    GPON_CHECK_EQ(encrypted[0], 0x010u);

    const std::vector<uint16_t> authorized = policy.authorizedPorts();
    GPON_CHECK_EQ(authorized.size(), 2u);
}

GPON_TEST(port_policy_encrypted_port_id_updates_rules) {
    GemPortPolicy policy;
    policy.authorize(0x100, PortSecurity::Plain);

    std::vector<std::pair<uint16_t, bool>> updates = {
        {0x100, true}, {0x101, true}, {0x102, false}};
    policy.applyEncryptedPortList(updates);

    GPON_CHECK_EQ(policy.securityOf(0x100), PortSecurity::Encrypted);
    GPON_CHECK_EQ(policy.securityOf(0x101), PortSecurity::Encrypted);
    GPON_CHECK_EQ(policy.securityOf(0x102), PortSecurity::Plain);
    GPON_CHECK_TRUE(policy.checkIngress(0x102).ok());

    policy.revoke(0x101);
    GPON_CHECK_FALSE(policy.isKnown(0x101));
    GPON_CHECK_EQ(policy.checkIngress(0x101).code, GponError::UnauthorizedPort);
}
