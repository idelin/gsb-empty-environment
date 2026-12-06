#pragma once

#include "ptp_security/ptp_types.hpp"

#include <map>
#include <utility>
#include <vector>

namespace ptpsec {

enum class MacAlgorithm {
    HmacSha256_128,
    Aes128Gmac
};

const char* macAlgorithmName(MacAlgorithm algorithm);

struct KeyMaterial {
    std::uint32_t id = 0;
    ByteVector secret;
};

struct SecurityAssociation {
    std::uint8_t domain_number = 0;
    std::uint8_t spp = 0;
    MacAlgorithm algorithm = MacAlgorithm::HmacSha256_128;
    std::size_t icv_length = 16;
    std::vector<KeyMaterial> keys;
};

class KeyStore {
public:
    // Validates and stores an association keyed by the exact
    // (domainNumber, SPP) security namespace.
    bool addSecurityAssociation(SecurityAssociation association);

    const SecurityAssociation* findSecurityAssociation(std::uint8_t domain_number,
                                                        std::uint8_t spp) const;

    const KeyMaterial* findKey(const SecurityAssociation& association,
                               std::uint32_t key_id) const;

    bool removeSecurityAssociation(std::uint8_t domain_number, std::uint8_t spp);
    void clear();
    std::size_t size() const;

private:
    std::map<std::pair<std::uint8_t, std::uint8_t>, SecurityAssociation> associations_;
};

} // namespace ptpsec
