#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "tetra_aie/key_store.hpp"
#include "tetra_aie/security_header.hpp"
#include "tetra_aie/types.hpp"

namespace tetra {

// Adjudication outcome for a single received frame.
enum class Verdict {
  Accepted,
  RejectMalformed,   // header/PDU parsing failed
  RejectCleartext,   // cleartext frame on an encryption-mandatory channel
  RejectDowngrade,   // security class below the channel minimum
  RejectReflection,  // frame arrived on the wrong link direction
  RejectRollback,    // hyperframe number moved backwards
  RejectReplay,      // slot address not newer than the last accepted frame
  RejectRevokedKey,  // key number refers to a revoked key
  RejectNoKey,       // key unknown or not yet active
  RejectBadMac,      // HMAC-SHA-256 verification failed
};

struct ChannelPolicy {
  SecurityClass minimum_class = SecurityClass::Class3;
  bool allow_cleartext = false;
};

struct FrameResult {
  Verdict verdict = Verdict::RejectMalformed;
  std::vector<std::uint8_t> plaintext; // valid only when Accepted
};

// Derives the 256-bit encryption and integrity sub-keys from a session key.
void deriveSubKeys(const std::array<std::uint8_t, 32>& session_key,
                   std::array<std::uint8_t, 32>& enc_key,
                   std::array<std::uint8_t, 32>& int_key);

// Receive-side security gateway for one logical channel. The host feeds
// every frame together with the MAC-layer slot address before RLC
// decapsulation; the gateway enforces channel policy, key lifecycle,
// direction, rollback and replay rules, then verifies integrity and
// decrypts.
class SecurityGateway {
public:
  SecurityGateway(Direction receive_direction, ChannelPolicy policy);

  KeyStore& keyStore() { return key_store_; }
  const KeyStore& keyStore() const { return key_store_; }

  bool applyKmmPdu(const std::vector<std::uint8_t>& pdu) {
    return key_store_.applyKmmPdu(pdu);
  }

  FrameResult processFrame(const SlotAddress& slot,
                           const std::vector<std::uint8_t>& frame);

  // Builds a protected frame for transmission / test purposes, using the
  // session key currently resolvable in the supplied store.
  static std::vector<std::uint8_t>
  buildFrame(const KeyStore& store, const SlotAddress& slot,
             SecurityClass cls, KeyType key_type, std::uint8_t key_number,
             const std::vector<std::uint8_t>& plaintext);

private:
  Direction receive_direction_;
  ChannelPolicy policy_;
  KeyStore key_store_;

  // Per-direction monotonic slot tracking for rollback/replay defence.
  std::array<SlotAddress, 2> last_accepted_{};
  std::array<bool, 2> have_accepted_{};
};

} // namespace tetra
