// Minimal embeddable usage example for the nas5g library.
// Build with the project (target `nas5g_demo`) or compile directly:
//   clang++ -std=c++17 -Iinclude examples/basic_verify.cpp \
//     src/*.cpp -o nas5g_demo

#include "nas5g/nas5g.hpp"

#include <cstdio>

using namespace nas5g;

static Key128 deterministicKey(uint8_t seed) {
  Key128 key{};
  for (uint8_t& byte : key) {
    byte = seed;
    seed = static_cast<uint8_t>(seed + 1);
  }
  return key;
}

int main() {
  std::printf("== nas5g AMF NAS security verification demo ==\n");

  SecurityPolicy policy = SecurityPolicy::amfStrict();
  NasSecurityVerifier verifier(policy);

  Key128 kNasInt = deterministicKey(0x10);
  Key128 kNasEnc = deterministicKey(0x50);
  NasSecurityContext context;
  context.establish(kNasInt, kNasEnc,
                     AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                                        CipherAlgorithm::NEA2_AesCtr});
  verifier.attachContext(&context);

  // 1) A valid integrity-protected Security Mode Complete (COUNT=0).
  ByteVector smcComplete = buildSecurityModeCompleteInner();
  ProtectedMessageRequest request;
  request.direction = Direction::Uplink;
  request.headerType = SecurityHeaderType::IntegrityProtected;
  request.count = 0;
  request.kNasInt = kNasInt;
  request.kNasEnc = kNasEnc;
  request.algorithms = context.algorithms;
  request.innerMessage = smcComplete;
  ByteVector protectedPdu = buildProtectedNasMessage(request);

  VerificationResult ok = verifier.verify(ByteSpan(protectedPdu));
  std::printf("[1] protected SMC complete: accepted=%d mac=%d type=0x%02X "
              "count=%u (%s)\n",
              ok.accepted ? 1 : 0, ok.macVerified ? 1 : 0, ok.messageType,
              ok.count, ok.accepted ? "OK" : ok.detail.c_str());
  if (!ok.accepted) {
    return 1;
  }

  // 2) Replay the same PDU: COUNT tracking rejects it.
  VerificationResult replay = verifier.verify(ByteSpan(protectedPdu));
  std::printf("[2] replay same PDU: accepted=%d error=%s\n",
              replay.accepted ? 1 : 0, nasErrorName(replay.error));
  if (replay.accepted || replay.error != NasError::ReplayDetected) {
    return 1;
  }

  // 3) Plaintext signaling after the context is established is rejected.
  ByteVector plain = buildPlainNasMessage(kMsgRegistrationRequest);
  VerificationResult plainResult = verifier.verify(ByteSpan(plain));
  std::printf("[3] plain registration after context: accepted=%d error=%s\n",
              plainResult.accepted ? 1 : 0, nasErrorName(plainResult.error));
  if (plainResult.accepted ||
      plainResult.error != NasError::PlaintextAfterContext) {
    return 1;
  }

  // 4) A Security Mode algorithms octet proposing NEA0 is a downgrade.
  PolicyDecision downgrade = verifier.checkSecurityModeOctet(0x20);
  std::printf("[4] SMC algorithms 0x20 (NIA2/NEA0): allowed=%d error=%s\n",
              downgrade.allowed ? 1 : 0, nasErrorName(downgrade.error));
  if (downgrade.allowed ||
      downgrade.error != NasError::NullCipheringDenied) {
    return 1;
  }

  std::printf("demo completed: integrity, replay, plaintext and downgrade "
              "checks behaved as required\n");
  return 0;
}
