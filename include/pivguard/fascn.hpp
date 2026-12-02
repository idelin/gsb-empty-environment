// FASC-N (Federal Agency Smart Credential Number) codec.
//
// The CHUID tag 0x30 value is a fixed 25-byte (200-bit) FASC-N carrying 40
// five-bit characters. Each five-bit character encodes either a BCD digit
// (4 data bits + odd parity) or one of the magnetic-stripe style control
// codes Start Sentinel (11010), Field Separator (10110) and End Sentinel
// (11111). Bits are packed MSB-first across the 25 octets; within a digit the
// BCD nibble is transmitted least-significant bit first followed by the odd
// parity bit (the convention used by PIV tooling such as YubiKey's _bcd).
//
// Canonical 40-character profile implemented here (counts match the FASC-N
// definition: 32 meaningful data digits + 1 LRC + 7 control characters):
//
//   index  0        Start Sentinel            11010
//   index  1..4     Agency Code (4 digits)
//   index  5        Field Separator           10110
//   index  6..11    System / Organizational Code (6 digits)
//   index  12       Field Separator
//   index  13..26   Credential / Person Number (14 digits)
//   index  27       Field Separator
//   index  28..31   Credential Series (4 digits)
//   index  32       Field Separator
//   index  33..36   Individual Credential Issue (4 digits)
//   index  37       Field Separator
//   index  38       End Sentinel               11111
//   index  39       LRC (longitudinal redundancy check)
//
// The LRC is the longitudinal XOR of the preceding 39 five-bit codes
// (equivalently XOR of all 40 codes is zero). Every character, including the
// LRC, must carry odd per-character parity.
#pragma once

#include "pivguard/result.hpp"

#include <array>
#include <string>

namespace pivguard {

constexpr std::size_t kFascnLength = 25;
constexpr std::size_t kFascnCharacterCount = 40;

constexpr Byte kFascnStartSentinel = 0b11010;  // 0x1A
constexpr Byte kFascnFieldSeparator = 0b10110;  // 0x16
constexpr Byte kFascnEndSentinel = 0b11111;   // 0x1F

struct FascnFields {
    std::string agencyCode;        // exactly 4 digits
    std::string systemCode;        // exactly 6 digits
    std::string credentialNumber;  // exactly 14 digits
    std::string credentialSeries;  // exactly 4 digits
    std::string individualIssue;   // exactly 4 digits
};

struct FascnInfo {
    std::array<Byte, kFascnLength> raw{};
    std::array<Byte, kFascnCharacterCount> codes{};
    // Decoded BCD digit for digit positions; -1 for control positions or when
    // the code is not a valid digit encoding.
    std::array<int, kFascnCharacterCount> digits{};

    bool perCharacterParityOk = false;
    bool startSentinelOk = false;
    bool endSentinelOk = false;
    bool separatorsOk = false;
    bool lrcOk = false;

    Byte lrcExpectedCode = 0;
    Byte lrcActualCode = 0;
    int lrcDigit = -1;

    // The 32 meaningful data digits concatenated in field order.
    std::string dataDigits;

    bool fullyValid() const {
        return perCharacterParityOk && startSentinelOk && endSentinelOk &&
               separatorsOk && lrcOk;
    }
};

class FascnCodec {
public:
    // Encode a canonical, self-consistent FASC-N (parity + LRC filled in).
    // Returns failure if a field has the wrong width or non-digit characters.
    static VerifyResult encode(const FascnFields& fields,
                                std::array<Byte, kFascnLength>& out);

    // Validate raw 25-byte FASC-N and optionally populate `info`.
    static VerifyResult validate(const Byte* raw, std::size_t length,
                                 FascnInfo* info = nullptr);
    static VerifyResult validate(const std::array<Byte, kFascnLength>& raw,
                                 FascnInfo* info = nullptr) {
        return validate(raw.data(), raw.size(), info);
    }

    // Odd parity over the five bits of a character code.
    static bool hasOddParity(Byte fiveBitCode) noexcept;

    // Map a decimal digit 0..9 to its 5-bit odd-parity stream code using the
    // reversed-BCD + parity convention. Returns 0xFF for out-of-range digits.
    static Byte encodeDigitCode(int digit) noexcept;

    // Inverse of encodeDigitCode. Returns false when `code` is not one of the
    // ten valid odd-parity BCD digit codes (parity is checked first).
    static bool decodeDigitCode(Byte code, int& digit) noexcept;

    // Pack 40 five-bit codes (MSB-first) into 25 bytes.
    static std::array<Byte, kFascnLength> packCodes(
        const std::array<Byte, kFascnCharacterCount>& codes);

    // Unpack 25 bytes into 40 five-bit codes (MSB-first).
    static std::array<Byte, kFascnCharacterCount> unpackCodes(
        const std::array<Byte, kFascnLength>& raw);

    // Longitudinal XOR of the first 39 codes (the expected LRC code).
    static Byte computeLrcCode(
        const std::array<Byte, kFascnCharacterCount>& codes);
};

}  // namespace pivguard
