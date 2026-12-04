// SPDX-License-Identifier: MIT
//
// AES-CCM* implementation for Zigbee (IEEE 802.15.4 / Zigbee PRO R22).
// Parameters: AES-128 via injected callback, L=2 length field, 13-byte
// Zigbee nonce (IEEE(8) || Frame Counter LE(4) || Security Control(1)),
// tag lengths M in {0,4,8,16}. M=0 is the CCM* no-security variant.

#include "zigbee_audit/zigbee_audit.hpp"

#include <cstring>

namespace zigbee_audit {

const char* status_name(Status status) noexcept {
  switch (status) {
    case Status::Ok: return "Ok";
    case Status::InvalidArgument: return "InvalidArgument";
    case Status::AesProviderMissing: return "AesProviderMissing";
    case Status::BufferTooSmall: return "BufferTooSmall";
    case Status::TruncatedFrame: return "TruncatedFrame";
    case Status::MalformedFrameControl: return "MalformedFrameControl";
    case Status::AuxHeaderTruncated: return "AuxHeaderTruncated";
    case Status::SecurityHeaderMissing: return "SecurityHeaderMissing";
    case Status::SecurityNotEnabled: return "SecurityNotEnabled";
    case Status::UnsupportedSecurityLevel: return "UnsupportedSecurityLevel";
    case Status::UnsupportedKeyIdentifier: return "UnsupportedKeyIdentifier";
    case Status::SecurityLevelDowngrade: return "SecurityLevelDowngrade";
    case Status::MicVerificationFailed: return "MicVerificationFailed";
    case Status::ReplayFrameCounter: return "ReplayFrameCounter";
    case Status::CounterSaturatedLocked: return "CounterSaturatedLocked";
    case Status::UnknownSender: return "UnknownSender";
    case Status::SenderIdentityMismatch: return "SenderIdentityMismatch";
    case Status::ApsSourceAddressMismatch: return "ApsSourceAddressMismatch";
    case Status::UnknownKeySequence: return "UnknownKeySequence";
    case Status::StaleKeySequence: return "StaleKeySequence";
    case Status::DefaultTcKeyBlocked: return "DefaultTcKeyBlocked";
    case Status::LinkKeyNotProvisioned: return "LinkKeyNotProvisioned";
    case Status::ApsParseError: return "ApsParseError";
    case Status::InternalError: return "InternalError";
  }
  return "UnknownStatus";
}

const char* status_description(Status status) noexcept {
  switch (status) {
    case Status::Ok: return "frame accepted by all audit checks";
    case Status::InvalidArgument: return "invalid parameter or unsupported length";
    case Status::AesProviderMissing: return "AES-128 block callback is not installed";
    case Status::BufferTooSmall: return "output buffer is too small";
    case Status::TruncatedFrame: return "frame is shorter than the header requires";
    case Status::MalformedFrameControl: return "frame control field is inconsistent";
    case Status::AuxHeaderTruncated: return "Auxiliary Header is truncated";
    case Status::SecurityHeaderMissing: return "security bit set but Auxiliary Header absent";
    case Status::SecurityNotEnabled: return "frame has no security while policy requires it";
    case Status::UnsupportedSecurityLevel: return "Security Level value is reserved/unsupported";
    case Status::UnsupportedKeyIdentifier: return "Key Identifier is not supported by policy";
    case Status::SecurityLevelDowngrade: return "Security Level is below the enforced policy floor";
    case Status::MicVerificationFailed: return "AES-CCM* MIC verification failed (tampered or wrong key)";
    case Status::ReplayFrameCounter: return "Frame Counter is not greater than the last accepted value";
    case Status::CounterSaturatedLocked: return "counter reached 0xFFFFFFFF and the key/counter is locked against wrap";
    case Status::UnknownSender: return "sender IEEE cannot be resolved from the device registry";
    case Status::SenderIdentityMismatch: return "claimed IEEE source address does not match the registered NWK address";
    case Status::ApsSourceAddressMismatch: return "APS Auxiliary Header IEEE differs from the NWK-authenticated sender";
    case Status::UnknownKeySequence: return "Key Sequence Number has no provisioned key";
    case Status::StaleKeySequence: return "Key Sequence Number is not the active network key sequence";
    case Status::DefaultTcKeyBlocked: return "global default Trust Center key used after unique link key negotiation";
    case Status::LinkKeyNotProvisioned: return "required Trust Center link key is not provisioned";
    case Status::ApsParseError: return "embedded APS frame could not be parsed";
    case Status::InternalError: return "internal audit error";
  }
  return "unknown status";
}

int mic_length_for_level(std::uint8_t security_level) noexcept {
  switch (security_level & 0x07u) {
    case 0: return 0;
    case 1: return 4;
    case 2: return 8;
    case 3: return 16;
    case 4: return 4;
    case 5: return 8;
    case 6: return 16;
    default: return -1; // 7 reserved
  }
}

bool level_encrypts_payload(std::uint8_t security_level) noexcept {
  const std::uint8_t level = security_level & 0x07u;
  return level >= 4 && level <= 6;
}

std::uint16_t le_read_u16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t le_read_u32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

void le_write_u16(std::uint8_t* p, std::uint16_t value) noexcept {
  p[0] = static_cast<std::uint8_t>(value & 0xFFu);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void le_write_u32(std::uint8_t* p, std::uint32_t value) noexcept {
  p[0] = static_cast<std::uint8_t>(value & 0xFFu);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

Ieee64 ieee_from_u64(std::uint64_t canonical_eui64) noexcept {
  Ieee64 address{};
  for (int i = 0; i < 8; ++i) {
    address[i] = static_cast<std::uint8_t>((canonical_eui64 >> (8 * i)) & 0xFFu);
  }
  return address;
}

std::uint64_t ieee_to_u64(const Ieee64& address) noexcept {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(address[i]) << (8 * i);
  }
  return value;
}

std::string ieee_to_string(const Ieee64& address) {
  static const char* hex = "0123456789ABCDEF";
  std::string result;
  result.resize(8 * 3 - 1);
  for (int i = 0; i < 8; ++i) {
    result[3 * i] = hex[(address[7 - i] >> 4) & 0x0F];
    result[3 * i + 1] = hex[address[7 - i] & 0x0F];
    if (i < 7) result[3 * i + 2] = ':';
  }
  return result;
}

bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                         std::size_t length) noexcept {
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < length; ++i) {
    diff = static_cast<std::uint8_t>(diff ^ static_cast<std::uint8_t>(a[i] ^ b[i]));
  }
  return diff == 0;
}

std::uint8_t apply_effective_level(std::uint8_t wire_security_control,
                                   std::uint8_t effective_level) noexcept {
  return static_cast<std::uint8_t>((wire_security_control & 0xF8u) |
                                   (effective_level & 0x07u));
}

void ccm_build_nonce13(const std::uint8_t ieee[8], std::uint32_t frame_counter,
                       std::uint8_t security_control,
                       std::uint8_t nonce[13]) noexcept {
  std::memcpy(nonce, ieee, kIeeeLen);
  le_write_u32(nonce + 8, frame_counter);
  nonce[12] = security_control;
}

namespace {

constexpr std::size_t kBlockSize = 16;

void aes_block(const AesProvider& aes, const std::uint8_t key[kAesKeyLen],
               const std::uint8_t input[kBlockSize],
               std::uint8_t output[kBlockSize]) noexcept {
  aes.encrypt_block(key, input, output, aes.context);
}

// Streaming CBC-MAC chaining value with zero padding of the final partial
// block (CCM pads both AAD and message to the 16-byte block boundary).
class CbcMacStream {
 public:
  CbcMacStream(const AesProvider& aes, const std::uint8_t key[kAesKeyLen],
               const std::uint8_t b0[kBlockSize]) noexcept
      : aes_(aes), key_(key) {
    aes_block(aes_, key_, b0, chain_);
  }

  void feed(const std::uint8_t* data, std::size_t length) noexcept {
    while (length > 0) {
      const std::size_t take = std::min(length, kBlockSize - fill_);
      std::memcpy(buffer_ + fill_, data, take);
      fill_ += take;
      data += take;
      length -= take;
      if (fill_ == kBlockSize) process_block();
    }
  }

  void finish_zero_padded() noexcept {
    if (fill_ != 0) {
      while (fill_ < kBlockSize) buffer_[fill_++] = 0;
      process_block();
    }
  }

  const std::uint8_t* mac() const noexcept { return chain_; }

 private:
  void process_block() noexcept {
    std::uint8_t input[kBlockSize];
    for (std::size_t i = 0; i < kBlockSize; ++i) {
      input[i] = static_cast<std::uint8_t>(chain_[i] ^ buffer_[i]);
    }
    aes_block(aes_, key_, input, chain_);
    fill_ = 0;
  }

  const AesProvider& aes_;
  const std::uint8_t* key_;
  std::uint8_t chain_[kBlockSize]{};
  std::uint8_t buffer_[kBlockSize]{};
  std::size_t fill_ = 0;
};

// CCM counter block A_i: flags (L'=1 -> 0x01) || nonce13 || counter BE16.
void build_counter_block(const std::uint8_t nonce13[kCcmNonceLen],
                         std::uint16_t counter,
                         std::uint8_t block[kBlockSize]) noexcept {
  block[0] = 0x01; // reserved bits zero, L-1 = 1 (L = 2)
  std::memcpy(block + 1, nonce13, kCcmNonceLen);
  block[14] = static_cast<std::uint8_t>((counter >> 8) & 0xFFu);
  block[15] = static_cast<std::uint8_t>(counter & 0xFFu);
}

void ctr_crypt(const AesProvider& aes, const std::uint8_t key[kAesKeyLen],
               const std::uint8_t nonce13[kCcmNonceLen],
               const std::uint8_t* input, std::size_t length,
               std::uint8_t* output) noexcept {
  std::uint16_t block_counter = 1; // A0 is reserved for MIC masking
  std::size_t offset = 0;
  while (offset < length) {
    std::uint8_t counter_block[kBlockSize];
    std::uint8_t keystream[kBlockSize];
    build_counter_block(nonce13, block_counter, counter_block);
    aes_block(aes, key, counter_block, keystream);
    const std::size_t chunk = std::min<std::size_t>(kBlockSize, length - offset);
    for (std::size_t i = 0; i < chunk; ++i) {
      output[offset + i] =
          static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
    }
    offset += chunk;
    ++block_counter;
  }
}

// Compute the on-wire MIC: first M bytes of CBC-MAC(T) XOR AES(A0).
Status compute_wire_mic(const CcmParams& params,
                       const std::uint8_t nonce13[kCcmNonceLen],
                       std::uint8_t mic_length,
                       const std::uint8_t* plaintext, std::size_t plaintext_len,
                       std::uint8_t mic_out[16]) noexcept {
  const std::uint8_t m = static_cast<std::uint8_t>(mic_length);
  if (m == 0) return Status::Ok;
  if (plaintext_len > 0xFFFFu || params.aad_length > 0xFF00u) {
    return Status::InvalidArgument; // L=2 length field / AAD prefix limit
  }

  std::uint8_t flags = 0x01; // L' = 1
  if (params.aad_length != 0) flags |= 0x40; // Adata
  flags |= static_cast<std::uint8_t>(((m / 2u - 1u) & 0x07u) << 3); // M'

  std::uint8_t b0[kBlockSize];
  b0[0] = flags;
  std::memcpy(b0 + 1, nonce13, kCcmNonceLen);
  b0[14] = static_cast<std::uint8_t>((plaintext_len >> 8) & 0xFFu);
  b0[15] = static_cast<std::uint8_t>(plaintext_len & 0xFFu);

  CbcMacStream mac(*params.aes, params.key, b0);
  if (params.aad_length != 0) {
    // 2-byte big-endian AAD length prefix (aLen < 65280).
    std::uint8_t aad_prefix[2] = {
        static_cast<std::uint8_t>((params.aad_length >> 8) & 0xFFu),
        static_cast<std::uint8_t>(params.aad_length & 0xFFu)};
    mac.feed(aad_prefix, sizeof(aad_prefix));
    mac.feed(params.aad, params.aad_length);
    mac.finish_zero_padded();
  }
  mac.feed(plaintext, plaintext_len);
  mac.finish_zero_padded();

  std::uint8_t a0[kBlockSize];
  std::uint8_t s0[kBlockSize];
  build_counter_block(nonce13, 0, a0);
  aes_block(*params.aes, params.key, a0, s0);
  for (std::uint8_t i = 0; i < m; ++i) {
    mic_out[i] = static_cast<std::uint8_t>(mac.mac()[i] ^ s0[i]);
  }
  return Status::Ok;
}

Status validate_common(const CcmParams& params) noexcept {
  if (params.aes == nullptr || !params.aes->valid()) {
    return Status::AesProviderMissing;
  }
  if (params.key == nullptr || params.ieee == nullptr) {
    return Status::InvalidArgument;
  }
  if (params.input_length > 0 && params.input == nullptr) {
    return Status::InvalidArgument;
  }
  const int m = mic_length_for_level(params.security_control);
  if (m < 0) return Status::UnsupportedSecurityLevel;
  if (params.input_length > 0xFFFFu) return Status::InvalidArgument;
  return Status::Ok;
}

} // namespace

Status ccm_star_seal(const CcmParams& params, std::size_t* output_length) noexcept {
  const Status valid = validate_common(params);
  if (valid != Status::Ok) return valid;

  const int mic_len = mic_length_for_level(params.security_control);
  const bool encrypt = level_encrypts_payload(params.security_control);
  const std::size_t mic_bytes = static_cast<std::size_t>(mic_len);
  const std::size_t total = params.input_length + mic_bytes;
  if (params.output_capacity < total) return Status::BufferTooSmall;
  if (output_length != nullptr) *output_length = total;

  std::uint8_t nonce13[kCcmNonceLen];
  ccm_build_nonce13(params.ieee, params.frame_counter,
                    params.nonce_security_control, nonce13);

  if (encrypt) {
    ctr_crypt(*params.aes, params.key, nonce13, params.input,
              params.input_length, params.output);
  } else if (params.input_length != 0) {
    std::memcpy(params.output, params.input, params.input_length);
  }

  if (mic_bytes != 0) {
    std::uint8_t mic[16]{};
    // MAC is computed over the plaintext (CCM authenticates the message).
    const Status mic_status =
        compute_wire_mic(params, nonce13, static_cast<std::uint8_t>(mic_bytes),
                         params.input, params.input_length, mic);
    if (mic_status != Status::Ok) return mic_status;
    std::memcpy(params.output + params.input_length, mic, mic_bytes);
  }
  return Status::Ok;
}

Status ccm_star_open(const CcmParams& params, std::size_t* output_length) noexcept {
  const Status valid = validate_common(params);
  if (valid != Status::Ok) return valid;

  const int mic_len = mic_length_for_level(params.security_control);
  const bool encrypt = level_encrypts_payload(params.security_control);
  const std::size_t mic_bytes = static_cast<std::size_t>(mic_len);
  if (params.input_length < mic_bytes) return Status::TruncatedFrame;
  const std::size_t plaintext_len = params.input_length - mic_bytes;
  if (plaintext_len > 0xFFFFu) return Status::InvalidArgument;
  if (params.output_capacity < plaintext_len) return Status::BufferTooSmall;
  if (output_length != nullptr) *output_length = plaintext_len;

  std::uint8_t nonce13[kCcmNonceLen];
  ccm_build_nonce13(params.ieee, params.frame_counter,
                    params.nonce_security_control, nonce13);

  const std::uint8_t* received_mic = params.input + plaintext_len;

  // Recover plaintext first (CCM verifies the MAC over the decrypted
  // message); the tag comparison itself is constant time.
  if (encrypt) {
    ctr_crypt(*params.aes, params.key, nonce13, params.input, plaintext_len,
              params.output);
  } else if (plaintext_len != 0) {
    std::memcpy(params.output, params.input, plaintext_len);
  }

  if (mic_bytes == 0) {
    return Status::Ok; // Security Level 0: no authentication in CCM*
  }

  CcmParams mac_params = params;
  mac_params.input = params.output;
  mac_params.input_length = plaintext_len;
  std::uint8_t expected_mic[16]{};
  const Status mic_status =
      compute_wire_mic(mac_params, nonce13, static_cast<std::uint8_t>(mic_bytes),
                        params.output, plaintext_len, expected_mic);
  if (mic_status != Status::Ok) return mic_status;

  if (!constant_time_equal(expected_mic, received_mic, mic_bytes)) {
    return Status::MicVerificationFailed;
  }
  return Status::Ok;
}

} // namespace zigbee_audit
