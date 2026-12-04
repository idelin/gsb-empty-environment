#include "erp6696/erp6696.hpp"

#include <stdexcept>

namespace erp6696 {

std::size_t auth_tag_length(Cryptosuite suite) noexcept {
  return auth_tag_length(static_cast<std::uint8_t>(suite));
}

std::size_t auth_tag_length(std::uint8_t suite_value) noexcept {
  switch (suite_value) {
  case static_cast<std::uint8_t>(Cryptosuite::HmacSha256_64):
    return 8;
  case static_cast<std::uint8_t>(Cryptosuite::HmacSha256_128):
    return 16;
  case static_cast<std::uint8_t>(Cryptosuite::HmacSha256_256):
    return 32;
  default:
    return 0;
  }
}

namespace {

void append_bytes(Bytes &out, std::string_view value) {
  out.insert(out.end(), value.data(), value.data() + value.size());
}

void append_u16_be(Bytes &out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
  out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

} // namespace

Bytes rfc5295_kdf(const Bytes &key, std::string_view label,
                  const Bytes &context, std::size_t output_length) {
  if (output_length == 0 || output_length > 0xffffU) {
    throw std::invalid_argument("erp6696: unsupported KDF output length");
  }

  // S = Label | 0x00 | Context | Length (two-octet big-endian, octets).
  Bytes seed;
  seed.reserve(label.size() + 1 + context.size() + 2);
  append_bytes(seed, label);
  seed.push_back(0x00U);
  seed.insert(seed.end(), context.begin(), context.end());
  append_u16_be(seed, static_cast<std::uint16_t>(output_length));

  // PRF+ (RFC 4306 / RFC 5295 Section 2):
  //   T1 = HMAC(K, S | 0x01)
  //   Ti = HMAC(K, T(i-1) | S | 0x0i)
  Bytes output;
  output.reserve(output_length);
  Bytes previous;
  unsigned counter = 1;
  while (output.size() < output_length) {
    Bytes message;
    message.reserve(previous.size() + seed.size() + 1);
    message.insert(message.end(), previous.begin(), previous.end());
    message.insert(message.end(), seed.begin(), seed.end());
    message.push_back(static_cast<std::uint8_t>(counter & 0xffU));

    const Bytes block = hmac_sha256(key, message);
    output.insert(output.end(), block.begin(), block.end());
    previous = block;
    ++counter;
    if (counter == 0) {
      break; // PRF+ is limited to 255 iterations
    }
  }
  output.resize(output_length);
  return output;
}

Bytes derive_dsrk(const Bytes &emsk, std::string_view realm) {
  Bytes context;
  append_bytes(context, realm);
  return rfc5295_kdf(emsk, kLabelDsrk, context, kKeyLength);
}

Bytes derive_rrk(const Bytes &dsrk) {
  return rfc5295_kdf(dsrk, kLabelRrk, Bytes{}, kKeyLength);
}

Bytes derive_rik(const Bytes &rrk, Cryptosuite suite) {
  // RFC 6696: rIK = KDF(rRK, "Re-authentication Integrity Key@ietf.org" |
  //                       0x00 | cryptosuite | length)
  Bytes context{static_cast<std::uint8_t>(suite)};
  return rfc5295_kdf(rrk, kLabelRik, context, kKeyLength);
}

Bytes derive_rmsk(const Bytes &rrk, std::uint16_t seq) {
  // RFC 6696 Section 4.6: rMSK = KDF(rRK, rMSK Label | 0x00 | SEQ | length)
  Bytes context{static_cast<std::uint8_t>((seq >> 8) & 0xffU),
                static_cast<std::uint8_t>(seq & 0xffU)};
  return rfc5295_kdf(rrk, kLabelRmsk, context, kKeyLength);
}

KeyHierarchy derive_key_hierarchy(const Bytes &emsk, std::string_view realm,
                                 std::uint16_t seq, Cryptosuite suite) {
  KeyHierarchy keys;
  keys.dsrk = derive_dsrk(emsk, realm);
  keys.rrk = derive_rrk(keys.dsrk);
  keys.rik = derive_rik(keys.rrk, suite);
  keys.rmsk = derive_rmsk(keys.rrk, seq);
  return keys;
}

const char *error_string(ErpError error) noexcept {
  switch (error) {
  case ErpError::Ok:
    return "ok";
  case ErpError::TruncatedPacket:
    return "truncated EAP-ERP packet";
  case ErpError::LengthMismatch:
    return "EAP Length field mismatch";
  case ErpError::BadCode:
    return "unsupported EAP code (expected 5 or 6)";
  case ErpError::IllegalFlags:
    return "illegal Flags bit combination";
  case ErpError::TlvLengthOutOfBounds:
    return "TLV length out of bounds";
  case ErpError::MissingKeyName:
    return "missing keyName-NAI TLV";
  case ErpError::DuplicateKeyName:
    return "duplicate keyName-NAI TLV";
  case ErpError::BadKeyNameNai:
    return "malformed keyName-NAI";
  case ErpError::UnknownPeer:
    return "keyName-NAI not bound to a registered peer/domain";
  case ErpError::UnsupportedCryptosuite:
    return "cryptosuite disabled or unsupported by policy";
  case ErpError::BadTagLength:
    return "authentication tag length mismatch";
  case ErpError::AuthTagMismatch:
    return "authentication tag verification failed";
  case ErpError::SeqReplay:
    return "SEQ replay detected";
  case ErpError::SeqRollback:
    return "SEQ rollback detected";
  case ErpError::UnexpectedCode:
    return "server expects Code 5 EAP-Initiate/Re-auth";
  case ErpError::InternalError:
    return "internal error";
  }
  return "unknown error";
}

} // namespace erp6696
