#include "mpgre/authority.hpp"

#include "mpgre/byteio.hpp"

namespace mpgre {

bool Authority::addTenant(std::uint32_t vrfId, std::string name) {
    if (tenants_.find(vrfId) != tenants_.end()) {
        return false;
    }
    Tenant tenant;
    tenant.vrfId = vrfId;
    tenant.name = std::move(name);
    tenants_.emplace(vrfId, std::move(tenant));
    return true;
}

bool Authority::addVpnLabel(std::uint32_t vrfId, std::uint32_t label) {
    const auto tenant = tenants_.find(vrfId);
    if (tenant == tenants_.end()) {
        return false;
    }
    if (label > kMplsLabelMask || label <= kMplsReservedLabelMax) {
        return false;
    }
    const auto owner = labelOwners_.find(label);
    if (owner != labelOwners_.end()) {
        return owner->second == vrfId;
    }
    tenant->second.vpnLabels.push_back(label);
    labelOwners_.emplace(label, vrfId);
    return true;
}

bool Authority::addSourcePrefixV4(std::uint32_t vrfId, const std::string& cidr) {
    const auto tenant = tenants_.find(vrfId);
    if (tenant == tenants_.end()) {
        return false;
    }
    Ipv4Prefix prefix;
    if (!parseIpv4Prefix(cidr, prefix)) {
        return false;
    }
    tenant->second.sourcePrefixesV4.push_back(prefix);
    return true;
}

bool Authority::addSourcePrefixV6(std::uint32_t vrfId, const std::string& cidr) {
    const auto tenant = tenants_.find(vrfId);
    if (tenant == tenants_.end()) {
        return false;
    }
    Ipv6Prefix prefix;
    if (!parseIpv6Prefix(cidr, prefix)) {
        return false;
    }
    tenant->second.sourcePrefixesV6.push_back(prefix);
    return true;
}

bool Authority::addTunnel(std::uint32_t outerSourceIp, std::uint32_t greKey,
                          std::uint32_t vrfId, bool trustedPeer) {
    if (tenants_.find(vrfId) == tenants_.end()) {
        return false;
    }
    const std::uint64_t key = tunnelMapKey(outerSourceIp, greKey);
    if (tunnels_.find(key) != tunnels_.end()) {
        return false;
    }
    TunnelBinding binding;
    binding.outerSourceIp = outerSourceIp;
    binding.greKey = greKey;
    binding.vrfId = vrfId;
    binding.trustedPeer = trustedPeer;
    tunnels_.emplace(key, binding);
    return true;
}

bool Authority::addTunnelByAddress(const std::string& sourceIpText,
                                   std::uint32_t greKey, std::uint32_t vrfId,
                                   bool trustedPeer) {
    std::uint32_t sourceIp = 0;
    if (!parseIpv4Address(sourceIpText, sourceIp)) {
        return false;
    }
    return addTunnel(sourceIp, greKey, vrfId, trustedPeer);
}

const Tenant* Authority::findTenant(std::uint32_t vrfId) const {
    const auto iterator = tenants_.find(vrfId);
    return iterator == tenants_.end() ? nullptr : &iterator->second;
}

const TunnelBinding* Authority::findTunnel(std::uint32_t outerSourceIp,
                                           std::uint32_t greKey) const {
    const auto iterator = tunnels_.find(tunnelMapKey(outerSourceIp, greKey));
    return iterator == tunnels_.end() ? nullptr : &iterator->second;
}

std::uint32_t Authority::labelOwner(std::uint32_t label) const {
    const auto iterator = labelOwners_.find(label);
    return iterator == labelOwners_.end() ? kNoVrf : iterator->second;
}

bool Authority::sourceAllowed(std::uint32_t vrfId, std::uint8_t family,
                              const std::uint8_t* sourceBytes) const {
    const Tenant* tenant = findTenant(vrfId);
    if (tenant == nullptr || sourceBytes == nullptr) {
        return false;
    }
    if (family == 4U) {
        const std::uint32_t address = loadBe32(sourceBytes);
        for (const Ipv4Prefix& prefix : tenant->sourcePrefixesV4) {
            if (ipv4PrefixContains(prefix, address)) {
                return true;
            }
        }
        return false;
    }
    if (family == 6U) {
        std::array<std::uint8_t, 16> address{};
        for (std::size_t i = 0; i < address.size(); ++i) {
            address[i] = sourceBytes[i];
        }
        for (const Ipv6Prefix& prefix : tenant->sourcePrefixesV6) {
            if (ipv6PrefixContains(prefix, address)) {
                return true;
            }
        }
        return false;
    }
    return false;
}

std::size_t Authority::tenantCount() const {
    return tenants_.size();
}

std::size_t Authority::tunnelCount() const {
    return tunnels_.size();
}

} // namespace mpgre
