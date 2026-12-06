#include "av2/derivation.hpp"

#include "av2/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace av2 {
namespace {

Bytes makeDomainSalt(const char* domain,
                     const std::uint8_t* extra,
                     std::size_t extraSize) {
    const std::size_t domainSize = std::strlen(domain);
    Bytes salt;
    salt.reserve(domainSize + extraSize);
    salt.insert(salt.end(), domain, domain + domainSize);
    if (extraSize != 0) {
        salt.insert(salt.end(), extra, extra + extraSize);
    }
    return salt;
}

}  // namespace

Key128 deriveNmk(const std::string& passphrase,
                 const Bytes& networkSalt,
                 std::uint32_t iterations) {
    Bytes password = toBytes(passphrase);
    Bytes salt = makeDomainSalt("HPAV2-NMK-v1", networkSalt.data(),
                                networkSalt.size());
    std::vector<std::uint8_t> derived =
        pbkdf2HmacSha256(password.data(), password.size(), salt.data(),
                         salt.size(), iterations, 16);
    Key128 nmk{};
    if (derived.size() == nmk.size()) {
        std::memcpy(nmk.data(), derived.data(), nmk.size());
    }
    if (!derived.empty()) {
        secureZero(derived.data(), derived.size());
    }
    secureZero(password.data(), password.size());
    secureZero(salt.data(), salt.size());
    return nmk;
}

Nid deriveNidFromNmk(const Key128& nmk, std::uint32_t iterations) {
    Bytes salt = makeDomainSalt("HPAV2-NID-v1", nullptr, 0);
    std::vector<std::uint8_t> derived =
        pbkdf2HmacSha256(nmk.data(), nmk.size(), salt.data(), salt.size(),
                         iterations, 7);
    Nid nid{};
    if (derived.size() == nid.size()) {
        std::memcpy(nid.data(), derived.data(), nid.size());
        nid = maskNid(nid);
    }
    if (!derived.empty()) {
        secureZero(derived.data(), derived.size());
    }
    return nid;
}

Key128 deriveNek(const Key128& nmk,
                 const Nid& nid,
                 std::uint8_t eks,
                 std::uint32_t iterations) {
    Bytes salt = makeDomainSalt("HPAV2-NEK-v1", nid.data(), nid.size());
    salt.push_back(eks & 0x0FU);
    std::vector<std::uint8_t> derived =
        pbkdf2HmacSha256(nmk.data(), nmk.size(), salt.data(), salt.size(),
                         iterations, 16);
    Key128 nek{};
    if (derived.size() == nek.size()) {
        std::memcpy(nek.data(), derived.data(), nek.size());
    }
    if (!derived.empty()) {
        secureZero(derived.data(), derived.size());
    }
    secureZero(salt.data(), salt.size());
    return nek;
}

NetworkMaterial deriveNetworkMaterial(const std::string& passphrase,
                                      const Bytes& networkSalt,
                                      std::uint32_t iterations) {
    NetworkMaterial material;
    material.nmk = deriveNmk(passphrase, networkSalt, iterations);
    material.nid = deriveNidFromNmk(material.nmk);
    return material;
}

}  // namespace av2
