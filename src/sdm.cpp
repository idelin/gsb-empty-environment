#include "ntag424/sdm.hpp"

#include "ntag424/aes128.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace ntag424 {

std::uint32_t PiccData::counterValue() const noexcept {
    return static_cast<std::uint32_t>(counterBytes[0]) |
           (static_cast<std::uint32_t>(counterBytes[1]) << 8) |
           (static_cast<std::uint32_t>(counterBytes[2]) << 16);
}

Bytes PiccData::serialize() const {
    if (uid.size() != kUidSize) {
        throw std::invalid_argument("UID must contain exactly 7 bytes");
    }
    if (randomPadding.size() != kPiccDataSize - 1 - kUidSize - kCounterSize) {
        throw std::invalid_argument("PICC random padding must contain 5 bytes");
    }

    Bytes result;
    result.reserve(kPiccDataSize);
    result.push_back(dataTag);
    result.insert(result.end(), uid.begin(), uid.end());
    result.insert(result.end(), counterBytes.begin(), counterBytes.end());
    result.insert(result.end(), randomPadding.begin(), randomPadding.end());
    return result;
}

PiccData parsePiccData(const Bytes& plaintext) {
    if (plaintext.size() != kPiccDataSize) {
        throw std::invalid_argument("PICCData must contain exactly 16 bytes");
    }

    PiccData picc;
    picc.dataTag = plaintext[0];
    if ((picc.dataTag & 0xC0U) != 0xC0U || (picc.dataTag & 0x0FU) != kUidSize) {
        throw std::runtime_error("unsupported PICCDataTag mirror configuration");
    }

    picc.uid.assign(plaintext.begin() + 1, plaintext.begin() + 1 + kUidSize);
    std::copy(plaintext.begin() + 1 + kUidSize,
              plaintext.begin() + 1 + kUidSize + kCounterSize,
              picc.counterBytes.begin());
    picc.randomPadding.assign(
        plaintext.begin() + 1 + kUidSize + kCounterSize, plaintext.end());
    return picc;
}

PiccData unsealPiccData(const Bytes& ciphertext, const Bytes& metaReadKey) {
    if (ciphertext.size() != kPiccDataSize) {
        throw std::invalid_argument("PICC ciphertext must contain exactly 16 bytes");
    }
    const Aes128 cipher(metaReadKey);
    return parsePiccData(cipher.decryptBlock(ciphertext));
}

Bytes sealPiccData(const PiccData& picc, const Bytes& metaReadKey) {
    const Aes128 cipher(metaReadKey);
    return cipher.encryptBlock(picc.serialize());
}

Bytes buildSdmSessionVariable(bool macPurpose, const Bytes& uid,
                              const std::array<Byte, kCounterSize>& counterBytes) {
    if (uid.size() != kUidSize) {
        throw std::invalid_argument("SDM session variable UID must contain 7 bytes");
    }

    Bytes variable;
    variable.reserve(6 + kUidSize + kCounterSize);
    if (macPurpose) {
        variable.insert(variable.end(), {0x3CU, 0xC3U, 0x00U, 0x01U, 0x00U, 0x80U});
    } else {
        variable.insert(variable.end(), {0xC3U, 0x3CU, 0x00U, 0x01U, 0x00U, 0x80U});
    }
    variable.insert(variable.end(), uid.begin(), uid.end());
    variable.insert(variable.end(), counterBytes.begin(), counterBytes.end());

    if (variable.size() != kPiccDataSize) {
        throw std::runtime_error("SDM session variable has invalid length");
    }
    return variable;
}

Bytes deriveSdmEncKey(const Bytes& fileReadKey, const Bytes& uid,
                      const std::array<Byte, kCounterSize>& counterBytes) {
    return aesCmac(fileReadKey, buildSdmSessionVariable(false, uid, counterBytes));
}

Bytes deriveSdmMacKey(const Bytes& fileReadKey, const Bytes& uid,
                      const std::array<Byte, kCounterSize>& counterBytes) {
    return aesCmac(fileReadKey, buildSdmSessionVariable(true, uid, counterBytes));
}

SdmSessionKeys deriveSdmSessionKeys(
    const Bytes& fileReadKey,
    const Bytes& uid,
    const std::array<Byte, kCounterSize>& counterBytes) {
    return {deriveSdmEncKey(fileReadKey, uid, counterBytes),
            deriveSdmMacKey(fileReadKey, uid, counterBytes)};
}

Bytes computeSdmTag(const Bytes& fileReadKey, const Bytes& uid,
                     const std::array<Byte, kCounterSize>& counterBytes,
                     const Bytes& macInput, CmacTruncation truncation) {
    const Bytes macKey = deriveSdmMacKey(fileReadKey, uid, counterBytes);
    const Bytes fullMac = aesCmac(macKey, macInput);
    return truncatedCmac(fullMac, truncation);
}

bool verifySdmTag(const Bytes& fileReadKey, const Bytes& uid,
                  const std::array<Byte, kCounterSize>& counterBytes,
                  const Bytes& macInput, const Bytes& providedTag,
                  CmacTruncation truncation) {
    if (providedTag.size() != kSdmTagSize) {
        return false;
    }
    const Bytes expectedTag =
        computeSdmTag(fileReadKey, uid, counterBytes, macInput, truncation);
    return constantTimeEqual(expectedTag, providedTag);
}

namespace {

bool equalCaseInsensitive(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

ParsedSdmUrl parseEncryptedSdmUrl(std::string_view url) {
    const std::size_t question = url.find('?');
    std::string_view query =
        question == std::string_view::npos ? url : url.substr(question + 1);
    const std::size_t fragment = query.find('#');
    if (fragment != std::string_view::npos) {
        query = query.substr(0, fragment);
    }

    ParsedSdmUrl parsed;
    parsed.url = std::string(url);

    std::size_t start = 0;
    bool hasPicc = false;
    bool hasMac = false;
    while (start <= query.size()) {
        const std::size_t ampersand = query.find('&', start);
        const std::string_view pair =
            ampersand == std::string_view::npos
                ? query.substr(start)
                : query.substr(start, ampersand - start);
        const std::size_t equals = pair.find('=');
        if (equals != std::string_view::npos) {
            const std::string_view name = pair.substr(0, equals);
            const std::string_view value = pair.substr(equals + 1);

            if (!hasPicc && (name == "e" || name == "picc_data")) {
                parsed.piccCiphertext = hexDecode(value);
                parsed.piccParameterName = std::string(name);
                hasPicc = true;
            } else if (!hasMac &&
                       (name == "c" || name == "cmac" || name == "mac")) {
                parsed.providedTag = hexDecode(value);
                parsed.macParameterName = std::string(name);
                hasMac = true;
            }
        }

        if (ampersand == std::string_view::npos) {
            break;
        }
        start = ampersand + 1;
    }

    if (!hasPicc || !hasMac) {
        throw std::invalid_argument("SDM URL must contain PICC data and CMAC parameters");
    }
    if (parsed.piccCiphertext.size() != kPiccDataSize) {
        throw std::invalid_argument("SDM PICC data must decode to 16 bytes");
    }
    if (parsed.providedTag.size() != kSdmTagSize) {
        throw std::invalid_argument("SDM CMAC must decode to 8 bytes");
    }
    return parsed;
}

Bytes macInputPrefixBeforeTag(std::string_view url, std::string_view tagHex) {
    if (tagHex.size() != kSdmTagSize * 2) {
        throw std::invalid_argument("truncated CMAC hex must contain 16 characters");
    }
    for (std::size_t i = 0; i + tagHex.size() <= url.size(); ++i) {
        if (equalCaseInsensitive(url.substr(i, tagHex.size()), tagHex)) {
            return Bytes(url.begin(), url.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    throw std::invalid_argument("CMAC hex value was not found in URL");
}

} // namespace ntag424
