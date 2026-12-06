#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "gsb/yubi_otp/error.hpp"
#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// YubiKey 严格 ModHex 字母表。下标即 nibble 值（0..15）：
//   0->c, 1->b, 2->d, 3->e, 4->f, 5->g, 6->h, 7->i,
//   8->j, 9->k, A->l, B->n, C->r, D->t, E->u, F->v
inline constexpr std::string_view kModHexAlphabet = "cbdefghijklnrtuv";

// 字符 -> nibble 值；非字母表字符返回 0xFF。
uint8_t modhex_char_value(char c) noexcept;

// 仅判断字符是否属于严格字母表（区分大小写，小写之外一律拒绝）。
bool is_modhex_char(char c) noexcept;

// 解码任意偶数长度 ModHex 文本为字节。调用方负责长度语义；
// 遇到非法字符返回 Error::InvalidModHexChar，并可通过 bad_index 拿到字符下标。
Error modhex_decode(std::string_view text, std::vector<uint8_t>& out,
                    std::size_t* bad_index = nullptr);

// 解码恰好 kOtpTextLength(44) 字符的 OTP 文本到 22 字节定长数组，
// 同时校验长度与字母表；bad_index 输出首个非法字符位置。
Error modhex_decode_otp(std::string_view otp, DecodedOtp& out,
                       std::size_t* bad_index = nullptr);

// 字节 -> ModHex 文本（字母表本身全小写，编码结果规范唯一）。
std::string modhex_encode(const uint8_t* bytes, std::size_t length);

template <std::size_t N>
std::string modhex_encode(const std::array<uint8_t, N>& bytes) {
  return modhex_encode(bytes.data(), bytes.size());
}

std::string modhex_encode(const PublicId& public_id, const PlaintextBlock& ciphertext);

}  // namespace gsb::yubi
