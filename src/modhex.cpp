#include "gsb/yubi_otp/modhex.hpp"

#include <array>

namespace gsb::yubi {

namespace {

// 256 项查表：下标为 unsigned char，值为 nibble 0..15；非法为 -1。
struct ModHexTable {
  int8_t value[256];
  constexpr ModHexTable() : value{} {
    for (int i = 0; i < 256; ++i) value[i] = -1;
    for (int nibble = 0; nibble < static_cast<int>(kModHexAlphabet.size()); ++nibble) {
      value[static_cast<unsigned char>(kModHexAlphabet[static_cast<std::size_t>(nibble)])] =
          static_cast<int8_t>(nibble);
    }
  }
};

constexpr ModHexTable kTable{};

}  // namespace

uint8_t modhex_char_value(char c) noexcept {
  const int v = kTable.value[static_cast<unsigned char>(c)];
  return v < 0 ? 0xFFu : static_cast<uint8_t>(v);
}

bool is_modhex_char(char c) noexcept { return modhex_char_value(c) != 0xFFu; }

Error modhex_decode(std::string_view text, std::vector<uint8_t>& out, std::size_t* bad_index) {
  out.clear();
  if ((text.size() & 1U) != 0) {
    if (bad_index) *bad_index = text.size();
    return Error::InvalidModHexChar;
  }
  out.resize(text.size() / 2);
  for (std::size_t i = 0; i < text.size(); i += 2) {
    const int high = kTable.value[static_cast<unsigned char>(text[i])];
    const int low = kTable.value[static_cast<unsigned char>(text[i + 1])];
    if (high < 0 || low < 0) {
      if (bad_index) *bad_index = (high < 0 ? i : i + 1);
      out.clear();
      return Error::InvalidModHexChar;
    }
    out[i / 2] = static_cast<uint8_t>((high << 4) | low);
  }
  return Error::Ok;
}

Error modhex_decode_otp(std::string_view otp, DecodedOtp& out, std::size_t* bad_index) {
  if (otp.size() != kOtpTextLength) {
    if (bad_index) *bad_index = otp.size();
    return Error::InvalidOtpLength;
  }
  for (std::size_t i = 0; i < kOtpTextLength; ++i) {
    if (kTable.value[static_cast<unsigned char>(otp[i])] < 0) {
      if (bad_index) *bad_index = i;
      return Error::InvalidModHexChar;
    }
  }
  for (std::size_t i = 0; i < kDecodedOtpBytes; ++i) {
    const int high = kTable.value[static_cast<unsigned char>(otp[2 * i])];
    const int low = kTable.value[static_cast<unsigned char>(otp[2 * i + 1])];
    out[i] = static_cast<uint8_t>((high << 4) | low);
  }
  return Error::Ok;
}

std::string modhex_encode(const uint8_t* bytes, std::size_t length) {
  std::string result;
  result.resize(length * 2);
  for (std::size_t i = 0; i < length; ++i) {
    result[2 * i] = kModHexAlphabet[static_cast<std::size_t>(bytes[i] >> 4)];
    result[2 * i + 1] = kModHexAlphabet[static_cast<std::size_t>(bytes[i] & 0x0F)];
  }
  return result;
}

std::string modhex_encode(const PublicId& public_id, const PlaintextBlock& ciphertext) {
  std::array<uint8_t, kDecodedOtpBytes> raw{};
  for (std::size_t i = 0; i < kPublicIdBytes; ++i) raw[i] = public_id[i];
  for (std::size_t i = 0; i < kPlaintextBytes; ++i) raw[kPublicIdBytes + i] = ciphertext[i];
  return modhex_encode(raw.data(), raw.size());
}

}  // namespace gsb::yubi
