#include "s2/ccm.hpp"

#include <cstring>

namespace s2 {

namespace {

constexpr Byte kCcmLParameter = 2;
constexpr Byte kCcmCounterFlags = static_cast<Byte>(kCcmLParameter - 1);

void makeBlock(Byte flags, const CcmNonce& nonce, std::uint16_t counter, AesBlock& block) {
    block.fill(0);
    block[0] = flags;
    std::memcpy(block.data() + 1, nonce.data(), kCcmNonceSize);
    storeBe16(block.data() + 14, counter);
}

ByteVector formatAssociatedData(ByteSpan aad) {
    if (aad.empty()) {
        return {};
    }
    if (aad.size() >= 0xFF00U) {
        return {};
    }
    ByteVector formatted;
    formatted.reserve(2 + aad.size() + 15);
    appendBe16(formatted, static_cast<std::uint16_t>(aad.size()));
    appendBytes(formatted, aad.data(), aad.size());
    while (formatted.size() % 16 != 0) {
        formatted.push_back(0);
    }
    return formatted;
}

ByteVector padMessage(ByteSpan message) {
    ByteVector padded;
    padded.reserve((message.size() + 15) & ~static_cast<std::size_t>(15));
    padded.insert(padded.end(), message.data(), message.data() + message.size());
    while (padded.size() % 16 != 0) {
        padded.push_back(0);
    }
    return padded;
}

CcmTag calculateTag(const Aes128Key& key, const CcmNonce& nonce, ByteSpan aad,
                    ByteSpan plaintext) {
    Aes128Cipher cipher(key);

    Byte flags = static_cast<Byte>(0x01U << 6);
    flags = static_cast<Byte>(flags | (((kCcmTagSize - 2U) / 2U) << 3));
    flags = static_cast<Byte>(flags | kCcmCounterFlags);
    if (aad.empty()) {
        flags = static_cast<Byte>(flags & ~0x40U);
    }

    AesBlock initialBlock;
    makeBlock(flags, nonce, static_cast<std::uint16_t>(plaintext.size()), initialBlock);

    ByteVector cbcInput;
    cbcInput.reserve(16 + formatAssociatedData(aad).size() + padMessage(plaintext).size());
    appendBytes(cbcInput, initialBlock.data(), initialBlock.size());

    ByteVector formattedAad = formatAssociatedData(aad);
    appendBytes(cbcInput, formattedAad.data(), formattedAad.size());

    ByteVector paddedPlaintext = padMessage(plaintext);
    appendBytes(cbcInput, paddedPlaintext.data(), paddedPlaintext.size());

    AesBlock mac{};
    for (std::size_t offset = 0; offset < cbcInput.size(); offset += 16) {
        AesBlock block;
        for (int index = 0; index < 16; ++index) {
            block[index] = static_cast<Byte>(mac[index] ^ cbcInput[offset + index]);
        }
        cipher.encryptBlock(block, mac);
    }

    AesBlock tagMaskBlock;
    AesBlock tagMask;
    makeBlock(kCcmCounterFlags, nonce, 0, tagMaskBlock);
    cipher.encryptBlock(tagMaskBlock, tagMask);

    CcmTag tag{};
    for (std::size_t index = 0; index < kCcmTagSize; ++index) {
        tag[index] = static_cast<Byte>(mac[index] ^ tagMask[index]);
    }
    return tag;
}

ByteVector transformCounter(const Aes128Key& key, const CcmNonce& nonce, ByteSpan input) {
    Aes128Cipher cipher(key);
    ByteVector output(input.size());
    std::uint16_t counter = 1;
    std::size_t offset = 0;
    while (offset < input.size()) {
        AesBlock counterBlock;
        AesBlock keystream;
        makeBlock(kCcmCounterFlags, nonce, counter, counterBlock);
        cipher.encryptBlock(counterBlock, keystream);
        std::size_t chunk = std::min<std::size_t>(16, input.size() - offset);
        for (std::size_t index = 0; index < chunk; ++index) {
            output[offset + index] = static_cast<Byte>(input[offset + index] ^ keystream[index]);
        }
        offset += chunk;
        ++counter;
    }
    return output;
}

}  // namespace

S2Status ccmSeal(const Aes128Key& key, const CcmNonce& nonce, ByteSpan aad,
                 ByteSpan plaintext, ByteVector& ciphertext, CcmTag& tag) {
    if (plaintext.size() > 0xFFFFU || aad.size() >= 0xFF00U) {
        return S2Status::InvalidArgument;
    }
    ciphertext = transformCounter(key, nonce, plaintext);
    tag = calculateTag(key, nonce, aad, plaintext);
    return S2Status::Ok;
}

S2Status ccmOpen(const Aes128Key& key, const CcmNonce& nonce, ByteSpan aad,
                 ByteSpan ciphertext, const CcmTag& tag, ByteVector& plaintext) {
    if (ciphertext.size() > 0xFFFFU || aad.size() >= 0xFF00U) {
        return S2Status::InvalidArgument;
    }
    ByteVector recovered = transformCounter(key, nonce, ciphertext);
    CcmTag expected = calculateTag(key, nonce, aad, recovered);
    if (!constantTimeEquals(ByteSpan(expected), ByteSpan(tag))) {
        return S2Status::AuthenticationFailed;
    }
    plaintext = std::move(recovered);
    return S2Status::Ok;
}

}  // namespace s2
