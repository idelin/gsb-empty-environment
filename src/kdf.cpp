#include "gsb/auth/kdf.hpp"

#include <cstring>

#include "gsb/auth/sha256.hpp"

namespace gsb::auth {

namespace {

void appendDomainString(Bytes& out, const char* label) {
  appendBytes(out, ByteSpan::fromCString(label));
}

Bytes buildDirectionInfo(Direction direction, const std::string& id_a,
                        const std::string& id_b) {
  Bytes info;
  appendDomainString(info, "GSB-AUTH/KDF-DIR/V1");
  info.push_back(static_cast<std::uint8_t>(direction));
  appendLengthString(info, id_a);
  appendLengthString(info, id_b);
  return info;
}

Bytes buildSessionInfo(const std::string& id_a, const std::string& id_b) {
  Bytes info;
  appendDomainString(info, "GSB-AUTH/KDF-SESSION/V1");
  appendLengthString(info, id_a);
  appendLengthString(info, id_b);
  return info;
}

}  // namespace

Bytes hkdfExtractSha256(ByteSpan salt, ByteSpan input_key_material) {
  std::array<std::uint8_t, 32> zero_salt{};
  const ByteSpan effective_salt = salt.empty() ? ByteSpan(zero_salt) : salt;
  const auto prk = hmacSha256(effective_salt, input_key_material);
  return Bytes(prk.begin(), prk.end());
}

Bytes hkdfExpandSha256(ByteSpan pseudorandom_key, ByteSpan info,
                       std::size_t length) {
  Bytes output;
  output.reserve(length);
  Bytes previous;
  std::uint8_t counter = 1;
  while (output.size() < length) {
    Bytes input = previous;
    appendBytes(input, info);
    input.push_back(counter);
    const auto block = hmacSha256(pseudorandom_key, ByteSpan(input));
    const std::size_t take =
        length - output.size() < block.size() ? length - output.size() : block.size();
    output.insert(output.end(), block.begin(), block.begin() + take);
    previous.assign(block.begin(), block.end());
    ++counter;
  }
  return output;
}

Bytes hkdfSha256(ByteSpan salt, ByteSpan ikm, ByteSpan info, std::size_t length) {
  const Bytes prk = hkdfExtractSha256(salt, ikm);
  return hkdfExpandSha256(ByteSpan(prk), info, length);
}

DirectionKeys deriveDirectionKeys(ByteSpan prk, Direction direction,
                                   const std::string& initiator_id,
                                   const std::string& responder_id) {
  const Bytes info = buildDirectionInfo(direction, initiator_id, responder_id);
  // 16 enc key + 32 MAC key + 12 GCM IV = 60 bytes.
  const Bytes okm = hkdfExpandSha256(prk, ByteSpan(info), 60);
  DirectionKeys keys;
  std::memcpy(keys.enc_key.data(), okm.data(), kGcmKeySize);
  std::memcpy(keys.mac_key.data(), okm.data() + 16, 32);
  std::memcpy(keys.gcm_iv.data(), okm.data() + 48, kGcmIvSize);
  return keys;
}

SessionKeyMaterial deriveSessionKeyMaterial(ByteSpan shared_key,
                                            const std::string& initiator_id,
                                            const std::string& responder_id,
                                            const Nonce& r_a, const Nonce& r_b) {
  Bytes salt;
  salt.reserve(kNonceSize * 2);
  appendBytes(salt, ByteSpan(r_a));
  appendBytes(salt, ByteSpan(r_b));

  const Bytes prk = hkdfExtractSha256(ByteSpan(salt), shared_key);

  SessionKeyMaterial material;
  const Bytes session_info = buildSessionInfo(initiator_id, responder_id);
  const Bytes session_key =
      hkdfExpandSha256(ByteSpan(prk), ByteSpan(session_info), 32);
  std::memcpy(material.session_key.data(), session_key.data(), 32);

  material.responder_to_initiator =
      deriveDirectionKeys(ByteSpan(prk), Direction::ResponderToInitiator,
                          initiator_id, responder_id);
  material.initiator_to_responder =
      deriveDirectionKeys(ByteSpan(prk), Direction::InitiatorToResponder,
                          initiator_id, responder_id);
  return material;
}

Bytes buildConfirmationMessage(Direction direction, const std::string& target_id,
                              const std::string& initiator_id,
                              const std::string& responder_id,
                              const Nonce& r_a, const Nonce& r_b) {
  Bytes message;
  appendDomainString(message, "GSB-AUTH/CONFIRM/V1");
  message.push_back(static_cast<std::uint8_t>(direction));
  appendLengthString(message, target_id);
  appendLengthString(message, initiator_id);
  appendLengthString(message, responder_id);
  appendBytes(message, ByteSpan(r_a));
  appendBytes(message, ByteSpan(r_b));
  return message;
}

ConfirmTag computeKeyConfirmation(ByteSpan mac_key, Direction direction,
                                  const std::string& target_id,
                                  const std::string& initiator_id,
                                  const std::string& responder_id,
                                  const Nonce& r_a, const Nonce& r_b) {
  const Bytes message = buildConfirmationMessage(
      direction, target_id, initiator_id, responder_id, r_a, r_b);
  const auto full = hmacSha256(mac_key, ByteSpan(message));
  ConfirmTag tag{};
  std::memcpy(tag.data(), full.data(), kConfirmTagSize);
  return tag;
}

}  // namespace gsb::auth
