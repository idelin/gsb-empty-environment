#include "isa100/keys.hpp"

namespace isa100 {

const char* key_role_name(KeyRole role) {
    switch (role) {
        case KeyRole::Join:
            return "JoinKey";
        case KeyRole::Master:
            return "MasterKey";
        case KeyRole::Session:
            return "SessionKey";
    }
    return "Unknown";
}

KeyRole required_key_role(FrameClass frame_class) {
    switch (frame_class) {
        case FrameClass::JoinRequest:
        case FrameClass::JoinResponse:
            return KeyRole::Join;
        case FrameClass::KeyManagement:
            return KeyRole::Master;
        case FrameClass::SessionData:
        case FrameClass::ControlCommand:
        case FrameClass::GenericData:
            return KeyRole::Session;
    }
    return KeyRole::Session;
}

KeyCredential KeyCredential::join_key(std::uint8_t index,
                                      const std::array<Byte, kAes128KeyBytes>& key,
                                      std::string label) {
    KeyCredential credential;
    credential.key = key;
    credential.role = KeyRole::Join;
    credential.key_index = index;
    credential.label = std::move(label);
    return credential;
}

KeyCredential KeyCredential::master_key(std::uint8_t index,
                                        const std::array<Byte, kAes128KeyBytes>& key,
                                        std::string label) {
    KeyCredential credential;
    credential.key = key;
    credential.role = KeyRole::Master;
    credential.key_index = index;
    credential.label = std::move(label);
    return credential;
}

KeyCredential KeyCredential::session_key(std::uint8_t index,
                                        const std::array<Byte, kAes128KeyBytes>& key,
                                        std::string label) {
    KeyCredential credential;
    credential.key = key;
    credential.role = KeyRole::Session;
    credential.key_index = index;
    credential.label = std::move(label);
    return credential;
}

namespace {

bool same_key_source(const Bytes& stored, ByteSpan requested) {
    if (stored.size() != requested.size()) {
        return false;
    }
    for (std::size_t i = 0; i < stored.size(); ++i) {
        if (stored[i] != requested[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

void KeyStore::add(KeyCredential credential) {
    keys_.push_back(std::move(credential));
}

void KeyStore::clear() {
    keys_.clear();
}

std::size_t KeyStore::size() const {
    return keys_.size();
}

const KeyCredential* KeyStore::find(KeyRole role, std::uint8_t key_index,
                                    ByteSpan key_source) const {
    for (const KeyCredential& credential : keys_) {
        if (credential.role == role && credential.key_index == key_index &&
            same_key_source(credential.key_source, key_source)) {
            return &credential;
        }
    }
    return nullptr;
}

const KeyCredential* KeyStore::find_by_id(std::uint8_t key_index, ByteSpan key_source) const {
    for (const KeyCredential& credential : keys_) {
        if (credential.key_index == key_index &&
            same_key_source(credential.key_source, key_source)) {
            return &credential;
        }
    }
    return nullptr;
}

} // namespace isa100
