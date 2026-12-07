#pragma once

#include "dukpt_aes/aes.hpp"
#include "dukpt_aes/bytes.hpp"
#include "dukpt_aes/dukpt.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace dukpt {

enum class KeyPurpose {
  Pin,
  RequestMac,
  ResponseMac,
  RequestData,
  ResponseData
};

struct TypedKey {
  Bytes material;
  KeyUsage usage = KeyUsage::KeyDerivation;
  AesKeySize algorithm = AesKeySize::Bits128;
  KeyPurpose purpose = KeyPurpose::Pin;
};

struct SignedRequest {
  Ksn ksn;
  Bytes payload;
  Bytes mac;
};

struct SignedResponse {
  Ksn ksn;
  Bytes payload;
  Bytes mac;
};

KeyUsage usage_for_purpose(KeyPurpose purpose);
KeyPurpose purpose_for_usage(KeyUsage usage);

TypedKey derive_typed_key(const DukptAes& dukpt, const Ksn& ksn, KeyPurpose purpose,
                          std::optional<AesKeySize> output_size = std::nullopt);

void require_key_purpose(const TypedKey& key, KeyPurpose expected);

Bytes generate_mac(const TypedKey& key, KeyPurpose purpose, ByteView message);
Bytes generate_mac(const TypedKey& key, KeyPurpose purpose, ByteView message,
                   std::size_t tag_length);
bool verify_mac(const TypedKey& key, KeyPurpose purpose, ByteView message, ByteView tag);

Bytes encrypt_data(const TypedKey& key, KeyPurpose purpose, ByteView iv, ByteView plaintext);
Bytes decrypt_data(const TypedKey& key, KeyPurpose purpose, ByteView iv, ByteView ciphertext);

class AcquiringHost {
 public:
  explicit AcquiringHost(Bytes bdk);
  explicit AcquiringHost(ByteView bdk);

  TypedKey key_for(const Ksn& ksn, KeyPurpose purpose) const;

  CounterTracker& counters() noexcept { return counters_; }
  const CounterTracker& counters() const noexcept { return counters_; }

  void set_response_tag_length(std::size_t tag_length);

  bool verify_request_mac(const SignedRequest& request) const;
  SignedResponse process_request(const SignedRequest& request, ByteView response_payload);

 private:
  DukptAes dukpt_;
  CounterTracker counters_;
  std::size_t response_tag_length_ = Aes::BLOCK_SIZE;
};

class PosTerminal {
 public:
  explicit PosTerminal(Bytes bdk);
  explicit PosTerminal(ByteView bdk);

  TypedKey request_mac_key(const Ksn& ksn) const;
  TypedKey response_mac_key(const Ksn& ksn) const;
  TypedKey pin_key(const Ksn& ksn) const;
  TypedKey request_data_key(const Ksn& ksn) const;
  TypedKey response_data_key(const Ksn& ksn) const;

  Bytes sign_request(const Ksn& ksn, ByteView message) const;
  bool verify_response(const Ksn& ksn, ByteView response_message, ByteView response_mac) const;

  Bytes encrypt_request_data(const Ksn& ksn, ByteView iv, ByteView plaintext) const;
  Bytes decrypt_response_data(const Ksn& ksn, ByteView iv, ByteView ciphertext) const;

 private:
  DukptAes dukpt_;
};

}  // namespace dukpt
