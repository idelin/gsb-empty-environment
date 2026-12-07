#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "calypso/common.hpp"

namespace calypso {

constexpr Byte kClaCalypso = 0x80;

namespace Ins {
constexpr Byte kOpenSecureSession = 0x8A;
constexpr Byte kCloseSecureSession = 0x8E;
constexpr Byte kAbortSecureSession = 0x8C;
constexpr Byte kReadRecord = 0xB2;
constexpr Byte kUpdateRecord = 0xDC;
constexpr Byte kAppendRecord = 0xE2;
constexpr Byte kDecreaseRecord = 0xD9;
}  // namespace Ins

namespace Sw {
constexpr std::uint16_t kOk = 0x9000;
constexpr std::uint16_t kWrongLength = 0x6700;
constexpr std::uint16_t kSecurityStatusNotSatisfied = 0x6982;
constexpr std::uint16_t kConditionsNotSatisfied = 0x6985;
constexpr std::uint16_t kDataInvalid = 0x6A80;
constexpr std::uint16_t kFileNotFound = 0x6A82;
constexpr std::uint16_t kRecordNotFound = 0x6A83;
constexpr std::uint16_t kInstructionNotSupported = 0x6D00;
constexpr std::uint16_t kClaNotSupported = 0x6E00;
constexpr std::uint16_t kTruncated = 0x6B00;
}  // namespace Sw

struct CommandApdu {
    Byte cla = kClaCalypso;
    Byte ins = 0;
    Byte p1 = 0;
    Byte p2 = 0;
    Bytes data;

    // Requested response length in bytes. A short Le value of 0 represents 256.
    // Extended Le 0x0000 represents 65536.
    std::optional<std::size_t> le;
    bool extended_lc = false;
    bool extended_le = false;

    Bytes encode() const;

    static CommandApdu decode(const Bytes& frame);
    static CommandApdu decode(const Byte* frame, std::size_t size);
};

struct ResponseApdu {
    Bytes data;
    std::uint16_t sw = Sw::kOk;

    Byte sw1() const noexcept { return static_cast<Byte>(sw >> 8); }
    Byte sw2() const noexcept { return static_cast<Byte>(sw & 0xFF); }
    bool success() const noexcept { return sw == Sw::kOk; }

    Bytes encode() const;

    static ResponseApdu decode(const Bytes& frame);
    static ResponseApdu decode(const Byte* frame, std::size_t size);
};

std::string apduDescribe(const Bytes& frame);

}  // namespace calypso
