#include "rplsec/crypto.hpp"

#include <algorithm>
#include <array>

namespace {

void appendBigEndian(std::vector<std::uint8_t>& output, std::uint64_t value,
                     std::size_t length) {
    for (std::size_t index = length; index > 0U; --index) {
        output.push_back(static_cast<std::uint8_t>(
            value >> ((index - 1U) * 8U)));
    }
}

bool validParameters(std::size_t nonceLength, std::size_t micLength,
                     std::size_t plaintextLength) {
    if (nonceLength < 7U || nonceLength > 13U) {
        return false;
    }
    if (micLength != 4U && micLength != 8U && micLength != 16U) {
        return false;
    }
    const std::size_t lengthBytes = 15U - nonceLength;
    if (lengthBytes < 8U) {
        const std::uint64_t limit = std::uint64_t{1} << (lengthBytes * 8U);
        if (static_cast<std::uint64_t>(plaintextLength) >= limit) {
            return false;
        }
    }
    return true;
}

std::array<std::uint8_t, 16> counterBlock(std::size_t nonceLength,
                                          const std::uint8_t* nonce,
                                          std::uint64_t counter) {
    std::array<std::uint8_t, 16> block{};
    const std::size_t lengthBytes = 15U - nonceLength;
    block[0] = static_cast<std::uint8_t>(lengthBytes - 1U);
    std::copy(nonce, nonce + nonceLength, block.begin() + 1);
    for (std::size_t index = 0; index < lengthBytes; ++index) {
        block[15U - index] = static_cast<std::uint8_t>(
            counter >> (index * 8U));
    }
    return block;
}

std::array<std::uint8_t, 16>
cbcMacBlock(const std::array<std::uint8_t, 16>& chain,
            const std::uint8_t* block, const rplsec::Aes128& aes) {
    std::array<std::uint8_t, 16> input{};
    for (std::size_t index = 0; index < 16U; ++index) {
        input[index] = static_cast<std::uint8_t>(chain[index] ^ block[index]);
    }
    std::array<std::uint8_t, 16> output{};
    aes.encryptBlock(input.data(), output.data());
    return output;
}

std::array<std::uint8_t, 16>
computeRawMac(const rplsec::Aes128Key& key, const std::uint8_t* nonce,
              std::size_t nonceLength, const std::uint8_t* aad,
              std::size_t aadLength, const std::uint8_t* plaintext,
              std::size_t plaintextLength, std::size_t micLength) {
    const rplsec::Aes128 aes(key);
    const std::size_t lengthBytes = 15U - nonceLength;
    const std::uint8_t flags = static_cast<std::uint8_t>(
        (aadLength != 0U ? 0x40U : 0U) |
        (static_cast<std::uint8_t>((micLength - 2U) / 2U) << 3U) |
        static_cast<std::uint8_t>(lengthBytes - 1U));

    std::vector<std::uint8_t> macInput;
    macInput.reserve(16U + aadLength + plaintextLength + 32U);

    std::array<std::uint8_t, 16> firstBlock{};
    firstBlock[0] = flags;
    std::copy(nonce, nonce + nonceLength, firstBlock.begin() + 1);
    for (std::size_t index = 0; index < lengthBytes; ++index) {
        firstBlock[15U - index] = static_cast<std::uint8_t>(
            static_cast<std::uint64_t>(plaintextLength) >> (index * 8U));
    }
    std::array<std::uint8_t, 16> chain = cbcMacBlock(
        std::array<std::uint8_t, 16>{}, firstBlock.data(), aes);

    if (aadLength != 0U) {
        std::vector<std::uint8_t> encodedLength;
        if (aadLength < 0xFF00U) {
            appendBigEndian(encodedLength,
                            static_cast<std::uint64_t>(aadLength), 2U);
        } else if (aadLength <= 0xFFFFFFFFULL) {
            encodedLength.push_back(0xFFU);
            encodedLength.push_back(0xFEU);
            appendBigEndian(encodedLength,
                            static_cast<std::uint64_t>(aadLength), 4U);
        } else {
            encodedLength.push_back(0xFFU);
            encodedLength.push_back(0xFFU);
            appendBigEndian(encodedLength,
                            static_cast<std::uint64_t>(aadLength), 8U);
        }

        std::vector<std::uint8_t> aadInput;
        aadInput.reserve(encodedLength.size() + aadLength + 15U);
        aadInput.insert(aadInput.end(), encodedLength.begin(),
                        encodedLength.end());
        if (aad != nullptr) {
            aadInput.insert(aadInput.end(), aad, aad + aadLength);
        }
        const std::size_t encodedTotal = aadInput.size();
        const std::size_t paddedTotal =
            ((encodedTotal + 15U) / 16U) * 16U;
        aadInput.resize(paddedTotal, 0U);
        for (std::size_t offset = 0; offset < paddedTotal; offset += 16U) {
            chain = cbcMacBlock(chain, aadInput.data() + offset, aes);
        }
    }

    if (plaintextLength != 0U) {
        std::vector<std::uint8_t> paddedPlaintext(plaintext,
                                                  plaintext + plaintextLength);
        const std::size_t paddedLength =
            ((plaintextLength + 15U) / 16U) * 16U;
        paddedPlaintext.resize(paddedLength, 0U);
        for (std::size_t offset = 0; offset < paddedLength; offset += 16U) {
            chain = cbcMacBlock(chain, paddedPlaintext.data() + offset, aes);
        }
    }

    return chain;
}

void xorWithKeystream(const std::array<std::uint8_t, 16>& keystream,
                      const std::uint8_t* input, std::size_t length,
                      std::uint8_t* output) {
    for (std::size_t index = 0; index < length; ++index) {
        output[index] = static_cast<std::uint8_t>(
            input[index] ^ keystream[index]);
    }
}

} // namespace

namespace rplsec {
namespace ccm {

bool seal(const Aes128Key& key, const std::uint8_t* nonce,
          std::size_t nonceLength, const std::uint8_t* aad,
          std::size_t aadLength, const std::uint8_t* plaintext,
          std::size_t plaintextLength, std::size_t micLength,
          std::vector<std::uint8_t>& ciphertext, Mic128& mic,
          ErrorCode& error) {
    error = ErrorCode::Ok;
    mic.fill(0U);
    if (nonce == nullptr || (aad == nullptr && aadLength != 0U) ||
        (plaintext == nullptr && plaintextLength != 0U)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }
    if (!validParameters(nonceLength, micLength, plaintextLength)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }

    const Aes128 aes(key);
    const std::array<std::uint8_t, 16> s0 =
        counterBlock(nonceLength, nonce, 0U);
    std::array<std::uint8_t, 16> s0Encrypted{};
    aes.encryptBlock(s0.data(), s0Encrypted.data());

    const std::array<std::uint8_t, 16> rawMac =
        computeRawMac(key, nonce, nonceLength, aad, aadLength, plaintext,
                      plaintextLength, micLength);
    for (std::size_t index = 0; index < micLength; ++index) {
        mic[index] = static_cast<std::uint8_t>(
            rawMac[index] ^ s0Encrypted[index]);
    }

    ciphertext.resize(plaintextLength);
    const std::uint64_t blocks =
        (static_cast<std::uint64_t>(plaintextLength) + 15U) / 16U;
    for (std::uint64_t blockIndex = 0; blockIndex < blocks; ++blockIndex) {
        const std::array<std::uint8_t, 16> counter =
            counterBlock(nonceLength, nonce, blockIndex + 1U);
        std::array<std::uint8_t, 16> keystream{};
        aes.encryptBlock(counter.data(), keystream.data());
        const std::size_t offset =
            static_cast<std::size_t>(blockIndex) * 16U;
        const std::size_t chunk =
            std::min<std::size_t>(16U, plaintextLength - offset);
        xorWithKeystream(keystream, plaintext + offset, chunk,
                         ciphertext.data() + offset);
    }
    return true;
}

bool open(const Aes128Key& key, const std::uint8_t* nonce,
          std::size_t nonceLength, const std::uint8_t* aad,
          std::size_t aadLength, const std::uint8_t* ciphertext,
          std::size_t ciphertextLength, const std::uint8_t* expectedMic,
          std::size_t micLength, std::vector<std::uint8_t>& plaintext,
          ErrorCode& error) {
    error = ErrorCode::Ok;
    if (nonce == nullptr || expectedMic == nullptr ||
        (aad == nullptr && aadLength != 0U) ||
        (ciphertext == nullptr && ciphertextLength != 0U)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }
    if (!validParameters(nonceLength, micLength, ciphertextLength)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }

    const Aes128 aes(key);
    plaintext.resize(ciphertextLength);
    const std::uint64_t blocks =
        (static_cast<std::uint64_t>(ciphertextLength) + 15U) / 16U;
    for (std::uint64_t blockIndex = 0; blockIndex < blocks; ++blockIndex) {
        const std::array<std::uint8_t, 16> counter =
            counterBlock(nonceLength, nonce, blockIndex + 1U);
        std::array<std::uint8_t, 16> keystream{};
        aes.encryptBlock(counter.data(), keystream.data());
        const std::size_t offset =
            static_cast<std::size_t>(blockIndex) * 16U;
        const std::size_t chunk =
            std::min<std::size_t>(16U, ciphertextLength - offset);
        xorWithKeystream(keystream, ciphertext + offset, chunk,
                         plaintext.data() + offset);
    }

    Mic128 computed{};
    if (!authenticate(key, nonce, nonceLength, aad, aadLength,
                      plaintext.data(), plaintext.size(), micLength,
                      computed, error)) {
        plaintext.clear();
        return false;
    }
    if (!constantTimeEqual(computed.data(), expectedMic, micLength)) {
        plaintext.clear();
        error = ErrorCode::AuthenticationFailed;
        return false;
    }
    return true;
}

bool authenticate(const Aes128Key& key, const std::uint8_t* nonce,
                  std::size_t nonceLength, const std::uint8_t* aad,
                  std::size_t aadLength, const std::uint8_t* plaintext,
                  std::size_t plaintextLength, std::size_t micLength,
                  Mic128& mic, ErrorCode& error) {
    error = ErrorCode::Ok;
    mic.fill(0U);
    if (nonce == nullptr || (aad == nullptr && aadLength != 0U) ||
        (plaintext == nullptr && plaintextLength != 0U)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }
    if (!validParameters(nonceLength, micLength, plaintextLength)) {
        error = ErrorCode::InvalidArgument;
        return false;
    }

    const Aes128 aes(key);
    std::array<std::uint8_t, 16> s0{};
    const std::array<std::uint8_t, 16> counter =
        counterBlock(nonceLength, nonce, 0U);
    aes.encryptBlock(counter.data(), s0.data());
    const std::array<std::uint8_t, 16> rawMac =
        computeRawMac(key, nonce, nonceLength, aad, aadLength, plaintext,
                      plaintextLength, micLength);
    for (std::size_t index = 0; index < micLength; ++index) {
        mic[index] = static_cast<std::uint8_t>(
            rawMac[index] ^ s0[index]);
    }
    return true;
}

bool verify(const Aes128Key& key, const std::uint8_t* nonce,
            std::size_t nonceLength, const std::uint8_t* aad,
            std::size_t aadLength, const std::uint8_t* plaintext,
            std::size_t plaintextLength, const std::uint8_t* expectedMic,
            std::size_t micLength, ErrorCode& error) {
    if (expectedMic == nullptr) {
        error = ErrorCode::InvalidArgument;
        return false;
    }
    Mic128 computed{};
    if (!authenticate(key, nonce, nonceLength, aad, aadLength, plaintext,
                      plaintextLength, micLength, computed, error)) {
        return false;
    }
    if (!constantTimeEqual(computed.data(), expectedMic, micLength)) {
        error = ErrorCode::AuthenticationFailed;
        return false;
    }
    return true;
}

} // namespace ccm
} // namespace rplsec
