#pragma once

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "gpon/result.hpp"

namespace gponsec {

// Security disposition of a provisioned GEM port (12-bit Port-ID).
enum class PortSecurity : uint8_t {
    Plain = 0,    // authorized, payload carried unencrypted
    Encrypted = 1,// authorized, payload protected with AES-CTR
    Blocked = 2   // explicitly forbidden
};

inline const char* portSecurityName(PortSecurity security) {
    switch (security) {
        case PortSecurity::Plain: return "Plain";
        case PortSecurity::Encrypted: return "Encrypted";
        case PortSecurity::Blocked: return "Blocked";
    }
    return "Unknown";
}

// Provisioning/authorization table for GEM Port-IDs. Every GEM frame handed
// to the security engine must reference a port present in this table; frames
// from unprovisioned ports (injected onto the shared broadcast channel) are
// refused before any crypto operation. The Encrypted_Port_ID PLOAM message
// feeds the encrypted/plain disposition.
class GemPortPolicy {
public:
    GemPortPolicy() = default;

    // Provision (or re-provision) a port. Default disposition is encrypted.
    void authorize(uint16_t portId, PortSecurity security = PortSecurity::Encrypted);
    void setSecurity(uint16_t portId, PortSecurity security);
    void revoke(uint16_t portId);
    void clear();

    bool isKnown(uint16_t portId) const;
    bool isAuthorized(uint16_t portId) const;
    PortSecurity securityOf(uint16_t portId) const;

    // Returns Ok for a usable port; UnauthorizedPort for unknown/revoked/
    // blocked ports.
    Status checkIngress(uint16_t portId) const;

    // Apply the parsed content of an Encrypted_Port_ID PLOAM message:
    // each entry toggles the encrypted disposition of the listed port.
    void applyEncryptedPortList(const std::vector<std::pair<uint16_t, bool>>& ports);

    std::vector<uint16_t> authorizedPorts() const;
    std::vector<uint16_t> encryptedPorts() const;
    size_t size() const { return rules_.size(); }

private:
    std::map<uint16_t, PortSecurity> rules_;
};

} // namespace gponsec
