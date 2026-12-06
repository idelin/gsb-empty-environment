// Development-only interop vector emitter. Build manually against the static
// library and pipe its JSON output to tools/interop_verify.js (Node built-in
// crypto acts as an independent oracle for HKDF/AES-128-GCM/HMAC-SHA256).
// This tool is not part of the CMake test targets.

#include <cstdio>

#include "gsb/auth/gsb_auth.hpp"

using namespace gsb::auth;

namespace {

Nonce toNonce(const char* hex) {
  const Bytes bytes = hexToBytes(hex);
  Nonce nonce{};
  for (std::size_t i = 0; i < kNonceSize && i < bytes.size(); ++i) {
    nonce[i] = bytes[i];
  }
  return nonce;
}

std::string hexArray(const std::array<std::uint8_t, 32>& value) {
  return toHex(ByteSpan(value));
}

}  // namespace

int main() {
  const Bytes shared_key = hexToBytes("00112233445566778899aabbccddeeff");
  const std::string id_a = "GW-G01";
  const std::string id_b = "DCU-B02";
  const Nonce r_a = toNonce("000102030405060708090a0b0c0d0e0f");
  const Nonce r_b = toNonce("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
  const std::uint64_t timestamp = 1700000000123ULL;

  const SessionKeyMaterial material =
      deriveSessionKeyMaterial(ByteSpan(shared_key), id_a, id_b, r_a, r_b);
  const DirectionKeys& keys = material.responder_to_initiator;

  AuthFrame frame;
  frame.version = kProtocolVersion;
  frame.stage = Stage::Respond;
  frame.direction = Direction::ResponderToInitiator;
  frame.initiator_id = id_a;
  frame.responder_id = id_b;
  frame.timestamp_ms = timestamp;
  frame.r_a = r_a;
  frame.r_b = r_b;

  StepPayload payload;
  payload.direction = Direction::ResponderToInitiator;
  payload.target_id = id_a;
  payload.r_a = r_a;
  payload.r_b = r_b;
  payload.confirm = computeKeyConfirmation(
      keys.mac_key, Direction::ResponderToInitiator, id_a, id_a, id_b, r_a, r_b);

  const Bytes plaintext = encodeStepPayload(payload).take();
  const Bytes aad = buildAad(frame);
  const Bytes sealed =
      gcmSeal(ByteSpan(keys.enc_key), ByteSpan(keys.gcm_iv), ByteSpan(aad),
              ByteSpan(plaintext))
          .take();
  frame.sealed = sealed;
  const Bytes wire = encodeFixedFrame(frame).take();

  std::printf("{\n");
  std::printf("  \"shared_key\": \"%s\",\n", toHex(ByteSpan(shared_key)).c_str());
  std::printf("  \"id_a\": \"%s\",\n", id_a.c_str());
  std::printf("  \"id_b\": \"%s\",\n", id_b.c_str());
  std::printf("  \"r_a\": \"%s\",\n", toHex(ByteSpan(r_a)).c_str());
  std::printf("  \"r_b\": \"%s\",\n", toHex(ByteSpan(r_b)).c_str());
  std::printf("  \"timestamp_ms\": %llu,\n",
              static_cast<unsigned long long>(timestamp));
  std::printf("  \"k_enc\": \"%s\",\n", toHex(ByteSpan(keys.enc_key)).c_str());
  std::printf("  \"k_mac\": \"%s\",\n", hexArray(keys.mac_key).c_str());
  std::printf("  \"gcm_iv\": \"%s\",\n", toHex(ByteSpan(keys.gcm_iv)).c_str());
  std::printf("  \"aad\": \"%s\",\n", toHex(ByteSpan(aad)).c_str());
  std::printf("  \"plaintext\": \"%s\",\n", toHex(ByteSpan(plaintext)).c_str());
  std::printf("  \"sealed\": \"%s\",\n", toHex(ByteSpan(sealed)).c_str());
  std::printf("  \"wire_fixed\": \"%s\"\n", toHex(ByteSpan(wire)).c_str());
  std::printf("}\n");
  return 0;
}
