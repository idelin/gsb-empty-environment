#include "gpon/port_policy.hpp"

namespace gponsec {

void GemPortPolicy::authorize(uint16_t portId, PortSecurity security) {
    rules_[static_cast<uint16_t>(portId & 0x0FFF)] = security;
}

void GemPortPolicy::setSecurity(uint16_t portId, PortSecurity security) {
    const uint16_t masked = static_cast<uint16_t>(portId & 0x0FFF);
    if (rules_.find(masked) == rules_.end()) {
        rules_.emplace(masked, security);
    } else {
        rules_[masked] = security;
    }
}

void GemPortPolicy::revoke(uint16_t portId) {
    rules_.erase(static_cast<uint16_t>(portId & 0x0FFF));
}

void GemPortPolicy::clear() {
    rules_.clear();
}

bool GemPortPolicy::isKnown(uint16_t portId) const {
    return rules_.find(static_cast<uint16_t>(portId & 0x0FFF)) != rules_.end();
}

bool GemPortPolicy::isAuthorized(uint16_t portId) const {
    const auto it = rules_.find(static_cast<uint16_t>(portId & 0x0FFF));
    return it != rules_.end() && it->second != PortSecurity::Blocked;
}

PortSecurity GemPortPolicy::securityOf(uint16_t portId) const {
    const auto it = rules_.find(static_cast<uint16_t>(portId & 0x0FFF));
    if (it == rules_.end()) {
        return PortSecurity::Blocked;
    }
    return it->second;
}

Status GemPortPolicy::checkIngress(uint16_t portId) const {
    const uint16_t masked = static_cast<uint16_t>(portId & 0x0FFF);
    const auto it = rules_.find(masked);
    if (it == rules_.end()) {
        return Status::failure(GponError::UnauthorizedPort,
                               "GEM Port-ID " + std::to_string(masked) +
                                   " is not provisioned");
    }
    if (it->second == PortSecurity::Blocked) {
        return Status::failure(GponError::UnauthorizedPort,
                               "GEM Port-ID " + std::to_string(masked) +
                                   " is blocked by policy");
    }
    return Status::success();
}

void GemPortPolicy::applyEncryptedPortList(
        const std::vector<std::pair<uint16_t, bool>>& ports) {
    for (const auto& entry : ports) {
        setSecurity(entry.first,
                   entry.second ? PortSecurity::Encrypted : PortSecurity::Plain);
    }
}

std::vector<uint16_t> GemPortPolicy::authorizedPorts() const {
    std::vector<uint16_t> result;
    result.reserve(rules_.size());
    for (const auto& entry : rules_) {
        if (entry.second != PortSecurity::Blocked) {
            result.push_back(entry.first);
        }
    }
    return result;
}

std::vector<uint16_t> GemPortPolicy::encryptedPorts() const {
    std::vector<uint16_t> result;
    for (const auto& entry : rules_) {
        if (entry.second == PortSecurity::Encrypted) {
            result.push_back(entry.first);
        }
    }
    return result;
}

} // namespace gponsec
