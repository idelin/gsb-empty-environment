// Authorization policy for decrypted cEMI frames: injected group-key table
// plus an ACL mapping sender identity (device serial and/or cEMI source
// physical address) to target group addresses with write rights and a
// required data-security level.

#pragma once

#include "knx_firewall/common.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace knxfw {

// Data-security level attained by a verified frame. The Secure Wrapper path
// is AES-128-CCM (encryption + 128-bit MIC), so a successfully unwrapped frame
// attains SecurityLevel::Encrypted. The ordering lets ACL rules express a
// minimum required level.
enum class SecurityLevel : int {
    None = 0,          // plaintext / no security
    Authenticated = 1, // integrity + origin authentication (MIC verified)
    Encrypted = 2      // authenticated encryption (AES-CCM)
};

const char* securityLevelToString(SecurityLevel level);

// A registered KNX group key for a group address. The key material is
// injected by the deployment (the firewall keyring); the library stores it
// as policy metadata and uses the record to raise the minimum security
// level required to operate the group. Cryptographic use of the outer session
// key remains entirely inside the injected CCM callback.
struct GroupKeyRecord {
    std::uint16_t groupAddress = 0;
    std::array<Byte, 16> key{};
    SecurityLevel requiredLevel = SecurityLevel::Encrypted;
    std::string label;
};

// One ACL rule. Matching is:
//   serial        : optional 48-bit device Serial Number (wrapper identity)
//   sourceAddress : optional cEMI source physical address (0x0000 semantics
//                   are still matched literally; use nullopt for "any")
//   groupAddress/groupMask : (destination & mask) == (groupAddress & mask)
//                            mask 0xFFFF = exact group; 0xF800 = main/area zone
// Rules are selected by best specificity; the first/most specific match
// decides.
struct AclRule {
    std::optional<std::uint64_t> serial;
    std::optional<std::uint16_t> sourceAddress;
    std::uint16_t groupAddress = 0;
    std::uint16_t groupMask = 0xFFFFu;
    bool allowWrite = true;
    SecurityLevel minSecurityLevel = SecurityLevel::Authenticated;
    std::string zoneName;
};

struct PolicyDecision {
    bool allowed = false;
    ErrorCode reason = ErrorCode::Ok;  // set when allowed == false
    const AclRule* matchedRule = nullptr;
    const GroupKeyRecord* matchedGroupKey = nullptr;
    std::string detail;
};

class SecurityPolicy {
public:
    void addGroupKey(GroupKeyRecord record);
    void addAclRule(AclRule rule);

    const std::vector<GroupKeyRecord>& groupKeys() const;
    const std::vector<AclRule>& aclRules() const;

    const GroupKeyRecord* findGroupKey(std::uint16_t groupAddress) const;

    // Evaluate a decrypted, cryptographically verified frame.
    //   serial        : wrapper 48-bit Serial Number
    //   sourceAddress : cEMI source physical address
    //   destGroup     : cEMI destination 16-bit group address
    //   frameLevel    : security level attained by the wrapper/cEMI path
    //   writeRequest  : true for L_Data.req style group write/command frames
    PolicyDecision authorize(std::uint64_t serial,
                             std::uint16_t sourceAddress,
                             std::uint16_t destGroup,
                             SecurityLevel frameLevel,
                             bool writeRequest) const;

private:
    std::vector<GroupKeyRecord> groupKeys_;
    std::vector<AclRule> aclRules_;
};

}  // namespace knxfw
