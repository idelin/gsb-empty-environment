#include "pef_security/pef.hpp"
#include "pef_detail.hpp"

#include <exception>
#include <limits>

namespace pef {

namespace {

using detail::BeReader;
using detail::addAlert;
using detail::makeAlert;
using detail::readVCount;

bool mulU64(std::uint64_t a, std::uint64_t b, std::uint64_t& product) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) return true;
    product = a * b;
    return false;
}

// Check that appending `addBytes` keeps the expanded stream inside both the
// declared unpacked limit and the configured bomb cap.  Returns false and
// records the precise finding when a boundary is crossed.
bool checkGrowth(std::vector<Alert>& alerts, std::uint64_t currentSize,
                 std::uint64_t addBytes, std::uint32_t unpackedLimit,
                 std::uint64_t bombCap, std::uint32_t sectionIndex,
                 std::size_t instrOffset) {
    if (addBytes > std::numeric_limits<std::size_t>::max() - currentSize) {
        addAlert(alerts, makeAlert(AlertCode::PidataCountOverflow,
                                   AlertSeverity::Error,
                                   "PIData expansion length overflows address space",
                                   sectionIndex, instrOffset, addBytes));
        return false;
    }
    const std::uint64_t end = currentSize + addBytes;
    if (end > static_cast<std::uint64_t>(unpackedLimit)) {
        addAlert(alerts,
                 makeAlert(AlertCode::PidataOutputExceedsUnpacked,
                           AlertSeverity::Error,
                           "PIData expansion writes past unpackedSize boundary",
                           sectionIndex, instrOffset, end));
        return false;
    }
    if (end > bombCap) {
        addAlert(alerts,
                 makeAlert(AlertCode::PidataBombDetected, AlertSeverity::Critical,
                           "PIData instruction expands beyond the configured "
                           "maximum output size (decompression bomb)",
                           sectionIndex, instrOffset, end));
        return false;
    }
    return true;
}

bool readArgumentCount(BeReader& reader, std::uint64_t& value,
                       std::vector<Alert>& alerts, std::uint32_t sectionIndex,
                       std::size_t instrOffset) {
    std::size_t consumed = 0;
    if (readVCount(reader, value, consumed)) return true;
    const bool truncated = !reader.ok() || reader.remaining() == 0;
    addAlert(alerts,
             makeAlert(truncated ? AlertCode::PidataTruncatedArgument
                                 : AlertCode::PidataCountOverflow,
                       AlertSeverity::Error,
                       truncated ? "PIData variable-length argument is truncated"
                                 : "PIData variable-length count is too large",
                       sectionIndex, instrOffset));
    return false;
}

}  // namespace

PidataExpandResult expandPidata(const std::uint8_t* stream, std::size_t streamSize,
                                std::uint32_t unpackedLimit,
                                const ScanOptions& options,
                                std::uint32_t sectionIndex) {
    PidataExpandResult result;
    if (stream == nullptr || streamSize == 0) {
        result.ok = true;  // Empty compressed stream expands to nothing.
        return result;
    }

    std::vector<Alert>& alerts = result.alerts;
    std::vector<std::uint8_t>& out = result.output;

    try {
        BeReader reader(stream, streamSize);

        while (reader.remaining() > 0) {
            const std::size_t instrOffset = reader.position();
            std::uint8_t instructionByte = 0;
            if (!reader.readU8(instructionByte)) {
                addAlert(alerts,
                         makeAlert(AlertCode::PidataTruncatedInstruction,
                                   AlertSeverity::Error,
                                   "PIData instruction byte is truncated",
                                   sectionIndex, instrOffset));
                break;
            }

            const std::uint8_t opcode = static_cast<std::uint8_t>(instructionByte >> 5);
            const std::uint8_t count5 = static_cast<std::uint8_t>(instructionByte & 0x1Fu);

            // Undefined opcodes are reported before consuming any arguments.
            if (opcode > detail::kPidataRepeatZero) {
                addAlert(alerts,
                         makeAlert(AlertCode::PidataUnknownOpcode,
                                   AlertSeverity::Error,
                                   "Unknown PIData opcode",
                                   sectionIndex, instrOffset, opcode));
                break;
            }

            std::uint64_t firstCount = count5;
            if (count5 == 0) {
                if (!readArgumentCount(reader, firstCount, alerts, sectionIndex,
                                       instrOffset)) {
                    break;
                }
            }
            ++result.instructionsDecoded;

            bool abortStream = false;

            switch (opcode) {
                case detail::kPidataZero: {
                    // Zero fill `firstCount` bytes.
                    if (!checkGrowth(alerts, out.size(), firstCount, unpackedLimit,
                                     options.maxPidataExpansion, sectionIndex,
                                     instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    out.insert(out.end(), static_cast<std::size_t>(firstCount), 0);
                    break;
                }

                case detail::kPidataBlock: {
                    // Block copy: `firstCount` literal bytes follow.
                    if (firstCount > reader.remaining()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataTruncatedLiteralData,
                                           AlertSeverity::Error,
                                           "PIData blockCopy literal data is truncated",
                                           sectionIndex, instrOffset, firstCount));
                        abortStream = true;
                        break;
                    }
                    if (!checkGrowth(alerts, out.size(), firstCount, unpackedLimit,
                                     options.maxPidataExpansion, sectionIndex,
                                     instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint8_t* literal = reader.current();
                    out.insert(out.end(), literal, literal + firstCount);
                    reader.skip(static_cast<std::size_t>(firstCount));
                    break;
                }

                case detail::kPidataRepeat: {
                    // repeatedBlock: repeat `blockSize` bytes (firstCount)
                    // `repeatField + 1` times (stored count is actual - 1).
                    std::uint64_t repeatField = 0;
                    if (!readArgumentCount(reader, repeatField, alerts, sectionIndex,
                                           instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    if (repeatField == std::numeric_limits<std::uint64_t>::max()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData repeatedBlock count overflows",
                                           sectionIndex, instrOffset, repeatField));
                        abortStream = true;
                        break;
                    }
                    const std::uint64_t repeatTimes = repeatField + 1;
                    if (firstCount > reader.remaining()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataTruncatedLiteralData,
                                           AlertSeverity::Error,
                                           "PIData repeatedBlock pattern is truncated",
                                           sectionIndex, instrOffset, firstCount));
                        abortStream = true;
                        break;
                    }
                    std::uint64_t planned = 0;
                    if (mulU64(firstCount, repeatTimes, planned)) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData repeatedBlock expansion size overflows",
                                           sectionIndex, instrOffset));
                        abortStream = true;
                        break;
                    }
                    if (!checkGrowth(alerts, out.size(), planned, unpackedLimit,
                                     options.maxPidataExpansion, sectionIndex,
                                     instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint8_t* pattern = reader.current();
                    const std::size_t blockSize = static_cast<std::size_t>(firstCount);
                    for (std::uint64_t i = 0; i < repeatTimes; ++i) {
                        out.insert(out.end(), pattern, pattern + blockSize);
                    }
                    reader.skip(blockSize);
                    break;
                }

                case detail::kPidataRepeatBlock: {
                    // interleaveRepeatBlockWithBlockCopy:
                    //   firstCount = commonSize (5-bit / first VLQ)
                    //   next VLQ   = customSize
                    //   next VLQ   = repeatCount (actual)
                    // Raw data: commonSize common bytes followed by
                    // customSize * repeatCount custom bytes.
                    std::uint64_t customSize = 0;
                    std::uint64_t repeatCount = 0;
                    if (!readArgumentCount(reader, customSize, alerts, sectionIndex,
                                           instrOffset) ||
                        !readArgumentCount(reader, repeatCount, alerts, sectionIndex,
                                           instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint64_t commonSize = firstCount;
                    std::uint64_t rawCustom = 0;
                    std::uint64_t commonPart = 0;
                    std::uint64_t customPart = 0;
                    std::uint64_t outputSize = 0;
                    std::uint64_t rawNeeded = 0;
                    if (mulU64(customSize, repeatCount, rawCustom) ||
                        mulU64(repeatCount + 1, commonSize, commonPart) ||
                        mulU64(customSize, repeatCount, customPart) ||
                        mulU64(commonSize, 1, rawNeeded)) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlock count overflows",
                                           sectionIndex, instrOffset));
                        abortStream = true;
                        break;
                    }
                    if (repeatCount == std::numeric_limits<std::uint64_t>::max()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlock repeat count overflows",
                                           sectionIndex, instrOffset));
                        abortStream = true;
                        break;
                    }
                    outputSize = commonPart + customPart;
                    rawNeeded = commonSize + rawCustom;
                    if (rawNeeded > reader.remaining()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataTruncatedLiteralData,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlock raw data is truncated",
                                           sectionIndex, instrOffset, rawNeeded));
                        abortStream = true;
                        break;
                    }
                    if (!checkGrowth(alerts, out.size(), outputSize, unpackedLimit,
                                     options.maxPidataExpansion, sectionIndex,
                                     instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint8_t* common = reader.current();
                    const std::uint8_t* custom = common + commonSize;
                    const std::size_t commonLen = static_cast<std::size_t>(commonSize);
                    const std::size_t customLen = static_cast<std::size_t>(customSize);
                    for (std::uint64_t i = 0; i < repeatCount; ++i) {
                        out.insert(out.end(), common, common + commonLen);
                        const std::uint8_t* customBlock =
                            custom + static_cast<std::size_t>(i) * customLen;
                        out.insert(out.end(), customBlock, customBlock + customLen);
                    }
                    out.insert(out.end(), common, common + commonLen);
                    reader.skip(static_cast<std::size_t>(rawNeeded));
                    break;
                }

                case detail::kPidataRepeatZero: {
                    // interleaveRepeatBlockWithZero: same parameters, but the
                    // common pattern is commonSize zero bytes (no raw common).
                    std::uint64_t customSize = 0;
                    std::uint64_t repeatCount = 0;
                    if (!readArgumentCount(reader, customSize, alerts, sectionIndex,
                                           instrOffset) ||
                        !readArgumentCount(reader, repeatCount, alerts, sectionIndex,
                                           instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint64_t commonSize = firstCount;
                    std::uint64_t rawCustom = 0;
                    std::uint64_t commonPart = 0;
                    std::uint64_t customPart = 0;
                    std::uint64_t outputSize = 0;
                    if (mulU64(customSize, repeatCount, rawCustom) ||
                        mulU64(repeatCount + 1, commonSize, commonPart) ||
                        mulU64(customSize, repeatCount, customPart)) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlockWithZero count overflows",
                                           sectionIndex, instrOffset));
                        abortStream = true;
                        break;
                    }
                    if (repeatCount == std::numeric_limits<std::uint64_t>::max()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataCountOverflow,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlockWithZero repeat count overflows",
                                           sectionIndex, instrOffset));
                        abortStream = true;
                        break;
                    }
                    outputSize = commonPart + customPart;
                    if (rawCustom > reader.remaining()) {
                        addAlert(alerts,
                                 makeAlert(AlertCode::PidataTruncatedLiteralData,
                                           AlertSeverity::Error,
                                           "PIData interleaveRepeatBlockWithZero custom data is truncated",
                                           sectionIndex, instrOffset, rawCustom));
                        abortStream = true;
                        break;
                    }
                    if (!checkGrowth(alerts, out.size(), outputSize, unpackedLimit,
                                     options.maxPidataExpansion, sectionIndex,
                                     instrOffset)) {
                        abortStream = true;
                        break;
                    }
                    const std::uint8_t* custom = reader.current();
                    const std::size_t commonLen = static_cast<std::size_t>(commonSize);
                    const std::size_t customLen = static_cast<std::size_t>(customSize);
                    for (std::uint64_t i = 0; i < repeatCount; ++i) {
                        out.insert(out.end(), commonLen, 0);
                        const std::uint8_t* customBlock =
                            custom + static_cast<std::size_t>(i) * customLen;
                        out.insert(out.end(), customBlock, customBlock + customLen);
                    }
                    out.insert(out.end(), commonLen, 0);
                    reader.skip(static_cast<std::size_t>(rawCustom));
                    break;
                }

                default:
                    addAlert(alerts,
                             makeAlert(AlertCode::PidataUnknownOpcode,
                                       AlertSeverity::Error,
                                       "Unknown PIData opcode",
                                       sectionIndex, instrOffset, opcode));
                    abortStream = true;
                    break;
            }

            if (abortStream) break;
        }

        result.ok = alerts.empty();
        return result;
    } catch (const std::exception& ex) {
        addAlert(alerts,
                 makeAlert(AlertCode::PidataBombDetected, AlertSeverity::Critical,
                           std::string("PIData expansion aborted: ") + ex.what(),
                           sectionIndex));
        result.ok = false;
        return result;
    }
}

}  // namespace pef
