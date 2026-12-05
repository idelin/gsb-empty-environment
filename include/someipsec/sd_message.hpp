#ifndef SOMEIPSEC_SD_MESSAGE_HPP
#define SOMEIPSEC_SD_MESSAGE_HPP

#include <array>
#include <cstdint>
#include <vector>

#include "someipsec/types.hpp"

namespace someipsec {

// Well-known SOME/IP-SD identifiers and header constants.
constexpr std::uint16_t kSdServiceId = 0xFFFFU;
constexpr std::uint16_t kSdMethodId = 0x8100U;

constexpr Byte kSdFlagReboot = 0x80U;
constexpr Byte kSdFlagUnicast = 0x40U;

// SOME/IP-SD entry type values (AUTOSAR FO R22-11, Table 7.13).
constexpr std::uint8_t kSdEntryFindService = 0x00U;
constexpr std::uint8_t kSdEntryOfferService = 0x01U;
constexpr std::uint8_t kSdEntryStopOfferService = 0x02U;
constexpr std::uint8_t kSdEntrySubscribe = 0x06U;
constexpr std::uint8_t kSdEntryStopSubscribe = 0x07U;
constexpr std::uint8_t kSdEntrySubscribeAck = 0x06U;

// Each entry is a fixed 16-byte structure on the wire.
constexpr std::uint32_t kSdEntrySize = 16U;
constexpr std::uint32_t kSdHeaderSize = 12U;
constexpr std::uint32_t kSdFreshnessSize = 4U;
constexpr std::uint32_t kSdAuthTagSize = 32U;

struct SdEntry {
    std::uint8_t type;
    std::uint8_t index1;       // First option run index.
    std::uint8_t num1;         // Number of options in first run.
    std::uint8_t index2;       // Second option run index.
    std::uint8_t num2;         // Number of options in second run.
    std::uint16_t serviceId;
    std::uint16_t instanceId;
    std::uint8_t majorVersion;
    std::uint32_t ttl;         // 24-bit TTL.
    std::uint32_t minorVersion;

    bool isOffer() const noexcept {
        return type == kSdEntryOfferService && ttl > 0U;
    }

    bool isStopOffer() const noexcept {
        return type == kSdEntryStopOfferService;
    }
};

struct SdOption {
    std::uint16_t length;     // Option payload length, excluding its header.
    std::uint8_t type;
    std::uint32_t arrayOffset;  // Byte offset inside the Options array.
    std::vector<Byte> payload;
};

struct SdMessage {
    bool reboot;
    bool unicast;
    std::uint8_t flags;
    std::vector<SdEntry> entries;
    std::vector<SdOption> options;
    std::uint32_t freshnessCounter;
    std::array<Byte, kSdAuthTagSize> authenticationTag{};
};

// Strictly parse the SD payload located immediately after the 16-byte
// SOME/IP header. The payload includes the 12-byte SD header, both arrays,
// the 4-byte freshness counter and the 32-byte authentication tag.
Result<SdMessage> parseSdPayload(const Byte* payload, std::size_t size);

}  // namespace someipsec

#endif
