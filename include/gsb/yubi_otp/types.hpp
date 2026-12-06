#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace gsb::yubi {

// YubiKey AES-128 OTP 线格式常量（Yubico OTP v1，44 字符 ModHex）。
inline constexpr std::size_t kModHexAlphabetSize = 16;
inline constexpr std::size_t kOtpTextLength = 44;        // 12 字符 Public ID + 32 字符密文
inline constexpr std::size_t kPublicIdTextLength = 12;   // 6 字节 -> 12 ModHex 字符
inline constexpr std::size_t kCipherTextLength = 32;      // 16 字节 -> 32 ModHex 字符

inline constexpr std::size_t kPublicIdBytes = 6;
inline constexpr std::size_t kAesKeyBytes = 16;
inline constexpr std::size_t kPlaintextBytes = 16;
inline constexpr std::size_t kDecodedOtpBytes = kPublicIdBytes + kPlaintextBytes;  // 22

inline constexpr std::size_t kUidBytes = 6;
inline constexpr std::size_t kUseCtrBytes = 2;
inline constexpr std::size_t kTimestampBytes = 3;  // 24-bit、8 Hz
inline constexpr std::size_t kSessionCtrBytes = 1;
inline constexpr std::size_t kRandomBytes = 2;
inline constexpr std::size_t kCrcBytes = 2;

// ISO/IEC 13239（HDLC CRC-16，反射多项式 0x8408）对完整 16 字节明文计算的 CRC 剩余值。
inline constexpr uint16_t kIso13239CrcResidual = 0xF0B8u;

using PublicId = std::array<uint8_t, kPublicIdBytes>;
using AesKey = std::array<uint8_t, kAesKeyBytes>;
using PrivateUid = std::array<uint8_t, kUidBytes>;
using PlaintextBlock = std::array<uint8_t, kPlaintextBytes>;
using DecodedOtp = std::array<uint8_t, kDecodedOtpBytes>;

}  // namespace gsb::yubi
