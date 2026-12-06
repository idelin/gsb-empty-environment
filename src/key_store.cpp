#include "ptp_security/key_store.hpp"

namespace ptpsec {

const char* macAlgorithmName(MacAlgorithm algorithm) {
    switch (algorithm) {
        case MacAlgorithm::HmacSha256_128:
            return "HMAC-SHA256-128";
        case MacAlgorithm::Aes128Gmac:
            return "AES-128-GMAC";
    }
    return "Unknown";
}

bool KeyStore::addSecurityAssociation(SecurityAssociation association) {
    if (association.icv_length == 0) {
        return false;
    }
    if (association.algorithm == MacAlgorithm::HmacSha256_128 &&
        association.icv_length > 32) {
        return false;
    }
    if (association.algorithm == MacAlgorithm::Aes128Gmac) {
        if (association.icv_length < 4 || association.icv_length > 16) {
            return false;
        }
        for (const KeyMaterial& key : association.keys) {
            if (key.secret.size() != 16) {
                return false;
            }
        }
    }

    associations_[{association.domain_number, association.spp}] = std::move(association);
    return true;
}

const SecurityAssociation* KeyStore::findSecurityAssociation(std::uint8_t domain_number,
                                                              std::uint8_t spp) const {
    auto found = associations_.find({domain_number, spp});
    return found == associations_.end() ? nullptr : &found->second;
}

const KeyMaterial* KeyStore::findKey(const SecurityAssociation& association,
                                    std::uint32_t key_id) const {
    for (const KeyMaterial& key : association.keys) {
        if (key.id == key_id) {
            return &key;
        }
    }
    return nullptr;
}

bool KeyStore::removeSecurityAssociation(std::uint8_t domain_number, std::uint8_t spp) {
    return associations_.erase({domain_number, spp}) > 0;
}

void KeyStore::clear() {
    associations_.clear();
}

std::size_t KeyStore::size() const {
    return associations_.size();
}

} // namespace ptpsec
