#include "eigrpsec/keychain.hpp"

#include <algorithm>

namespace eigrpsec {

void KeyChain::addKey(Key key) {
    keys_.push_back(std::move(key));
}

const Key* KeyChain::find(uint32_t keyId) const {
    for (const Key& key : keys_) {
        if (key.id == keyId) {
            return &key;
        }
    }
    return nullptr;
}

const Key* KeyChain::findAcceptable(uint32_t keyId, uint64_t nowMs) const {
    for (const Key& key : keys_) {
        if (key.id == keyId && key.acceptsAt(nowMs)) {
            return &key;
        }
    }
    return nullptr;
}

} // namespace eigrpsec
