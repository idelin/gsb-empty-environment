#pragma once

#include "ble_smp/types.hpp"

namespace ble_smp {

struct P256PublicKey {
    Bytes32 x{};
    Bytes32 y{};
};

struct P256KeyPair {
    Bytes32 privateKey{};
    P256PublicKey publicKey{};
};

bool operator==(const P256PublicKey &left, const P256PublicKey &right);

class P256 {
public:
    static Status validatePublicKey(const P256PublicKey &publicKey);
    static bool isOnCurve(const Bytes32 &xWireLittleEndian, const Bytes32 &yWireLittleEndian);
    static Status deriveSharedSecret(const Bytes32 &privateKeyWireLittleEndian,
                                     const P256PublicKey &peerPublicKey,
                                     Bytes32 &sharedSecretWireLittleEndian);
    static Status generateKeyPair(const RandomSource &randomSource, P256KeyPair &keyPair);
    static Status publicKeyFromPrivate(const Bytes32 &privateKeyWireLittleEndian,
                                      P256PublicKey &publicKey);
};

} // namespace ble_smp
