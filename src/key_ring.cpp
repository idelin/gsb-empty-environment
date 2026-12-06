#include "ripv2_auth/key_ring.hpp"

namespace ripauth {

void KeyRing::add_key(const std::string& interface_name, KeyRecord key) {
    const uint8_t key_id = key.key_id;
    keys_by_interface_[interface_name][key_id] = std::move(key);
}

const KeyRecord* KeyRing::find(const std::string& interface_name, uint8_t key_id) const {
    const auto interface_iterator = keys_by_interface_.find(interface_name);
    if (interface_iterator == keys_by_interface_.end()) {
        return nullptr;
    }
    const auto key_iterator = interface_iterator->second.find(key_id);
    if (key_iterator == interface_iterator->second.end()) {
        return nullptr;
    }
    return &key_iterator->second;
}

bool KeyRing::remove_key(const std::string& interface_name, uint8_t key_id) {
    const auto interface_iterator = keys_by_interface_.find(interface_name);
    if (interface_iterator == keys_by_interface_.end()) {
        return false;
    }
    return interface_iterator->second.erase(key_id) != 0;
}

void KeyRing::clear_interface(const std::string& interface_name) {
    keys_by_interface_.erase(interface_name);
}

size_t KeyRing::key_count() const {
    size_t count = 0;
    for (const auto& interface_entry : keys_by_interface_) {
        count += interface_entry.second.size();
    }
    return count;
}

size_t KeyRing::interface_count() const {
    return keys_by_interface_.size();
}

}  // namespace ripauth
