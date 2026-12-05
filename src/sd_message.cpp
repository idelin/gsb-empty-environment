#include "someipsec/sd_message.hpp"

#include <limits>

#include "someipsec/codec.hpp"

namespace someipsec {
namespace {

bool isKnownEntryType(std::uint8_t type) noexcept {
    switch (type) {
        case kSdEntryFindService:
        case kSdEntryOfferService:
        case kSdEntryStopOfferService:
        case kSdEntrySubscribe:
        case kSdEntryStopSubscribe:
            return true;
        default:
            return false;
    }
}

}  // namespace

Result<SdMessage> parseSdPayload(const Byte* payload, std::size_t size) {
    if (payload == nullptr || size < kSdHeaderSize) {
        return SecError::Truncated;
    }

    const Byte flags = payload[0];
    // The three bytes after Flags are mandated to be zero.
    if (payload[1] != 0U || payload[2] != 0U || payload[3] != 0U) {
        return SecError::SdBadReserved;
    }

    const std::uint32_t entriesLength = readU32(payload + 4U);
    const std::uint32_t optionsLength = readU32(payload + 8U);

    const std::uint64_t declared =
        static_cast<std::uint64_t>(kSdHeaderSize) + entriesLength +
        optionsLength + kSdFreshnessSize + kSdAuthTagSize;
    if (declared > std::numeric_limits<std::size_t>::max() ||
        declared != size) {
        // Any mismatch means truncated arrays or smuggled trailing bytes.
        return SecError::SdBadLength;
    }

    if ((entriesLength % kSdEntrySize) != 0U) {
        return SecError::SdBadEntry;
    }

    SdMessage message{};
    message.flags = flags;
    message.reboot = (flags & kSdFlagReboot) != 0U;
    message.unicast = (flags & kSdFlagUnicast) != 0U;

    const std::size_t entriesStart = kSdHeaderSize;
    const std::size_t entriesEnd = entriesStart + entriesLength;
    const std::size_t optionsStart = entriesEnd;
    const std::size_t optionsEnd = optionsStart + optionsLength;

    const std::uint32_t entryCount = entriesLength / kSdEntrySize;
    message.entries.reserve(entryCount);
    for (std::uint32_t index = 0; index < entryCount; ++index) {
        const std::size_t offset =
            entriesStart + (static_cast<std::size_t>(index) * kSdEntrySize);
        const Byte* entry = payload + offset;

        const std::uint8_t type = entry[0];
        if (!isKnownEntryType(type)) {
            return SecError::SdBadEntry;
        }

        SdEntry parsed{};
        parsed.type = type;
        parsed.index1 = entry[1];
        parsed.num1 = entry[2];
        parsed.index2 = entry[3];
        parsed.num2 = entry[4];
        parsed.serviceId = readU16(entry + 5U);
        parsed.instanceId = readU16(entry + 7U);
        parsed.majorVersion = entry[8];
        parsed.ttl = readU24(entry + 9U);
        parsed.minorVersion = readU32(entry + 12U);
        message.entries.push_back(parsed);
    }

    // Walk every option using its own Length field. The length includes the
    // Type byte and the option payload, while the 2-byte Length field itself
    // is excluded.
    std::size_t cursor = optionsStart;
    while (cursor < optionsEnd) {
        if (cursor + 3U > optionsEnd) {
            return SecError::SdBadOption;
        }
        const std::uint16_t optionLength = readU16(payload + cursor);
        if (optionLength < 1U) {
            return SecError::SdBadOption;
        }

        const std::size_t optionTotal =
            static_cast<std::size_t>(optionLength) + 2U;
        if (optionTotal > (optionsEnd - cursor)) {
            return SecError::SdBadOption;
        }

        SdOption option{};
        option.arrayOffset = static_cast<std::uint32_t>(cursor - optionsStart);
        option.length = optionLength;
        option.type = payload[cursor + 2U];
        option.payload.assign(payload + cursor + 3U,
                              payload + cursor + optionTotal);
        message.options.push_back(option);
        cursor += optionTotal;
    }
    if (cursor != optionsEnd) {
        return SecError::TrailingBytes;
    }

    // Option indices are counts of options, not byte offsets. Validate both
    // four-bit style option runs against the parsed option count.
    const std::uint8_t optionCount =
        static_cast<std::uint8_t>(message.options.size());
    for (const SdEntry& entry : message.entries) {
        const auto checkRun = [&](std::uint8_t runIndex,
                                  std::uint8_t runCount) -> bool {
            if (runCount == 0U) {
                return true;
            }
            const std::uint16_t first = runIndex;
            const std::uint32_t last =
                static_cast<std::uint32_t>(first) + runCount;
            return last <= optionCount;
        };
        if (!checkRun(entry.index1, entry.num1) ||
            !checkRun(entry.index2, entry.num2)) {
            return SecError::SdBadOptionIndex;
        }
    }

    const std::size_t freshnessOffset = optionsEnd;
    message.freshnessCounter = readU32(payload + freshnessOffset);
    const std::size_t tagOffset = freshnessOffset + kSdFreshnessSize;
    for (std::size_t i = 0; i < kSdAuthTagSize; ++i) {
        message.authenticationTag[i] = payload[tagOffset + i];
    }

    if (tagOffset + kSdAuthTagSize != size) {
        return SecError::TrailingBytes;
    }
    return message;
}

}  // namespace someipsec
