#include "bissca/rsa_oaep.hpp"

#include "bissca/sha256.hpp"

#include <algorithm>
#include <cstring>

namespace bissca {

namespace {

constexpr size_t SHA256_LEN = 32;

Bytes oaepLabelHash() {
    // Empty label (the BISS-CA profile does not bind an OAEP label).
    return sha256(Bytes{});
}

} // namespace

Bytes mgf1Sha256(const Bytes& seed, size_t length) {
    Bytes output;
    output.reserve(length);
    uint32_t counter = 0;
    while (output.size() < length) {
        ByteWriter block;
        block.bytes(seed);
        block.u32(counter);
        Bytes digest = sha256(block.data());
        size_t take = std::min(digest.size(), length - output.size());
        output.insert(output.end(), digest.begin(), digest.begin() + static_cast<ptrdiff_t>(take));
        ++counter;
    }
    return output;
}

BigInt rsaPublicPrimitive(const RsaPublicKey& key, const BigInt& message) {
    uint8_t eBe[8];
    writeU64Be(eBe, key.e);
    BigInt exponent = BigInt::fromBytesBe(eBe, sizeof(eBe));
    return BigInt::modPow(message, exponent, key.n);
}

BigInt rsaPrivatePrimitive(const RsaPrivateKey& key, const BigInt& ciphertext) {
    return BigInt::modPow(ciphertext, key.d, key.n);
}

Bytes rsaOaepEncrypt(const RsaPublicKey& key, const Bytes& message, Rng& rng) {
    const size_t k = key.byteSize();
    if (k != 256) throwError(ErrorCode::InvalidArgument, "BISS-CA requires RSA-2048 (k=256)");
    if (message.size() > k - 2 * SHA256_LEN - 2) {
        throwError(ErrorCode::InvalidArgument, "OAEP message too long");
    }

    const Bytes lHash = oaepLabelHash();
    Bytes seed = rng.bytes(SHA256_LEN);

    const size_t psLen = k - message.size() - 2 * SHA256_LEN - 2;
    ByteWriter dbWriter;
    dbWriter.bytes(lHash);
    dbWriter.zeros(psLen);
    dbWriter.u8(0x01);
    dbWriter.bytes(message);
    Bytes db = dbWriter.take();
    if (db.size() != k - SHA256_LEN - 1) {
        throwError(ErrorCode::CryptoError, "OAEP DB length mismatch");
    }

    Bytes dbMask = mgf1Sha256(seed, db.size());
    Bytes maskedDb(db.size());
    for (size_t i = 0; i < db.size(); ++i) maskedDb[i] = static_cast<uint8_t>(db[i] ^ dbMask[i]);

    Bytes seedMask = mgf1Sha256(maskedDb, SHA256_LEN);
    Bytes maskedSeed(SHA256_LEN);
    for (size_t i = 0; i < SHA256_LEN; ++i) {
        maskedSeed[i] = static_cast<uint8_t>(seed[i] ^ seedMask[i]);
    }

    ByteWriter em;
    em.u8(0x00);
    em.bytes(maskedSeed);
    em.bytes(maskedDb);
    Bytes encoded = em.take();
    if (encoded.size() != k) throwError(ErrorCode::CryptoError, "OAEP EM length mismatch");

    BigInt emInt = BigInt::fromBytesBe(encoded);
    BigInt c = rsaPublicPrimitive(key, emInt);
    return c.toBytesBe(k);
}

Bytes rsaOaepDecrypt(const RsaPrivateKey& key, const Bytes& ciphertext) {
    const size_t k = key.byteSize();
    if (k != 256) throwError(ErrorCode::InvalidArgument, "BISS-CA requires RSA-2048 (k=256)");
    if (ciphertext.size() != k) {
        throwError(ErrorCode::OaepDecodeFailed, "RSA ciphertext must be exactly 256 bytes");
    }

    BigInt c = BigInt::fromBytesBe(ciphertext);
    if (c.compareTo(key.n) >= 0) {
        throwError(ErrorCode::OaepDecodeFailed, "ciphertext representative out of range");
    }

    BigInt m = rsaPrivatePrimitive(key, c);
    Bytes em = m.toBytesBe(k);
    if (em.empty() || em[0] != 0x00) {
        throwError(ErrorCode::OaepDecodeFailed, "OAEP leading zero octet missing");
    }

    const uint8_t* maskedSeed = em.data() + 1;
    const uint8_t* maskedDb = em.data() + 1 + SHA256_LEN;
    const size_t dbLen = k - SHA256_LEN - 1;

    Bytes seedMask = mgf1Sha256(Bytes(maskedDb, maskedDb + dbLen), SHA256_LEN);
    Bytes seed(SHA256_LEN);
    for (size_t i = 0; i < SHA256_LEN; ++i) {
        seed[i] = static_cast<uint8_t>(maskedSeed[i] ^ seedMask[i]);
    }

    Bytes dbMask = mgf1Sha256(seed, dbLen);
    Bytes db(dbLen);
    for (size_t i = 0; i < dbLen; ++i) {
        db[i] = static_cast<uint8_t>(maskedDb[i] ^ dbMask[i]);
    }

    const Bytes expectedLHash = oaepLabelHash();
    if (!constantTimeEqual(db.data(), expectedLHash.data(), SHA256_LEN)) {
        throwError(ErrorCode::OaepDecodeFailed, "OAEP label hash mismatch");
    }

    // After lHash: PS (zero octets), then a single 0x01 separator, then M.
    size_t pos = SHA256_LEN;
    while (pos < db.size() && db[pos] == 0x00) ++pos;
    if (pos >= db.size() || db[pos] != 0x01) {
        throwError(ErrorCode::OaepDecodeFailed, "OAEP separator not found");
    }
    ++pos;
    Bytes message(db.begin() + static_cast<ptrdiff_t>(pos), db.end());
    if (message.empty()) {
        throwError(ErrorCode::OaepDecodeFailed, "OAEP empty message");
    }
    return message;
}

} // namespace bissca
