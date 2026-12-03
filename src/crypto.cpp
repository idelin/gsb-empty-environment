#include "matter_case/crypto.hpp"

namespace matter_case {

Status validateCryptoCallbacks(const CryptoCallbacks& crypto) {
    if (!crypto.random_bytes || !crypto.sha256 || !crypto.hmac_sha256 ||
        !crypto.hkdf_sha256 || !crypto.generate_p256_keypair || !crypto.ecdh_p256 ||
        !crypto.ecdsa_p256_sha256_sign || !crypto.ecdsa_p256_sha256_verify ||
        !crypto.aes_128_ccm_seal || !crypto.aes_128_ccm_open) {
        return Status::failure(ErrorCode::CryptoCallbackMissing,
                               "all crypto callbacks must be provided");
    }
    return Status::success();
}

Result<Bytes> cryptoRandom(const CryptoCallbacks& crypto, size_t length) {
    if (!crypto.random_bytes) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (length == 0) return Bytes{};
    Bytes output(length);
    if (!crypto.random_bytes(output.data(), output.size()))
        return Result<Bytes>(ErrorCode::CryptoFailed, "random bytes callback failed");
    return output;
}

Result<Bytes> cryptoSha256(const CryptoCallbacks& crypto, ByteView data) {
    if (!crypto.sha256) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    Bytes digest = crypto.sha256(data);
    if (digest.size() != kSha256DigestLength)
        return Result<Bytes>(ErrorCode::HashFailed, "SHA-256 callback returned an invalid digest");
    return digest;
}

Result<Bytes> cryptoHmacSha256(const CryptoCallbacks& crypto, ByteView key,
                               std::vector<ByteView> parts) {
    if (!crypto.hmac_sha256) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    Bytes mac = crypto.hmac_sha256(key, parts);
    if (mac.size() != kSha256DigestLength)
        return Result<Bytes>(ErrorCode::HmacFailed, "HMAC-SHA256 callback returned an invalid MAC");
    return mac;
}

Result<Bytes> cryptoHkdfSha256(const CryptoCallbacks& crypto, ByteView ikm,
                               ByteView salt, ByteView info, size_t output_length) {
    if (!crypto.hkdf_sha256) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (output_length == 0 || output_length > 255 * kSha256DigestLength)
        return Result<Bytes>(ErrorCode::InvalidArgument, "invalid HKDF output length");
    Bytes output = crypto.hkdf_sha256(ikm, salt, info, output_length);
    if (output.size() != output_length)
        return Result<Bytes>(ErrorCode::HkdfFailed, "HKDF callback returned an invalid key length");
    return output;
}

Result<EcdhKeyPair> cryptoGenerateP256KeyPair(const CryptoCallbacks& crypto) {
    if (!crypto.generate_p256_keypair) return Result<EcdhKeyPair>(ErrorCode::CryptoCallbackMissing);
    Result<EcdhKeyPair> pair = crypto.generate_p256_keypair();
    if (!pair.ok()) return pair.error();
    if (!isUncompressedP256PublicKey(pair.value().public_key) ||
        pair.value().private_key.size() != kP256PrivateKeyLength) {
        return Result<EcdhKeyPair>(ErrorCode::InvalidEphemeralPublicKey,
                                   "ECDH callback returned an invalid P-256 key pair");
    }
    return pair;
}

Result<Bytes> cryptoEcdh(const CryptoCallbacks& crypto, ByteView private_key,
                          ByteView peer_public_key) {
    if (!crypto.ecdh_p256) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (private_key.size != kP256PrivateKeyLength ||
        !isUncompressedP256PublicKey(peer_public_key))
        return Result<Bytes>(ErrorCode::InvalidEphemeralPublicKey, "invalid ECDH key material");
    Bytes shared = crypto.ecdh_p256(private_key, peer_public_key);
    if (shared.empty()) return Result<Bytes>(ErrorCode::EcdhFailed, "ECDH callback failed");
    return shared;
}

Result<Bytes> cryptoEcdsaSign(const CryptoCallbacks& crypto, ByteView private_key,
                              ByteView message) {
    if (!crypto.ecdsa_p256_sha256_sign) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (private_key.size != kP256PrivateKeyLength || message.size == 0)
        return Result<Bytes>(ErrorCode::InvalidArgument, "invalid ECDSA signing input");
    Bytes signature = crypto.ecdsa_p256_sha256_sign(private_key, message);
    if (signature.empty()) return Result<Bytes>(ErrorCode::CryptoFailed, "ECDSA signing failed");
    return signature;
}

Status cryptoEcdsaVerify(const CryptoCallbacks& crypto, ByteView public_key,
                          ByteView message, ByteView signature) {
    if (!crypto.ecdsa_p256_sha256_verify)
        return Status::failure(ErrorCode::CryptoCallbackMissing);
    if (!isUncompressedP256PublicKey(public_key) || signature.size == 0 || message.size == 0)
        return Status::failure(ErrorCode::SignatureInvalid, "invalid ECDSA verification input");
    if (!crypto.ecdsa_p256_sha256_verify(public_key, message, signature))
        return Status::failure(ErrorCode::SignatureInvalid, "ECDSA signature verification failed");
    return Status::success();
}

Result<Bytes> cryptoAesCcmSeal(const CryptoCallbacks& crypto, ByteView key,
                               ByteView nonce, ByteView aad, ByteView plaintext) {
    if (!crypto.aes_128_ccm_seal) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (key.size != kAes128KeyLength)
        return Result<Bytes>(ErrorCode::InvalidArgument, "AES-128 key must be 16 bytes");
    if (nonce.size < 7 || nonce.size > 13)
        return Result<Bytes>(ErrorCode::InvalidArgument, "AES-CCM nonce must be 7..13 bytes");
    Bytes sealed = crypto.aes_128_ccm_seal(key, nonce, aad, plaintext);
    if (sealed.size() < plaintext.size + kAesCcmTagLength)
        return Result<Bytes>(ErrorCode::AeadFailed, "AES-CCM seal returned an invalid sealed buffer");
    return sealed;
}

Result<Bytes> cryptoAesCcmOpen(const CryptoCallbacks& crypto, ByteView key,
                               ByteView nonce, ByteView aad, ByteView sealed) {
    if (!crypto.aes_128_ccm_open) return Result<Bytes>(ErrorCode::CryptoCallbackMissing);
    if (key.size != kAes128KeyLength || nonce.size < 7 || nonce.size > 13 ||
        sealed.size < kAesCcmTagLength)
        return Result<Bytes>(ErrorCode::AeadFailed, "invalid AES-CCM open input");
    std::optional<Bytes> plaintext = crypto.aes_128_ccm_open(key, nonce, aad, sealed);
    if (!plaintext.has_value())
        return Result<Bytes>(ErrorCode::AeadFailed, "AES-CCM authentication failed");
    return *plaintext;
}

bool isUncompressedP256PublicKey(ByteView key) {
    return key.size == kP256UncompressedPublicKeyLength && key.data != nullptr &&
           key.data[0] == 0x04;
}

}  // namespace matter_case
