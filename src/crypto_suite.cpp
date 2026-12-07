#include "rfid/protocol.hpp"

#include <cstring>

namespace rfid::auth {

std::uint16_t constantForProfile(Profile profile) {
    switch (profile) {
        case Profile::Tam1:
        case Profile::Tam2:
            return kCTam;
        case Profile::Mam1:
            return kCMam1;
        case Profile::Mam2:
            return kCMam2;
    }
    return 0;
}

std::uint8_t domainContext(Profile profile, TokenRole role) {
    return static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(profile) << 4) |
        static_cast<std::uint8_t>(role));
}

Block128 buildDomainBlock(Profile profile, std::uint16_t trnd,
                          const Challenge80& challenge, std::uint8_t keyId,
                          std::uint8_t context) {
    Block128 block{};
    const std::uint16_t constant = constantForProfile(profile);
    block[0] = static_cast<std::uint8_t>(constant >> 8);
    block[1] = static_cast<std::uint8_t>(constant & 0xFFU);
    block[2] = static_cast<std::uint8_t>(trnd >> 8);
    block[3] = static_cast<std::uint8_t>(trnd & 0xFFU);
    std::memcpy(block.data() + 4, challenge.data(), kChallengeBytes);
    block[14] = keyId;
    block[15] = context;
    return block;
}

Status sealDomainToken(const Key128& key, Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId,
                       TokenRole role, Block128& token) {
    const Block128 input = buildDomainBlock(
        profile, trnd, challenge, keyId, domainContext(profile, role));
    const rfid::aes::Aes128 cipher(key);
    token = cipher.encryptBlock(input);
    return Status{};
}

Status inspectDomainToken(const Key128& key, const Block128& token,
                         TokenClaim& claim) {
    const rfid::aes::Aes128 cipher(key);
    const Block128 plain = cipher.decryptBlock(token);
    claim.constant = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(plain[0]) << 8) | plain[1]);
    claim.trnd = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(plain[2]) << 8) | plain[3]);
    std::memcpy(claim.challenge.data(), plain.data() + 4, kChallengeBytes);
    claim.keyId = plain[14];
    claim.context = plain[15];
    return Status{};
}

Status verifyDomainToken(const Key128& key, const Block128& token,
                         Profile expectedProfile, TokenRole expectedRole,
                         const Challenge80& expectedChallenge,
                         std::uint8_t expectedKeyId, std::uint16_t& trndOut) {
    TokenClaim claim;
    inspectDomainToken(key, token, claim);

    const std::uint16_t expectedConstant = constantForProfile(expectedProfile);
    const std::uint8_t expectedContext = domainContext(expectedProfile, expectedRole);
    if (claim.constant != expectedConstant || claim.context != expectedContext ||
        claim.keyId != expectedKeyId || claim.challenge != expectedChallenge) {
        return makeStatus(Error::TokenInvalid,
                          "domain token does not bind the expected profile, "
                          "role, KeyID or challenge");
    }
    trndOut = claim.trnd;
    return Status{};
}

Block128 deriveChainIv(const Key128& key, Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId) {
    const Block128 ivInput = buildDomainBlock(
        profile, trnd, challenge, keyId,
        domainContext(profile, TokenRole::ChainIvBinding));
    const rfid::aes::Aes128 cipher(key);
    return cipher.encryptBlock(ivInput);
}

Bytes customCbcEncrypt(const Key128& key, const Bytes& plaintext,
                       Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId) {
    if (plaintext.empty() || plaintext.size() % kBlockBytes != 0) {
        return {};
    }
    const Block128 iv = deriveChainIv(key, profile, trnd, challenge, keyId);
    const rfid::aes::Aes128 cipher(key);
    return cipher.cbcEncrypt(plaintext, iv);
}

Status customCbcDecrypt(const Key128& key, const Bytes& ciphertext,
                        Profile profile, std::uint16_t trnd,
                        const Challenge80& challenge, std::uint8_t keyId,
                        Bytes& plaintext) {
    if (ciphertext.empty() || ciphertext.size() % kBlockBytes != 0) {
        return makeStatus(Error::TruncatedFrame,
                          "protected memory must contain whole 128-bit blocks");
    }
    const Block128 iv = deriveChainIv(key, profile, trnd, challenge, keyId);
    const rfid::aes::Aes128 cipher(key);
    plaintext = cipher.cbcDecrypt(ciphertext, iv);
    if (plaintext.empty()) {
        return makeStatus(Error::MemoryVerificationFailed,
                          "custom CBC chain produced no plaintext");
    }
    return Status{};
}

}  // namespace rfid::auth
