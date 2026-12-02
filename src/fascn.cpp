#include "pivguard/fascn.hpp"

namespace pivguard {

bool FascnCodec::hasOddParity(Byte fiveBitCode) noexcept {
    int ones = 0;
    for (int bit = 0; bit < 5; ++bit) {
        ones += (fiveBitCode >> bit) & 0x01;
    }
    return (ones & 1) == 1;
}

Byte FascnCodec::encodeDigitCode(int digit) noexcept {
    if (digit < 0 || digit > 9) {
        return 0xFF;
    }
    // Standard BCD nibble bits b3 b2 b1 b0 (MSB-first). The FASC-N stream
    // transmits the data nibble least-significant bit first: b0 b1 b2 b3.
    const int b0 = digit & 1;
    const int b1 = (digit >> 1) & 1;
    const int b2 = (digit >> 2) & 1;
    const int b3 = (digit >> 3) & 1;
    const int dataOnes = b0 + b1 + b2 + b3;
    // Odd parity bit makes the complete 5-bit character have an odd popcount.
    const int parity = (dataOnes + 1) & 1;

    Byte code = 0;
    const int streamBits[5] = {b0, b1, b2, b3, parity};
    for (int bit : streamBits) {
        code = static_cast<Byte>((code << 1) | static_cast<Byte>(bit));
    }
    return code;
}

bool FascnCodec::decodeDigitCode(Byte code, int& digit) noexcept {
    if (!hasOddParity(code)) {
        return false;
    }
    // The first four stream bits are the reversed BCD nibble; reverse them to
    // recover the standard BCD value.
    Byte reversedNibble = static_cast<Byte>((code >> 1) & 0x0F);
    Byte nibble = 0;
    for (int i = 0; i < 4; ++i) {
        nibble |= static_cast<Byte>(((reversedNibble >> i) & 1) << (3 - i));
    }
    if (nibble > 9) {
        return false;
    }
    if (encodeDigitCode(nibble) != code) {
        return false;  // parity/data combination not a canonical digit code
    }
    digit = nibble;
    return true;
}

std::array<Byte, kFascnCharacterCount> FascnCodec::unpackCodes(
    const std::array<Byte, kFascnLength>& raw) {
    std::array<Byte, kFascnCharacterCount> codes{};
    for (std::size_t i = 0; i < kFascnCharacterCount; ++i) {
        Byte code = 0;
        for (std::size_t bit = 0; bit < 5; ++bit) {
            const std::size_t streamPosition = i * 5 + bit;
            const std::size_t byteIndex = streamPosition / 8;
            const int bitInByte = static_cast<int>(7 - (streamPosition % 8));
            const int value = (raw[byteIndex] >> bitInByte) & 0x01;
            code = static_cast<Byte>((code << 1) | static_cast<Byte>(value));
        }
        codes[i] = code;
    }
    return codes;
}

std::array<Byte, kFascnLength> FascnCodec::packCodes(
    const std::array<Byte, kFascnCharacterCount>& codes) {
    std::array<Byte, kFascnLength> raw{};
    std::size_t streamPosition = 0;
    for (Byte code : codes) {
        for (int bit = 4; bit >= 0; --bit) {
            const std::size_t byteIndex = streamPosition / 8;
            const int bitInByte = static_cast<int>(7 - (streamPosition % 8));
            if (((code >> bit) & 0x01) != 0) {
                raw[byteIndex] |= static_cast<Byte>(1u << bitInByte);
            }
            ++streamPosition;
        }
    }
    return raw;
}

Byte FascnCodec::computeLrcCode(
    const std::array<Byte, kFascnCharacterCount>& codes) {
    Byte lrc = 0;
    for (std::size_t i = 0; i + 1 < kFascnCharacterCount; ++i) {
        lrc = static_cast<Byte>(lrc ^ codes[i]);
    }
    return lrc;
}

namespace {

VerifyResult requireDigits(const std::string& value, std::size_t expectedWidth,
                           const char* fieldName) {
    if (value.size() != expectedWidth) {
        return VerifyResult::failure(
            ErrorCode::InvalidArgument,
            std::string("FASC-N field ") + fieldName + " must be exactly " +
                std::to_string(expectedWidth) + " digits",
            "actual length=" + std::to_string(value.size()));
    }
    for (char c : value) {
        if (c < '0' || c > '9') {
            return VerifyResult::failure(
                ErrorCode::InvalidArgument,
                std::string("FASC-N field ") + fieldName + " contains a non-digit");
        }
    }
    return VerifyResult::success();
}

// Digit-position ranges in the canonical 40-character profile.
constexpr std::size_t kAgencyStart = 1;
constexpr std::size_t kAgencyWidth = 4;
constexpr std::size_t kSystemStart = 6;
constexpr std::size_t kSystemWidth = 6;
constexpr std::size_t kCredentialStart = 13;
constexpr std::size_t kCredentialWidth = 14;
constexpr std::size_t kSeriesStart = 28;
constexpr std::size_t kSeriesWidth = 4;
constexpr std::size_t kIssueStart = 33;
constexpr std::size_t kIssueWidth = 4;

void fillDigits(std::array<Byte, kFascnCharacterCount>& codes,
                 std::size_t start, const std::string& digits) {
    for (std::size_t i = 0; i < digits.size(); ++i) {
        codes[start + i] = FascnCodec::encodeDigitCode(digits[i] - '0');
    }
}

void appendDataDigits(const FascnInfo& info, std::string& out) {
    const auto append = [&](std::size_t start, std::size_t width) {
        for (std::size_t i = 0; i < width; ++i) {
            const int digit = info.digits[start + i];
            if (digit >= 0 && digit <= 9) {
                out.push_back(static_cast<char>('0' + digit));
            }
        }
    };
    append(kAgencyStart, kAgencyWidth);
    append(kSystemStart, kSystemWidth);
    append(kCredentialStart, kCredentialWidth);
    append(kSeriesStart, kSeriesWidth);
    append(kIssueStart, kIssueWidth);
}

}  // namespace

VerifyResult FascnCodec::encode(const FascnFields& fields,
                                std::array<Byte, kFascnLength>& out) {
    VerifyResult result = requireDigits(fields.agencyCode, kAgencyWidth, "agencyCode");
    if (!result.ok()) return result;
    result = requireDigits(fields.systemCode, kSystemWidth, "systemCode");
    if (!result.ok()) return result;
    result = requireDigits(fields.credentialNumber, kCredentialWidth, "credentialNumber");
    if (!result.ok()) return result;
    result = requireDigits(fields.credentialSeries, kSeriesWidth, "credentialSeries");
    if (!result.ok()) return result;
    result = requireDigits(fields.individualIssue, kIssueWidth, "individualIssue");
    if (!result.ok()) return result;

    std::array<Byte, kFascnCharacterCount> codes{};
    codes[0] = kFascnStartSentinel;
    codes[5] = kFascnFieldSeparator;
    codes[12] = kFascnFieldSeparator;
    codes[27] = kFascnFieldSeparator;
    codes[32] = kFascnFieldSeparator;
    codes[37] = kFascnFieldSeparator;
    codes[38] = kFascnEndSentinel;

    fillDigits(codes, kAgencyStart, fields.agencyCode);
    fillDigits(codes, kSystemStart, fields.systemCode);
    fillDigits(codes, kCredentialStart, fields.credentialNumber);
    fillDigits(codes, kSeriesStart, fields.credentialSeries);
    fillDigits(codes, kIssueStart, fields.individualIssue);

    codes[39] = computeLrcCode(codes);
    out = packCodes(codes);

    FascnInfo check;
    VerifyResult validated = validate(out.data(), out.size(), &check);
    if (!validated.ok()) {
        return VerifyResult::failure(ErrorCode::InternalError,
                                     "encoded FASC-N failed self-validation: " +
                                         validated.toString());
    }
    return VerifyResult::success("FASC-N encoded");
}

VerifyResult FascnCodec::validate(const Byte* raw, std::size_t length,
                                  FascnInfo* info) {
    if (raw == nullptr) {
        return VerifyResult::failure(ErrorCode::InvalidArgument, "null FASC-N data");
    }
    if (length != kFascnLength) {
        return VerifyResult::failure(
            ErrorCode::FascnLength,
            "FASC-N must be exactly 25 bytes",
            "actual length=" + std::to_string(length));
    }

    std::array<Byte, kFascnLength> rawArray{};
    std::copy(raw, raw + length, rawArray.begin());
    const std::array<Byte, kFascnCharacterCount> codes = unpackCodes(rawArray);

    FascnInfo local;
    local.raw = rawArray;
    local.codes = codes;
    local.digits.fill(-1);

    bool parityOk = true;
    for (Byte code : codes) {
        if (!hasOddParity(code)) {
            parityOk = false;
            break;
        }
    }
    local.perCharacterParityOk = parityOk;
    if (info != nullptr) {
        *info = local;
    }
    if (!parityOk) {
        return VerifyResult::failure(
            ErrorCode::FascnParity,
            "FASC-N 5-bit character fails odd parity (bit tampering or framing error)");
    }

    local.startSentinelOk = (codes[0] == kFascnStartSentinel);
    if (info != nullptr) info->startSentinelOk = local.startSentinelOk;
    if (!local.startSentinelOk) {
        return VerifyResult::failure(
            ErrorCode::FascnStartSentinel,
            "FASC-N start sentinel must be 11010 (0x1A)",
            "first code=0x" + toHex(&codes[0], 1));
    }

    local.separatorsOk =
        codes[5] == kFascnFieldSeparator && codes[12] == kFascnFieldSeparator &&
        codes[27] == kFascnFieldSeparator && codes[32] == kFascnFieldSeparator &&
        codes[37] == kFascnFieldSeparator;
    if (info != nullptr) info->separatorsOk = local.separatorsOk;
    if (!local.separatorsOk) {
        return VerifyResult::failure(ErrorCode::FascnSeparator,
                                     "FASC-N field separator (10110) missing at a "
                                     "canonical position");
    }

    local.endSentinelOk = (codes[38] == kFascnEndSentinel);
    if (info != nullptr) info->endSentinelOk = local.endSentinelOk;
    if (!local.endSentinelOk) {
        return VerifyResult::failure(
            ErrorCode::FascnEndSentinel,
            "FASC-N end sentinel must be 11111 (0x1F) at character 39",
            "code at index 38=0x" + toHex(&codes[38], 1));
    }

    // Decode every digit position.
    const std::size_t digitRanges[][2] = {
        {kAgencyStart, kAgencyWidth}, {kSystemStart, kSystemWidth},
        {kCredentialStart, kCredentialWidth}, {kSeriesStart, kSeriesWidth},
        {kIssueStart, kIssueWidth}};
    for (const auto& range : digitRanges) {
        for (std::size_t i = 0; i < range[1]; ++i) {
            const std::size_t index = range[0] + i;
            int digit = -1;
            if (!decodeDigitCode(codes[index], digit)) {
                if (info != nullptr) {
                    info->digits[index] = -1;
                }
                return VerifyResult::failure(
                    ErrorCode::FascnDigit,
                    "FASC-N data character is not a valid 5-bit BCD digit",
                    "index=" + std::to_string(index) +
                        " code=0x" + toHex(&codes[index], 1));
            }
            local.digits[index] = digit;
            if (info != nullptr) {
                info->digits[index] = digit;
            }
        }
    }

    local.lrcExpectedCode = computeLrcCode(codes);
    local.lrcActualCode = codes[39];
    int lrcDigit = -1;
    decodeDigitCode(codes[39], lrcDigit);  // may be a non-digit odd code; that is informational
    local.lrcDigit = lrcDigit;
    local.lrcOk = (local.lrcActualCode == local.lrcExpectedCode);
    appendDataDigits(local, local.dataDigits);

    if (info != nullptr) {
        info->lrcExpectedCode = local.lrcExpectedCode;
        info->lrcActualCode = local.lrcActualCode;
        info->lrcDigit = local.lrcDigit;
        info->lrcOk = local.lrcOk;
        info->dataDigits = local.dataDigits;
    }

    if (!local.lrcOk) {
        return VerifyResult::failure(
            ErrorCode::FascnLrc,
            "FASC-N longitudinal redundancy check mismatch (payload altered without "
            "updating LRC)",
            "expected=0x" + toHex(&local.lrcExpectedCode, 1) +
                " actual=0x" + toHex(&local.lrcActualCode, 1));
    }

    return VerifyResult::success("FASC-N valid");
}

}  // namespace pivguard
