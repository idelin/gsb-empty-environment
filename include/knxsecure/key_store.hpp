#pragma once

#include <cstdint>
#include <map>
#include <utility>

#include "knxsecure/errors.hpp"
#include "knxsecure/types.hpp"

namespace knxsecure {

/// Key table used by a secure endpoint.
///
/// - Tool keys are addressed by the device whose tool key is used.
/// - Group keys are addressed by the exact destination group and key slot.
/// - Peer keys are addressed by the peer individual address and key slot.
///
/// Key selection is always address-bound.  A MAC made for group 1/2/3 can
/// therefore never validate for group 1/2/4, even if the same key material is
/// mistakenly installed under both groups, because the destination address is
/// part of B0/Ctr0.
class KeyStore {
public:
    Error addToolKey(std::uint16_t deviceAddress, const Key& key);
    Error addGroupKey(std::uint16_t groupAddress, std::uint8_t keySlot, const Key& key);
    Error addPeerKey(std::uint16_t peerAddress, std::uint8_t keySlot, const Key& key);

    const Key* toolKey(std::uint16_t deviceAddress) const;
    const Key* groupKey(std::uint16_t groupAddress, std::uint8_t keySlot) const;
    const Key* peerKey(std::uint16_t peerAddress, std::uint8_t keySlot) const;

    bool hasToolKey(std::uint16_t deviceAddress) const;
    bool hasGroupKey(std::uint16_t groupAddress, std::uint8_t keySlot) const;
    bool hasPeerKey(std::uint16_t peerAddress, std::uint8_t keySlot) const;

private:
    std::map<std::uint16_t, Key> toolKeys_;
    std::map<std::pair<std::uint16_t, std::uint8_t>, Key> groupKeys_;
    std::map<std::pair<std::uint16_t, std::uint8_t>, Key> peerKeys_;
};

}  // namespace knxsecure
