#pragma once

#include "matter_case/bytes.hpp"
#include "matter_case/error.hpp"

#include <functional>
#include <optional>
#include <vector>

namespace matter_case {

constexpr size_t kSha256DigestLength = 32;
constexpr size_t kP256PrivateKeyLength = 32;
constexpr size_t kP256UncompressedPublicKeyLength = 65;
constexpr size_t kAes128KeyLength = 16;
constexpr size_t kAesCcmTagLength = 16;
constexpr size_t kCaseRandomLength = 32;
constexpr size_t kDestinationIdLength = 32;
constexpr size_t kIpKLength = 16;

struct EcdhKeyPair {
    Bytes private_key;
    Bytes public_key;
};

// All cryptographic operations are injected. The library never links a
// third-party cryptography implementation. AEAD callbacks use the wire form
// ciphertext || 16-byte CCM tag.
struct CryptoCallbacks {
    std::function<bool(uint8_t* output, size_t length)> random_bytes;
    std::function<Bytes(ByteView data)> sha256;
    std::function<Bytes(ByteView key, const std::vector<ByteView>& parts)> hmac_sha256;
    std::function<Bytes(ByteView input_key_material, ByteView salt, ByteView info,
                        size_t output_length)>
        hkdf_sha256;
    std::function<Result<EcdhKeyPair>()> generate_p256_keypair;
    std::function<Bytes(ByteView private_key, ByteView peer_public_key)> ecdh_p256;
    std::function<Bytes(ByteView private_key, ByteView message)> ecdsa_p256_sha256_sign;
    std::function<bool(ByteView public_key, ByteView message, ByteView signature)>
        ecdsa_p256_sha256_verify;
    std::function<Bytes(ByteView key, ByteView nonce, ByteView additional_data,
                         ByteView plaintext)>
        aes_128_ccm_seal;
    std::function<std::optional<Bytes>(ByteView key, ByteView nonce,
                                       ByteView additional_data, ByteView sealed)>
        aes_128_ccm_open;
};

Status validateCryptoCallbacks(const CryptoCallbacks& crypto);

Result<Bytes> cryptoRandom(const CryptoCallbacks& crypto, size_t length);
Result<Bytes> cryptoSha256(const CryptoCallbacks& crypto, ByteView data);
Result<Bytes> cryptoHmacSha256(const CryptoCallbacks& crypto, ByteView key,
                               std::vector<ByteView> parts);
Result<Bytes> cryptoHkdfSha256(const CryptoCallbacks& crypto, ByteView ikm,
                               ByteView salt, ByteView info, size_t output_length);
Result<EcdhKeyPair> cryptoGenerateP256KeyPair(const CryptoCallbacks& crypto);
Result<Bytes> cryptoEcdh(const CryptoCallbacks& crypto, ByteView private_key,
                          ByteView peer_public_key);
Result<Bytes> cryptoEcdsaSign(const CryptoCallbacks& crypto, ByteView private_key,
                              ByteView message);
Status cryptoEcdsaVerify(const CryptoCallbacks& crypto, ByteView public_key,
                          ByteView message, ByteView signature);
Result<Bytes> cryptoAesCcmSeal(const CryptoCallbacks& crypto, ByteView key,
                               ByteView nonce, ByteView aad, ByteView plaintext);
Result<Bytes> cryptoAesCcmOpen(const CryptoCallbacks& crypto, ByteView key,
                               ByteView nonce, ByteView aad, ByteView sealed);

bool isUncompressedP256PublicKey(ByteView key);

}  // namespace matter_case
