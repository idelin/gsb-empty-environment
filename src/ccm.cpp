#include "pkmv2/ccm.hpp"

#include "pkmv2/aes.hpp"

#include <algorithm>
#include <cstring>

namespace pkmv2 {

namespace {

void writeCounterBlock(Byte flags,
                       const FixedBytes<kCcmNonceLength>& nonce,
                       std::uint32_t counter,
                       std::size_t lengthFieldBytes,
                       Byte block[kAesBlockSize]) {
    block[0] = flags;
    std::memcpy(block + 1, nonce.data(), nonce.size());
    Byte* counterField = block + 1 + nonce.size();
    for (std::size_t i = 0; i < lengthFieldBytes; ++i) {
        const std::size_t shift = 8 * (lengthFieldBytes - 1 - i);
        counterField[i] = static_cast<Byte>((counter >> shift) & 0xFFU);
    }
}

Bytes ctrCrypt(const FixedBytes<kAes128KeySize>& key,
               const FixedBytes<kCcmNonceLength>& nonce,
               const Bytes& input,
               std::size_t lengthFieldBytes) {
    Aes128 cipher(key);
    Bytes output(input.size());
    Byte counterBlock[kAesBlockSize]{};
    Byte keystream[kAesBlockSize]{};

    std::uint32_t counter = 1;
    std::size_t offset = 0;
    while (offset < input.size()) {
        writeCounterBlock(static_cast<Byte>(lengthFieldBytes - 1), nonce,
                          counter, lengthFieldBytes, counterBlock);
        cipher.encryptBlock(counterBlock, keystream);
        const std::size_t chunk =
            std::min(kAesBlockSize, input.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<Byte>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        ++counter;
    }
    return output;
}

void xorBlock(FixedBytes<kCmacTagSize>& state, const Byte* block) {
    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        state[i] ^= block[i];
    }
}

void processPaddedData(Aes128& cipher, FixedBytes<kCmacTagSize>& mac,
                       const Bytes& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        Byte block[kAesBlockSize]{};
        const std::size_t chunk = std::min(kAesBlockSize, data.size() - offset);
        std::memcpy(block, data.data() + offset, chunk);
        xorBlock(mac, block);
        cipher.encryptBlock(mac.data(), mac.data());
        offset += chunk;
    }
}

Bytes encodeAadLength(std::size_t length) {
    Bytes encoded;
    if (length < 65280U) {
        encoded.resize(2);
        storeBe16(encoded.data(), static_cast<std::uint16_t>(length));
    } else if (length <= 0xFFFFFFFFULL) {
        encoded.resize(6);
        encoded[0] = 0xFF;
        encoded[1] = 0xFE;
        storeBe32(encoded.data() + 2, static_cast<std::uint32_t>(length));
    } else {
        encoded.resize(10);
        encoded[0] = 0xFF;
        encoded[1] = 0xFF;
        storeBe64(encoded.data() + 2, length);
    }
    return encoded;
}

FixedBytes<kCmacTagSize> computeCcmMac(
    const FixedBytes<kAes128KeySize>& key,
    const FixedBytes<kCcmNonceLength>& nonce,
    const Bytes& aad,
    const Bytes& plaintext,
    std::size_t tagLength,
    std::size_t lengthFieldBytes) {
    Aes128 cipher(key);
    FixedBytes<kCmacTagSize> mac{};

    const Byte flags = static_cast<Byte>(
        (aad.empty() ? 0x00U : 0x40U) |
        (((tagLength - 2) / 2U) << 3) |
        (lengthFieldBytes - 1U));

    Byte b0[kAesBlockSize]{};
    b0[0] = flags;
    std::memcpy(b0 + 1, nonce.data(), nonce.size());
    Byte* lengthField = b0 + 1 + nonce.size();
    for (std::size_t i = 0; i < lengthFieldBytes; ++i) {
        const std::size_t shift = 8 * (lengthFieldBytes - 1 - i);
        lengthField[i] =
            static_cast<Byte>((plaintext.size() >> shift) & 0xFFU);
    }
    xorBlock(mac, b0);
    cipher.encryptBlock(mac.data(), mac.data());

    if (!aad.empty()) {
        Bytes formattedAad = encodeAadLength(aad.size());
        formattedAad.insert(formattedAad.end(), aad.begin(), aad.end());
        processPaddedData(cipher, mac, formattedAad);
    }

    processPaddedData(cipher, mac, plaintext);
    return mac;
}

FixedBytes<kCmacTagSize> tagMask(
    const FixedBytes<kAes128KeySize>& key,
    const FixedBytes<kCcmNonceLength>& nonce,
    std::size_t lengthFieldBytes) {
    FixedBytes<kAesBlockSize> counterBlock{};
    writeCounterBlock(static_cast<Byte>(lengthFieldBytes - 1), nonce, 0,
                      lengthFieldBytes, counterBlock.data());
    return Aes128::encryptBlock(key, counterBlock);
}

bool validOptions(const CcmOptions& options,
                  const FixedBytes<kCcmNonceLength>& nonce) {
    if (options.tagLength < 4 || options.tagLength > kCcmTagSize ||
        (options.tagLength % 2) != 0) {
        return false;
    }
    if (options.lengthFieldBytes < 2 || options.lengthFieldBytes > 8) {
        return false;
    }
    return nonce.size() + options.lengthFieldBytes == kAesBlockSize - 1U;
}

}  // namespace

Bytes ccmSeal(const FixedBytes<kAes128KeySize>& key,
              const FixedBytes<kCcmNonceLength>& nonce,
              const Bytes& associatedData,
              const Bytes& plaintext,
              const CcmOptions& options) {
    if (!validOptions(options, nonce)) {
        return {};
    }

    const FixedBytes<kCmacTagSize> mac = computeCcmMac(
        key, nonce, associatedData, plaintext, options.tagLength,
        options.lengthFieldBytes);
    const FixedBytes<kCmacTagSize> mask =
        tagMask(key, nonce, options.lengthFieldBytes);
    const Bytes ciphertext =
        ctrCrypt(key, nonce, plaintext, options.lengthFieldBytes);

    Bytes sealed;
    sealed.reserve(ciphertext.size() + options.tagLength);
    sealed.insert(sealed.end(), ciphertext.begin(), ciphertext.end());
    for (std::size_t i = 0; i < options.tagLength; ++i) {
        sealed.push_back(static_cast<Byte>(mac[i] ^ mask[i]));
    }
    return sealed;
}

bool ccmOpen(const FixedBytes<kAes128KeySize>& key,
             const FixedBytes<kCcmNonceLength>& nonce,
             const Bytes& associatedData,
             const Bytes& sealed,
             Bytes& plaintextOut,
             const CcmOptions& options) {
    plaintextOut.clear();
    if (!validOptions(options, nonce) || sealed.size() < options.tagLength) {
        return false;
    }

    const std::size_t ciphertextLength = sealed.size() - options.tagLength;
    const Bytes ciphertext(sealed.begin(), sealed.begin() + ciphertextLength);
    const Bytes providedTag(sealed.end() - static_cast<std::ptrdiff_t>(options.tagLength),
                            sealed.end());

    const Bytes plaintext =
        ctrCrypt(key, nonce, ciphertext, options.lengthFieldBytes);
    const FixedBytes<kCmacTagSize> mac = computeCcmMac(
        key, nonce, associatedData, plaintext, options.tagLength,
        options.lengthFieldBytes);
    const FixedBytes<kCmacTagSize> mask =
        tagMask(key, nonce, options.lengthFieldBytes);

    FixedBytes<kCcmTagSize> expectedTag{};
    for (std::size_t i = 0; i < options.tagLength; ++i) {
        expectedTag[i] = static_cast<Byte>(mac[i] ^ mask[i]);
    }

    if (!constantTimeEquals(expectedTag.data(), providedTag.data(),
                            options.tagLength)) {
        return false;
    }

    plaintextOut = std::move(plaintext);
    return true;
}

FixedBytes<kCcmNonceLength> makeWiMaxCcmNonce(std::uint16_t said,
                                              std::uint8_t eks,
                                              std::uint8_t direction,
                                              std::uint32_t wirePn) {
    FixedBytes<kCcmNonceLength> nonce{};
    nonce[0] = 0x57U;
    nonce[1] = 0x36U;
    storeBe16(nonce.data() + 2, said);
    nonce[4] = static_cast<Byte>(eks & 0x03U);
    nonce[5] = static_cast<Byte>(direction & 0x01U);
    storeBe32(nonce.data() + 6, wirePn);
    nonce[10] = 0x01U;
    return nonce;
}

}  // namespace pkmv2
