#pragma once

#include <cstdint>

#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// AES 解密后的 16 字节 YubiKey OTP 明文结构体（线格式，全部多字节整数为小端）：
//   偏移  长度  字段
//   0     6    私有 UID（绑定的私密标识）
//   6     2    use_ctr（非易失使用计数器，小端 uint16）
//   8     3    时间戳（24-bit，8 Hz  tick，小端）
//   11    1    session_ctr（易失会话计数器，0..255）
//   12    2    随机数
//   14    2    CRC-16/ISO-IEC-13239（小端；线格式为 CRC 寄存器值的按位取反，
//              覆盖前 14 字节；整帧剩余值校验常量为 0xF0B8）
struct OtpPlaintext {
  PrivateUid uid{};
  uint16_t use_ctr = 0;
  uint8_t timestamp_raw[kTimestampBytes] = {0, 0, 0};
  uint8_t session_ctr = 0;
  std::array<uint8_t, kRandomBytes> random{};
  uint16_t crc_stored = 0;  // 从线格式解析出的 CRC（小端）

  // 24-bit 小端时间戳原始计数值（单位 1/8 秒）。
  uint32_t timestamp_8hz() const noexcept {
    return static_cast<uint32_t>(timestamp_raw[0]) |
           (static_cast<uint32_t>(timestamp_raw[1]) << 8) |
           (static_cast<uint32_t>(timestamp_raw[2]) << 16);
  }
};

// 从 16 字节明文按固定偏移解析字段（不做 CRC 校验，CRC 由 crc16 模块负责）。
OtpPlaintext otp_parse_plaintext(const PlaintextBlock& bytes) noexcept;

// 按线格式序列化字段并写入 CRC 字段（寄存器值取反后小端）。
// 封包后的 16 字节必满足 crc16_iso13239(整帧) == 0xF0B8，可被核验器接受。
void otp_seal_plaintext(const OtpPlaintext& fields, PlaintextBlock& out) noexcept;

// 小端读写辅助。
uint16_t load_le_u16(const uint8_t* p) noexcept;
void store_le_u16(uint8_t* p, uint16_t value) noexcept;
uint32_t load_le_u24(const uint8_t* p) noexcept;
void store_le_u24(uint8_t* p, uint32_t value) noexcept;

}  // namespace gsb::yubi
