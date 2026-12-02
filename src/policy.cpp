#include "knx_firewall/policy.hpp"

#include <cstdio>

namespace knxfw {

const char* securityLevelToString(SecurityLevel level) {
    switch (level) {
        case SecurityLevel::None: return "None";
        case SecurityLevel::Authenticated: return "Authenticated";
        case SecurityLevel::Encrypted: return "Encrypted";
    }
    return "Unknown";
}

void SecurityPolicy::addGroupKey(GroupKeyRecord record) {
    groupKeys_.push_back(std::move(record));
}

void SecurityPolicy::addAclRule(AclRule rule) {
    aclRules_.push_back(std::move(rule));
}

const std::vector<GroupKeyRecord>& SecurityPolicy::groupKeys() const {
    return groupKeys_;
}

const std::vector<AclRule>& SecurityPolicy::aclRules() const {
    return aclRules_;
}

const GroupKeyRecord* SecurityPolicy::findGroupKey(
    std::uint16_t groupAddress) const {
    for (const GroupKeyRecord& record : groupKeys_) {
        if (record.groupAddress == groupAddress) {
            return &record;
        }
    }
    return nullptr;
}

namespace {

std::size_t popcount16(std::uint16_t value) {
    std::size_t count = 0;
    while (value != 0) {
        count += static_cast<std::size_t>(value & 0x1u);
        value = static_cast<std::uint16_t>(value >> 1);
    }
    return count;
}

std::string toHex16(std::uint16_t value) {
    char buffer[7];
    std::snprintf(buffer, sizeof(buffer), "0x%04X",
                  static_cast<unsigned>(value));
    return std::string(buffer);
}

PolicyDecision deny(ErrorCode reason, std::string detail) {
    PolicyDecision decision;
    decision.allowed = false;
    decision.reason = reason;
    decision.detail = std::move(detail);
    return decision;
}

}  // namespace

PolicyDecision SecurityPolicy::authorize(
    std::uint64_t serial,
    std::uint16_t sourceAddress,
    std::uint16_t destGroup,
    SecurityLevel frameLevel,
    bool writeRequest) const {
    const AclRule* bestRule = nullptr;
    int bestSpecificity = -1;

    for (const AclRule& rule : aclRules_) {
        if (rule.serial.has_value() && *rule.serial != serial) {
            continue;
        }
        if (rule.sourceAddress.has_value() &&
            *rule.sourceAddress != sourceAddress) {
            continue;
        }
        if ((static_cast<std::uint32_t>(destGroup) & rule.groupMask) !=
            (static_cast<std::uint32_t>(rule.groupAddress) & rule.groupMask)) {
            continue;
        }

        // Specificity score: identity constraints beat address-mask breadth.
        int score = 0;
        if (rule.serial.has_value()) {
            score += 8;
        }
        if (rule.sourceAddress.has_value()) {
            score += 4;
        }
        score += static_cast<int>(popcount16(rule.groupMask));

        if (score > bestSpecificity) {
            bestSpecificity = score;
            bestRule = &rule;
        }
    }

    if (bestRule == nullptr) {
        return deny(ErrorCode::AclDenied,
                    "No ACL rule matches sender serial/physical address and "
                    "target group address " + toHex16(destGroup));
    }

    if (writeRequest && !bestRule->allowWrite) {
        PolicyDecision decision =
            deny(ErrorCode::AclDenied,
                 "Matched ACL rule '" + bestRule->zoneName +
                     "' grants no write permission to group 0x" +
                     toHex16(destGroup));
        decision.matchedRule = bestRule;
        return decision;
    }

    SecurityLevel requiredLevel = bestRule->minSecurityLevel;
    const GroupKeyRecord* groupKey = findGroupKey(destGroup);
    if (groupKey != nullptr &&
        static_cast<int>(groupKey->requiredLevel) >
            static_cast<int>(requiredLevel)) {
        requiredLevel = groupKey->requiredLevel;
    }

    if (static_cast<int>(frameLevel) < static_cast<int>(requiredLevel)) {
        PolicyDecision decision =
            deny(ErrorCode::SecurityLevelInsufficient,
                 "Frame security level " +
                     std::string(securityLevelToString(frameLevel)) +
                     " is below required " +
                     securityLevelToString(requiredLevel) +
                     " for group " + toHex16(destGroup));
        decision.matchedRule = bestRule;
        decision.matchedGroupKey = groupKey;
        return decision;
    }

    PolicyDecision decision;
    decision.allowed = true;
    decision.reason = ErrorCode::Ok;
    decision.matchedRule = bestRule;
    decision.matchedGroupKey = groupKey;
    decision.detail = "Authorized by ACL rule '" + bestRule->zoneName + "'";
    return decision;
}

}  // namespace knxfw
