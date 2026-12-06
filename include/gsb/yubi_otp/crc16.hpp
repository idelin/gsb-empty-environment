#pragma once

#include <cstddef>
#include <cstdint>

#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// ISO/IEC 13239（HDLC）CRC-16：
//   多项式 0x1021（反射形式 0x8408），初值 0xFFFF，输入/输出按位反射，
//   本实现返回移位寄存器原始值（不做最终异或）。YubiKey OTP 的校验约定是：
//   对包含末尾 2 字节 CRC 的完整 16 字节明文再跑一次本函数，
//   剩余值（residual）必须恰好等于 0xF0B8。
uint16_t crc16_iso13239(const uint8_t* data, std::size_t length,
                         uint16_t initial = 0xFFFFu) noexcept;

template <std::size_t N>
uint16_t crc16_iso13239(const std::array<uint8_t, N>& data,
                         uint16_t initial = 0xFFFFu) noexcept {
  return crc16_iso13239(data.data(), data.size(), initial);
}

// 校验完整 16 字节 YubiKey 明文的 CRC 剩余值是否为 0xF0B8。
bool yubi_crc_residual_valid(const PlaintextBlock& plaintext) noexcept;

}  // namespace gsb::yubi
