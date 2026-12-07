#include "dmrpsync/key_registry.hpp"

#include <utility>

namespace dmrpsync {

Status KeyRegistry::registerKey(uint16_t keyId, const uint8_t* key,
                               size_t length) {
    if (key == nullptr || length != AES256_KEY_BYTES) {
        return Status::failure(Error::BadKeyLength,
                               "AES-256 key must be exactly 32 bytes");
    }
    Bytes stored(key, key + length);
    keys_[keyId] = std::move(stored);
    return Status::success();
}

Status KeyRegistry::registerKey(uint16_t keyId, const Bytes& key) {
    return registerKey(keyId, key.empty() ? nullptr : key.data(), key.size());
}

bool KeyRegistry::has(uint16_t keyId) const {
    return keys_.find(keyId) != keys_.end();
}

size_t KeyRegistry::size() const {
    return keys_.size();
}

void KeyRegistry::clear() {
    keys_.clear();
}

const Bytes* KeyRegistry::find(uint16_t keyId) const {
    auto it = keys_.find(keyId);
    return (it == keys_.end()) ? nullptr : &it->second;
}

} // namespace dmrpsync
