#include "pana/auth.hpp"
#include "pana/sha256.hpp"

#include <algorithm>

namespace pana::auth {

const Avp* authAvp(const PanaMessage& message) {
    return message.findAvp(AVP_CODE_AUTH);
}

Bytes deriveAuthKey(const Bytes& msk, const Bytes& pacNonce, const Bytes& paaNonce,
                   std::uint32_t sessionId, std::uint32_t keyId) {
    if (msk.empty()) {
        fail(PanaError::CryptoFailure, "MSK is empty");
    }
    if (pacNonce.empty() || paaNonce.empty()) {
        fail(PanaError::MissingAvp, "both PaC and PAA nonces are required for key derivation");
    }

    Bytes seed;
    seed.reserve(pacNonce.size() + paaNonce.size() + 8);
    seed.insert(seed.end(), pacNonce.begin(), pacNonce.end());
    seed.insert(seed.end(), paaNonce.begin(), paaNonce.end());
    writeBe32(seed, sessionId);
    writeBe32(seed, keyId);

    return prfPlusHmacSha256(msk, seed, AUTH_MAC_LENGTH_SHA256);
}

Bytes canonicalAuthenticatedBytes(const PanaMessage& message) {
    PanaMessage canonical = message;

    // Drop every AUTH AVP, then append a zero-filled placeholder of the fixed
    // MAC length so that offsets/lengths match the final signed message.
    canonical.avps.erase(
        std::remove_if(canonical.avps.begin(), canonical.avps.end(),
                       [](const Avp& avp) { return avp.code == AVP_CODE_AUTH; }),
        canonical.avps.end());
    canonical.avps.push_back(
        Avp::octetValue(AVP_CODE_AUTH, Bytes(AUTH_MAC_LENGTH_SHA256, 0x00)));

    return canonical.encode();
}

Bytes computeMac(const PanaMessage& message, const Bytes& key) {
    const Bytes signedBytes = canonicalAuthenticatedBytes(message);
    return hmacSha256(key, signedBytes);
}

void attachAuth(PanaMessage& message, const Bytes& key) {
    if (key.size() != AUTH_MAC_LENGTH_SHA256) {
        fail(PanaError::CryptoFailure, "PANA_AUTH_KEY must be 32 bytes for HMAC-SHA-256");
    }
    const Bytes mac = computeMac(message, key);
    message.avps.erase(
        std::remove_if(message.avps.begin(), message.avps.end(),
                       [](const Avp& avp) { return avp.code == AVP_CODE_AUTH; }),
        message.avps.end());
    message.avps.push_back(Avp::octetValue(AVP_CODE_AUTH, mac));
}

bool verifyAuth(const PanaMessage& message, const Bytes& key) {
    const Avp* auth = authAvp(message);
    if (auth == nullptr) {
        return false;
    }
    if (auth->value.size() != AUTH_MAC_LENGTH_SHA256) {
        return false;
    }
    if (key.size() != AUTH_MAC_LENGTH_SHA256) {
        return false;
    }

    const Bytes expected = computeMac(message, key);
    return constantTimeEqual(expected, auth->value);
}

}  // namespace pana::auth
