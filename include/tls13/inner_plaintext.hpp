#ifndef TLS13_INNER_PLAINTEXT_HPP
#define TLS13_INNER_PLAINTEXT_HPP

#include "tls13/common.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace tls13 {

struct DecodedInnerPlaintext {
  ByteView content{};
  ContentType content_type = ContentType::ApplicationData;
  std::size_t padding_length = 0;

  Bytes copy_content() const {
    if (content.size == 0) {
      return Bytes{};
    }
    return Bytes(content.data, content.data + content.size);
  }
};

// Encode content || content_type || zero padding.  The complete
// TLSInnerPlaintext is bounded by the 2^14 record plaintext limit.
inline Result<Bytes> encode_inner_plaintext(
    ByteView content, ContentType content_type,
    std::size_t padding_length = 0) {
  const std::uint8_t type_byte = static_cast<std::uint8_t>(content_type);
  if (!is_known_content_type(type_byte)) {
    return Result<Bytes>::failure(Alert::UnexpectedMessage);
  }
  if (content.size != 0 && content.data == nullptr) {
    return Result<Bytes>::failure(Alert::UnexpectedMessage);
  }

  // One byte is always required for the real content type.
  if (content.size >= kMaxPlaintextLength) {
    return Result<Bytes>::failure(Alert::RecordOverflow);
  }
  const std::size_t without_padding = content.size + 1U;
  if (padding_length > kMaxPlaintextLength - without_padding) {
    return Result<Bytes>::failure(Alert::RecordOverflow);
  }

  const std::size_t total = without_padding + padding_length;
  Bytes encoded;
  encoded.reserve(total);
  if (content.size != 0) {
    encoded.insert(encoded.end(), content.data, content.data + content.size);
  }
  encoded.push_back(type_byte);
  encoded.resize(total, std::uint8_t{0});
  return Result<Bytes>::success(std::move(encoded));
}

// Decode TLSInnerPlaintext.  Trailing zero octets are padding; the last
// non-zero octet is the real content type.  An all-zero plaintext is a fatal
// unexpected_message condition (RFC 8446, Section 5.4).
inline Result<DecodedInnerPlaintext> decode_inner_plaintext(ByteView encoded) {
  if (encoded.size > kMaxPlaintextLength) {
    return Result<DecodedInnerPlaintext>::failure(Alert::RecordOverflow);
  }
  if (encoded.size == 0 || encoded.data == nullptr) {
    return Result<DecodedInnerPlaintext>::failure(Alert::UnexpectedMessage);
  }

  std::size_t type_end = encoded.size;
  while (type_end != 0 && encoded.data[type_end - 1U] == 0) {
    --type_end;
  }
  if (type_end == 0) {
    return Result<DecodedInnerPlaintext>::failure(Alert::UnexpectedMessage);
  }

  const std::size_t type_index = type_end - 1U;
  const std::uint8_t type_byte = encoded.data[type_index];
  if (!is_known_content_type(type_byte)) {
    return Result<DecodedInnerPlaintext>::failure(Alert::UnexpectedMessage);
  }

  DecodedInnerPlaintext decoded;
  decoded.content = ByteView(encoded.data, type_index);
  decoded.content_type = static_cast<ContentType>(type_byte);
  decoded.padding_length = encoded.size - type_end;
  return Result<DecodedInnerPlaintext>::success(decoded);
}

inline Status validate_plaintext_length(std::size_t length) noexcept {
  if (length > kMaxPlaintextLength) {
    return Status::failure(Alert::RecordOverflow);
  }
  return Status::success();
}

inline Status validate_ciphertext_length(std::size_t length) noexcept {
  if (length > kMaxCiphertextLength) {
    return Status::failure(Alert::RecordOverflow);
  }
  return Status::success();
}

// Combined record-size admission check used after AEAD decryption reports the
// plaintext length and the wire record reports the ciphertext length.
inline Status validate_record_lengths(std::size_t plaintext_length,
                                      std::size_t ciphertext_length) noexcept {
  const Status plaintext_status = validate_plaintext_length(plaintext_length);
  if (!plaintext_status.ok) {
    return plaintext_status;
  }
  return validate_ciphertext_length(ciphertext_length);
}

}  // namespace tls13

#endif  // TLS13_INNER_PLAINTEXT_HPP
