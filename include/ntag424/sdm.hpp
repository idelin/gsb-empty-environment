#pragma once

#include "ntag424/cmac.hpp"
#include "ntag424/bytes.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ntag424 {

constexpr std::size_t kAes128KeySize = 16;
constexpr std::size_t kUidSize = 7;
constexpr std::size_t kCounterSize = 3;
constexpr std::size_t kPiccDataSize = 16;
constexpr std::size_t kSdmTagSize = 8;
constexpr std::uint8_t kStandardPiccDataTag = 0xC7;
constexpr std::uint32_t kSdmCounterMaximum = 0x00FFFFFFU;

struct TagKeys {
    Bytes metaReadKey;
    Bytes fileReadKey;
};

struct PiccData {
    Byte dataTag = kStandardPiccDataTag;
    Bytes uid;
    std::array<Byte, kCounterSize> counterBytes{};
    Bytes randomPadding;

    std::uint32_t counterValue() const noexcept;
    Bytes serialize() const;
};

PiccData parsePiccData(const Bytes& plaintext);
PiccData unsealPiccData(const Bytes& ciphertext, const Bytes& metaReadKey);
Bytes sealPiccData(const PiccData& picc, const Bytes& metaReadKey);

Bytes buildSdmSessionVariable(bool macPurpose, const Bytes& uid,
                              const std::array<Byte, kCounterSize>& counterBytes);

struct SdmSessionKeys {
    Bytes enc;
    Bytes mac;
};

SdmSessionKeys deriveSdmSessionKeys(
    const Bytes& fileReadKey,
    const Bytes& uid,
    const std::array<Byte, kCounterSize>& counterBytes);

Bytes deriveSdmEncKey(const Bytes& fileReadKey, const Bytes& uid,
                      const std::array<Byte, kCounterSize>& counterBytes);

Bytes deriveSdmMacKey(const Bytes& fileReadKey, const Bytes& uid,
                      const std::array<Byte, kCounterSize>& counterBytes);

Bytes computeSdmTag(const Bytes& fileReadKey, const Bytes& uid,
                     const std::array<Byte, kCounterSize>& counterBytes,
                     const Bytes& macInput,
                     CmacTruncation truncation = CmacTruncation::NxpEvenIndexedBytes);

bool verifySdmTag(const Bytes& fileReadKey, const Bytes& uid,
                  const std::array<Byte, kCounterSize>& counterBytes,
                  const Bytes& macInput, const Bytes& providedTag,
                  CmacTruncation truncation = CmacTruncation::NxpEvenIndexedBytes);

struct SdmTapSubmission {
    Bytes uid;
    Bytes piccCiphertext;
    Bytes providedTag;
    Bytes macInput;
    CmacTruncation truncation = CmacTruncation::NxpEvenIndexedBytes;
    std::optional<std::chrono::steady_clock::time_point> receivedAt;
    std::string requestId;
};

struct ParsedSdmUrl {
    std::string url;
    Bytes piccCiphertext;
    Bytes providedTag;
    std::string piccParameterName;
    std::string macParameterName;
};

ParsedSdmUrl parseEncryptedSdmUrl(std::string_view url);

Bytes macInputPrefixBeforeTag(std::string_view url, std::string_view tagHex);

} // namespace ntag424
