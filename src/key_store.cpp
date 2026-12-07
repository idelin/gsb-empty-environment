#include "knxsecure/key_store.hpp"

namespace knxsecure {

Error KeyStore::addToolKey(std::uint16_t deviceAddress, const Key& key) {
    toolKeys_[deviceAddress] = key;
    return Error::Ok;
}

Error KeyStore::addGroupKey(std::uint16_t groupAddress, std::uint8_t keySlot,
                            const Key& key) {
    groupKeys_[std::make_pair(groupAddress, keySlot)] = key;
    return Error::Ok;
}

Error KeyStore::addPeerKey(std::uint16_t peerAddress, std::uint8_t keySlot,
                           const Key& key) {
    peerKeys_[std::make_pair(peerAddress, keySlot)] = key;
    return Error::Ok;
}

const Key* KeyStore::toolKey(std::uint16_t deviceAddress) const {
    const auto it = toolKeys_.find(deviceAddress);
    return it == toolKeys_.end() ? nullptr : &it->second;
}

const Key* KeyStore::groupKey(std::uint16_t groupAddress, std::uint8_t keySlot) const {
    const auto it = groupKeys_.find(std::make_pair(groupAddress, keySlot));
    return it == groupKeys_.end() ? nullptr : &it->second;
}

const Key* KeyStore::peerKey(std::uint16_t peerAddress, std::uint8_t keySlot) const {
    const auto it = peerKeys_.find(std::make_pair(peerAddress, keySlot));
    return it == peerKeys_.end() ? nullptr : &it->second;
}

bool KeyStore::hasToolKey(std::uint16_t deviceAddress) const {
    return toolKeys_.find(deviceAddress) != toolKeys_.end();
}

bool KeyStore::hasGroupKey(std::uint16_t groupAddress, std::uint8_t keySlot) const {
    return groupKeys_.find(std::make_pair(groupAddress, keySlot)) != groupKeys_.end();
}

bool KeyStore::hasPeerKey(std::uint16_t peerAddress, std::uint8_t keySlot) const {
    return peerKeys_.find(std::make_pair(peerAddress, keySlot)) != peerKeys_.end();
}

}  // namespace knxsecure
