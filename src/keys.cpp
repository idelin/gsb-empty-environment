#include "seos/keys.hpp"

#include "seos/aes.hpp"

#include <stdexcept>

namespace seos {

CardKeys deriveCardKeys(const Bytes& masterKey,
                        const Bytes& adfOid,
                        const Bytes& diversifier) {
    if (masterKey.size() != kMasterKeySize) {
        throw std::invalid_argument("master key must be exactly 16 bytes (AES-128)");
    }
    if (diversifier.size() != kDiversifierSize) {
        throw std::invalid_argument("diversifier must be exactly 8 bytes");
    }
    if (adfOid.empty() || adfOid.size() > kAdfOidMaxSize) {
        throw std::invalid_argument("ADF OID must be 1..64 bytes");
    }

    const Aes128 masterAes(masterKey);
    const Bytes encInput =
        concatBytes({Bytes(1, 0x45), adfOid, diversifier});  // 'E' 域分离
    const Bytes macInput =
        concatBytes({Bytes(1, 0x4D), adfOid, diversifier});  // 'M' 域分离

    CardKeys keys;
    keys.kEnc = aesCmac(masterAes, encInput);
    keys.kMac = aesCmac(masterAes, macInput);
    return keys;
}

}  // namespace seos
