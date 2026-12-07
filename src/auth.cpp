#include "dukpt_aes/auth.hpp"

#include "dukpt_aes/cmac.hpp"
#include "dukpt_aes/error.hpp"

#include <utility>

namespace dukpt {

KeyUsage usage_for_purpose(KeyPurpose purpose) {
  switch (purpose) {
    case KeyPurpose::Pin: return KeyUsage::PinEncryption;
    case KeyPurpose::RequestMac: return KeyUsage::MacGeneration;
    case KeyPurpose::ResponseMac: return KeyUsage::MacVerification;
    case KeyPurpose::RequestData: return KeyUsage::DataEncryption;
    case KeyPurpose::ResponseData: return KeyUsage::DataDecryption;
  }
  throw DukptError(ErrorCode::InvalidArgument, "unknown key purpose");
}

KeyPurpose purpose_for_usage(KeyUsage usage) {
  switch (usage) {
    case KeyUsage::PinEncryption: return KeyPurpose::Pin;
    case KeyUsage::MacGeneration: return KeyPurpose::RequestMac;
    case KeyUsage::MacVerification: return KeyPurpose::ResponseMac;
    case KeyUsage::DataEncryption: return KeyPurpose::RequestData;
    case KeyUsage::DataDecryption: return KeyPurpose::ResponseData;
    default:
      throw DukptError(ErrorCode::KeyPurposeMismatch,
                       "key usage is not a transaction request/response purpose");
  }
}

TypedKey derive_typed_key(const DukptAes& dukpt, const Ksn& ksn, KeyPurpose purpose,
                          std::optional<AesKeySize> output_size) {
  const KeyUsage usage = usage_for_purpose(purpose);
  const AesKeySize size = output_size.value_or(dukpt.bdk_key_size());
  const DerivedKey derived = dukpt.derive_working_key(ksn, usage, size);
  return TypedKey{derived.material, usage, size, purpose};
}

void require_key_purpose(const TypedKey& key, KeyPurpose expected) {
  if (key.purpose != expected || key.usage != usage_for_purpose(expected)) {
    throw DukptError(ErrorCode::KeyPurposeMismatch,
                     "key purpose/usage does not match the requested cryptographic operation");
  }
  if (key.material.size() != aes_key_byte_length(key.algorithm)) {
    throw DukptError(ErrorCode::InvalidKeyLength, "typed key material has an invalid length");
  }
}

Bytes generate_mac(const TypedKey& key, KeyPurpose purpose, ByteView message) {
  return generate_mac(key, purpose, message, Aes::BLOCK_SIZE);
}

Bytes generate_mac(const TypedKey& key, KeyPurpose purpose, ByteView message,
                   std::size_t tag_length) {
  require_key_purpose(key, purpose);
  return aes_cmac(key.material, message, tag_length);
}

bool verify_mac(const TypedKey& key, KeyPurpose purpose, ByteView message, ByteView tag) {
  require_key_purpose(key, purpose);
  return aes_cmac_verify(key.material, message, tag);
}

Bytes encrypt_data(const TypedKey& key, KeyPurpose purpose, ByteView iv, ByteView plaintext) {
  require_key_purpose(key, purpose);
  return aes_cbc_encrypt(key.material, iv, plaintext);
}

Bytes decrypt_data(const TypedKey& key, KeyPurpose purpose, ByteView iv,
                   ByteView ciphertext) {
  require_key_purpose(key, purpose);
  return aes_cbc_decrypt(key.material, iv, ciphertext);
}

AcquiringHost::AcquiringHost(Bytes bdk) : dukpt_(std::move(bdk)) {}

AcquiringHost::AcquiringHost(ByteView bdk) : dukpt_(bdk) {}

TypedKey AcquiringHost::key_for(const Ksn& ksn, KeyPurpose purpose) const {
  return derive_typed_key(dukpt_, ksn, purpose);
}

void AcquiringHost::set_response_tag_length(std::size_t tag_length) {
  if (tag_length == 0 || tag_length > Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::InvalidArgument, "response CMAC tag length must be 1..16 bytes");
  }
  response_tag_length_ = tag_length;
}

bool AcquiringHost::verify_request_mac(const SignedRequest& request) const {
  const TypedKey request_key = key_for(request.ksn, KeyPurpose::RequestMac);
  return verify_mac(request_key, KeyPurpose::RequestMac, request.payload,
                     ByteView(request.mac));
}

SignedResponse AcquiringHost::process_request(const SignedRequest& request,
                                             ByteView response_payload) {
  if (request.mac.empty() || request.mac.size() > Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::MacVerificationFailed, "request CMAC must be 1..16 bytes");
  }

  counters_.check(request.ksn);

  const TypedKey request_key = key_for(request.ksn, KeyPurpose::RequestMac);
  if (!verify_mac(request_key, KeyPurpose::RequestMac, request.payload,
                  ByteView(request.mac))) {
    throw DukptError(ErrorCode::MacVerificationFailed, "request CMAC verification failed");
  }

  counters_.commit(request.ksn);

  const TypedKey response_key = key_for(request.ksn, KeyPurpose::ResponseMac);
  SignedResponse response;
  response.ksn = request.ksn;
  response.payload.assign(response_payload.data(),
                          response_payload.data() + response_payload.size());
  response.mac = generate_mac(response_key, KeyPurpose::ResponseMac,
                             ByteView(response.payload), response_tag_length_);
  return response;
}

PosTerminal::PosTerminal(Bytes bdk) : dukpt_(std::move(bdk)) {}

PosTerminal::PosTerminal(ByteView bdk) : dukpt_(bdk) {}

TypedKey PosTerminal::request_mac_key(const Ksn& ksn) const {
  return derive_typed_key(dukpt_, ksn, KeyPurpose::RequestMac);
}

TypedKey PosTerminal::response_mac_key(const Ksn& ksn) const {
  return derive_typed_key(dukpt_, ksn, KeyPurpose::ResponseMac);
}

TypedKey PosTerminal::pin_key(const Ksn& ksn) const {
  return derive_typed_key(dukpt_, ksn, KeyPurpose::Pin);
}

TypedKey PosTerminal::request_data_key(const Ksn& ksn) const {
  return derive_typed_key(dukpt_, ksn, KeyPurpose::RequestData);
}

TypedKey PosTerminal::response_data_key(const Ksn& ksn) const {
  return derive_typed_key(dukpt_, ksn, KeyPurpose::ResponseData);
}

Bytes PosTerminal::sign_request(const Ksn& ksn, ByteView message) const {
  const TypedKey key = request_mac_key(ksn);
  return generate_mac(key, KeyPurpose::RequestMac, message);
}

bool PosTerminal::verify_response(const Ksn& ksn, ByteView response_message,
                                  ByteView response_mac) const {
  const TypedKey key = response_mac_key(ksn);
  return verify_mac(key, KeyPurpose::ResponseMac, response_message, response_mac);
}

Bytes PosTerminal::encrypt_request_data(const Ksn& ksn, ByteView iv,
                                       ByteView plaintext) const {
  const TypedKey key = request_data_key(ksn);
  return encrypt_data(key, KeyPurpose::RequestData, iv, plaintext);
}

Bytes PosTerminal::decrypt_response_data(const Ksn& ksn, ByteView iv,
                                         ByteView ciphertext) const {
  const TypedKey key = response_data_key(ksn);
  return decrypt_data(key, KeyPurpose::ResponseData, iv, ciphertext);
}

}  // namespace dukpt
