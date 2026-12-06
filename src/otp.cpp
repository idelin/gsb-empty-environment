#include "gsb/yubi_otp/otp.hpp"

#include "gsb/yubi_otp/crc16.hpp"

namespace gsb::yubi {

uint16_t load_le_u16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

void store_le_u16(uint8_t* p, uint16_t value) noexcept {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

uint32_t load_le_u24(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16);
}

void store_le_u24(uint8_t* p, uint32_t value) noexcept {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
}

OtpPlaintext otp_parse_plaintext(const PlaintextBlock& bytes) noexcept {
  OtpPlaintext out;
  for (std::size_t i = 0; i < kUidBytes; ++i) out.uid[i] = bytes[i];
  out.use_ctr = load_le_u16(bytes.data() + 6);
  for (std::size_t i = 0; i < kTimestampBytes; ++i)
    out.timestamp_raw[i] = bytes[8 + i];
  out.session_ctr = bytes[11];
  out.random[0] = bytes[12];
  out.random[1] = bytes[13];
  out.crc_stored = load_le_u16(bytes.data() + 14);
  return out;
}

void otp_seal_plaintext(const OtpPlaintext& fields, PlaintextBlock& out) noexcept {
  for (std::size_t i = 0; i < kUidBytes; ++i) out[i] = fields.uid[i];
  store_le_u16(out.data() + 6, fields.use_ctr);
  store_le_u24(out.data() + 8, fields.timestamp_8hz());
  out[11] = fields.session_ctr;
  out[12] = fields.random[0];
  out[13] = fields.random[1];

  // YubiKey 线格式约定（经真实令牌向量核实）：CRC 字段存放 CRC 寄存器原值的
  // 按位取反（ISO 13239 HDLC FCS 约定），小端；接收方对完整 16 字节再跑同一
  // 反射 CRC 例程，剩余值恰为 0xF0B8。
  const uint16_t crc_register = crc16_iso13239(out.data(), 14);
  store_le_u16(out.data() + 14, static_cast<uint16_t>(crc_register ^ 0xFFFFu));
}

}  // namespace gsb::yubi
