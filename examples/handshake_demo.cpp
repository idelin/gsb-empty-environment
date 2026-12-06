// In-process demonstration of the GSB-Auth three-pass mutual handshake.
// Both endpoints run inside one process and exchange frames over queues;
// the same code works over CAN-Ethernet/UDP/TCP by moving the Bytes frames.

#include <cstdio>

#include "gsb/auth/gsb_auth.hpp"

using namespace gsb::auth;

namespace {

PeerConfig endpointConfig(const std::string& local_id, const std::string& peer_id,
                        FrameCodec codec) {
  PeerConfig config;
  config.local_id = local_id;
  config.peer_id = peer_id;
  // Pre-shared symmetric key provisioned out of band (16 bytes = AES-128).
  config.shared_key = hexToBytes("2b7e151628aed2a6abf7158809cf4f3c");
  config.codec = codec;
  return config;  // default SystemRng + SystemClock
}

bool runWithCodec(FrameCodec codec, const char* codec_name) {
  AuthPeer initiator(endpointConfig("GW-G01", "DCU-B02", codec),
                     PeerRole::Initiator);
  AuthPeer responder(endpointConfig("DCU-B02", "GW-G01", codec),
                     PeerRole::Responder);

  Result<Bytes> step1 = initiator.startInit();
  if (!step1.ok()) {
    std::printf("[%s] startInit failed: %s\n", codec_name,
                 authErrorName(step1.error()));
    return false;
  }

  Result<Bytes> step2 = responder.handleFrame(step1.value());
  if (!step2.ok()) {
    std::printf("[%s] responder rejected step1: %s\n", codec_name,
                 authErrorName(step2.error()));
    return false;
  }

  Result<Bytes> step3 = initiator.handleFrame(step2.value());
  if (!step3.ok()) {
    std::printf("[%s] initiator rejected step2: %s\n", codec_name,
                 authErrorName(step3.error()));
    return false;
  }

  Result<Bytes> done = responder.handleFrame(step3.value());
  if (!done.ok()) {
    std::printf("[%s] responder rejected step3: %s\n", codec_name,
                 authErrorName(done.error()));
    return false;
  }

  const SessionInfo* sa = initiator.session();
  const SessionInfo* sb = responder.session();
  if (sa == nullptr || sb == nullptr) {
    std::printf("[%s] missing session material\n", codec_name);
    return false;
  }

  std::printf("[%s] handshake OK: %s <-> %s\n", codec_name,
              sa->initiator_id.c_str(), sa->responder_id.c_str());
  std::printf("[%s] step sizes: f1=%zu f2=%zu f3=%zu bytes\n", codec_name,
              step1.value().size(), step2.value().size(), step3.value().size());
  std::printf("[%s] session key: %s\n", codec_name,
              toHex(ByteSpan(sa->session_key)).c_str());
  std::printf("[%s] peer session keys match: %s\n", codec_name,
              constantTimeEqual(ByteSpan(sa->session_key),
                                ByteSpan(sb->session_key))
                  ? "yes"
                  : "NO");
  return true;
}

}  // namespace

int main() {
  bool ok = true;
  ok &= runWithCodec(FrameCodec::Fixed, "fixed");
  ok &= runWithCodec(FrameCodec::Tlv, "tlv   ");
  std::printf(ok ? "demo completed successfully\n" : "demo failed\n");
  return ok ? 0 : 1;
}
